#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <map>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/Utils/FilamentMatcher.hpp"
#include "slic3r/Utils/QidiPrinterAgent.hpp"
#include "slic3r/Utils/bambu_networking.hpp"

using namespace Slic3r;

namespace {

// Abridged from the officiall_filas_list.cfg QIDI ships in its printer configs.
const char* const qidi_dict_sample = R"([fila1]
filament = PLA
min_temp = 190
max_temp = 240
type = PLA

[fila2]
filament = PLA Matte
min_temp = 190
max_temp = 240
type = PLA

[fila9]
filament =
type =

[colordict]
1 = #FAFAFA
2 = #060606

[vendor_list]
0 = Generic
1 = QIDI
)";

struct QidiPreset
{
    std::string name;
    std::string type;
    std::string vendor     = "QIDI";
    bool        compatible = true;
};

struct QidiFilaments
{
    PresetCollection coll{Preset::TYPE_FILAMENT, Preset::filament_options(),
                          static_cast<const PrintRegionConfig&>(FullPrintConfig::defaults())};

    // Loaded first and flagged after, since a load can move the presets already in the collection.
    explicit QidiFilaments(const std::vector<QidiPreset>& presets)
    {
        for (const QidiPreset& spec : presets) {
            DynamicPrintConfig cfg;
            cfg.set_key_value("filament_type", new ConfigOptionStrings{spec.type});
            cfg.set_key_value("filament_vendor", new ConfigOptionStrings{spec.vendor});
            coll.load_preset("", spec.name, cfg, /*select=*/false);
        }
        for (const QidiPreset& spec : presets) {
            Preset* p        = coll.find_preset(spec.name, false);
            p->filament_id   = "OF-" + spec.name;
            p->is_system     = true;
            p->is_visible    = true;
            p->is_compatible = spec.compatible;
        }
    }

    std::string preset_for(const FilamentMatchInput& input) const { return FilamentMatcher::resolve(&coll, input).preset_name; }
};

// Slot 0's save_variables as older firmware writes them: indexes into officiall_filas_list.cfg.
nlohmann::json numeric_slot(int vendor, int filament, int color)
{
    return {{"vendor_slot0", vendor}, {"filament_slot0", filament}, {"color_slot0", color}};
}

// Slot 0 as newer firmware writes it: the vendor index, QIDI's material code and a hex color list in
// save_variables, and what the code stands for in multi_color_controller.
nlohmann::json coded_slot_variables(const std::string& color, int vendor = 1)
{
    return {{"vendor_slot0", vendor}, {"filament_slot0", "QFG03"}, {"color_slot0", nlohmann::json::array({color})}};
}

nlohmann::json coded_slot_status(const std::string& vendor, const std::string& product, const std::string& type)
{
    return {{"multi_color_controller",
             {{"box",
               {{"box0_filament_info_0_vendor_str", vendor},
                {"box0_filament_info_0_filament_str", product},
                {"box0_filament_info_0_filament_type", type}}}}}};
}

} // namespace

TEST_CASE("The filament dictionary is read by section", "[QidiPrinterAgent]")
{
    const auto dict = QidiPrinterAgent::parse_filament_dict(qidi_dict_sample);

    CHECK(dict.vendors == std::map<int, std::string>{{0, "Generic"}, {1, "QIDI"}});
    CHECK(dict.filaments.at(1) == "PLA");
    CHECK(dict.filaments.at(2) == "PLA Matte");
    CHECK(dict.colors.at(2) == "#060606");
}

TEST_CASE("A numeric slot tells the matcher its dictionary names, with its indexes under the series prefix", "[QidiPrinterAgent]")
{
    const auto dict = QidiPrinterAgent::parse_filament_dict(qidi_dict_sample);

    const auto in = QidiPrinterAgent::slot_match_input(dict, "1", numeric_slot(1, 2, 2), {}, 0, nullptr);
    CHECK(in.prefix == "QD_1");
    CHECK(in.vendor_name == "QIDI");
    CHECK(in.vendor_type == 1);
    CHECK(in.filament_idx == 2);
    CHECK(in.filament_name == "PLA Matte");
    CHECK(in.tray_type == "PLA");
    CHECK(in.color == "#060606");
}

TEST_CASE("A slot of a printer with no numeric series has no prefix", "[QidiPrinterAgent]")
{
    const auto dict   = QidiPrinterAgent::parse_filament_dict(qidi_dict_sample);
    const std::string series = GENERATE(std::string(), std::string("x-max"));
    CAPTURE(series);

    CHECK(QidiPrinterAgent::slot_match_input(dict, series, numeric_slot(1, 2, 2), {}, 0, nullptr).prefix.empty());
}

TEST_CASE("A numeric slot's indexes the dictionary does not list give no names", "[QidiPrinterAgent]")
{
    const auto dict = QidiPrinterAgent::parse_filament_dict(qidi_dict_sample);
    const auto in   = QidiPrinterAgent::slot_match_input(dict, "1", numeric_slot(5, 30, 7), {}, 0, nullptr);

    CHECK(in.vendor_name.empty());
    CHECK(in.vendor_type == 5);
    CHECK(in.filament_name.empty());
    CHECK(in.filament_idx == 30);
    CHECK(in.tray_type == "PLA");
    CHECK(in.color.empty());
}

TEST_CASE("A coded slot tells the matcher the vendor, product and type its Box reports", "[QidiPrinterAgent]")
{
    const auto dict = QidiPrinterAgent::parse_filament_dict(qidi_dict_sample);

    const auto in = QidiPrinterAgent::slot_match_input(dict, "1", coded_slot_variables("060606"),
                                                       coded_slot_status("QIDI", "PETG Tough", "PETG"), 0, nullptr);
    CHECK(in.vendor_name == "QIDI");
    CHECK(in.filament_name == "PETG Tough");
    CHECK(in.tray_type == "PETG");
    CHECK(in.color == "060606");
    // The material code indexes nothing in the dictionary, so no id is composed from the indexes
    CHECK(in.vendor_type == -1);
    CHECK(in.filament_idx == -1);
    CHECK(in.prefix == "QD_1");
}

TEST_CASE("A coded slot whose Box reports nothing goes on as PLA with no names", "[QidiPrinterAgent]")
{
    const auto dict = QidiPrinterAgent::parse_filament_dict(qidi_dict_sample);
    const auto in   = QidiPrinterAgent::slot_match_input(dict, "1", coded_slot_variables("060606"), {}, 0, nullptr);

    CHECK(in.vendor_name.empty());
    CHECK(in.filament_name.empty());
    CHECK(in.tray_type == "PLA");
}

TEST_CASE("A slot's type is one the profiles define, else the static ladder's", "[QidiPrinterAgent]")
{
    CHECK(QidiPrinterAgent::slot_tray_type(nullptr, "PLA-CF") == "PLA");

    QidiFilaments with_cf({{"QIDI PLA-CF", "PLA-CF"}, {"QIDI PLA", "PLA"}});
    CHECK(QidiPrinterAgent::slot_tray_type(&with_cf.coll, "PLA-CF") == "PLA-CF");
    CHECK(QidiPrinterAgent::slot_tray_type(&with_cf.coll, "PLA Matte") == "PLA");

    QidiFilaments no_cf({{"QIDI PLA", "PLA"}});
    CHECK(QidiPrinterAgent::slot_tray_type(&no_cf.coll, "PLA-CF") == "PLA");
}

TEST_CASE("A numeric slot named by the dictionary takes the vendor's preset of that name", "[QidiPrinterAgent]")
{
    QidiFilaments f({{"QIDI PLA Rapido", "PLA"}, {"QIDI PLA Matte", "PLA"}});
    const auto    dict = QidiPrinterAgent::parse_filament_dict(qidi_dict_sample);

    CHECK(f.preset_for(QidiPrinterAgent::slot_match_input(dict, "1", numeric_slot(1, 2, 2), {}, 0, &f.coll)) == "QIDI PLA Matte");
}

// A Max 4 on current firmware with three Box slots loaded, as reported in the field: each takes its own
// preset, where matching the material code by type alone synced both PETG spools as Generic PETG.
TEST_CASE("A coded slot takes the vendor's preset for the product its Box reports", "[QidiPrinterAgent]")
{
    QidiFilaments f({{"QIDI PETG Basic @Qidi X-Max 4 0.4 nozzle", "PETG"},
                     {"QIDI PETG Tough @Qidi X-Max 4 0.4 nozzle", "PETG"},
                     {"QIDI PETG-CF @Qidi X-Max 4 0.4 nozzle", "PETG-CF"},
                     {"Generic PETG @Qidi X-Max 4 0.4 nozzle", "PETG", "Generic"},
                     {"Generic PLA @Qidi X-Max 4 0.4 nozzle", "PLA", "Generic"}});
    const auto dict = QidiPrinterAgent::parse_filament_dict(qidi_dict_sample);

    struct Slot
    {
        int         vendor_idx;
        std::string vendor, product, type, preset;
    };
    const Slot slot = GENERATE(Slot{1, "QIDI", "PETG Tough", "PETG", "QIDI PETG Tough @Qidi X-Max 4 0.4 nozzle"},
                               Slot{1, "QIDI", "PETG-CF", "PETG-CF", "QIDI PETG-CF @Qidi X-Max 4 0.4 nozzle"},
                               Slot{0, "Generic", "PLA", "PLA", "Generic PLA @Qidi X-Max 4 0.4 nozzle"});
    CAPTURE(slot.product);

    const auto in = QidiPrinterAgent::slot_match_input(dict, "1", coded_slot_variables("FFFFFF", slot.vendor_idx),
                                                       coded_slot_status(slot.vendor, slot.product, slot.type), 0, &f.coll);
    CHECK(f.preset_for(in) == slot.preset);
}

// QIDI names some per-nozzle presets without an "@" suffix; only the one for the installed nozzle is compatible.
TEST_CASE("A coded slot reaches the product's preset for the installed nozzle", "[QidiPrinterAgent]")
{
    QidiFilaments f({{"QIDI PETG Basic", "PETG"},
                     {"QIDI PETG Tough", "PETG", "QIDI", /*compatible=*/false},
                     {"QIDI PETG Tough 0.2 nozzle", "PETG"}});
    const auto dict = QidiPrinterAgent::parse_filament_dict(qidi_dict_sample);

    const auto in = QidiPrinterAgent::slot_match_input(dict, "1", coded_slot_variables("FFFFFF"),
                                                       coded_slot_status("QIDI", "PETG Tough", "PETG"), 0, &f.coll);
    CHECK(f.preset_for(in) == "QIDI PETG Tough 0.2 nozzle");
}

TEST_CASE("A coded slot's product name never takes a preset of another material", "[QidiPrinterAgent]")
{
    const auto dict = QidiPrinterAgent::parse_filament_dict(qidi_dict_sample);
    const auto status = coded_slot_status("QIDI", "PETG Tough", "PLA");

    // Nor Generic's, for a QIDI spool.
    QidiFilaments without({{"QIDI PETG Tough", "PETG"}, {"Generic PLA", "PLA", "Generic"}});
    const auto    in = QidiPrinterAgent::slot_match_input(dict, "1", coded_slot_variables("FFFFFF"), status, 0, &without.coll);
    const auto    r  = FilamentMatcher::resolve(&without.coll, in);
    CHECK(r.filament_id.empty());
    CHECK(r.preset_name.empty());

    QidiFilaments with({{"QIDI PETG Tough", "PETG"}, {"QIDI PLA Basic", "PLA"}, {"Generic PLA", "PLA", "Generic"}});
    CHECK(with.preset_for(QidiPrinterAgent::slot_match_input(dict, "1", coded_slot_variables("FFFFFF"), status, 0, &with.coll))
          == "QIDI PLA Basic");
}

// The firmware takes any vendor index, not only those its dictionary lists.
TEST_CASE("A numeric slot's id is composed from the vendor index as reported", "[QidiPrinterAgent]")
{
    QidiFilaments f({{"Acme PLA", "PLA", "Acme"}, {"Generic PLA", "PLA", "Generic"}});
    f.coll.find_preset("Acme PLA", false)->filament_id = "QD_1_5_30";
    const auto dict = QidiPrinterAgent::parse_filament_dict(qidi_dict_sample);

    CHECK(f.preset_for(QidiPrinterAgent::slot_match_input(dict, "1", numeric_slot(5, 30, 1), {}, 0, &f.coll)) == "Acme PLA");
}

// ams_mapping2 entries as the print dialog writes them
static const std::string no_choice     = R"({"ams_id": 255, "slot_id": 255})";
static const std::string external_main = R"({"ams_id": 255, "slot_id": 0})";

static std::string box_slot(int box, int slot) { return R"({"ams_id": )" + std::to_string(box) + R"(, "slot_id": )" + std::to_string(slot) + "}"; }

TEST_CASE("A filament mapped to a Box slot turns the Box on and saves that slot in its tool variable", "[QidiPrinterAgent]")
{
    // Filament 2 is mapped to slot 5 (Box 2, slot 1); filaments 0 and 1 have no slot.
    // SAVE_VARIABLE reads VALUE as a Python literal, so the slot name needs its own quotes.
    CHECK(QidiPrinterAgent::build_tool_slot_script("[-1, -1, 5]", "[" + no_choice + ", " + no_choice + ", " + box_slot(1, 1) + "]") ==
          "SAVE_VARIABLE VARIABLE=enable_box VALUE=1\n"
          "SAVE_VARIABLE VARIABLE=value_t2 VALUE=\"'slot5'\"");
}

TEST_CASE("Each mapped filament gets its own tool variable line", "[QidiPrinterAgent]")
{
    CHECK(QidiPrinterAgent::build_tool_slot_script("[3, -1, 0]", "[" + box_slot(0, 3) + ", " + no_choice + ", " + box_slot(0, 0) + "]") ==
          "SAVE_VARIABLE VARIABLE=enable_box VALUE=1\n"
          "SAVE_VARIABLE VARIABLE=value_t0 VALUE=\"'slot3'\"\n"
          "SAVE_VARIABLE VARIABLE=value_t2 VALUE=\"'slot0'\"");
}

TEST_CASE("Filaments on the external spool turn the Box off and save no tool variable", "[QidiPrinterAgent]")
{
    // The print dialog writes -1 in ams_mapping for the external spool and marks it in ams_mapping2.
    // A printer without a Box offers only the external spool, so the dialog maps every filament there.
    const int ams_id = GENERATE(255, 254); // main and deputy external spool
    CAPTURE(ams_id);
    const std::string external = R"({"ams_id": )" + std::to_string(ams_id) + R"(, "slot_id": 0})";

    CHECK(QidiPrinterAgent::build_tool_slot_script("[-1, -1]", "[" + external + ", " + external + "]") ==
          "SAVE_VARIABLE VARIABLE=enable_box VALUE=0");
}

TEST_CASE("A mapping with both Box slots and the external spool turns the Box off and keeps the Box slots", "[QidiPrinterAgent]")
{
    // Filament 0 is on the external spool and filament 1 on slot 2.
    CHECK(QidiPrinterAgent::build_tool_slot_script("[-1, 2]", "[" + external_main + ", " + box_slot(0, 2) + "]") ==
          "SAVE_VARIABLE VARIABLE=enable_box VALUE=0\n"
          "SAVE_VARIABLE VARIABLE=value_t1 VALUE=\"'slot2'\"");
}

TEST_CASE("An external spool tray id in the slot mapping turns the Box off", "[QidiPrinterAgent]")
{
    // Calibration prints put the external spool's tray id in ams_mapping itself.
    CHECK(QidiPrinterAgent::build_tool_slot_script("[255]", "[" + external_main + "]") == "SAVE_VARIABLE VARIABLE=enable_box VALUE=0");
    CHECK(QidiPrinterAgent::build_tool_slot_script("[254]", "") == "SAVE_VARIABLE VARIABLE=enable_box VALUE=0");
}

TEST_CASE("A mapping without a usable Box slot or the external spool saves nothing", "[QidiPrinterAgent]")
{
    const std::string mapping = GENERATE(as<std::string>{},
                                         "",           // empty mapping
                                         "[]",         // no filaments
                                         "[-1, -1]",   // no filament has a slot
                                         "[16]",       // past the firmware's slot15
                                         "[\"slot1\"]", // not a slot index
                                         "{\"0\": 1}", // not an array
                                         "[1,");       // not valid JSON
    CAPTURE(mapping);
    CHECK(QidiPrinterAgent::build_tool_slot_script(mapping, "").empty());
}

TEST_CASE("A filament with no choice in ams_mapping2 is not taken for the external spool", "[QidiPrinterAgent]")
{
    const std::string mapping2 = GENERATE(as<std::string>{},
                                          "[" + no_choice + ", " + no_choice + "]", // no filament was mapped
                                          "[" + box_slot(0, 1) + "]",               // a Box slot the dialog then dropped
                                          R"([{"ams_id": "255", "slot_id": 0}])",   // not a number
                                          R"({"ams_id": 255, "slot_id": 0})",       // not an array
                                          "[{");                                    // not valid JSON
    CAPTURE(mapping2);
    CHECK(QidiPrinterAgent::build_tool_slot_script("[-1, -1]", mapping2).empty());
}

TEST_CASE("The external spool is not read from a mapping that is not an array", "[QidiPrinterAgent]")
{
    CHECK(QidiPrinterAgent::build_tool_slot_script("", "[" + external_main + "]").empty());
}

TEST_CASE("Filaments past the firmware's last tool variable are skipped", "[QidiPrinterAgent]")
{
    // The firmware has value_t0 to value_t15: filament 15 maps to slot 1, filament 16 to slot 4.
    std::string mapping = "[";
    for (int filament = 0; filament < 15; ++filament)
        mapping += "-1, ";
    mapping += "1, 4]";

    CHECK(QidiPrinterAgent::build_tool_slot_script(mapping, "") ==
          "SAVE_VARIABLE VARIABLE=enable_box VALUE=1\n"
          "SAVE_VARIABLE VARIABLE=value_t15 VALUE=\"'slot1'\"");
}

TEST_CASE("The print start of a 3MF names the plate to print", "[QidiPrinterAgent]")
{
    PrintParams params;
    params.plate_index = 2;

    CHECK(QidiPrinterAgent::print_start_request(params, "Cube.gcode.3mf") ==
          nlohmann::json{{"filename", "Cube.gcode.3mf"}, {"plateindex", "2"}});
    CHECK(QidiPrinterAgent::print_start_request(params, "Cube.gcode") == nlohmann::json{{"filename", "Cube.gcode"}});
}

TEST_CASE("The external spool's filament is read from the controller's extra object", "[QidiPrinterAgent]")
{
    // As a Q2 on firmware that stores the external spool as slot16 reports it
    const auto status = nlohmann::json::parse(R"({"multi_color_controller": {"extra": {"identity": "external",
        "filament_info": {"filament_id": "QFB54", "filament_str": "ABS Rapido", "filament_type": "ABS",
                          "color_rgb_str": ["#060606"], "vendor_str": "QIDI", "min_temp": 240, "max_temp": 280}}}})");

    QidiPrinterAgent::ExternalSpool spool;
    REQUIRE(QidiPrinterAgent::parse_external_spool(status, spool));
    CHECK(spool.vendor == "QIDI");
    CHECK(spool.product == "ABS Rapido");
    CHECK(spool.type == "ABS");
    CHECK(spool.colors == std::vector<std::string>{"#060606"});
}

TEST_CASE("An external spool without a vendor keeps its type and product", "[QidiPrinterAgent]")
{
    const auto status = nlohmann::json::parse(R"({"multi_color_controller": {"extra": {
        "filament_info": {"filament_type": "PETG", "vendor_str": "", "filament_str": "PETG Tough", "color_rgb_str": []}}}})");

    QidiPrinterAgent::ExternalSpool spool;
    REQUIRE(QidiPrinterAgent::parse_external_spool(status, spool));
    CHECK(spool.vendor.empty());
    CHECK(spool.product == "PETG Tough");
    CHECK(spool.type == "PETG");
    CHECK(spool.colors.empty());
}

TEST_CASE("No external spool is read when the printer reports no material for it", "[QidiPrinterAgent]")
{
    const std::string status = GENERATE(as<std::string>{},
                                        R"({})",                                                          // older firmware
                                        R"({"multi_color_controller": {"extra": {}}})",                    // no filament info
                                        R"({"multi_color_controller": {"extra": {"filament_info": []}}})", // not an object
                                        R"({"multi_color_controller": {"extra": {"filament_info": {"filament_type": " "}}}})",
                                        R"({"multi_color_controller": {"extra": {"filament_info": {"filament_type": 3}}}})");
    CAPTURE(status);

    QidiPrinterAgent::ExternalSpool spool;
    CHECK_FALSE(QidiPrinterAgent::parse_external_spool(nlohmann::json::parse(status), spool));
}

TEST_CASE("The external spool tells the matcher the vendor, product, type and first color its printer reports", "[QidiPrinterAgent]")
{
    const QidiPrinterAgent::ExternalSpool spool{"QIDI", "ABS Rapido", "ABS", {"#060606", "#FAFAFA"}};

    const auto in = QidiPrinterAgent::external_spool_match_input(spool, nullptr);
    CHECK(in.vendor_name == "QIDI");
    CHECK(in.filament_name == "ABS Rapido");
    CHECK(in.tray_type == "ABS");
    CHECK(in.color == "#060606");
}

TEST_CASE("The external spool takes the vendor's preset for the product it reports", "[QidiPrinterAgent]")
{
    QidiFilaments f({{"QIDI ABS Rapido", "ABS"}, {"QIDI ABS-GF", "ABS-GF"}, {"Generic ABS", "ABS", "Generic"}});
    const QidiPrinterAgent::ExternalSpool spool{"QIDI", "ABS Rapido", "ABS", {"#060606"}};

    CHECK(f.preset_for(QidiPrinterAgent::external_spool_match_input(spool, &f.coll)) == "QIDI ABS Rapido");
}

TEST_CASE("An external spool's carbon-fiber type picks a carbon-fiber preset over one of its plain material", "[QidiPrinterAgent]")
{
    const auto [plain, carbon_fiber] = GENERATE(table<const char*, const char*>({{"PETG", "PETG-CF"}, {"PA", "PA-CF"}}));
    CAPTURE(carbon_fiber);
    QidiFilaments f({{std::string("Generic ") + plain, plain, "Generic"}, {std::string("Generic ") + carbon_fiber, carbon_fiber, "Generic"}});
    const QidiPrinterAgent::ExternalSpool spool{"", "", carbon_fiber, {}};

    CHECK(f.preset_for(QidiPrinterAgent::external_spool_match_input(spool, &f.coll)) == std::string("Generic ") + carbon_fiber);
}

TEST_CASE("An external spool type with no preset of its own picks a preset of its normalized type", "[QidiPrinterAgent]")
{
    QidiFilaments f({{"Generic PETG", "PETG", "Generic"}});
    const QidiPrinterAgent::ExternalSpool spool{"", "", "PETG-HF", {}};

    const auto in = QidiPrinterAgent::external_spool_match_input(spool, &f.coll);
    CHECK(in.tray_type == "PETG");
    CHECK(f.preset_for(in) == "Generic PETG");
}
