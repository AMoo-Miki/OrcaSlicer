#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/Utils/FilamentMatcher.hpp"

#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;

namespace {

// PresetCollection holds a mutex, so the fixture owns it in place.
struct Filaments
{
    PresetCollection coll;

    Filaments()
        : coll(Preset::TYPE_FILAMENT,
               Preset::filament_options(),
               static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()),
               "Default Filament")
    {}

    // `colour` "" declares none; `inherits` makes a derived (GUI-saved) preset.
    Preset &add(const std::string &name,
                const std::string &filament_id,
                const std::string &type,
                const std::string &vendor,
                const std::string &colour,
                const std::string &inherits = "")
    {
        DynamicPrintConfig cfg;
        cfg.set_key_value("filament_type", new ConfigOptionStrings{type});
        cfg.set_key_value("filament_vendor", new ConfigOptionStrings{vendor});
        cfg.set_key_value("default_filament_colour", new ConfigOptionStrings{colour});
        if (!inherits.empty())
            cfg.set_key_value("inherits", new ConfigOptionString(inherits));

        Preset &p = coll.load_preset("", name, cfg, /*select=*/false);
        p.filament_id   = filament_id;
        p.is_visible    = true;
        p.is_compatible = true;
        return p;
    }

    Preset &add_system(const std::string &name,
                       const std::string &filament_id,
                       const std::string &type)
    {
        Preset &p   = add(name, filament_id, type, "", "");
        p.is_system = true;
        return p;
    }
};

// eSun PLA presets with their real colours.
void add_esun_pla(Filaments &f)
{
    f.add("eSun Matte PLA Almond", "GFL99", "PLA", "eSun", "#E9E795");
    f.add("eSun Matte PLA Black", "GFL99", "PLA", "eSun", "#202020");
    f.add("eSun PLA Matte @Qidi X-Plus 4 0.4 nozzle", "GFL99", "PLA", "eSun", "#404040");
    f.add("eSun PLA+ Black", "GFL99", "PLA", "eSun", "#000000");
    f.add("eSun PLA+ Brown", "GFL99", "PLA", "eSun", "#4A2500");
}

FilamentMatchInput qidi_slot(const std::string &vendor,
                             const std::string &name,
                             const std::string &type,
                             const std::string &colour)
{
    FilamentMatchInput in;
    in.prefix        = "QD_0";
    in.vendor_name   = vendor;
    in.filament_name = name;
    in.tray_type     = type;
    in.color         = colour;
    return in;
}

} // namespace

// ---------------------------------------------------------------------------
// Colour must not select identity.
// ---------------------------------------------------------------------------

TEST_CASE("A reported product name outranks a nearer colour", "[FilamentMatcher]")
{
    Filaments f;
    add_esun_pla(f);

    // By colour alone 060606 is nearer "eSun PLA+ Black" (#000000) than the matte (#202020).
    const auto r = FilamentMatcher::resolve(&f.coll, qidi_slot("eSUN", "PLA_Matte", "PLA", "060606"));

    REQUIRE(r.preset_name == "eSun Matte PLA Black");
}

TEST_CASE("Name matching ignores word order", "[FilamentMatcher]")
{
    Filaments f;
    f.add("eSun Matte PLA Black", "GFL99", "PLA", "eSun", "#202020");
    f.add("eSun PLA+ Black", "GFL99", "PLA", "eSun", "#000000");

    const auto r = FilamentMatcher::resolve(&f.coll, qidi_slot("eSUN", "PLA_Matte", "PLA", "060606"));

    REQUIRE(r.preset_name == "eSun Matte PLA Black");
}

TEST_CASE("A name match with no colour beats a colour match with the wrong name",
          "[FilamentMatcher]")
{
    Filaments f;
    f.add("eSun PLA Matte Black", "GFL99", "PLA", "eSun", ""); // declares no colour
    f.add("eSun PLA+ Black", "GFL99", "PLA", "eSun", "#000000");

    const auto r = FilamentMatcher::resolve(&f.coll, qidi_slot("eSUN", "PLA_Matte", "PLA", "060606"));

    REQUIRE(r.preset_name == "eSun PLA Matte Black");
}

TEST_CASE("A reported PLA matches a preset named PLA+", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Sunlu PLA+ White @Qidi X-Plus 4", "GFL99", "PLA", "Sunlu", "#FFFFFF");
    // The spool's exact colour, but its name does not carry the reported "PLA".
    f.add("Sunlu Silk White", "GFL98", "PLA", "Sunlu", "#FAFAFA");

    const auto r = FilamentMatcher::resolve(&f.coll, qidi_slot("SUNLU", "PLA", "PLA", "FAFAFA"));

    REQUIRE(r.preset_name == "Sunlu PLA+ White @Qidi X-Plus 4");
}

TEST_CASE("A PLA+ spool takes the PLA+ preset and a PLA spool the PLA one", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Elegoo PLA", "E-PLA", "PLA", "Elegoo", "");
    f.add("Elegoo PLA+", "E-PLAP", "PLA", "Elegoo", "");

    CHECK(FilamentMatcher::resolve(&f.coll, qidi_slot("Elegoo", "PLA+", "PLA", "")).preset_name == "Elegoo PLA+");
    CHECK(FilamentMatcher::resolve(&f.coll, qidi_slot("Elegoo", "PLA Plus", "PLA", "")).preset_name == "Elegoo PLA+");
    CHECK(FilamentMatcher::resolve(&f.coll, qidi_slot("Elegoo", "PLA", "PLA", "")).preset_name == "Elegoo PLA");
}

TEST_CASE("A coloured preset of a more specific product does not take the spool from the plainer one", "[FilamentMatcher]")
{
    // Only the plain presets claim nothing the spool did not report; the others are the spool's colour.
    Filaments f;
    f.add("Elegoo PLA", "E-PLA", "PLA", "Elegoo", "");
    f.add("Elegoo PLA+", "E-PLAP", "PLA", "Elegoo", "#FFFFFF");
    f.add("QIDI PETG", "Q-PETG", "PETG", "QIDI", "").is_system = true;
    f.add("QIDI PETG Tough", "Q-TOUGH", "PETG", "QIDI", "").is_system = true;
    f.add("My Tough", "Q-TOUGH", "PETG", "QIDI", "#FFFFFF", "QIDI PETG Tough");

    CHECK(FilamentMatcher::resolve(&f.coll, qidi_slot("Elegoo", "PLA", "PLA", "FFFFFF")).preset_name == "Elegoo PLA");
    CHECK(FilamentMatcher::resolve(&f.coll, qidi_slot("QIDI", "PETG", "PETG", "FFFFFF")).preset_name == "QIDI PETG");
}

TEST_CASE("A colour in a preset's name does not count against it", "[FilamentMatcher]")
{
    // "White" names the colour the preset declares, not a product the spool did not report.
    Filaments f;
    f.add("Acme PLA", "A-PLA", "PLA", "Acme", "");
    f.add("Acme PLA White", "A-PLA", "PLA", "Acme", "#FFFFFF");

    CHECK(FilamentMatcher::resolve(&f.coll, qidi_slot("Acme", "PLA", "PLA", "FAFAFA")).preset_name == "Acme PLA White");
}

TEST_CASE("A composite with no visible preset of its own goes to its library generic, not its base", "[FilamentMatcher]")
{
    Filaments f;
    f.add_system("Generic PLA @System", "G-PLA", "PLA");
    f.add_system("Generic PLA-CF @System", "G-PLA-CF", "PLA-CF").is_visible = false;

    FilamentMatchInput in;
    in.tray_type = "PLA-CF";

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).filament_id == "G-PLA-CF");
}

TEST_CASE("A finish in the reported type picks the preset that names it, before colour", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Generic PLA", "G-PLA", "PLA", "Generic", "").is_system = true;
    f.add("Generic PLA Red", "G-RED", "PLA", "Generic", "#FF0000").is_system = true;
    f.add("Generic PLA Silk", "G-SILK", "PLA", "Generic", "").is_system = true;

    FilamentMatchInput in;
    in.tray_type = GENERATE(std::string("PLA Silk"), std::string("pla silk"));
    in.color     = GENERATE(std::string(), std::string("FF0000"));
    CAPTURE(in.tray_type, in.color);

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Generic PLA Silk");
}

TEST_CASE("A preset of the reported type declaring no colour beats a plainer type's in that colour", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Generic PLA Red", "G-RED", "PLA", "Generic", "#FF0000").is_system = true;
    f.add("Generic Silk", "G-SILK", "PLA Silk", "Generic", "").is_system = true;

    FilamentMatchInput in;
    in.tray_type = "PLA Silk";
    in.color     = "FF0000";

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Generic Silk");
}

TEST_CASE("A reported type of PLA+ picks the brand's PLA+ preset", "[FilamentMatcher]")
{
    Filaments f;
    f.add("eSun PLA", "E-PLA", "PLA", "eSun", "").is_system = true;
    f.add("eSun PLA+", "E-PLAP", "PLA", "eSun", "").is_system = true;

    FilamentMatchInput in;
    in.vendor_name = "eSun";
    in.tray_type   = GENERATE(std::string("PLA+"), std::string("pla+"));
    CAPTURE(in.tray_type);

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "eSun PLA+");
}

TEST_CASE("A PLA+ spool takes the id authored for PLA+, not the one for PLA", "[FilamentMatcher]")
{
    // The PLA id is the exact colour, so only the "+" can tell them apart.
    Filaments f;
    f.add("Elegoo PLA Red", "Elegoo_PLA_FF0000", "PLA", "Elegoo", "");
    f.add("Elegoo PLA+ Green", "Elegoo_PLA_Plus_00FF00", "PLA", "Elegoo", "");

    // Reported as the spool's name, or as its type.
    const auto [name, type] = GENERATE(std::make_pair(std::string("PLA+"), std::string("PLA")),
                                       std::make_pair(std::string(), std::string("PLA+")));
    CAPTURE(name, type);

    FilamentMatchInput in;
    in.vendor_name   = "Elegoo";
    in.filament_name = name;
    in.tray_type     = type;
    in.color         = "FF0000";

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Elegoo PLA+ Green");
}

TEST_CASE("A hyphenated finish falls back to its material, a blend does not", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Acme PLA Matte", "A-MATTE", "PLA", "Acme", "").is_system = true;
    f.add("Acme PC", "A-PC", "PC", "Acme", "").is_system = true;
    f.add("Acme ABS", "A-ABS", "ABS", "Acme", "").is_system = true;

    FilamentMatchInput in;
    in.vendor_name = "Acme";

    in.tray_type = "PLA-Matte";
    CHECK(FilamentMatcher::resolve(&f.coll, in).preset_name == "Acme PLA Matte");

    in.tray_type = "PC-ABS";
    CHECK(FilamentMatcher::resolve(&f.coll, in).preset_name.empty());
}

TEST_CASE("A finish reported before its material still reaches that material", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Acme PLA", "A-PLA", "PLA", "Acme", "").is_system = true;
    f.add("Acme PLA Silk", "A-SILK", "PLA", "Acme", "").is_system = true;

    FilamentMatchInput in;
    in.vendor_name = "Acme";
    in.tray_type   = GENERATE(std::string("Silk PLA"), std::string("silk-pla"));
    CAPTURE(in.tray_type);

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Acme PLA Silk");
}

TEST_CASE("A user's copy typed apart from its parent goes with its own type's generic id", "[FilamentMatcher]")
{
    // The parent's id would type the tray as the parent's material.
    Filaments f;
    f.add("Generic PLA", "G-PLA", "PLA", "Generic", "").is_system = true;
    f.add_system("Generic PLA-CF @System", "G-PLA-CF", "PLA-CF").is_visible = false;
    f.add("My PLA-CF", "G-PLA", "PLA-CF", "Generic", "", "Generic PLA");

    FilamentMatchInput in;
    in.tray_type = "PLA-CF";

    const auto r = FilamentMatcher::resolve(&f.coll, in);
    CHECK(r.preset_name == "My PLA-CF");
    CHECK(r.filament_id == "G-PLA-CF");
}

TEST_CASE("A printer's dictionary indexes are tried only under its prefix", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Bare Pair", "7_52", "PLA", "Someone", "");
    f.add("Bare Pair Colored", "7_52_102030", "PLA", "Someone", "");
    f.add("Bare Index", "52", "PLA", "Someone", "");
    f.add("Bare Index Colored", "52_102030", "PLA", "Someone", "");

    // No type is reported, so only the id rungs can match. Unguarded, the vendor-level ones would
    // reach "7_52" (2b) or "7_52_<hex>" (1b), and the filament-level ones "52" (4b) or "52_<hex>" (3b).
    FilamentMatchInput in;
    in.prefix       = "QD_0";
    in.vendor_type  = 7;
    in.filament_idx = 52;
    in.color        = GENERATE(std::string(), std::string("102030"));
    CAPTURE(in.color);

    CHECK(FilamentMatcher::resolve(&f.coll, in).preset_name.empty());

    f.add("Prefixed", "QD_0_7_52", "PLA", "Someone", "");
    CHECK(FilamentMatcher::resolve(&f.coll, in).preset_name == "Prefixed");
}

TEST_CASE("A printer's dictionary indexes without its prefix leave the spool to its type", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Bare Pair", "7_52", "PLA", "Someone", "");
    f.add("Bare Index", "52", "PLA", "Someone", "");
    f.add_system("Generic PLA", "G-PLA", "PLA");

    FilamentMatchInput in;
    in.vendor_type  = 7;
    in.filament_idx = 52;
    in.tray_type    = "PLA";

    CHECK(FilamentMatcher::resolve(&f.coll, in).preset_name == "Generic PLA");
}

TEST_CASE("A fibre spelled as a separate word does not fall back to its base material", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Generic PLA", "G-PLA", "PLA", "Generic", "").is_system = true;

    FilamentMatchInput in;
    in.tray_type = "PLA CF";

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name.empty());
}

TEST_CASE("A reported type is read in the profiles' spelling", "[FilamentMatcher]")
{
    // A fibre type has no first-word fallback, so only the spelling can find it.
    Filaments f;
    f.add("Acme PLA-CF", "A-PLA-CF", "PLA-CF", "Acme", "");

    FilamentMatchInput in;
    in.vendor_name = "Acme";
    in.tray_type   = "pla-cf";

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Acme PLA-CF");
}

// In these, a shipped preset of another vendor takes any rung that ignores the vendor.
TEST_CASE("Vendor matching ignores case", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Sunlu PLA White", "GFL99", "PLA", "Sunlu", "#FFFFFF");
    f.add("PLA White", "O-WHITE", "PLA", "Other", "#FFFFFF").is_system = true;

    REQUIRE(FilamentMatcher::resolve(&f.coll, qidi_slot("SUNLU", "PLA", "PLA", "FFFFFF")).preset_name
            == "Sunlu PLA White");
}

TEST_CASE("Vendor matching bridges a separator difference", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Acme Inc PLA White", "GFL99", "PLA", "Acme-Inc", "#FFFFFF");
    f.add("PLA White", "O-WHITE", "PLA", "Other", "#FFFFFF").is_system = true;

    const auto r = FilamentMatcher::resolve(
        &f.coll, qidi_slot(FilamentMatcher::sanitize_for_id("Acme Inc"), "PLA", "PLA", "FFFFFF"));

    REQUIRE(r.preset_name == "Acme Inc PLA White");
}

// ---------------------------------------------------------------------------
// Colour is evidence, not a default.
// ---------------------------------------------------------------------------

TEST_CASE("A preset declaring no colour sits out the closest-colour rung", "[FilamentMatcher]")
{
    // Scored as black, the colourless preset would be nearer the spool, and it
    // sorts first by name.
    Filaments f;
    f.add("Acme PLA Aaa", "GFL99", "PLA", "Acme", "");
    f.add("Acme PLA Black", "GFL99", "PLA", "Acme", "#202020");

    const auto r = FilamentMatcher::resolve(&f.coll, qidi_slot("Acme", "PLA", "PLA", "050505"));

    REQUIRE(r.preset_name == "Acme PLA Black");
}

TEST_CASE("A colourless preset is still reachable when nothing declares a colour",
          "[FilamentMatcher]")
{
    Filaments f;
    f.add("Acme PLA Unspecified", "GFL99", "PLA", "Acme", "");

    const auto r = FilamentMatcher::resolve(&f.coll, qidi_slot("Acme", "PLA", "PLA", "123456"));

    REQUIRE(r.preset_name == "Acme PLA Unspecified");
}

TEST_CASE("Closest colour picks the nearest of several same-vendor profiles", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Acme PLA White", "GFL99", "PLA", "Acme", "#FFFFFF");
    f.add("Acme PLA Red", "GFL99", "PLA", "Acme", "#FF0000");
    f.add("Acme PLA Black", "GFL99", "PLA", "Acme", "#000000");

    const auto r = FilamentMatcher::resolve(&f.coll, qidi_slot("Acme", "PLA", "PLA", "EE1111"));

    REQUIRE(r.preset_name == "Acme PLA Red");
}

// ---------------------------------------------------------------------------
// Which presets are eligible at all.
// ---------------------------------------------------------------------------

TEST_CASE("A derived preset is eligible for config matching", "[FilamentMatcher]")
{
    // Every GUI-saved preset is derived, and has no authored id of its own.
    Filaments f;
    f.add("Qidi Generic PLA", "GFL99", "PLA", "Qidi", "");
    f.add("Flashforge Red HS PLA @Qidi X-Plus 4 0.4 nozzle", "GFL99", "PLA", "Flashforge",
          "#800000", /*inherits=*/"Qidi Generic PLA");

    const auto r = FilamentMatcher::resolve(&f.coll, qidi_slot("Flashforge", "PLA_HS", "PLA", "FF362D"));

    REQUIRE(r.preset_name == "Flashforge Red HS PLA @Qidi X-Plus 4 0.4 nozzle");
}

TEST_CASE("Invisible and incompatible presets are never matched", "[FilamentMatcher]")
{
    Filaments f;
    Preset &hidden = f.add("Acme PLA Hidden", "GFL99", "PLA", "Acme", "#FF0000");
    hidden.is_visible = false;
    Preset &incompatible = f.add("Acme PLA Incompatible", "GFL99", "PLA", "Acme", "#FF0000");
    incompatible.is_compatible = false;
    f.add("Acme PLA Visible", "GFL99", "PLA", "Acme", "#0000FF");

    const auto r = FilamentMatcher::resolve(&f.coll, qidi_slot("Acme", "PLA", "PLA", "FF0000"));

    REQUIRE(r.preset_name == "Acme PLA Visible");
}

// ---------------------------------------------------------------------------
// The id levels: hand-authored filament_ids still win.
// ---------------------------------------------------------------------------

TEST_CASE("An authored vendor+filament id outranks a match on vendor, type and colour", "[FilamentMatcher]")
{
    // The config preset fits all but the reported name; the id states the product.
    Filaments f;
    f.add("Acme PLA By Config", "GFL99", "PLA", "Acme", "#FF0000");
    f.add("Acme PLA By Id", "Acme_PLA_Matte", "PLA", "SomeoneElse", "");

    const auto r = FilamentMatcher::resolve(&f.coll, qidi_slot("Acme", "PLA_Matte", "PLA", "FF0000"));

    REQUIRE(r.preset_name == "Acme PLA By Id");
}

TEST_CASE("A preset carrying the reported vendor, type and name comes before an authored id", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Acme PLA Matte By Config", "GFL99", "PLA", "Acme", "");
    f.add("Acme PLA By Id", "Acme_PLA_Matte", "PLA", "SomeoneElse", "");

    const auto r = FilamentMatcher::resolve(&f.coll, qidi_slot("Acme", "PLA_Matte", "PLA", "FF0000"));

    REQUIRE(r.preset_name == "Acme PLA Matte By Config");
}

TEST_CASE("An authored id with a colour suffix picks the nearest colour", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Acme PLA Red", "Acme_PLA_FF0000", "PLA", "Acme", "");
    f.add("Acme PLA Blue", "Acme_PLA_0000FF", "PLA", "Acme", "");

    const auto r = FilamentMatcher::resolve(&f.coll, qidi_slot("Acme", "PLA", "PLA", "EE1111"));

    REQUIRE(r.preset_name == "Acme PLA Red");
}

TEST_CASE("A colour-suffixed id group never matches a longer id", "[FilamentMatcher]")
{
    // Only the id could reach "Unrelated Profile" ahead of the vendor's own
    // preset; its first six characters after the group are valid hex, so only
    // the id's length rules it out.
    Filaments f;
    f.add("Unrelated Profile", "Acme_PLA_FF0000_Matte", "PLA", "SomeoneElse", "");
    f.add("Acme PLA", "A-PLA", "PLA", "Acme", "").is_system = true;

    const auto r = FilamentMatcher::resolve(&f.coll, qidi_slot("Acme", "PLA", "PLA", "FF0000"));

    REQUIRE(r.preset_name == "Acme PLA");
}

TEST_CASE("An authored id goes to the shipped preset carrying it, not a user's copy", "[FilamentMatcher]")
{
    // The copies carry their parents' ids and sort first.
    Filaments f;
    f.add("Acme PLA Matte", "Acme_PLA_Matte", "PLA", "SomeoneElse", "").is_system = true;
    f.add("AAA test", "Acme_PLA_Matte", "PLA", "SomeoneElse", "", "Acme PLA Matte");
    f.add("Acme PLA Red", "Acme_PLA_FF0000", "PLA", "SomeoneElse", "").is_system = true;
    f.add("AAA red", "Acme_PLA_FF0000", "PLA", "SomeoneElse", "", "Acme PLA Red");

    // An exact id, and an id with a colour suffix at the same distance.
    CHECK(FilamentMatcher::resolve(&f.coll, qidi_slot("Acme", "PLA_Matte", "PLA", "")).preset_name == "Acme PLA Matte");
    CHECK(FilamentMatcher::resolve(&f.coll, qidi_slot("Acme", "PLA", "PLA", "FF0000")).preset_name == "Acme PLA Red");
}

// ---------------------------------------------------------------------------
// The result must be able to name a preset, not just an id.
// ---------------------------------------------------------------------------

TEST_CASE("A matched preset is named even when its filament_id is shared", "[FilamentMatcher]")
{
    Filaments f;
    add_esun_pla(f);

    const auto r = FilamentMatcher::resolve(&f.coll, qidi_slot("eSUN", "PLA_Matte", "PLA", "060606"));

    REQUIRE(r.filament_id == "GFL99");
    REQUIRE(r.preset_name == "eSun Matte PLA Black");
}

TEST_CASE("A matched preset with no filament_id still reaches sync as a loaded slot", "[FilamentMatcher]")
{
    // Sync reads an empty id as an empty slot.
    Filaments f;
    f.add_system("Generic PLA @System", "GFL-GENERIC", "PLA");
    f.add("My Acme PLA", "", "PLA", "Acme", "");

    FilamentMatchInput in;
    in.vendor_name = "Acme";
    in.tray_type   = "PLA";

    const auto r = FilamentMatcher::resolve(&f.coll, in);

    CHECK(r.preset_name == "My Acme PLA");
    CHECK(r.filament_id == "GFL-GENERIC");
}

TEST_CASE("The library generic fallback names no preset", "[FilamentMatcher]")
{
    // Hidden, so only the family lookup reaches it; "PLA+" maps to the PLA family.
    Filaments f;
    f.add_system("Generic PLA @System", "GFL-GENERIC", "PLA").is_visible = false;

    FilamentMatchInput in;
    in.tray_type = "PLA+";

    const auto r = FilamentMatcher::resolve(&f.coll, in);

    REQUIRE(r.preset_name.empty());
    REQUIRE(r.filament_id == "GFL-GENERIC");
}

TEST_CASE("With no filament collection a type resolves to the unknown id, and a branded spool to none", "[FilamentMatcher]")
{
    FilamentMatchInput in;
    in.tray_type = "PLA";

    CHECK(FilamentMatcher::resolve(nullptr, in).filament_id == UNKNOWN_FILAMENT_ID);
    CHECK(FilamentMatcher::map_type_to_generic_id(nullptr, "PLA") == UNKNOWN_FILAMENT_ID);

    // A branded spool takes no generic id in place of its brand's presets.
    in.vendor_name = "Acme";
    CHECK(FilamentMatcher::resolve(nullptr, in).filament_id.empty());
}

// ---------------------------------------------------------------------------
// Ranking among presets that fit equally well.
// ---------------------------------------------------------------------------

TEST_CASE("An unbranded spool takes the least specific preset of its vendor", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Acme PLA High Speed", "A-HS", "PLA", "Acme", "");
    f.add("Acme PLA Matte", "A-MATTE", "PLA", "Acme", "");
    f.add("Acme PLA", "A-PLA", "PLA", "Acme", "");

    FilamentMatchInput in;
    in.vendor_name = "Acme";
    in.tray_type   = "PLA";

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Acme PLA");
}

TEST_CASE("A spool from a vendor with no preset of its own is left unselected", "[FilamentMatcher]")
{
    // Generic, another brand's shipped preset, a user's copy of one, and a
    // user's preset of no brand: none is the spool's brand.
    Filaments f;
    f.add("Otherbrand PLA Matte", "O-MATTE", "PLA", "Otherbrand", "#FF0000").is_system = true;
    f.add("Otherbrand PLA Matte tuned", "O-MATTE", "PLA", "Otherbrand", "#FF0000", "Otherbrand PLA Matte");
    f.add("Generic PLA", "G-PLA", "PLA", "Generic", "").is_system = true;
    f.add_system("Basic PLA", "B-PLA", "PLA");
    f.add("My PLA", "M-PLA", "PLA", "", "");

    const std::string name = GENERATE(std::string("PLA_Matte"), std::string());
    CAPTURE(name);

    const auto r = FilamentMatcher::resolve(&f.coll, qidi_slot("Nobody", name, "PLA", "FF0000"));
    CHECK(r.filament_id.empty());
    CHECK(r.preset_name.empty());
}

TEST_CASE("An id naming no vendor reaches only the reported vendor's presets", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Otherbrand PLA", "PLA_Plus", "PLA", "Otherbrand", "");
    f.add("Otherbrand PLA Red", "PLA_Plus_FF0000", "PLA", "Otherbrand", "");

    FilamentMatchInput in;
    in.filament_name = "PLA+";
    in.tray_type     = "PLA";
    in.color         = GENERATE(std::string(), std::string("FF0000"));
    CAPTURE(in.color);

    // With no vendor reported, an id authored for the product answers for it.
    CHECK_FALSE(FilamentMatcher::resolve(&f.coll, in).preset_name.empty());

    in.vendor_name = "Acme";
    CHECK(FilamentMatcher::resolve(&f.coll, in).preset_name.empty());

    f.add("Acme PLA+", "PLA_Plus", "PLA", "Acme", "");
    CHECK(FilamentMatcher::resolve(&f.coll, in).preset_name == "Acme PLA+");
}

TEST_CASE("A spool reporting Generic as its vendor takes the library generic", "[FilamentMatcher]")
{
    // Hidden, so only the family lookup reaches it.
    Filaments f;
    f.add_system("Generic PLA @System", "GFL-GENERIC", "PLA").is_visible = false;

    FilamentMatchInput in;
    // A legacy tag may name the whole product in its vendor field.
    in.vendor_name = GENERATE(std::string(), std::string("Generic"), std::string("Generic PLA"));
    in.tray_type   = "PLA";
    CAPTURE(in.vendor_name);

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).filament_id == "GFL-GENERIC");
}

TEST_CASE("With no vendor reported, a product name reaches its brand's preset before Generic", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Generic PLA", "G-PLA", "PLA", "Generic", "#00FF00");
    f.add("Polymaker PolyLite PLA", "PM-PLA", "PLA", "Polymaker", "");

    FilamentMatchInput in;
    // A vendor beginning with "Unknown" names none.
    in.vendor_name   = GENERATE(std::string(), std::string("Unknown(5)"), std::string("unknown"));
    in.filament_name = "PolyLite PLA";
    in.tray_type     = "PLA";
    in.color         = GENERATE(std::string(), std::string("00FF00"));
    CAPTURE(in.vendor_name, in.color);

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Polymaker PolyLite PLA");
}

TEST_CASE("With no vendor reported, only a word naming one brand reaches that brand's presets", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Generic PLA", "G-PLA", "PLA", "Generic", "");
    f.add("Acme PLA Black", "A-BLACK", "PLA", "Acme", "#000000");
    f.add("Acme PLA Pro", "A-PRO", "PLA", "Acme", "");
    f.add("Bcme PLA Pro", "B-PRO", "PLA", "Bcme", "");
    f.add("Polymaker PolyLite PLA", "PM-PLA", "PLA", "Polymaker", "");

    // A colour, a material, and a word two brands carry name no brand.
    const auto [name, preset] = GENERATE(std::make_pair(std::string("Black PLA"), std::string("Generic PLA")),
                                         std::make_pair(std::string("PLA Pro"), std::string("Generic PLA")),
                                         std::make_pair(std::string("Polymaker PLA"), std::string("Polymaker PolyLite PLA")),
                                         std::make_pair(std::string("PolyLite"), std::string("Polymaker PolyLite PLA")));
    CAPTURE(name);

    FilamentMatchInput in;
    in.filament_name = name;
    in.tray_type     = "PLA";

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == preset);
}

TEST_CASE("With no vendor reported, a Generic preset carrying the name still comes first", "[FilamentMatcher]")
{
    // Acme's preset is the spool's exact colour, so only the order of the rungs keeps it out.
    Filaments f;
    f.add("Generic PLA Silk", "G-SILK", "PLA", "Generic", "#FFFFFF");
    f.add("Acme PLA Silk", "A-SILK", "PLA", "Acme", "#102030");

    FilamentMatchInput in;
    in.filament_name = "Silk";
    in.tray_type     = "PLA";
    in.color         = "102030";

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Generic PLA Silk");
}

TEST_CASE("A reported vendor and name reach an authored id though they carry spaces", "[FilamentMatcher]")
{
    // Only the id can reach "Unrelated Profile".
    Filaments f;
    f.add("Unrelated Profile", "Acme_Inc_PLA_Silk", "PLA", "Someone", "");
    f.add("Generic PLA", "G-PLA", "PLA", "Generic", "");

    FilamentMatchInput in;
    in.vendor_name   = "Acme Inc";
    in.filament_name = "PLA Silk";
    in.tray_type     = "PLA";

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Unrelated Profile");
}

TEST_CASE("A reported type reaches an authored id though it carries a dash", "[FilamentMatcher]")
{
    // Only the id can reach "Unrelated Profile".
    Filaments f;
    f.add("Unrelated Profile", "Acme_PLA_CF", "PLA-CF", "Someone", "");
    f.add_system("Basic PLA-CF", "B-PLA-CF", "PLA-CF");

    FilamentMatchInput in;
    in.vendor_name = "Acme";
    in.tray_type   = "PLA-CF";

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Unrelated Profile");
}

TEST_CASE("A user's copy of a bundle's unbranded preset answers to that bundle's vendor", "[FilamentMatcher]")
{
    // Only the bundle names Creality; without it the shipped "Basic PLA" takes
    // the type-only rung.
    VendorProfile creality("Creality");
    creality.name = "Creality";
    Filaments f;
    Preset &shipped   = f.add("Hyper PLA @K2", "H-PLA", "PLA", "", "");
    shipped.is_system = true;
    shipped.vendor    = &creality;
    f.add("Hyper PLA @K2 tuned", "H-PLA", "PLA", "", "", "Hyper PLA @K2");
    f.add("Basic PLA", "B-PLA", "PLA", "Other", "").is_system = true;

    FilamentMatchInput in;
    in.vendor_name = "Creality";
    in.tray_type   = "PLA";

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Hyper PLA @K2 tuned");
}

TEST_CASE("The default preset is never matched", "[FilamentMatcher]")
{
    Filaments f;
    Preset &def       = f.coll.preset(0, /*real=*/true);
    def.is_visible    = true;
    def.is_compatible = true;
    def.config.set_key_value("filament_type", new ConfigOptionStrings{"PLA"});
    REQUIRE(def.is_default);

    FilamentMatchInput in;
    in.tray_type = "PLA";

    CHECK(FilamentMatcher::resolve(&f.coll, in).preset_name.empty());
    CHECK(FilamentMatcher::resolve_filament_type(f.coll, "PLA").empty());
}

TEST_CASE("A vendor field naming the whole product still finds the vendor", "[FilamentMatcher]")
{
    // The shipped preset of another vendor takes any rung that ignores the vendor.
    Filaments f;
    f.add("Anycubic PLA Basic", "ANY-BASIC", "PLA", "Anycubic", "");
    f.add("PLA Basic", "O-BASIC", "PLA", "Other", "").is_system = true;

    FilamentMatchInput in;
    in.vendor_name = "Anycubic PLA Basic";
    in.tray_type   = "PLA";

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Anycubic PLA Basic");
}

TEST_CASE("A fibre loading matches its fibre and nothing longer", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Acme PA12-CF10", "A-CF10", "PA12-CF", "Acme", "");
    f.add("Acme PA12-CFX", "A-CFX", "PA12-CF", "Acme", "");

    CHECK(FilamentMatcher::resolve(&f.coll, qidi_slot("Acme", "CF", "PA12-CF", "")).preset_name == "Acme PA12-CF10");
    CHECK(FilamentMatcher::resolve(&f.coll, qidi_slot("Acme", "CF15", "PA12-CF", "")).preset_name == "Acme PA12-CF10");
}

TEST_CASE("A user's preset beats the shipped preset it was saved from", "[FilamentMatcher]")
{
    // Though "Tuned" is a word the spool never claimed.
    Filaments f;
    f.add("Acme PLA", "A-PLA", "PLA", "Acme", "").is_system = true;
    f.add("Acme PLA Tuned", "A-PLA", "PLA", "Acme", "", "Acme PLA");

    FilamentMatchInput in;
    in.vendor_name = "Acme";
    in.tray_type   = "PLA";

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Acme PLA Tuned");
}

TEST_CASE("A spool with no vendor takes the user's Generic preset, not another brand's", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Generic PLA", "G-PLA", "PLA", "Generic", "").is_system = true;
    f.add("My Generic PLA", "G-PLA", "PLA", "Generic", "", "Generic PLA");
    f.add("Acme PLA Tuned", "A-PLA", "PLA", "Acme", "");

    FilamentMatchInput in;
    in.tray_type = "PLA";

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "My Generic PLA");
}

TEST_CASE("A printer's own variant beats the library preset", "[FilamentMatcher]")
{
    // The variant's name sorts later, so only its scope can pick it.
    Filaments f;
    f.add("Generic PLA @System", "G-PLA", "PLA", "Generic", "").is_system = true;
    Preset &variant    = f.add("Generic PLA @Zeta Z1", "G-PLA", "PLA", "Generic", "");
    variant.is_system  = true;
    variant.config.set_key_value("compatible_printers", new ConfigOptionStrings{"Zeta Z1 0.4 nozzle"});

    FilamentMatchInput in;
    in.tray_type = "PLA";

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Generic PLA @Zeta Z1");
}

TEST_CASE("A user's copy is ranked by the preset it was copied from", "[FilamentMatcher]")
{
    // By their own names the Silk copy ("daily", one unclaimed word) would win.
    Filaments f;
    f.add("Acme PLA", "A-PLA", "PLA", "Acme", "").is_system = true;
    f.add("Acme PLA Silk", "A-PLA-S", "PLA", "Acme", "").is_system = true;
    f.add("Acme PLA daily", "A-PLA-S", "PLA", "Acme", "", "Acme PLA Silk");
    f.add("Acme PLA my tuned", "A-PLA", "PLA", "Acme", "", "Acme PLA");

    FilamentMatchInput in;
    in.vendor_name   = "Acme";
    in.filament_name = "PLA";
    in.tray_type     = "PLA";

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Acme PLA my tuned");
}

TEST_CASE("A user's copy answers to the product name of the preset it was copied from", "[FilamentMatcher]")
{
    Filaments f;
    f.add("eSun PLA Matte", "E-MATTE", "PLA", "eSun", "").is_system = true;
    f.add("Daily", "E-MATTE", "PLA", "eSun", "", "eSun PLA Matte");

    REQUIRE(FilamentMatcher::resolve(&f.coll, qidi_slot("eSun", "PLA_Matte", "PLA", "")).preset_name == "Daily");
}

TEST_CASE("A user's copy does not answer to a word only its own name carries", "[FilamentMatcher]")
{
    // The copy is plain PLA whatever the user named it.
    Filaments f;
    f.add("Generic PLA", "G-PLA", "PLA", "Generic", "").is_system = true;
    f.add("Generic PLA Matte", "G-MATTE", "PLA", "Generic", "").is_system = true;
    f.add("Matte test", "G-PLA", "PLA", "Generic", "", "Generic PLA");

    FilamentMatchInput in;
    in.filament_name = "Matte";
    in.tray_type     = "PLA";

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Generic PLA Matte");
}

TEST_CASE("A user's copy does not answer to a vendor only its own name carries", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Generic PLA", "G-PLA", "PLA", "Generic", "").is_system = true;
    f.add("Polymaker tuned", "G-PLA", "PLA", "Generic", "", "Generic PLA");
    f.add("Polymaker PolyLite PLA", "P-PLA", "PLA", "Polymaker", "").is_system = true;

    FilamentMatchInput in;
    in.vendor_name = "Polymaker";
    in.tray_type   = "PLA";

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Polymaker PolyLite PLA");
}

TEST_CASE("A user's copy of a more specific product does not take a plainer spool", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Generic PLA", "G-PLA", "PLA", "Generic", "").is_system = true;
    f.add("Generic PLA High Speed", "G-HS", "PLA", "Generic", "").is_system = true;
    f.add("Generic PLA High Speed tuned", "G-HS", "PLA", "Generic", "", "Generic PLA High Speed");

    FilamentMatchInput in;
    in.tray_type = "PLA";

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Generic PLA");
}

TEST_CASE("A user's copy made for another brand is not judged by its parent's brand", "[FilamentMatcher]")
{
    // Counted with its parent's "Qidi", the copy would lose to the shipped preset.
    Filaments f;
    f.add("Qidi Generic PLA", "Q-PLA", "PLA", "Qidi", "").is_system = true;
    f.add("Flashforge PLA", "F-PLA", "PLA", "Flashforge", "").is_system = true;
    f.add("Flashforge PLA tuned", "Q-PLA", "PLA", "Flashforge", "", "Qidi Generic PLA");

    FilamentMatchInput in;
    in.vendor_name = "Flashforge";
    in.tray_type   = "PLA";

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Flashforge PLA tuned");
}

TEST_CASE("A user's copy made for another brand answers to the product words of its own name", "[FilamentMatcher]")
{
    // Judged by their parents' names, the Matte copy is a high-speed PLA and the
    // PLA+ copy a plain one, which would take the Matte spool.
    Filaments f;
    f.add("Qidi Generic PLA High Speed", "Q-HS", "PLA", "Qidi", "").is_system = true;
    f.add("Creality Generic PLA", "C-PLA", "PLA", "Creality", "").is_system = true;
    f.add("QIDI PLA Rapido Matte", "Q-MATTE", "PLA", "Qidi", "").is_system = true;
    f.add("eSun Matte PLA Black", "Q-HS", "PLA", "eSun", "#202020", "Qidi Generic PLA High Speed");
    f.add("eSun PLA+ Black", "C-PLA", "PLA", "eSun", "#000000", "Creality Generic PLA");

    REQUIRE(FilamentMatcher::resolve(&f.coll, qidi_slot("eSun", "PLA_Matte", "PLA", "060606")).preset_name == "eSun Matte PLA Black");
}

TEST_CASE("A user's copy made for another brand answers to its type though its name omits it", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Generic PLA", "G-PLA", "PLA", "Generic", "").is_system = true;
    f.add("eSUN PLA+", "E-PLUS", "PLA", "eSUN", "").is_system = true;
    f.add("eSun Black", "G-PLA", "PLA", "eSun", "", "Generic PLA");

    REQUIRE(FilamentMatcher::resolve(&f.coll, qidi_slot("eSUN", "PLA", "PLA", "")).preset_name == "eSun Black");
}

TEST_CASE("Copies made for another brand tell PLA+ from PLA by their own names", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Generic PLA", "G-PLA", "PLA", "Generic", "").is_system = true;
    f.add("Generic PLA+", "G-PLUS", "PLA", "Generic", "").is_system = true;
    f.add("eSun PLA Black", "G-PLA", "PLA", "eSun", "", "Generic PLA");
    f.add("eSun PLA+ Black", "G-PLA", "PLA", "eSun", "", "Generic PLA");

    CHECK(FilamentMatcher::resolve(&f.coll, qidi_slot("eSun", "PLA+", "PLA", "")).preset_name == "eSun PLA+ Black");
    CHECK(FilamentMatcher::resolve(&f.coll, qidi_slot("eSun", "PLA", "PLA", "")).preset_name == "eSun PLA Black");
}

TEST_CASE("A brand or nozzle size in a copy's own name names no product", "[FilamentMatcher]")
{
    // As product words, "Qidi", "0", "6" and "nozzle" would leave the copy behind the shipped preset.
    Filaments f;
    f.add("Qidi Generic PLA", "Q-PLA", "PLA", "Qidi", "").is_system = true;
    f.add("QIDI PLA Rapido 0.6 nozzle", "Q-RAPIDO", "PLA", "Qidi", "").is_system = true;
    f.add("eSun PLA", "E-PLA", "PLA", "eSun", "").is_system = true;
    f.add("eSun PLA Qidi 0.6 nozzle", "Q-PLA", "PLA", "eSun", "", "Qidi Generic PLA");

    REQUIRE(FilamentMatcher::resolve(&f.coll, qidi_slot("eSun", "PLA", "PLA", "")).preset_name == "eSun PLA Qidi 0.6 nozzle");
}

// ---------------------------------------------------------------------------
// A printer that names the preset (preset_ref).
// ---------------------------------------------------------------------------

namespace {

void add_acme_pla(Filaments &f)
{
    f.add("Acme PLA", "A-PLA", "PLA", "Acme", "").is_system = true;
    f.add("Acme PLA Tuned", "A-PLA", "PLA", "Acme", "", "Acme PLA");
    f.add("Other PETG", "O-PETG", "PETG", "Other", "").is_system = true;
}

} // namespace

TEST_CASE("A reported id some preset carries goes on in that preset's spelling", "[FilamentMatcher]")
{
    // Sync picks among the presets sharing the id, as for a Bambu tray.
    Filaments f;
    add_acme_pla(f);

    FilamentMatchInput in;
    in.preset_ref = "o-petg";
    in.tray_type  = "PLA";

    const auto r = FilamentMatcher::resolve(&f.coll, in);

    CHECK(r.filament_id == "O-PETG");
    CHECK(r.preset_name.empty());
}

TEST_CASE("A reported preset name loads that preset", "[FilamentMatcher]")
{
    Filaments f;
    add_acme_pla(f);

    FilamentMatchInput in;
    in.preset_ref = "Acme PLA Tuned";
    in.tray_type  = "PLA";

    const auto r = FilamentMatcher::resolve(&f.coll, in);

    CHECK(r.filament_id == "A-PLA");
    CHECK(r.preset_name == "Acme PLA Tuned");
}

TEST_CASE("A reference nothing answers to falls through to the rest of the report", "[FilamentMatcher]")
{
    Filaments f;
    add_acme_pla(f);

    FilamentMatchInput in;
    in.preset_ref  = "M3d - Pla Basic";
    in.vendor_name = "Other";
    in.tray_type   = "PETG";

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Other PETG");
}

TEST_CASE("A reported id only a derived preset carries loads that preset", "[FilamentMatcher]")
{
    // Sync looks ids up among base presets only.
    Filaments f;
    f.add("Acme PLA", "A-PLA", "PLA", "Acme", "").is_system = true;
    f.add("My Acme PLA", "MY-ID", "PLA", "Acme", "", "Acme PLA");

    FilamentMatchInput in;
    in.preset_ref = "MY-ID";
    in.tray_type  = "PLA";

    const auto r = FilamentMatcher::resolve(&f.coll, in);

    CHECK(r.filament_id == "MY-ID");
    CHECK(r.preset_name == "My Acme PLA");
}

TEST_CASE("A reported reference reaches a preset hidden from the filament list", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Acme PLA", "A-PLA", "PLA", "Acme", "").is_visible = false;
    f.add("Generic PLA", "G-PLA", "PLA", "Generic", "");

    FilamentMatchInput in;
    in.tray_type  = "PLA";
    in.preset_ref = GENERATE(std::string("A-PLA"), std::string("Acme PLA"));
    CAPTURE(in.preset_ref);

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).filament_id == "A-PLA");
}

TEST_CASE("A reported name in another case loads the one preset answering to it", "[FilamentMatcher]")
{
    // Shipped names can differ only in case.
    Filaments f;
    f.add("PolyLite PETG @Base", "P-BASE", "PETG", "Polymaker", "").is_system = true;
    f.add("PolyLite PETG @base", "P-BASE2", "PETG", "Polymaker", "").is_system = true;
    f.add("Acme PLA", "A-PLA", "PLA", "Acme", "").is_system = true;

    FilamentMatchInput in;
    in.preset_ref = "acme pla";
    CHECK(FilamentMatcher::resolve(&f.coll, in).preset_name == "Acme PLA");

    in.preset_ref = "PolyLite PETG @base";
    CHECK(FilamentMatcher::resolve(&f.coll, in).preset_name == "PolyLite PETG @base");

    // Two presets answer to this spelling, so it names neither.
    in.preset_ref = "POLYLITE PETG @BASE";
    CHECK(FilamentMatcher::resolve(&f.coll, in).preset_name.empty());
}

TEST_CASE("A reference survives as both id and name when there is no collection to check it against", "[FilamentMatcher]")
{
    // It may be either; sync tries the name first.
    FilamentMatchInput in;
    in.preset_ref = "A-PLA";
    in.tray_type  = "PLA";

    const auto r = FilamentMatcher::resolve(nullptr, in);
    CHECK(r.filament_id == "A-PLA");
    CHECK(r.preset_name == "A-PLA");
}

TEST_CASE("An id authored with the agent's prefix and the printer's numbers is matched", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Unrelated Profile", "QD_0_7_52", "PLA", "Someone", "");
    f.add_system("Basic PLA", "B-PLA", "PLA");

    FilamentMatchInput in = qidi_slot("Acme", "PLA", "PLA", "");
    in.vendor_type  = 7;
    in.filament_idx = 52;

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Unrelated Profile");
}

TEST_CASE("Resolving without a preset collection still yields an id", "[FilamentMatcher]")
{
    FilamentMatchInput in = qidi_slot("Acme", "PLA", "PLA", "FF0000");
    in.vendor_type   = 7;
    in.filament_idx  = 52;

    const auto r = FilamentMatcher::resolve(nullptr, in);

    REQUIRE(r.preset_name.empty());
    REQUIRE(r.filament_id == "QD_0_7_52");
}

// ---------------------------------------------------------------------------
// Printers that report no filament name (Snapmaker, Moonraker).
// ---------------------------------------------------------------------------

TEST_CASE("Vendor and type still match when no filament name is reported", "[FilamentMatcher]")
{
    Filaments f;
    f.add("eSun PLA-CF Black", "GFL98", "PLA-CF", "eSUN", "#000000");
    f.add("eSun PLA-CF White", "GFL98", "PLA-CF", "eSUN", "#FFFFFF");

    FilamentMatchInput in;
    in.vendor_name = "eSUN";
    in.tray_type   = "PLA-CF";
    in.color       = "F0F0F0FF"; // Snapmaker reports RRGGBBAA

    const auto r = FilamentMatcher::resolve(&f.coll, in);

    REQUIRE(r.preset_name == "eSun PLA-CF White");
}

TEST_CASE("A type-only report takes the Generic preset of that type", "[FilamentMatcher]")
{
    Filaments f;
    f.add_system("Generic PLA", "OGFL99", "PLA");
    f.add_system("Generic ABS", "OGFB99", "ABS");

    FilamentMatchInput in;
    in.tray_type = "PLA";

    const auto r = FilamentMatcher::resolve(&f.coll, in);

    CHECK(r.preset_name == "Generic PLA");
    CHECK(r.filament_id == "OGFL99");
}

TEST_CASE("A type of several words also reaches presets typed by its first word", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Generic ASA", "G-ASA", "ASA", "Generic", "");

    FilamentMatchInput in;
    in.tray_type = "ASA Sparkle";

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Generic ASA");
}

TEST_CASE("A brand's preset typed by the base material beats another brand's typed with the finish",
          "[FilamentMatcher]")
{
    Filaments f;
    f.add("Creality PLA Silk", "C-SILK", "PLA", "Creality", "");
    f.add("Goofoo PLA Silk", "GF-SILK", "PLA Silk", "Goofoo", "");

    FilamentMatchInput in;
    in.vendor_name   = "Creality";
    in.filament_name = "PLA Silk";
    in.tray_type     = FilamentMatcher::resolve_filament_type(f.coll, "PLA Silk");
    REQUIRE(in.tray_type == "PLA Silk");

    REQUIRE(FilamentMatcher::resolve(&f.coll, in).preset_name == "Creality PLA Silk");
}

// ---------------------------------------------------------------------------
// filament_type resolution, read out of the collection rather than hardcoded.
// ---------------------------------------------------------------------------

TEST_CASE("A composite filament type is not flattened to its base", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Generic PLA", "OGFL99", "PLA", "", "");
    f.add("Generic PLA-CF", "OGFL98", "PLA-CF", "", "");

    REQUIRE(FilamentMatcher::resolve_filament_type(f.coll, "PLA-CF") == "PLA-CF");
    REQUIRE(FilamentMatcher::resolve_filament_type(f.coll, "PLA") == "PLA");
}

TEST_CASE("A finish word does not create a composite type", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Generic PLA", "OGFL99", "PLA", "", "");
    f.add("Generic PLA-CF", "OGFL98", "PLA-CF", "", "");

    REQUIRE(FilamentMatcher::resolve_filament_type(f.coll, "PLA Matte") == "PLA");
}

TEST_CASE("A composite degrades to its base when no composite profile exists",
          "[FilamentMatcher]")
{
    Filaments f;
    f.add("Generic PLA", "OGFL99", "PLA", "", "");

    REQUIRE(FilamentMatcher::resolve_filament_type(f.coll, "PLA-CF") == "PLA");
}

TEST_CASE("Multi-word and prefix-colliding types resolve to the right one", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Generic PA", "OGFN99", "PA", "", "");
    f.add("Generic PA-CF", "OGFN98", "PA-CF", "", "");
    f.add("Generic PAHT-CF", "x1", "PAHT-CF", "", "");
    f.add("Generic ABS", "OGFB99", "ABS", "", "");
    f.add("Generic PC", "OGFC99", "PC", "", "");
    f.add("Generic PC-ABS-FR", "x2", "PC-ABS-FR", "", "");

    REQUIRE(FilamentMatcher::resolve_filament_type(f.coll, "PAHT-CF") == "PAHT-CF");
    REQUIRE(FilamentMatcher::resolve_filament_type(f.coll, "PC-ABS-FR") == "PC-ABS-FR");
    REQUIRE(FilamentMatcher::resolve_filament_type(f.coll, "PA-CF") == "PA-CF");
}

TEST_CASE("A blend with no type of its own resolves to the material reported first", "[FilamentMatcher]")
{
    // "ABS" is the longer name, so only the order the words came in can pick PC.
    Filaments f;
    f.add("Generic ABS", "OGFB99", "ABS", "", "");
    f.add("Generic PC", "OGFC99", "PC", "", "");

    CHECK(FilamentMatcher::resolve_filament_type(f.coll, "PC-ABS") == "PC");
    CHECK(FilamentMatcher::resolve_filament_type(f.coll, "ABS-PC") == "ABS");
}

TEST_CASE("A fibre loading resolves to the type of that fibre", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Generic PETG", "G-PETG", "PETG", "", "");
    f.add("Generic PETG-CF", "G-PETG-CF", "PETG-CF", "", "");

    CHECK(FilamentMatcher::resolve_filament_type(f.coll, "PETG-CF10") == "PETG-CF");

    // Where a type carries the loading too, each keeps its own spelling.
    f.add("Acme PETG-CF10", "A-CF10", "PETG-CF10", "", "");
    CHECK(FilamentMatcher::resolve_filament_type(f.coll, "PETG-CF10") == "PETG-CF10");
    CHECK(FilamentMatcher::resolve_filament_type(f.coll, "PETG-CF") == "PETG-CF");
}

TEST_CASE("A type differing only in punctuation does not take the reported type's place", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Acme PLA Basic", "A-B", "PLA Basic", "", "");
    f.add("Acme PLA Basic+", "A-BP", "PLA Basic+", "", "");

    CHECK(FilamentMatcher::resolve_filament_type(f.coll, "PLA Basic") == "PLA Basic");
    CHECK(FilamentMatcher::resolve_filament_type(f.coll, "PLA Basic+") == "PLA Basic+");
}

TEST_CASE("Nylon resolves to PA", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Generic PA", "OGFN99", "PA", "", "");

    REQUIRE(FilamentMatcher::resolve_filament_type(f.coll, "Nylon") == "PA");
}

TEST_CASE("An unrecognized material resolves to no type", "[FilamentMatcher]")
{
    Filaments f;
    f.add("Generic PLA", "OGFL99", "PLA", "", "");

    REQUIRE(FilamentMatcher::resolve_filament_type(f.coll, "Unobtanium").empty());
    REQUIRE(FilamentMatcher::resolve_filament_type(f.coll, "").empty());
}

// ---------------------------------------------------------------------------
// sanitize_for_id, which builds the id rungs' groups.
// ---------------------------------------------------------------------------

TEST_CASE("Names are sanitized into id-safe tokens", "[FilamentMatcher]")
{
    CHECK(FilamentMatcher::sanitize_for_id("Acme Inc") == "Acme_Inc");
    CHECK(FilamentMatcher::sanitize_for_id("PLA Plus") == "PLA_Plus");
    CHECK(FilamentMatcher::sanitize_for_id("PLA+") == "PLA_Plus");
    CHECK(FilamentMatcher::sanitize_for_id("PLA+ Silk") == "PLA_Plus_Silk");
    CHECK(FilamentMatcher::sanitize_for_id("PLA-AERO") == "PLA_AERO");
    CHECK(FilamentMatcher::sanitize_for_id("TPU-AERO 64D") == "TPU_AERO_64D");
    CHECK(FilamentMatcher::sanitize_for_id("  Acme -- Inc  ") == "Acme_Inc");
}
