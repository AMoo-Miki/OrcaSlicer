#pragma once

#include <string>

namespace Slic3r {

class PresetCollection;

// Matches what a printer reports about a spool to a filament preset, for every
// printer agent.  An agent fills in whatever it knows:
//
//   V  vendor  : vendor_name and/or vendor_type
//   F  filament: filament_name and/or filament_idx and/or tray_type (T)
//   C  color
//   P  prefix  : optional agent+model tag; id rungs try "P_..." and "...".
//                vendor_type and filament_idx index a printer's own dictionary,
//                so they take part only under P.
//
// The cascade it walks and how it ranks candidates are in docs/HLSD/filament_id.md,
// "Matching a reported spool".

struct FilamentMatchInput {
    // What the printer called the preset outright: a filament_id, or the name of
    // a preset, in another case only when one preset answers to it (optional).
    std::string preset_ref;

    std::string prefix;            // e.g. "QD_3" (optional)

    std::string vendor_name;       // e.g. "Acme Inc"; one beginning with "Unknown" names none
    int         vendor_type = -1;  // >= 0 when provided

    std::string filament_name;     // e.g. "PLA Plus"
    int         filament_idx = -1; // > 0 when provided
    std::string tray_type;         // e.g. "PLA", "PLA-CF"

    std::string color;             // RRGGBB or RRGGBBAA, optional leading '#'
};

namespace FilamentMatcher {

// filament_id travels as the tray's tray_info_idx; it is empty only when a
// reported vendor has no preset that fits, or no presets are loaded to fit,
// which sync treats as a spool the printer could not name.  preset_name is set when the match picked one preset.
// Ids are shared across products and by every copy a user saves, so sync looks
// the id up only when no name came with it.  A picked preset with no id of its
// own, or a user's copy typed apart from its parent, gives its own material's
// generic id, or UNKNOWN_FILAMENT_ID for a material the library has no generic for.
struct FilamentMatchResult {
    std::string filament_id;
    std::string preset_name;
};

// `filaments` is null before any preset bundle loads; a preset_ref then goes on
// as both id and name, for sync to resolve once presets are in, and a branded
// spool with neither a reference nor a printer's indexes gets an empty result.
FilamentMatchResult resolve(const PresetCollection* filaments, const FilamentMatchInput& input);

// "Acme Inc" -> "Acme_Inc", "PLA-AERO" -> "PLA_AERO", "PLA+" -> "PLA_Plus"
std::string sanitize_for_id(const std::string& name);

// "CF10" -> "CF", "GF30" -> "GF"; "CFX" is another product and stays.  Upper case input.
std::string normalize_fibre_token(const std::string& token);

// The filament_id of the OrcaFilamentLibrary generic for a material, or
// UNKNOWN_FILAMENT_ID.
std::string map_type_to_generic_id(const PresetCollection* filaments, const std::string& filament_type);

// The most specific filament_type of a visible, compatible preset whose every
// word the reported material carries ("PLA-CF" -> PLA-CF if such a preset is
// typed so, else PLA), or "".  Read from the presets, so a composite survives
// and a new material needs no code change.
std::string resolve_filament_type(const PresetCollection& filaments, const std::string& reported);

} // namespace FilamentMatcher
} // namespace Slic3r
