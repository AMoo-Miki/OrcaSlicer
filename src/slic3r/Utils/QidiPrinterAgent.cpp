#include "QidiPrinterAgent.hpp"
#include "FilamentMatcher.hpp"
#include "Http.hpp"
#include "MoonrakerPrinterAgent.hpp"
#include "IPrinterAgent.hpp"
#include "NetworkAgentFactory.hpp"
#include "bambu_networking.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/GUI_App.hpp"

#include "nlohmann/json.hpp"
#include <boost/algorithm/string.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/log/trivial.hpp>
#include <cctype>
#include "libslic3r/Preset.hpp"
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

const std::string QidiPrinterAgent_VERSION = "0.0.1";

QidiPrinterAgent::QidiPrinterAgent(std::string log_dir) : MoonrakerPrinterAgent(std::move(log_dir))
{
}

AgentInfo QidiPrinterAgent::get_agent_info_static()
{
    return AgentInfo{QIDI_PRINTER_AGENT_ID, "Qidi", QidiPrinterAgent_VERSION, "Qidi printer agent"};
}

bool QidiPrinterAgent::fetch_filament_info(std::string dev_id, FilamentSyncMode /*sync_mode*/)
{
    std::string error;

    // 1. Fetch device info and infer series_id
    std::string series_id;
    {
        MoonrakerDeviceInfo info;
        if (fetch_device_info(device_info.base_url, device_info.api_key, info, error, {})) {
            series_id = infer_series_id(info.model_id, info.dev_name);
        }
    }
    if (series_id.empty()) {
        // Fall back to the configured Orca model if Moonraker doesn't expose a usable identifier.
        series_id = infer_series_id(device_info.model_id, device_info.model_name);
    }

    // 2. Fetch filament dictionary
    QidiFilamentDict dict;
    if (!fetch_filament_dict(device_info.base_url, device_info.api_key, dict, error)) {
        BOOST_LOG_TRIVIAL(warning) << "QidiPrinterAgent::fetch_filament_info: Failed to fetch filament dict: " << error;
    }

    // 3. Fetch slot info and build AmsTrayData directly
    std::vector<AmsTrayData>   trays;
    std::optional<AmsTrayData> external_spool;
    int                        box_count = 0;
    bool                       slots_ok  = false;
    try {
        slots_ok = fetch_slot_info(device_info.base_url, device_info.api_key, dict, series_id, trays, external_spool, box_count, error);
    } catch (const nlohmann::json::exception& e) {
        // A slot value of an unexpected type fails the sync instead of escaping to the UI
        error = e.what();
    }
    if (!slots_ok) {
        BOOST_LOG_TRIVIAL(warning) << "QidiPrinterAgent::fetch_filament_info: Failed to fetch slot info: " << error;
        return false;
    }

    // 4. Build the AMS payload. A Qidi Box is a four-slot box, so it uses the AMS view like the CFS.
    build_ams_payload(box_count, box_count * 4 - 1, trays, external_spool ? &*external_spool : nullptr, DevAmsType::AMS);
    return true;
}

std::string QidiPrinterAgent::build_tool_slot_script(const std::string& ams_mapping, const std::string& ams_mapping2)
{
    // The firmware has value_t0 to value_t15 and slots 0 to 15
    constexpr int slot_count = 16;

    // One entry per filament: its Box slot index, negative when no slot was chosen.
    // The print dialog writes -1 for the external spool too, so ams_mapping2 tells it apart:
    // {"ams_id": 255 or 254, "slot_id": 0} is the external spool, {"ams_id": 255, "slot_id": 255} no choice
    const auto mapping  = nlohmann::json::parse(ams_mapping, nullptr, false);
    const auto mapping2 = nlohmann::json::parse(ams_mapping2, nullptr, false);
    if (!mapping.is_array()) {
        return {};
    }
    auto is_external_spool = [&](int filament) {
        if (!mapping2.is_array() || filament >= int(mapping2.size()) || !mapping2[filament].is_object()) {
            return false;
        }
        const auto ams_id  = mapping2[filament].value("ams_id", nlohmann::json());
        const auto slot_id = mapping2[filament].value("slot_id", nlohmann::json());
        return ams_id.is_number_integer() && devPrinterUtil::IsVirtualSlot(ams_id.get<int>()) && slot_id == 0;
    };

    std::string slot_lines;
    bool        uses_external_spool = false;
    for (int filament = 0; filament < int(mapping.size()) && filament < slot_count; ++filament) {
        if (!mapping[filament].is_number_integer()) {
            continue;
        }
        const int slot = mapping[filament].get<int>();
        if (slot < 0 || slot >= slot_count) {
            // Calibration prints keep the external spool's tray id (254 or 255) in ams_mapping
            uses_external_spool = uses_external_spool || devPrinterUtil::IsVirtualSlot(slot) || is_external_spool(filament);
            continue;
        }
        if (!slot_lines.empty()) {
            slot_lines += '\n';
        }
        // SAVE_VARIABLE reads VALUE as a Python literal, so the slot name keeps its own quotes
        slot_lines += "SAVE_VARIABLE VARIABLE=value_t" + std::to_string(filament) + " VALUE=\"'slot" + std::to_string(slot) + "'\"";
    }
    if (slot_lines.empty() && !uses_external_spool) {
        return {};
    }

    // enable_box is the printer's Use QIDI Box setting. Print start and the T<n> macros read it, and it lasts across prints.
    // As on QIDI's touchscreen, any filament on the external spool turns the Box off; the slots picked for the others are still saved.
    // A printer without a Box offers only the external spool, so it never turns the Box on
    std::string script = std::string("SAVE_VARIABLE VARIABLE=enable_box VALUE=") + (uses_external_spool ? "0" : "1");
    if (!slot_lines.empty()) {
        script += '\n' + slot_lines;
    }
    return script;
}

bool QidiPrinterAgent::print_uploaded_file(const PrintParams& params, const std::string& filename)
{
    const std::string script = build_tool_slot_script(params.ams_mapping, params.ams_mapping2);
    if (!script.empty() && !send_gcode_sync(device_info.dev_id, script)) {
        return false;
    }

    // On the X-Max 4 and Q2, Klipper only opens the copy Moonraker's print start makes, so SDCARD_PRINT_FILE can't find the upload
    std::string response;
    return send_jsonrpc_command(device_info.base_url, device_info.api_key, print_start_request(params, filename), response);
}

nlohmann::json QidiPrinterAgent::print_start_request(const PrintParams& params, const std::string& filename)
{
    nlohmann::json request{{"filename", filename}};
    // Qidi's Moonraker prints Metadata/plate_<plateindex>.gcode from a 3MF, defaulting to plate 1
    if (boost::iends_with(filename, ".3mf"))
        request["plateindex"] = std::to_string(params.plate_index);
    return request;
}

bool QidiPrinterAgent::fetch_slot_info(const std::string&          base_url,
                                       const std::string&          api_key,
                                       const QidiFilamentDict&     dict,
                                       const std::string&          series_id,
                                       std::vector<AmsTrayData>&   trays,
                                       std::optional<AmsTrayData>& external_spool,
                                       int&                        box_count,
                                       std::string&                error)
{
    std::string url = join_url(base_url, "/printer/objects/query?save_variables=variables&multi_color_controller=box,extra");
    for (int i = 0; i < 16; ++i) {
        url += "&box_stepper%20slot" + std::to_string(i) + "=runout_button";
    }

    std::string response_body;
    bool        success = false;
    std::string http_error;

    auto http = Http::get(url);
    if (!api_key.empty()) {
        http.header("X-Api-Key", api_key);
    }
    http.timeout_connect(5)
        .timeout_max(10)
        .on_complete([&](std::string body, unsigned status) {
            if (status == 200) {
                response_body = body;
                success       = true;
            } else {
                http_error = "HTTP error: " + std::to_string(status);
            }
        })
        .on_error([&](std::string body, std::string err, unsigned status) {
            http_error = err;
            if (status > 0) {
                http_error += " (HTTP " + std::to_string(status) + ")";
            }
        })
        .perform_sync();

    if (!success) {
        error = http_error.empty() ? "Connection failed" : http_error;
        return false;
    }

    auto json = nlohmann::json::parse(response_body, nullptr, false, true);
    if (json.is_discarded()) {
        error = "Invalid JSON response";
        return false;
    }

    if (!json.contains("result") || !json["result"].contains("status") || !json["result"]["status"].contains("save_variables") ||
        !json["result"]["status"]["save_variables"].contains("variables")) {
        error = "Unexpected JSON structure";
        return false;
    }

    auto& variables = json["result"]["status"]["save_variables"]["variables"];
    auto& status    = json["result"]["status"];

    box_count = variables.value("box_count", 1);
    if (box_count < 0) {
        box_count = 0;
    }

    const int max_slots = box_count * 4;
    trays.clear();
    trays.reserve(max_slots);

    for (int i = 0; i < max_slots; ++i) {
        AmsTrayData tray;
        tray.slot_index = i;

        std::string box_stepper_key = "box_stepper slot" + std::to_string(i);
        tray.has_filament = false;
        if (status.contains(box_stepper_key)) {
            auto& box_stepper = status[box_stepper_key];
            if (box_stepper.contains("runout_button") && !box_stepper["runout_button"].is_null()) {
                int runout_button = box_stepper["runout_button"].template get<int>();
                tray.has_filament = (runout_button == 0);
            }
        }

        if (tray.has_filament) {
            auto* preset_bundle = GUI::wxGetApp().preset_bundle;
            const PresetCollection* filaments = preset_bundle ? &preset_bundle->filaments : nullptr;
            const FilamentMatchInput input = slot_match_input(dict, series_id, variables, status, i, filaments);
            tray.tray_type  = input.tray_type;
            tray.tray_color = input.color.empty() ? "FFFFFFFF" : input.color;

            const auto match = FilamentMatcher::resolve(filaments, input);
            tray.tray_info_idx       = match.filament_id;
            tray.matched_preset_name = match.preset_name;
        }

        trays.push_back(tray);
    }

    // Newer firmware reports the external spool in multi_color_controller's "extra" object; older firmware has
    // none, and its external spool is left as it was
    external_spool.reset();
    if (status.contains(nlohmann::json::json_pointer("/multi_color_controller/extra"))) {
        AmsTrayData   spool;
        ExternalSpool info;
        spool.has_filament = parse_external_spool(status, info);
        if (spool.has_filament) {
            auto*                    preset_bundle = GUI::wxGetApp().preset_bundle;
            const PresetCollection*  filaments     = preset_bundle ? &preset_bundle->filaments : nullptr;
            const FilamentMatchInput input         = external_spool_match_input(info, filaments);
            spool.tray_type  = input.tray_type;
            spool.tray_color = input.color.empty() ? "FFFFFFFF" : input.color;
            if (info.colors.size() > 1)
                spool.tray_colors = info.colors;

            const auto match          = FilamentMatcher::resolve(filaments, input);
            spool.tray_info_idx       = match.filament_id;
            spool.matched_preset_name = match.preset_name;
        }
        external_spool = spool;
    }

    return true;
}

bool QidiPrinterAgent::parse_external_spool(const nlohmann::json& status, ExternalSpool& spool)
{
    const nlohmann::json::json_pointer info_ptr("/multi_color_controller/extra/filament_info");
    if (!status.contains(info_ptr) || !status[info_ptr].is_object())
        return false;
    const auto& info  = status[info_ptr];
    auto        field = [&](const char* key) {
        return info.contains(key) && info[key].is_string() ? boost::trim_copy(info[key].get<std::string>()) : std::string();
    };

    spool      = ExternalSpool{};
    spool.type = field("filament_type");
    if (spool.type.empty())
        return false;
    spool.vendor  = field("vendor_str");
    spool.product = field("filament_str");
    if (info.contains("color_rgb_str") && info["color_rgb_str"].is_array()) {
        for (const auto& color : info["color_rgb_str"])
            if (color.is_string() && !color.get<std::string>().empty())
                spool.colors.push_back(color.get<std::string>());
    }
    return true;
}

FilamentMatchInput QidiPrinterAgent::external_spool_match_input(const ExternalSpool& spool, const PresetCollection* filaments)
{
    FilamentMatchInput input;
    input.vendor_name   = spool.vendor;
    input.filament_name = spool.product;
    input.tray_type     = slot_tray_type(filaments, spool.type);
    if (!spool.colors.empty())
        input.color = spool.colors.front();
    return input;
}

bool QidiPrinterAgent::fetch_filament_dict(const std::string& base_url,
                                           const std::string& api_key,
                                           QidiFilamentDict& dict,
                                           std::string& error) const
{
    std::string url = join_url(base_url, "/server/files/config/officiall_filas_list.cfg");

    std::string response_body;
    bool        success = false;
    std::string http_error;

    auto http = Http::get(url);
    if (!api_key.empty()) {
        http.header("X-Api-Key", api_key);
    }
    http.timeout_connect(5)
        .timeout_max(10)
        .on_complete([&](std::string body, unsigned status) {
            if (status == 200) {
                response_body = body;
                success       = true;
            } else {
                http_error = "HTTP error: " + std::to_string(status);
            }
        })
        .on_error([&](std::string body, std::string err, unsigned status) {
            http_error = err;
            if (status > 0) {
                http_error += " (HTTP " + std::to_string(status) + ")";
            }
        })
        .perform_sync();

    if (!success) {
        error = http_error.empty() ? "Connection failed" : http_error;
        return false;
    }

    dict = parse_filament_dict(response_body);
    return !dict.colors.empty();
}

QidiPrinterAgent::QidiFilamentDict QidiPrinterAgent::parse_filament_dict(const std::string& content)
{
    QidiFilamentDict dict;
    parse_ini_section(content, "colordict", dict.colors);
    parse_filament_sections(content, dict.filaments);
    parse_ini_section(content, "vendor_list", dict.vendors);
    return dict;
}

FilamentMatchInput QidiPrinterAgent::slot_match_input(const QidiFilamentDict& dict,
                                                      const std::string&      series_id,
                                                      const nlohmann::json&   variables,
                                                      const nlohmann::json&   status,
                                                      int                     slot,
                                                      const PresetCollection* filaments)
{
    const std::string n              = std::to_string(slot);
    const auto        filament_value = variables.value("filament_slot" + n, nlohmann::json(1));
    const auto        color_value    = variables.value("color_slot" + n, nlohmann::json(1));

    FilamentMatchInput input;
    // Hand-authored ids carry the printer's numeric series ("QD_1_0_52"); without one there is no prefix.
    input.prefix = is_numeric(series_id) ? "QD_" + series_id : std::string();

    std::string type = "PLA";
    if (filament_value.is_string()) {
        // Newer firmware stores QIDI's material code ("QFG03"), which no preset carries, and reports the
        // vendor, product and type it stands for in multi_color_controller. Those name the vendor, and no
        // id is composed without a filament index, so the slot's vendor index is not needed.
        const std::string field_prefix = "/multi_color_controller/box/box" + std::to_string(slot / 4) + "_filament_info_" +
                                         std::to_string(slot % 4) + "_";
        auto box_field = [&](const char* field) -> std::optional<std::string> {
            const nlohmann::json::json_pointer ptr(field_prefix + field);
            if (status.contains(ptr) && status[ptr].is_string())
                return status[ptr].get<std::string>();
            return std::nullopt;
        };
        if (auto reported = box_field("filament_type"))
            type = *reported;
        input.vendor_name   = box_field("vendor_str").value_or(std::string());
        input.filament_name = box_field("filament_str").value_or(std::string());
    } else {
        const auto vendor_value = variables.value("vendor_slot" + n, nlohmann::json(0));
        input.vendor_type       = vendor_value.is_number() ? vendor_value.get<int>() : 0;
        input.filament_idx      = filament_value.is_number() ? filament_value.get<int>() : 0;
        if (const auto it = dict.vendors.find(input.vendor_type); it != dict.vendors.end())
            input.vendor_name = it->second;
        if (const auto it = dict.filaments.find(input.filament_idx); it != dict.filaments.end()) {
            type                = it->second;
            input.filament_name = it->second;
        }
    }
    input.tray_type = slot_tray_type(filaments, type);

    // Newer firmware stores a hex color list, older firmware an index into the dictionary's colors.
    if (color_value.is_array() && !color_value.empty() && color_value[0].is_string()) {
        input.color = color_value[0].get<std::string>();
    } else if (const auto it = dict.colors.find(color_value.is_number() ? color_value.get<int>() : 0); it != dict.colors.end()) {
        input.color = it->second;
    }
    return input;
}

std::string QidiPrinterAgent::slot_tray_type(const PresetCollection* filaments, const std::string& filament_name)
{
    // A type the profiles define keeps a composite ("PLA-CF") from collapsing onto PLA.
    const std::string type = filaments ? FilamentMatcher::resolve_filament_type(*filaments, filament_name) : std::string();
    return type.empty() ? normalize_filament_type(filament_name) : type;
}

void QidiPrinterAgent::parse_ini_section(const std::string& content, const std::string& section_name, std::map<int, std::string>& result)
{
    std::istringstream stream(content);
    std::string        line;
    bool               in_section     = false;
    std::string        section_header = "[" + section_name + "]";

    while (std::getline(stream, line)) {
        boost::trim(line);
        if (!line.empty() && line[0] == '[') {
            in_section = (line == section_header);
            continue;
        }
        if (line.empty() || line[0] == '#' || line[0] == ';') {
            continue;
        }
        if (in_section) {
            auto pos = line.find('=');
            if (pos != std::string::npos) {
                std::string key   = line.substr(0, pos);
                std::string value = line.substr(pos + 1);
                boost::trim(key);
                boost::trim(value);
                try {
                    int index     = std::stoi(key);
                    result[index] = value;
                } catch (...) {}
            }
        }
    }
}

void QidiPrinterAgent::parse_filament_sections(const std::string& content, std::map<int, std::string>& result)
{
    std::istringstream stream(content);
    std::string        line;
    int                current_fila_index = -1;

    while (std::getline(stream, line)) {
        boost::trim(line);
        if (!line.empty() && line[0] == '[') {
            current_fila_index = -1;
            if (line.size() > 5 && line.substr(0, 5) == "[fila" && line.back() == ']') {
                std::string num_str = line.substr(5, line.size() - 6);
                try {
                    current_fila_index = std::stoi(num_str);
                } catch (...) {
                    current_fila_index = -1;
                }
            }
            continue;
        }
        if (line.empty() || line[0] == '#' || line[0] == ';') {
            continue;
        }
        if (current_fila_index > 0) {
            auto pos = line.find('=');
            if (pos != std::string::npos) {
                std::string key   = line.substr(0, pos);
                std::string value = line.substr(pos + 1);
                boost::trim(key);
                boost::trim(value);
                if (key == "filament") {
                    result[current_fila_index] = value;
                }
            }
        }
    }
}

std::string QidiPrinterAgent::normalize_model_key(std::string value)
{
    boost::algorithm::to_lower(value);
    std::string normalized;
    normalized.reserve(value.size());
    for (unsigned char c : value) {
        if (std::isalnum(c)) {
            normalized.push_back(static_cast<char>(c));
        }
    }
    return normalized;
}

std::string QidiPrinterAgent::infer_series_id(const std::string& model_id, const std::string& dev_name)
{
    std::string source = model_id.empty() ? dev_name : model_id;
    boost::trim(source);
    if (source.empty()) {
        return "";
    }
    if (is_numeric(source)) {
        return source;
    }

    const std::string key = normalize_model_key(source);
    if (key.find("q2") != std::string::npos) {
        return "1";
    }
    if (key.find("xmax") != std::string::npos && key.find("4") != std::string::npos) {
        return "3";
    }
    if ((key.find("xplus") != std::string::npos || key.find("plus") != std::string::npos) && key.find("4") != std::string::npos) {
        return "0";
    }
    return "";
}

std::string QidiPrinterAgent::normalize_filament_type(const std::string& filament_type)
{
    const std::string upper = trim_and_upper(filament_type);

    if (upper.find("PLA") != std::string::npos)
        return "PLA";
    if (upper.find("ABS") != std::string::npos)
        return "ABS";
    if (upper.find("PETG") != std::string::npos)
        return "PETG";
    if (upper.find("TPU") != std::string::npos)
        return "TPU";
    if (upper.find("ASA") != std::string::npos)
        return "ASA";
    if (upper.find("PA") != std::string::npos || upper.find("NYLON") != std::string::npos)
        return "PA";
    if (upper.find("PC") != std::string::npos)
        return "PC";
    if (upper.find("PVA") != std::string::npos)
        return "PVA";

    return upper;
}

} // namespace Slic3r
