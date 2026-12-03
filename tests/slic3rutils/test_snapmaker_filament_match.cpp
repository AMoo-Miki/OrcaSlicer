#include <algorithm>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <string>
#include <vector>

#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/Utils/FilamentMatcher.hpp"
#include "slic3r/Utils/SnapmakerPrinterAgent.hpp"

using namespace Slic3r;

namespace {

// A standalone filament collection, built the same way PresetBundle builds its own, so the
// matcher can be exercised without loading the shipped profiles or touching a printer.
struct FilamentTestCollection : public PresetCollection
{
    FilamentTestCollection()
        : PresetCollection(Preset::TYPE_FILAMENT, Preset::filament_options(),
                           static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()))
    {}
};

struct FilamentSpec
{
    const char *name;
    const char *filament_id;
    const char *filament_type;
    const char *vendor;
    const char *colour;        // "#RRGGBB", as a profile stores it
    const char *inherits = ""; // non-empty makes this a derived user preset
    bool        in_bundle = false; // shipped in the Snapmaker bundle
};

// Load the specs into the collection, then stamp the fields the matcher reads. Done in a second
// pass because load_preset() keeps m_presets sorted, so a reference taken during the first pass
// can be left dangling by a later load.
void populate(PresetCollection &filaments, const std::vector<FilamentSpec> &specs, const VendorProfile &bundle)
{
    for (const FilamentSpec &spec : specs) {
        DynamicPrintConfig config(filaments.default_preset().config);
        config.option<ConfigOptionStrings>("filament_type", true)->values           = {spec.filament_type};
        config.option<ConfigOptionStrings>("filament_vendor", true)->values         = {spec.vendor};
        config.option<ConfigOptionStrings>("default_filament_colour", true)->values = {spec.colour};
        config.option<ConfigOptionString>("inherits", true)->value                  = spec.inherits;
        filaments.load_preset(std::string(), spec.name, config, /*select=*/false);
    }
    for (auto it = filaments.begin(); it != filaments.end(); ++it) {
        const auto spec = std::find_if(specs.begin(), specs.end(),
                                       [&](const FilamentSpec &s) { return it->name == s.name; });
        if (spec == specs.end())
            continue;
        it->filament_id   = spec->filament_id;
        it->vendor        = spec->in_bundle ? &bundle : nullptr;
        it->is_system     = std::string(spec->inherits).empty();
        it->is_default    = false;
        it->is_visible    = true;
        it->is_compatible = true;
    }
}

FilamentMatcher::FilamentMatchResult match_result(const std::vector<FilamentSpec> &specs, const std::string &vendor,
                                                  const std::string &type, const std::string &sub_type,
                                                  const std::string &colour)
{
    FilamentTestCollection filaments;
    VendorProfile          bundle("Snapmaker");
    bundle.name = "Snapmaker";
    populate(filaments, specs, bundle);
    return SnapmakerPrinterAgent::match_filament(&filaments, vendor, type, sub_type, colour);
}

std::string match(const std::vector<FilamentSpec> &specs, const std::string &vendor,
                  const std::string &type, const std::string &sub_type, const std::string &colour)
{
    return match_result(specs, vendor, type, sub_type, colour).filament_id;
}

// Two variants of the same vendor and type, as the U1 profiles ship them: the variant lives in the
// preset name, not in filament_type, and only their colours differ.
const std::vector<FilamentSpec> pla_variants{
    {"Snapmaker PLA Basic", "PLA-BASIC", "PLA", "Snapmaker", "#102030"},
    {"Snapmaker PLA Matte", "PLA-MATTE", "PLA", "Snapmaker", "#F0A0B0"},
    {"Snapmaker PLA Silk",  "PLA-SILK",  "PLA", "Snapmaker", "#30F060"},
};

} // namespace

// Orca: a spool reports its variant as a sub type, so a Matte spool must not resolve to whichever
// variant happens to sit nearest in colour - here Basic, which the spool colour matches exactly.
TEST_CASE("A spool's sub type beats a closer colour", "[Snapmaker]")
{
    CHECK(match(pla_variants, "Snapmaker", "PLA", "Matte", "102030FF") == "PLA-MATTE");
    // With no sub type to go on, colour decides as before.
    CHECK(match(pla_variants, "Snapmaker", "PLA", "", "102030FF") == "PLA-BASIC");
}

// Orca: the printer sends an empty colour for a spool with no tag.
TEST_CASE("An unusable spool colour still matches by sub type instead of throwing", "[Snapmaker]")
{
    CHECK(match(pla_variants, "Snapmaker", "PLA", "Matte", "") == "PLA-MATTE");
    CHECK(match(pla_variants, "Snapmaker", "PLA", "Matte", "not-a-colour") == "PLA-MATTE");
    CHECK(match(pla_variants, "Snapmaker", "PLA", "Matte", "#") == "PLA-MATTE");
}

// Orca: a tag's vendor field and a profile's filament_vendor rarely agree exactly. The match is
// case-insensitive and accepts a whole-word containment either way, so a tag that carries the
// whole product name still reaches the vendor's presets.
TEST_CASE("Vendor matching ignores case and accepts a product name in the vendor field", "[Snapmaker]")
{
    const std::vector<FilamentSpec> sunlu{
        {"SUNLU PLA", "SUNLU-PLA", "PLA", "SUNLU", "#102030"},
    };
    CHECK(match(sunlu, "Sunlu", "PLA", "", "102030FF") == "SUNLU-PLA");

    const std::vector<FilamentSpec> anycubic{
        {"Anycubic PLA Basic", "ANY-BASIC", "PLA", "Anycubic", "#102030"},
        {"Anycubic PLA Matte", "ANY-MATTE", "PLA", "Anycubic", "#F0A0B0"},
    };
    // A legacy tag names the whole product in the vendor field and leaves the sub type empty;
    // "Anycubic PLA Basic" still matches the profiles whose vendor is just "Anycubic".
    CHECK(match(anycubic, "Anycubic PLA Basic", "PLA", "", "102030FF") == "ANY-BASIC");
    // With no sub type to go on, the variant named in the vendor field decides, so Basic wins
    // even when Matte is the exact colour match.
    CHECK(match(anycubic, "Anycubic PLA Basic", "PLA", "", "F0A0B0FF") == "ANY-BASIC");
}

// Orca: the vendor's own Generic presets say "Generic" as their vendor, not "Snapmaker".
TEST_CASE("A plain vendor tag reaches the vendor's own Generic presets", "[Snapmaker]")
{
    const std::vector<FilamentSpec> u1{
        {"Snapmaker PLA Basic",  "PLA-BASIC", "PLA", "Snapmaker", "#102030"},
        {"Generic PLA Silk @U1", "PLA-SILK",  "PLA", "Generic",   "#F0A0B0", "", /*in_bundle=*/true},
    };
    CHECK(match(u1, "Snapmaker", "PLA", "", "F0A0B0FF") == "PLA-SILK");
}

// Orca: the vendor's Generic presets answer to it only through its bundle, so where colour does not
// decide, the preset it put its own name on comes first, though "Generic" sorts ahead.
TEST_CASE("A plain vendor tag prefers the vendor's own preset to its Generic one", "[Snapmaker]")
{
    const std::vector<FilamentSpec> u1{
        {"Generic PLA @U1",   "PLA-GENERIC", "PLA", "Generic",   "", "", /*in_bundle=*/true},
        {"Snapmaker PLA @U1", "PLA-BASIC",   "PLA", "Snapmaker", "", "", /*in_bundle=*/true},
    };
    CHECK(match(u1, "Snapmaker", "PLA", "", "102030FF") == "PLA-BASIC");
}

// Orca: the vendor stands in for a missing sub type as the name, but names no product, so an id
// authored for the vendor and type comes before the vendor's presets, even one of the spool's colour.
TEST_CASE("A plain vendor tag reaches an id authored for the vendor and type", "[Snapmaker]")
{
    const std::vector<FilamentSpec> authored{
        {"Custom Spool",        "Snapmaker_PLA", "PLA", "Other",     "#102030"},
        {"Snapmaker PLA Basic", "PLA-BASIC",     "PLA", "Snapmaker", "#102030"},
        {"Generic PLA",         "PLA-GENERIC",   "PLA", "Generic",   "#102030"},
    };
    CHECK(match(authored, "Snapmaker", "PLA", "", "102030FF") == "Snapmaker_PLA");
}

// Orca: a finish lives in the preset name - only a handful of profiles put it in filament_type.
TEST_CASE("A finish sub type is preferred, and falls back within the vendor", "[Snapmaker]")
{
    // Basic is an exact colour match and still loses to the Silk preset the spool asks for.
    CHECK(match(pla_variants, "Snapmaker", "PLA", "Silk", "102030FF") == "PLA-SILK");

    const std::vector<FilamentSpec> no_silk{
        {"Snapmaker PLA Basic", "PLA-BASIC", "PLA", "Snapmaker", "#102030"},
        {"Snapmaker PLA Matte", "PLA-MATTE", "PLA", "Snapmaker", "#F0A0B0"},
    };
    CHECK(match(no_silk, "Snapmaker", "PLA", "Silk", "102030FF") == "PLA-BASIC");
    CHECK(match(no_silk, "Snapmaker", "PLA", "Silk", "F0A0B0FF") == "PLA-MATTE");
}

// Orca: a grade or brand word names the same material, so it stays a preference. A Polar Filament
// "Pure" spool has no "Pure" preset to find - Snapmaker ships Generic PLA, High Speed, Silk and
// Matte for the U1 - and must still resolve by colour rather than coming back empty.
TEST_CASE("A brand sub type stays a preference", "[Snapmaker]")
{
    CHECK(match(pla_variants, "Snapmaker", "PLA", "Pure", "102030FF") == "PLA-BASIC");
    CHECK(match(pla_variants, "Snapmaker", "PLA", "Basic", "30F060FF") == "PLA-BASIC");
}

// Orca: CF10, CF15 and friends are fibre loadings of the same material, so a CF sub type has to
// match them all and colour decides between them. A trailing letter is a different product.
TEST_CASE("A CF sub type matches every CF fibre loading", "[Snapmaker]")
{
    const std::vector<FilamentSpec> cf_presets{
        {"Snapmaker PA12-CF",   "PA12-CF",   "PA12-CF", "Snapmaker", "#F0A0B0"},
        {"Snapmaker PA12-CF10", "PA12-CF10", "PA12-CF", "Snapmaker", "#102030"},
    };
    // Both match the sub type, so the closer colour wins - either way round.
    CHECK(match(cf_presets, "Snapmaker", "PA12-CF", "CF", "102030FF") == "PA12-CF10");
    CHECK(match(cf_presets, "Snapmaker", "PA12-CF", "CF", "F0A0B0FF") == "PA12-CF");
    // And a tag that reports the loading itself still matches the plain -CF preset.
    CHECK(match(cf_presets, "Snapmaker", "PA12-CF", "CF10", "F0A0B0FF") == "PA12-CF");
    CHECK(match(cf_presets, "Snapmaker", "PA12-CF", "CF15", "102030FF") == "PA12-CF10");
}

// Orca: the same for glass fibre. QIDI ships "QIDI PPS-GF" (filament_type PPS-GF), and a GF20
// spool has to reach it as readily as a preset that spells the loading out.
TEST_CASE("A GF sub type matches every GF fibre loading", "[Snapmaker]")
{
    const std::vector<FilamentSpec> gf_presets{
        {"QIDI PPS-GF",   "PPS-GF",   "PPS-GF", "QIDI", "#F0A0B0"},
        {"QIDI PPS-GF20", "PPS-GF20", "PPS-GF", "QIDI", "#102030"},
    };
    CHECK(match(gf_presets, "QIDI", "PPS-GF", "GF", "102030FF") == "PPS-GF20");
    CHECK(match(gf_presets, "QIDI", "PPS-GF", "GF", "F0A0B0FF") == "PPS-GF");
    // A tag reporting the loading reaches the plain -GF preset too.
    CHECK(match(gf_presets, "QIDI", "PPS-GF", "GF20", "F0A0B0FF") == "PPS-GF");
    CHECK(match(gf_presets, "QIDI", "PPS-GF", "GF20", "102030FF") == "PPS-GF20");
}

// Orca: the fibre word still has to end at a digit or a boundary. "CFX" is its own product, so a
// CF spool must not prefer it - here it is an exact colour match and still has to lose.
TEST_CASE("A CF sub type does not match a CFX preset", "[Snapmaker]")
{
    const std::vector<FilamentSpec> cfx_presets{
        {"Snapmaker PA12-CF",  "PA12-CF",  "PA12-CF", "Snapmaker", "#F0A0B0"},
        {"Snapmaker PA12-CFX", "PA12-CFX", "PA12-CF", "Snapmaker", "#102030"},
    };
    CHECK(match(cfx_presets, "Snapmaker", "PA12-CF", "CF", "102030FF") == "PA12-CF");
}

// Orca: combine_filament_type() has already folded CF into filament_type, so a CF spool may still
// take a correctly typed preset whose name does not repeat the fibre - unlike a finish sub type.
TEST_CASE("A CF sub type stays a preference once the type carries the fibre", "[Snapmaker]")
{
    const std::vector<FilamentSpec> unnamed_fibre{
        {"Snapmaker PA12 Structural", "PA12-STRUCT", "PA12-CF", "Snapmaker", "#102030"},
    };
    CHECK(match(unnamed_fibre, "Snapmaker", "PA12-CF", "CF", "102030FF") == "PA12-STRUCT");
}

// Orca: a profile with no declared colour used to score as black, which let it win every dark
// spool and beat profiles that do declare a colour. It sits out the colour ranking instead.
TEST_CASE("A preset with no colour is unranked, not black", "[Snapmaker]")
{
    const std::vector<FilamentSpec> mixed{
        {"Snapmaker PETG Clear", "PETG-CLEAR", "PETG", "Snapmaker", "#FFFFFF"},
        {"Snapmaker PETG Basic", "PETG-BASIC", "PETG", "Snapmaker", ""},
    };
    // A dark spool: black would be the closer match, but the colourless preset cannot be ranked.
    CHECK(match(mixed, "Snapmaker", "PETG", "", "292929FF") == "PETG-CLEAR");
    CHECK(match(mixed, "Snapmaker", "PETG", "", "FEFEFEFF") == "PETG-CLEAR");

    // With nothing else to go on it is still returned, rather than reporting no match at all.
    const std::vector<FilamentSpec> colourless{
        {"Snapmaker PETG", "PETG-PLAIN", "PETG", "Snapmaker", ""},
    };
    CHECK(match(colourless, "Snapmaker", "PETG", "", "292929FF") == "PETG-PLAIN");
}

// Orca: a colour only ranks presets that claim as much of the spool, so a plain PETG spool takes the
// plain preset over a coloured variant of a product it never reported.
TEST_CASE("A colourless plain preset beats a coloured variant the spool did not report", "[Snapmaker]")
{
    const std::vector<FilamentSpec> plain_and_variant{
        {"Snapmaker PETG Tough", "PETG-TOUGH", "PETG", "Snapmaker", "#FFFFFF"},
        {"Snapmaker PETG",       "PETG-PLAIN", "PETG", "Snapmaker", ""},
    };
    CHECK(match(plain_and_variant, "Snapmaker", "PETG", "", "FEFEFEFF") == "PETG-PLAIN");
}

// Orca: a spool's brand is its identity. With no preset of that brand, neither a Generic preset nor
// another brand's, which would print with that brand's temperatures and flow, answers for it: the
// slot is left for the user.
TEST_CASE("A spool from a vendor with no preset of its own is left unselected", "[Snapmaker]")
{
    const std::vector<FilamentSpec> others{
        {"Generic PLA",         "PLA-GENERIC", "PLA",    "Generic",   "#102030"},
        {"Generic PLA Silk",    "PLA-SILK",    "PLA",    "Generic",   "#F0A0B0"},
        {"Snapmaker PLA Matte", "SM-MATTE",    "PLA",    "Snapmaker", "#F0A0B0"},
        {"QIDI PPS-GF",         "PPS-GF",      "PPS-GF", "QIDI",      "#102030"},
    };
    struct Spool
    {
        std::string type, sub_type, colour;
    };
    const Spool spool = GENERATE(Spool{"PLA", "", "102030FF"}, Spool{"PLA", "Silk", "F0A0B0FF"}, Spool{"PLA", "Matte", "F0A0B0FF"},
                                 Spool{"PLA", "Pure", "102030FF"}, Spool{"PPS-GF", "GF", "102030FF"});
    CAPTURE(spool.type, spool.sub_type);

    const auto r = match_result(others, "Polar Filament", spool.type, spool.sub_type, spool.colour);
    CHECK(r.filament_id.empty());
    CHECK(r.preset_name.empty());
}

// Orca: a tag that reports no vendor matches no profile's filament_vendor, so the vendor pass
// finds nothing for it - a vendorless spool must not take the closest-coloured preset of any
// brand. The Generic pass then handles it, with or without a sub type.
TEST_CASE("A tag with no vendor does not match every vendor", "[Snapmaker]")
{
    const std::vector<FilamentSpec> library{
        {"Generic PLA",      "PLA-GENERIC", "PLA", "Generic",   "#102030"},
        {"Snapmaker PLA",    "SM-PLA",      "PLA", "Snapmaker", "#102030"},
        {"Generic PLA Silk", "PLA-SILK",    "PLA", "Generic",   "#F0A0B0"},
        {"QIDI PPS-GF",      "PPS-GF",      "PPS-GF", "QIDI",   "#102030"},
    };
    // The Snapmaker preset is an equally exact colour match and is never considered.
    CHECK(match(library, "", "PLA", "", "102030FF") == "PLA-GENERIC");
    // A vendorless tag that does name a sub type still reaches it through the Generic pass.
    CHECK(match(library, "", "PLA", "Silk", "102030FF") == "PLA-SILK");
    // With no Generic preset of the type, a brand's preset is no answer either.
    CHECK(match_result(library, "", "PPS-GF", "GF", "102030FF").preset_name.empty());
}

// Orca: a user copy shares its parent's filament_id; only the matched name tells them apart.
TEST_CASE("A derived user preset is matched like any other", "[Snapmaker]")
{
    const std::vector<FilamentSpec> with_copy{
        {"Snapmaker PLA Basic",      "PLA-BASIC", "PLA", "Snapmaker", "#F0A0B0"},
        {"Snapmaker PLA Basic copy", "PLA-BASIC", "PLA", "Snapmaker", "#102030", "Snapmaker PLA Basic"},
    };
    CHECK(match_result(with_copy, "Snapmaker", "PLA", "", "102030FF").preset_name == "Snapmaker PLA Basic copy");
    CHECK(match_result(with_copy, "Snapmaker", "PLA", "", "F0A0B0FF").preset_name == "Snapmaker PLA Basic");
}

// Orca: only CF and GF are material types; every other sub type is a finish or a brand name, and a
// base that already carries the suffix must not gain a second one.
TEST_CASE("Only CF and GF change the material type", "[Snapmaker]")
{
    CHECK(SnapmakerPrinterAgent::combine_filament_type("PLA", "CF") == "PLA-CF");
    CHECK(SnapmakerPrinterAgent::combine_filament_type("PETG", "GF") == "PETG-GF");
    CHECK(SnapmakerPrinterAgent::combine_filament_type("PA12-CF", "CF") == "PA12-CF");
    // A fibre loading is not a material type: MaterialType::all() has PA12-CF, never PA12-CF10.
    CHECK(SnapmakerPrinterAgent::combine_filament_type("PA12", "CF10") == "PA12-CF");
    CHECK(SnapmakerPrinterAgent::combine_filament_type("PA12-CF", "CF10") == "PA12-CF");
    CHECK(SnapmakerPrinterAgent::combine_filament_type("ABS", "GF30") == "ABS-GF");
    CHECK(SnapmakerPrinterAgent::combine_filament_type("PPS", "GF20") == "PPS-GF");
    CHECK(SnapmakerPrinterAgent::combine_filament_type("PPS-GF", "GF20") == "PPS-GF");
    CHECK(SnapmakerPrinterAgent::combine_filament_type("PLA", "Silk") == "PLA");
    CHECK(SnapmakerPrinterAgent::combine_filament_type("PLA", "NONE") == "PLA");
    CHECK(SnapmakerPrinterAgent::combine_filament_type("", "CF") == "PLA");
}
