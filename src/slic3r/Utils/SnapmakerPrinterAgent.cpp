#include "SnapmakerPrinterAgent.hpp"
#include "FilamentMatcher.hpp"
#include "Http.hpp"
#include "MoonrakerPrinterAgent.hpp"
#include "IPrinterAgent.hpp"
#include "NetworkAgentFactory.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/GUI/GUI_App.hpp"

#include "nlohmann/json.hpp"
#include <boost/log/trivial.hpp>
#include <vector>
#include <string>
#include "libslic3r/Preset.hpp"
#include <cstddef>
#include <utility>
#include <algorithm>
#include <cstdio>

namespace Slic3r {

namespace {

constexpr const char* SNAPMAKER_AGENT_VERSION = "0.0.1";

// Safely access a parallel array by index, returning a fallback if out of bounds.
template<typename T>
T safe_at(const std::vector<T>& vec, int index, const T& fallback)
{
    return (index >= 0 && index < static_cast<int>(vec.size())) ? vec[index] : fallback;
}

} // anonymous namespace

FilamentMatcher::FilamentMatchResult SnapmakerPrinterAgent::match_filament(const PresetCollection* filaments,
                                                                           const std::string&      vendor_name,
                                                                           const std::string&      filament_type,
                                                                           const std::string&      sub_type,
                                                                           const std::string&      color_rgba)
{
    // Profiles carry the tag's variant (Matte, Silk, CF10) in the preset name, not in
    // filament_type. Tags from older tools put the whole product in the vendor field ("Anycubic
    // PLA Basic"), so without a sub type the vendor field is the name; a plain vendor narrows
    // nothing, since every preset of that vendor carries it.
    std::string sub = sub_type;
    if (trim_and_upper(sub) == "NONE")
        sub.clear();

    FilamentMatchInput input;
    input.vendor_name   = vendor_name;
    input.filament_name = sub.empty() ? vendor_name : sub;
    input.tray_type     = filament_type;
    input.color         = color_rgba;
    return FilamentMatcher::resolve(filaments, input);
}

SnapmakerPrinterAgent::SnapmakerPrinterAgent(std::string log_dir) : MoonrakerPrinterAgent(std::move(log_dir)) {}

AgentInfo SnapmakerPrinterAgent::get_agent_info_static()
{
    return AgentInfo{SNAPMAKER_PRINTER_AGENT_ID, "Snapmaker", SNAPMAKER_AGENT_VERSION, "Snapmaker printer agent"};
}

std::string SnapmakerPrinterAgent::combine_filament_type(const std::string& type, const std::string& sub_type)
{
    const std::string base = trim_and_upper(type);
    const std::string sub  = trim_and_upper(sub_type);

    if (base.empty())
        return "PLA";

    if (sub.empty() || sub == "NONE")
        return base;

    // Only CF and GF are material types, whatever fibre loading the tag reports ("CF10"); skip
    // the suffix when the base already carries it.
    const std::string fibre = FilamentMatcher::normalize_fibre_token(sub);
    if (fibre == "CF" || fibre == "GF") {
        const std::string suffix     = "-" + fibre;
        const bool        has_suffix = base.size() >= suffix.size() &&
                                base.compare(base.size() - suffix.size(), suffix.size(), suffix) == 0;
        return has_suffix ? base : base + suffix;
    }

    // Every other sub type is a finish or a brand name, not a material type.
    return base;
}

bool SnapmakerPrinterAgent::fetch_filament_info(std::string dev_id, FilamentSyncMode /*sync_mode*/)
{
    // A printer fed by AFC lists its lanes in lane_data. With no filament in them, the stock status below may still
    // know the spool of each toolhead.
    if (fetch_lane_filament_info())
        return true;

    std::string url = join_url(device_info.base_url, "/printer/objects/query?print_task_config&filament_detect");

    std::string response_body;
    bool        success = false;
    std::string http_error;

    auto http = Http::get(url);
    if (!device_info.api_key.empty()) {
        http.header("X-Api-Key", device_info.api_key);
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
        BOOST_LOG_TRIVIAL(warning) << "SnapmakerPrinterAgent::fetch_filament_info: HTTP request failed: " << http_error;
        return false;
    }

    auto json = nlohmann::json::parse(response_body, nullptr, false, true);
    if (json.is_discarded() || !json.contains("result") || !json["result"].contains("status")) {
        BOOST_LOG_TRIVIAL(warning) << "SnapmakerPrinterAgent::fetch_filament_info: Invalid JSON response";
        return false;
    }

    auto*                    bundle = GUI::wxGetApp().preset_bundle;
    std::vector<AmsTrayData> trays;
    if (!parse_filament_status(json["result"]["status"], bundle ? &bundle->filaments : nullptr, trays))
        return false;

    build_ams_payload(1, static_cast<int>(trays.size()) - 1, trays);
    return true;
}

bool SnapmakerPrinterAgent::parse_filament_status(const nlohmann::json&     status,
                                                  const PresetCollection*   filaments,
                                                  std::vector<AmsTrayData>& trays)
{
    trays.clear();
    if (!status.is_object() || !status.contains("print_task_config") || !status["print_task_config"].is_object()) {
        BOOST_LOG_TRIVIAL(warning) << "SnapmakerPrinterAgent::parse_filament_status: Missing print_task_config in response";
        return false;
    }

    // value() throws when a field holds the wrong type; a printer that reports one must not
    // abort the sync with an exception.
    try {
        const auto& ptc = status["print_task_config"];

        // Read parallel arrays from print_task_config
        auto filament_exist    = ptc.value("filament_exist", std::vector<bool>{});
        auto filament_type     = ptc.value("filament_type", std::vector<std::string>{});
        auto filament_sub_type = ptc.value("filament_sub_type", std::vector<std::string>{});
        auto filament_color    = ptc.value("filament_color_rgba", std::vector<std::string>{});
        auto filament_vendor   = ptc.value("filament_vendor", std::vector<std::string>{});

        const int slot_count = static_cast<int>(filament_exist.size());
        if (slot_count == 0) {
            BOOST_LOG_TRIVIAL(info) << "SnapmakerPrinterAgent::parse_filament_status: No filament slots reported";
            return false;
        }

        // Read NFC filament_detect data for temperature info (optional)
        nlohmann::json nfc_info;
        if (status.contains("filament_detect") && status["filament_detect"].is_object() &&
            status["filament_detect"].contains("info")) {
            nfc_info = status["filament_detect"]["info"];
        }

        // Every colour of a multi-colour spool (optional), per head, e.g.
        // {"nums": 2, "alpha": 255, "mode": 0, "colors": ["FF0000", "0000FF"]}
        const nlohmann::json color_multi = ptc.value("filament_color_multi", nlohmann::json::array());

        static const std::string empty_str;
        static const std::string default_color = "FFFFFFFF";

        trays.reserve(slot_count);

        for (int i = 0; i < slot_count; ++i) {
            AmsTrayData tray;
            tray.slot_index   = i;
            tray.has_filament = filament_exist[i];

            if (!tray.has_filament) {
                trays.emplace_back(std::move(tray));
                continue;
            }

            const std::string reported_color = safe_at(filament_color, i, empty_str);
            // The matcher gets no colour rather than this white, which would rank as one.
            tray.tray_color = reported_color.empty() ? default_color : reported_color;

            // A loaded head that reports NONE or no type names no preset, so build_ams_payload marks it
            // as a placeholder and the sync keeps the project filament in that position.
            const std::string raw_type = safe_at(filament_type, i, empty_str);
            const std::string upper    = trim_and_upper(raw_type);
            if (upper.empty() || upper == "NONE") {
                trays.emplace_back(std::move(tray));
                continue;
            }

            const std::string raw_sub_type = safe_at(filament_sub_type, i, empty_str);
            tray.tray_type = combine_filament_type(raw_type, raw_sub_type);

            if (color_multi.is_array() && i < static_cast<int>(color_multi.size()) && color_multi[i].is_object()) {
                // The colors are optional: a malformed record leaves this slot with its single
                // color rather than failing the whole sync.
                try {
                    const auto& multi = color_multi[i];
                    if (multi.contains("colors") && multi["colors"].is_array()) {
                        const auto& colors = multi["colors"];
                        // Use no more colors than the record says it holds
                        size_t count = colors.size();
                        if (multi.contains("nums") && multi["nums"].is_number_integer())
                            count = std::min(count, static_cast<size_t>(std::max(multi["nums"].get<int>(), 0)));

                        // RRGGBB colors with one alpha for the spool
                        const int alpha = multi.contains("alpha") && multi["alpha"].is_number() ?
                                              static_cast<int>(std::clamp(multi["alpha"].get<double>(), 0.0, 255.0)) :
                                              255;
                        char alpha_hex[3];
                        std::snprintf(alpha_hex, sizeof(alpha_hex), "%02X", static_cast<unsigned>(alpha));

                        std::vector<std::string> tray_colors;
                        for (size_t c = 0; c < count; ++c) {
                            if (!colors[c].is_string())
                                continue;
                            std::string value = colors[c].get<std::string>();
                            tray_colors.push_back(value.size() == 6 ? value + alpha_hex : value);
                        }
                        if (tray_colors.size() > 1) {
                            tray.tray_colors = std::move(tray_colors);
                            // Mode 0 = co-extruded (segments), other modes = gradient
                            tray.colors_gradient = safe_json_int(multi, "mode") != 0;
                        }
                    }
                } catch (const nlohmann::json::exception& e) {
                    tray.tray_colors.clear();
                    tray.colors_gradient = false;
                    BOOST_LOG_TRIVIAL(warning) << "SnapmakerPrinterAgent::parse_filament_status: Ignoring malformed "
                                                  "filament_color_multi for slot " << i << ": " << e.what();
                }
            }

            const auto match = match_filament(filaments, safe_at(filament_vendor, i, empty_str), tray.tray_type, raw_sub_type,
                                              reported_color);
            tray.tray_info_idx       = match.filament_id;
            tray.matched_preset_name = match.preset_name;

            // Extract NFC temperature data if available
            if (nfc_info.is_array() && i < static_cast<int>(nfc_info.size()) && nfc_info[i].is_object()) {
                auto& nfc_slot = nfc_info[i];
                tray.bed_temp  = safe_json_int(nfc_slot, "BED_TEMP");
                // build_ams_payload publishes this as `nozzle_temp_max`, and FIRST_LAYER_TEMP is 0 for external tags.
                tray.nozzle_temp = safe_json_int(nfc_slot, "HOTEND_MAX_TEMP");
            }

            trays.emplace_back(std::move(tray));
        }
        return true;
    } catch (const nlohmann::json::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "SnapmakerPrinterAgent::parse_filament_status: Malformed print_task_config: " << e.what();
        trays.clear();
        return false;
    }
}

} // namespace Slic3r
