#include "FilamentMatcher.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/join.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/log/trivial.hpp>
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <functional>
#include <initializer_list>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace Slic3r {
namespace FilamentMatcher {

namespace {

constexpr const char* GENERIC_VENDOR = "Generic";

using Tokens = std::vector<std::string>;

//   "eSun Matte PLA Black @Qidi X-Plus 4" -> [ESUN, MATTE, PLA, BLACK]
//   "PLA+"                                -> [PLA, PLUS]
Tokens name_tokens_of(const std::string& name)
{
    const std::string base = name.substr(0, name.find('@'));

    Tokens      tokens;
    std::string cur;
    for (char c : base) {
        if (std::isalnum(static_cast<unsigned char>(c))) {
            cur.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
            continue;
        }
        if (!cur.empty()) {
            tokens.push_back(cur);
            cur.clear();
        }
        if (c == '+')
            tokens.emplace_back("PLUS");
    }
    if (!cur.empty())
        tokens.push_back(cur);
    return tokens;
}

Tokens reported_tokens_of(const std::string& text)
{
    Tokens tokens = name_tokens_of(text);
    for (auto& t : tokens)
        t = normalize_fibre_token(t);
    return tokens;
}

// A reported CF / GF is met by any loading of that fibre ("CF10").
bool token_covers(const std::string& have, const std::string& want)
{
    if (have == want)
        return true;
    return (want == "CF" || want == "GF") && normalize_fibre_token(have) == want;
}

bool tokens_cover(const Tokens& have, const Tokens& wanted)
{
    for (const auto& w : wanted)
        if (std::none_of(have.begin(), have.end(), [&w](const std::string& h) { return token_covers(h, w); }))
            return false;
    return true;
}

// Whole words only: "Anycubic" is in "Anycubic PLA Basic", "Any" is not.
bool contains_run(const Tokens& hay, const Tokens& needle)
{
    if (needle.empty() || needle.size() > hay.size())
        return false;
    return std::search(hay.begin(), hay.end(), needle.begin(), needle.end()) != hay.end();
}

bool is_defined_vendor(const std::string& vendor)
{
    return !vendor.empty() && vendor != "(Undefined)";
}

// The bundle that ships the preset; a user's copy belongs to its parent's.
const VendorProfile* owner_of(const PresetCollection& filaments, const Preset& p)
{
    if (p.vendor != nullptr)
        return p.vendor;
    const Preset* base = filaments.get_preset_base(p);
    return base != nullptr ? base->vendor : nullptr;
}

// Either way round, so a legacy tag naming the whole product ("Anycubic PLA
// Basic") reaches presets of vendor "Anycubic".
bool own_vendor_matches(const Preset& p, const Tokens& reported)
{
    const std::string fv = p.config.opt_string("filament_vendor", 0u);
    if (reported.empty() || !is_defined_vendor(fv))
        return false;
    const Tokens fv_tokens = name_tokens_of(fv);
    return contains_run(fv_tokens, reported) || contains_run(reported, fv_tokens);
}

// A preset whose vendor is unset or "Generic" belongs to the bundle that ships
// it ("Generic PLA @K2-all" is Creality's); one whose name carries a brand
// answers to it ("eSUN PLA+ @K2 Plus-all", shipped by Creality), a user's copy
// by its parent's name.
bool vendor_matches(const PresetCollection& filaments, const Preset& p, const Tokens& reported)
{
    if (reported.empty())
        return false;
    if (own_vendor_matches(p, reported))
        return true;

    const std::string fv = p.config.opt_string("filament_vendor", 0u);
    if (is_defined_vendor(fv) && !boost::iequals(fv, GENERIC_VENDOR))
        return false;
    if (const VendorProfile* owner = owner_of(filaments, p)) {
        const Tokens owner_tokens = name_tokens_of(owner->name);
        if (contains_run(owner_tokens, reported) || contains_run(reported, owner_tokens))
            return true;
    }
    const Preset* base = filaments.get_preset_base(p);
    return contains_run(name_tokens_of(base != nullptr ? base->name : p.name), reported);
}

// The brand a preset answers to, as vendor_matches() attributes it, upper case;
// "" for a preset of no brand.
std::string brand_of(const PresetCollection& filaments, const Preset& p)
{
    const std::string fv = p.config.opt_string("filament_vendor", 0u);
    if (is_defined_vendor(fv) && !boost::iequals(fv, GENERIC_VENDOR))
        return boost::to_upper_copy(fv);
    const VendorProfile* owner = owner_of(filaments, p);
    return owner != nullptr ? boost::to_upper_copy(owner->name) : std::string();
}

// The words of shipped preset names that name a product ("Matte", "HS"): no
// brand, nozzle size or number, which a user's name may carry for other reasons.
using Vocabulary = std::set<std::string>;

Vocabulary product_words_of(const PresetCollection& filaments)
{
    std::set<std::string> brands{"NOZZLE"};
    for (const auto& p : filaments.get_presets()) {
        for (auto& t : name_tokens_of(brand_of(filaments, p)))
            brands.insert(std::move(t));
        for (auto& t : name_tokens_of(p.config.opt_string("filament_vendor", 0u)))
            brands.insert(std::move(t));
    }
    Vocabulary words;
    for (const auto& p : filaments.get_presets())
        if (p.is_system)
            for (auto& t : name_tokens_of(p.name))
                if (brands.count(t) == 0 && !std::all_of(t.begin(), t.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
                    words.insert(std::move(t));
    return words;
}

// The words naming the preset's product.  A user's copy is the product of the
// preset it was copied from, as its own name is free text.  A copy the user set
// to another brand than its parent's ("eSun Matte PLA" saved from "Qidi Generic
// PLA" or "Generic PLA") has only a template behind it, so its type and its own
// name speak, in product words only: "Matte" counts, "tuned" does not.
Tokens product_name_of(const PresetCollection& filaments, const Vocabulary& vocabulary, const Preset& p)
{
    const Preset* base = filaments.get_preset_base(p);
    if (base == nullptr || base == &p)
        return name_tokens_of(p.name);
    const std::string fv = p.config.opt_string("filament_vendor", 0u);
    if (!is_defined_vendor(fv) || boost::iequals(fv, GENERIC_VENDOR))
        return name_tokens_of(base->name);
    const Tokens own    = name_tokens_of(fv);
    const Tokens parent = name_tokens_of(brand_of(filaments, *base));
    if (contains_run(own, parent) || contains_run(parent, own))
        return name_tokens_of(base->name);

    Tokens words = name_tokens_of(p.config.opt_string("filament_type", 0u));
    for (auto& t : name_tokens_of(p.name))
        if (vocabulary.count(t) != 0)
            words.push_back(std::move(t));
    return words;
}

// The preset's product name and vendor, with the vendor attributed as
// vendor_matches() does.
Tokens identity_tokens_of(const PresetCollection& filaments, const Vocabulary& vocabulary, const Preset& p)
{
    Tokens tokens = product_name_of(filaments, vocabulary, p);
    const std::string fv = p.config.opt_string("filament_vendor", 0u);
    if (is_defined_vendor(fv))
        for (auto& t : name_tokens_of(fv))
            tokens.push_back(std::move(t));
    if (!is_defined_vendor(fv) || boost::iequals(fv, GENERIC_VENDOR))
        if (const VendorProfile* owner = owner_of(filaments, p))
            for (auto& t : name_tokens_of(owner->name))
                tokens.push_back(std::move(t));
    return tokens;
}

// A preset named for its color ("eSun Matte PLA Black") is still the product
// its other words name; default_filament_colour judges the color.
bool is_color_word(const std::string& token)
{
    static const std::set<std::string> words{
        "AQUA",  "BEIGE", "BLACK",    "BLUE",   "BROWN",  "CLEAR",  "CORAL",
        "CREAM", "CYAN",  "DARK",     "GOLD",   "GOLDEN", "GRAY",   "GREEN",     "GREY",    "IVORY",
        "KHAKI", "LIGHT", "LIME",     "MAGENTA", "MAROON", "NATURAL", "NAVY",    "OLIVE",   "ORANGE",
        "PINK",  "PURPLE", "RED",     "SILVER", "TAN",    "TEAL",   "TRANSPARENT", "TURQUOISE", "VIOLET",
        "WHITE", "YELLOW"};
    return words.count(token) != 0;
}

// The brands a reported name names through a word that, across every loaded
// preset, only that brand's presets carry ("PolyLite" is Polymaker's).  A
// color, or a word of any filament_type ("GF", "Matte"), names no brand.
std::set<std::string> brands_named_by(const PresetCollection& filaments, const Vocabulary& vocabulary, const Tokens& name)
{
    Tokens                                        material;
    std::map<std::string, std::set<std::string>> carriers;
    for (const auto& p : filaments.get_presets()) {
        if (p.is_default)
            continue;
        for (auto& t : name_tokens_of(p.config.opt_string("filament_type", 0u)))
            material.push_back(std::move(t));
        const Tokens identity = identity_tokens_of(filaments, vocabulary, p);
        for (const auto& w : name)
            if (std::any_of(identity.begin(), identity.end(), [&w](const std::string& h) { return token_covers(h, w); }))
                carriers[w].insert(brand_of(filaments, p));
    }
    std::set<std::string> brands;
    for (const auto& carried : carriers) {
        const std::string&           word   = carried.first;
        const std::set<std::string>& owners = carried.second;
        if (owners.size() == 1 && !owners.begin()->empty() && !is_color_word(word)
            && std::none_of(material.begin(), material.end(), [&word](const std::string& m) { return token_covers(m, word); }))
            brands.insert(*owners.begin());
    }
    return brands;
}

// Words of the preset's product name nothing reported accounts for ("High
// Speed", "Matte"); "Generic" and a color never count.
size_t unclaimed_words(const PresetCollection& filaments, const Vocabulary& vocabulary, const Preset& p, const Tokens& claimed)
{
    size_t n = 0;
    for (const auto& t : product_name_of(filaments, vocabulary, p))
        if (t != "GENERIC" && !is_color_word(t)
            && std::none_of(claimed.begin(), claimed.end(), [&t](const std::string& c) { return token_covers(t, c); }))
            ++n;
    return n;
}

// An empty list means every printer, as for the Orca Filament Library.
bool is_printer_scoped(const Preset& p)
{
    const auto* printers = p.config.option<ConfigOptionStrings>("compatible_printers");
    if (printers != nullptr && !printers->values.empty())
        return true;
    const auto* condition = p.config.option<ConfigOptionString>("compatible_printers_condition");
    return condition != nullptr && !condition->value.empty();
}

// "RRGGBB" or "RRGGBBAA", optional leading '#'; alpha is ignored.
bool parse_rgb_hex(const std::string& color, unsigned int& rgb_out)
{
    const size_t start = (!color.empty() && color.front() == '#') ? 1 : 0;
    if (color.size() < start + 6)
        return false;
    const std::string rgb = color.substr(start, 6);
    if (rgb.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
        return false;
    rgb_out = static_cast<unsigned int>(std::stoul(rgb, nullptr, 16));
    return true;
}

// Squared Euclidean distance.
unsigned int rgb_distance(unsigned int a, unsigned int b)
{
    const int db = static_cast<int>(a & 0xff)         - static_cast<int>(b & 0xff);
    const int dg = static_cast<int>((a >> 8) & 0xff)  - static_cast<int>((b >> 8) & 0xff);
    const int dr = static_cast<int>((a >> 16) & 0xff) - static_cast<int>((b >> 16) & 0xff);
    return static_cast<unsigned int>(dr * dr + dg * dg + db * db);
}

using Accept = std::function<bool(const Preset&)>;

// The preset whose filament_id is `group` + "_" + six hex digits nearest to
// target_rgb, among those `accept` takes.  The exact length keeps "..._PLA" from
// matching "..._PLA_FF0000_Silk".  No distance limit: one authored color covers
// every color of that vendor and filament.
const Preset* id_closest_color(const PresetCollection& filaments, const std::string& group, unsigned int target_rgb, const Accept& accept)
{
    // (distance, is derived): a base preset before a copy carrying its id.
    const Preset*                 best = nullptr;
    std::pair<unsigned int, bool> best_key{std::numeric_limits<unsigned int>::max(), true};

    for (const auto& p : filaments.get_presets()) {
        if (!(p.is_visible && p.is_compatible))
            continue;
        const std::string& id = p.filament_id;
        if (id.size() != group.size() + 7 || id[group.size()] != '_'
            || !boost::iequals(id.substr(0, group.size()), group))
            continue;
        unsigned int cand_rgb = 0;
        if (!parse_rgb_hex(id.substr(group.size() + 1), cand_rgb) || !accept(p))
            continue;
        const std::pair<unsigned int, bool> key{rgb_distance(target_rgb, cand_rgb), filaments.get_preset_base(p) != &p};
        if (key < best_key) {
            best_key = key;
            best     = &p;
        }
    }
    return best;
}

// The presets a match may pick, with their types, gathered once per lookup:
// resolve() runs many rungs over the same collection for every slot.
struct Candidate {
    const Preset* preset;
    std::string   type;
};
using Pool = std::vector<Candidate>;

Pool pool_of(const PresetCollection& filaments)
{
    Pool pool;
    for (const auto& p : filaments.get_presets())
        if (p.is_visible && p.is_compatible && !p.is_default)
            pool.push_back({&p, p.config.opt_string("filament_type", 0u)});
    return pool;
}

// The most specific type in the pool of at most `max_words` words, every one of
// which the reported material carries.
std::string most_specific_type(const Pool& pool, const std::string& reported, size_t max_words)
{
    Tokens want = name_tokens_of(reported);
    if (want.empty())
        return {};

    // The one synonym the profiles do not spell out.
    for (auto& t : want)
        if (t == "NYLON")
            t = "PA";

    auto spelled = [&want](const std::string& t) { return std::find(want.begin(), want.end(), t) != want.end(); };
    // Where t stands among the reported words, or want.size() if it is not there.
    auto position = [&want](const std::string& t) {
        const std::string fibre = normalize_fibre_token(t);
        return size_t(std::find_if(want.begin(), want.end(),
                                   [&fibre](const std::string& w) { return normalize_fibre_token(w) == fibre; })
                      - want.begin());
    };
    auto same_fibre = [&want, &position](const std::string& t) { return position(t) < want.size(); };

    // More words, then more of them spelled as reported (a "PETG-CF" spool keeps
    // PETG-CF over PETG-CF10), then the one reported first, as the base of a
    // blend ("PC-ABS" with no PC-ABS preset is PC), then name.
    using Key = std::tuple<size_t, size_t, size_t>;
    std::string best;
    Key         best_key{0, 0, 0};

    for (const auto& c : pool) {
        if (c.type.empty() || c.type == best)
            continue;
        const Tokens have = name_tokens_of(c.type);
        if (have.empty() || have.size() > max_words || !std::all_of(have.begin(), have.end(), same_fibre))
            continue;

        const Key key{have.size(), size_t(std::count_if(have.begin(), have.end(), spelled)), want.size() - position(have.front())};
        if (best.empty() || key > best_key || (key == best_key && c.type < best)) {
            best     = c.type;
            best_key = key;
        }
    }
    return best;
}

// An empty `vendor` means any vendor; an empty `name`, no name to narrow by.
struct ConfigQuery {
    Tokens            vendor;
    std::string       type;
    Tokens            name;
    bool              have_color = false;
    unsigned int      target_rgb = 0;
    const Tokens*     claimed    = nullptr;
    const Accept*     accept     = nullptr;
    const Vocabulary* vocabulary = nullptr;
};

// Ranked as docs/HLSD/filament_id.md documents.  Copies are eligible: a preset
// saved in the GUI is derived, and the name the match carries lets sync load it
// though it shares its parent's id.
const Preset* config_match(const PresetCollection& filaments, const Pool& pool, const ConfigQuery& q)
{
    std::vector<std::pair<const Preset*, size_t>> fitting;
    size_t                                        fewest = std::numeric_limits<size_t>::max();
    for (const auto& c : pool) {
        if (c.type != q.type)
            continue;
        const Preset& p = *c.preset;
        if (!q.vendor.empty() && !vendor_matches(filaments, p, q.vendor))
            continue;
        if (!q.name.empty() && !tokens_cover(identity_tokens_of(filaments, *q.vocabulary, p), q.name))
            continue;
        if (q.accept != nullptr && !(*q.accept)(p))
            continue;
        const size_t unclaimed = unclaimed_words(filaments, *q.vocabulary, p, *q.claimed);
        fitting.emplace_back(&p, unclaimed);
        fewest = std::min(fewest, unclaimed);
    }

    // Lower sorts first; the bools are false for the preferred side.
    using Key = std::tuple<unsigned int, bool, bool, bool, std::string>;
    const Preset* best = nullptr;
    Key           best_key;

    for (const auto& [candidate, unclaimed] : fitting) {
        // A color only tells apart presets that claim as much of the spool, so a
        // colored "PLA Matte" never takes a plain PLA spool from a colorless "PLA".
        if (unclaimed != fewest)
            continue;
        const Preset& p        = *candidate;
        unsigned int  distance = 0;
        if (q.have_color) {
            unsigned int p_rgb = 0;
            if (!parse_rgb_hex(p.config.opt_string("default_filament_colour", 0u), p_rgb))
                continue;
            distance = rgb_distance(q.target_rgb, p_rgb);
        }
        const bool is_user = !p.is_system && !p.is_default;
        Key key{distance, !is_user, !is_printer_scoped(p), !q.vendor.empty() && !own_vendor_matches(p, q.vendor), p.name};
        if (best == nullptr || key < best_key) {
            best     = &p;
            best_key = std::move(key);
        }
    }
    return best;
}

// A visible, compatible preset carrying `filament_id` (case-insensitive) that
// `accept` takes, a base preset before a derived one, which carries its parent's id.
const Preset* find_visible_preset(const PresetCollection& filaments, const std::string& filament_id, const Accept& accept)
{
    const Preset* derived = nullptr;
    for (const auto& p : filaments.get_presets()) {
        if (!(p.is_visible && p.is_compatible) || !boost::iequals(p.filament_id, filament_id) || !accept(p))
            continue;
        if (filaments.get_preset_base(p) == &p)
            return &p;
        if (derived == nullptr)
            derived = &p;
    }
    return derived;
}

} // namespace

std::string normalize_fibre_token(const std::string& token)
{
    for (const char* fibre : {"CF", "GF"}) {
        const std::string prefix = fibre;
        if (token.size() > prefix.size() && token.compare(0, prefix.size(), prefix) == 0
            && std::all_of(token.begin() + prefix.size(), token.end(),
                           [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; }))
            return prefix;
    }
    return token;
}

std::string sanitize_for_id(const std::string& name)
{
    std::string result;
    result.reserve(name.size());
    for (char c : name) {
        if (std::isalnum(static_cast<unsigned char>(c))) {
            result.push_back(c);
            continue;
        }
        if (!result.empty() && result.back() != '_')
            result.push_back('_');
        // As in the name tokens, so a PLA+ spool never takes an id authored for PLA.
        if (c == '+')
            result += "Plus_";
    }
    if (!result.empty() && result.back() == '_')
        result.pop_back();
    return result;
}

std::string map_type_to_generic_id(const PresetCollection* filaments, const std::string& filament_type)
{
    const std::string upper = boost::to_upper_copy(boost::trim_copy(filament_type));

    // Normalize reported material names (trimmed, uppercased) to an OrcaFilamentLibrary
    // generic family. The family's filament_id is resolved from the loaded system presets
    // below rather than hardcoded, so profile id re-mints never require touching this table.
    // scripts/test_moonraker_lane_data.py parses this initializer; keep the {"A", "B"} format.
    static const std::map<std::string, std::string> type_to_ofl_family = {
        // PLA variants
        {"PLA", "PLA"},
        {"PLA+", "PLA"},
        {"PLA PRO", "PLA"},
        {"PLA-CF", "PLA-CF"},
        {"PLA MATTE", "PLA Matte"},
        {"PLA-MATTE", "PLA Matte"},
        {"PLA SILK", "PLA Silk"},
        {"PLA-SILK", "PLA Silk"},
        {"PLA HIGH SPEED", "PLA High Speed"},
        {"PLA-HS", "PLA High Speed"},
        {"PLA HS", "PLA High Speed"},

        // ABS/ASA variants
        {"ABS", "ABS"},
        {"ABS+", "ABS"},
        {"ASA", "ASA"},

        // PETG/PET variants
        {"PETG", "PETG"},
        {"PETG+", "PETG"},
        {"PET", "PETG"},
        {"PETG HF", "PETG HF"},
        {"PETG-HF", "PETG HF"},
        {"PETG-CF", "PETG-CF"},
        {"PCTG", "PCTG"},

        // PA/Nylon variants
        {"PA", "PA"},
        {"NYLON", "PA"},
        {"PA-CF", "PA-CF"},
        {"PPA", "PPA-CF"},
        {"PPA-CF", "PPA-CF"},
        {"PPA-GF", "PPA-GF"},

        // PC variants
        {"PC", "PC"},

        // PP/PE variants
        {"PE", "PE"},
        {"PE-CF", "PE-CF"},
        {"PP", "PP"},
        {"PP-CF", "PP-CF"},
        {"PP-GF", "PP-GF"},

        // Support materials
        {"PVA", "PVA"},
        {"HIPS", "HIPS"},
        {"BVOH", "BVOH"},

        // TPU variants
        {"TPU", "TPU"},

        // Other materials
        {"EVA", "EVA"},
        {"PHA", "PHA"},
        {"COPE", "CoPE"},
        {"SBS", "SBS"},
    };

    auto it = type_to_ofl_family.find(upper);
    if (it == type_to_ofl_family.end() || filaments == nullptr)
        return UNKNOWN_FILAMENT_ID;

    const Preset* preset = filaments->find_preset("Generic " + it->second + " @System");
    if (preset != nullptr && preset->is_system && !preset->filament_id.empty())
        return preset->filament_id;

    return UNKNOWN_FILAMENT_ID;
}

std::string resolve_filament_type(const PresetCollection& filaments, const std::string& reported)
{
    return most_specific_type(pool_of(filaments), reported, std::numeric_limits<size_t>::max());
}

FilamentMatchResult resolve(const PresetCollection* filaments, const FilamentMatchInput& input)
{
    const bool have_prefix = !input.prefix.empty();

    unsigned int target_rgb = 0;
    const bool   have_color = parse_rgb_hex(input.color, target_rgb);

    BOOST_LOG_TRIVIAL(info) << "FilamentMatcher::resolve: ref=\"" << input.preset_ref
                            << "\" prefix=\"" << input.prefix
                            << "\" vendor=\"" << input.vendor_name << "\" name=\""
                            << input.filament_name << "\" type=\"" << input.tray_type
                            << "\" color=\"" << input.color << "\"";

    const Pool       pool       = filaments ? pool_of(*filaments) : Pool{};
    const Vocabulary vocabulary = filaments ? product_words_of(*filaments) : Vocabulary{};

    // A reader that cannot tell the brand may say so ("Unknown(5)" from Happy Hare's tag parser), which names none.
    const std::string vendor_name = boost::istarts_with(boost::trim_copy(input.vendor_name), "unknown") ? std::string() : input.vendor_name;
    const Tokens vendor_tokens = reported_tokens_of(vendor_name);
    const Tokens name_tokens   = reported_tokens_of(input.filament_name);
    const bool   have_names    = !name_tokens.empty();
    // A name that only repeats the vendor ("Snapmaker" for a spool with no sub
    // type) names no product: the ids take the type in its place, and come
    // before the named config rungs.  Those still run, as a legacy tag may carry
    // the whole product in its vendor field ("Anycubic PLA Basic").
    const bool   have_product  = have_names && !contains_run(vendor_tokens, name_tokens);

    // Authored ids are written sanitized ("Acme_Inc_PLA_Silk").
    const std::string vendor_id = sanitize_for_id(vendor_name);
    const std::string type_id   = sanitize_for_id(input.tray_type);

    // Numeric parts are a printer's dictionary indexes, which mean something
    // only under its prefix, so the unprefixed ids take only parts that are bare().
    auto bare = [](const std::string& part) {
        return !std::all_of(part.begin(), part.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
    };
    std::vector<std::string> vendors;
    if (!vendor_id.empty())                     vendors.push_back(vendor_id);
    if (input.vendor_type >= 0)                 vendors.push_back(std::to_string(input.vendor_type));

    // The base type stays out of the vendor-level ids when a name is reported,
    // so "PLA Plus" never takes an id authored for plain PLA.
    std::vector<std::string> fil_vf;
    if (have_product)                           fil_vf.push_back(sanitize_for_id(input.filament_name));
    if (input.filament_idx > 0)                 fil_vf.push_back(std::to_string(input.filament_idx));
    if (!have_product && !type_id.empty())      fil_vf.push_back(type_id);

    std::vector<std::string> fil_f = fil_vf;
    if (have_product && !type_id.empty() && std::find(fil_f.begin(), fil_f.end(), type_id) == fil_f.end())
        fil_f.push_back(type_id);

    const bool cfg_f  = filaments && !input.tray_type.empty();
    const bool cfg_vf = cfg_f && !vendor_tokens.empty();

    const Tokens type_tokens = reported_tokens_of(input.tray_type);
    Tokens       claimed     = vendor_tokens;
    claimed.insert(claimed.end(), name_tokens.begin(), name_tokens.end());
    claimed.insert(claimed.end(), type_tokens.begin(), type_tokens.end());

    // Most profiles type a silk PLA "PLA" and say "Silk" in the name, so a type
    // of several words ("PLA Silk", "Silk PLA", "PLA+", "PLA-Matte") also tries
    // the plainer type among them, looking first for a preset whose name carries
    // the words it dropped.  Those words must name no material: a fibre ("PLA
    // CF") or a blend ("PC-ABS") is a material of its own.
    std::string base_type = type_tokens.size() > 1 ? most_specific_type(pool, input.tray_type, type_tokens.size() - 1) : std::string();
    Tokens      dropped;
    {
        const Tokens base_tokens = reported_tokens_of(base_type);
        for (const auto& t : type_tokens)
            if (std::find(base_tokens.begin(), base_tokens.end(), t == "NYLON" ? "PA" : t) == base_tokens.end())
                dropped.push_back(t);
        const bool dropped_material = std::any_of(dropped.begin(), dropped.end(), [](const std::string& t) { return t == "CF" || t == "GF"; })
                                      || !most_specific_type(pool, boost::join(dropped, " "), std::numeric_limits<size_t>::max()).empty();
        if (dropped_material)
            base_type.clear();
    }

    // filament_type compares exactly, so the config rungs read the reported type
    // in the profiles' spelling ("pla" -> "PLA"), but never as a plainer type: a
    // PLA-CF spool with no PLA-CF preset goes on to its library generic, not PLA.
    std::string cfg_type = most_specific_type(pool, input.tray_type, std::numeric_limits<size_t>::max());
    if (cfg_type.empty() || name_tokens_of(cfg_type).size() != type_tokens.size())
        cfg_type = input.tray_type;

    const Tokens generic_tokens = name_tokens_of(GENERIC_VENDOR);
    auto cfg = [&](const Tokens& vendor, bool with_name, bool with_color, const Accept* accept = nullptr) {
        ConfigQuery q;
        q.vendor     = vendor;
        q.accept     = accept;
        q.type       = cfg_type;
        q.name       = with_name ? name_tokens : Tokens{};
        q.have_color = with_color;
        q.target_rgb = target_rgb;
        q.claimed    = &claimed;
        q.vocabulary = &vocabulary;
        if (const Preset* p = config_match(*filaments, pool, q))
            return p;
        if (base_type.empty() || base_type == cfg_type)
            return static_cast<const Preset*>(nullptr);
        // The reported type is identity too: a preset of it declaring no color
        // comes, in the caller's colorless rung, before a plainer type's.
        if (with_color) {
            ConfigQuery colorless = q;
            colorless.have_color  = false;
            if (config_match(*filaments, pool, colorless) != nullptr)
                return static_cast<const Preset*>(nullptr);
        }
        q.type = base_type;
        if (!dropped.empty()) {
            // The dropped words are identity, so they come before color.
            ConfigQuery named = q;
            named.name.insert(named.name.end(), dropped.begin(), dropped.end());
            if (const Preset* p = config_match(*filaments, pool, named))
                return p;
            named.have_color = false;
            if (const Preset* p = config_match(*filaments, pool, named))
                return p;
        }
        return config_match(*filaments, pool, q);
    };

    // Sync reads an empty id as an empty slot before it looks at the name, and
    // the device view types a tray by the system preset carrying its id.  So a
    // preset with no id of its own, or a copy whose type is no longer its
    // parent's, goes with its own material's generic id.
    auto matched = [&](const Preset* p, const char* label) {
        const std::string type    = p->config.opt_string("filament_type", 0u);
        const Preset*     base    = filaments->get_preset_base(*p);
        const bool        retyped = base != nullptr && base != p && base->config.opt_string("filament_type", 0u) != type;
        const std::string id      = !p->filament_id.empty() && !retyped ? p->filament_id : map_type_to_generic_id(filaments, type);
        BOOST_LOG_TRIVIAL(info) << "  -> matched at " << label << ": \"" << id
                                << "\" (preset \"" << p->name << "\")";
        return FilamentMatchResult{id, p->name};
    };
    auto matched_id = [](const std::string& id, const char* label) {
        BOOST_LOG_TRIVIAL(info) << "  -> matched at " << label << ": \"" << id << "\"";
        return FilamentMatchResult{id, std::string()};
    };

    if (filaments && !input.preset_ref.empty()) {
        // ---- Level 0 ----
        // Sync looks an id up among base presets and picks among those sharing
        // it, as for a Bambu tray; an id only a copy carries must name the copy.
        // Hidden presets count: the printer named this one, and sync loads any
        // compatible preset.
        const Preset* derived_carrier = nullptr;
        for (const auto& p : filaments->get_presets()) {
            if (!p.is_compatible || p.is_default || !boost::iequals(p.filament_id, input.preset_ref))
                continue;
            if (filaments->get_preset_base(p) == &p)
                return matched_id(p.filament_id, "0a id");
            if (derived_carrier == nullptr)
                derived_carrier = &p;
        }
        if (derived_carrier != nullptr)
            return matched(derived_carrier, "0a id on a derived preset");
        if (const Preset* named = filaments->find_preset_any_case(input.preset_ref, [](const Preset& p) { return p.is_compatible; }))
            return matched(named, "0b preset name");
    }

    // A reported brand is the spool's identity: only that brand's presets may
    // answer for it, so a spool none of them fits is left for the user, never
    // given another brand's preset or Generic.
    const bool   have_vendor    = !vendor_tokens.empty();
    // A legacy tag may name the whole product in its vendor field ("Generic PLA").
    const bool   branded        = have_vendor && vendor_tokens.front() != generic_tokens.front();
    const Accept any_vendor     = [](const Preset&) { return true; };
    const Accept of_vendor      = [&](const Preset& p) { return !have_vendor || vendor_matches(*filaments, p, vendor_tokens); };

    if (filaments) {
        // ---- Level 1 ----
        // The vendor-level ids name the vendor themselves.
        if (have_color) {
            for (const auto& v : vendors)
                for (const auto& f : fil_vf) {
                    if (have_prefix) {
                        const Preset* p = id_closest_color(*filaments, input.prefix + "_" + v + "_" + f, target_rgb, any_vendor);
                        if (p) return matched(p, "1a id");
                    }
                    if (bare(v) && bare(f))
                        if (const Preset* p = id_closest_color(*filaments, v + "_" + f, target_rgb, any_vendor)) return matched(p, "1b id");
                }
        }
        auto vendor_ids = [&]() -> const Preset* {
            for (const auto& v : vendors)
                for (const auto& f : fil_vf) {
                    if (have_prefix)
                        if (const Preset* p = find_visible_preset(*filaments, input.prefix + "_" + v + "_" + f, any_vendor)) return p;
                    if (bare(v) && bare(f))
                        if (const Preset* p = find_visible_preset(*filaments, v + "_" + f, any_vendor)) return p;
                }
            return nullptr;
        };
        if (!have_product)
            if (const Preset* p = vendor_ids()) return matched(p, "2a/2b id");
        if (cfg_vf && have_names) {
            if (have_color)
                if (const Preset* p = cfg(vendor_tokens, true, true)) return matched(p, "1c cfg V+T+name+color");
            if (const Preset* p = cfg(vendor_tokens, true, false)) return matched(p, "1d cfg V+T+name");
        }

        // ---- Level 2 ----
        if (have_product)
            if (const Preset* p = vendor_ids()) return matched(p, "2a/2b id");
        if (cfg_vf) {
            if (have_color)
                if (const Preset* p = cfg(vendor_tokens, false, true)) return matched(p, "2c cfg V+T+color");
            if (const Preset* p = cfg(vendor_tokens, false, false)) return matched(p, "2d cfg V+T");
        }

        // ---- Level 3 and Generic ----
        // These ids name no vendor, so under a reported one they reach only its presets.
        if (have_color) {
            for (const auto& f : fil_f) {
                if (have_prefix) {
                    const Preset* p = id_closest_color(*filaments, input.prefix + "_" + f, target_rgb, of_vendor);
                    if (p) return matched(p, "3a id");
                }
                if (bare(f))
                    if (const Preset* p = id_closest_color(*filaments, f, target_rgb, of_vendor)) return matched(p, "3b id");
            }
        }
        // With no vendor reported, the name is the spool's only identity
        // ("PolyLite PLA" is Polymaker's); Generic carrying it still comes first,
        // and only a word naming one brand reaches that brand's presets.
        // A reported vendor, Generic included, was tried in full above.
        if (cfg_f && !have_vendor) {
            if (have_names) {
                if (have_color)
                    if (const Preset* p = cfg(generic_tokens, true, true)) return matched(p, "G1 cfg Generic+T+name+color");
                if (const Preset* p = cfg(generic_tokens, true, false)) return matched(p, "G2 cfg Generic+T+name");
                const std::set<std::string> named_brands = brands_named_by(*filaments, vocabulary, name_tokens);
                const Accept of_named = [&](const Preset& p) { return named_brands.count(brand_of(*filaments, p)) != 0; };
                if (!named_brands.empty()) {
                    if (have_color)
                        if (const Preset* p = cfg({}, true, true, &of_named)) return matched(p, "3c cfg T+name+color");
                    if (const Preset* p = cfg({}, true, false, &of_named)) return matched(p, "3d cfg T+name");
                }
            }
            if (have_color)
                if (const Preset* p = cfg(generic_tokens, false, true)) return matched(p, "G3 cfg Generic+T+color");
            if (const Preset* p = cfg(generic_tokens, false, false)) return matched(p, "G4 cfg Generic+T");
        }

        // ---- Level 4 ----
        for (const auto& f : fil_f) {
            if (have_prefix) {
                const Preset* p = find_visible_preset(*filaments, input.prefix + "_" + f, of_vendor);
                if (p) return matched(p, "4a id");
            }
            if (bare(f))
                if (const Preset* p = find_visible_preset(*filaments, f, of_vendor)) return matched(p, "4b id");
        }
    }
    // Before any presets load, a reference or numeric id goes on for sync to
    // resolve later.  A reference may be an id or a preset's name, so it goes
    // on as both: sync tries the name first and the id when no preset has it.
    else if (!input.preset_ref.empty()) {
        BOOST_LOG_TRIVIAL(info) << "  -> no-bundle ref: \"" << input.preset_ref << "\"";
        return FilamentMatchResult{input.preset_ref, input.preset_ref};
    }
    else if (have_prefix && input.vendor_type >= 0 && input.filament_idx > 0) {
        return matched_id(input.prefix + "_" + std::to_string(input.vendor_type) + "_"
                          + std::to_string(input.filament_idx), "no-bundle numeric");
    }

    if (branded) {
        BOOST_LOG_TRIVIAL(info) << "  -> no preset of the reported vendor fits; left unselected";
        return {};
    }

    // ---- Level 5 ----
    if (!input.tray_type.empty()) {
        std::string id = map_type_to_generic_id(filaments, input.tray_type);
        BOOST_LOG_TRIVIAL(info) << "  Level 5: map_type_to_generic_id(\"" << input.tray_type
                                << "\") -> \"" << id << "\"";
        return FilamentMatchResult{id, std::string()};
    }

    BOOST_LOG_TRIVIAL(info) << "  -> no match, returning UNKNOWN";
    return FilamentMatchResult{UNKNOWN_FILAMENT_ID, std::string()};
}

} // namespace FilamentMatcher
} // namespace Slic3r
