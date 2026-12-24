#include "CrealityPrintAgent.hpp"
#include "CrealityPrint.hpp"
#include "PrintHost.hpp"
#include "MoonrakerPrinterAgent.hpp"
#include "IPrinterAgent.hpp"
#include "NetworkAgentFactory.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "bambu_networking.hpp"
#include "FilamentMatcher.hpp"
#include "slic3r/Utils/Http.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"

#include <boost/log/trivial.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include "libslic3r/Config.hpp"
#include <exception>
#include <nlohmann/json.hpp>
#include <wx/string.h>

#include <map>
#include <memory>
#include <string>
#include <vector>
#include <utility>

using json = nlohmann::json;

namespace Slic3r {

namespace {

constexpr const char* CrealityPrintAgent_VERSION = "0.1.0";

// A K2 printer runs two HTTP services: Creality's own web server (model info at /info,
// uploads at /upload/, the port-9999 CuraPrint WebSocket) and Moonraker behind nginx on
// another port. CrealityPrint only talks to the former, and its make_url() never appends a
// port, so the host is built from the printer's bare IP. The Moonraker base URL must not be
// passed here: its nginx does not proxy /upload/ or /info.
// The constructor copies the config values, so the local config can go away.
std::unique_ptr<CrealityPrint> make_creality_host(const std::string& dev_ip, const std::string& api_key)
{
    DynamicPrintConfig cfg;
    cfg.set_key_value("print_host", new ConfigOptionString("http://" + dev_ip));
    cfg.set_key_value("print_host_webui", new ConfigOptionString(""));
    cfg.set_key_value("printhost_cafile", new ConfigOptionString(""));
    cfg.set_key_value("printhost_port", new ConfigOptionString(""));
    cfg.set_key_value("printhost_apikey", new ConfigOptionString(api_key));
    cfg.set_key_value("printhost_ssl_ignore_revoke", new ConfigOptionBool(false));
    return std::make_unique<CrealityPrint>(&cfg);
}


} // namespace

std::string CrealityPrintAgent::moonraker_port_for(const std::string& model_code, const std::string& entered_port, bool use_ssl)
{
    // The stock K2 firmware serves Moonraker through nginx on this port; the bare address
    // is Creality's own web server, which answers Moonraker's endpoints with 404 or 501
    // (observed on a K2 Pro, firmware 1.1.5.5). An address without a port is parsed as 80.
    // Other Creality models keep the entered port. Moonraker on the K2 is not served over
    // TLS, so a printer reached by https keeps the entered port as well.
    static const std::string k2_port = "4408";
    const bool bare = entered_port.empty() || entered_port == "80";
    if (use_ssl || !bare || !CrealityPrint::is_k2_family_model_code(model_code))
        return entered_port;
    return k2_port;
}

bool CrealityPrintAgent::init_device_info(const std::string& dev_id, const std::string& dev_ip, const std::string& username,
                                          const std::string& password, bool use_ssl, const std::string& port)
{
    // Resolves the model, so the family is only known after the base call.
    if (!MoonrakerPrinterAgent::init_device_info(dev_id, dev_ip, username, password, use_ssl, port))
        return false;

    // The firmware model code stored at discovery identifies the family directly; a printer
    // saved before it was recorded is resolved from its model name or preset model id.
    std::string model_code = device_info.model_code;
    if (model_code.empty())
        model_code = CrealityPrint::model_code_for(device_info.model_name);
    if (model_code.empty())
        model_code = CrealityPrint::model_code_for(device_info.model_id);
    // A saved printer record may carry only the firmware model code ("F012") or the preset
    // model name. Replace it with the vendor model id the GUI compares against the selected
    // preset, and with the model name that id stands for.
    if (!model_code.empty()) {
        if (PresetBundle* preset_bundle = GUI::wxGetApp().preset_bundle) {
            bool resolved = false;
            for (const auto& vendor : preset_bundle->vendors) {
                for (const auto& model : vendor.second.models) {
                    if (!model.model_id.empty() && CrealityPrint::model_code_for(model.model_id) == model_code) {
                        device_info.model_id   = model.model_id;
                        device_info.model_name = model.name;
                        resolved               = true;
                        break;
                    }
                }
                if (resolved)
                    break;
            }
        }
    }
    // No vendor profile lists this firmware code: show the model name it stands for anyway.
    if (const std::string display = CrealityPrint::model_display_name(device_info.model_name); !display.empty())
        device_info.model_name = "Creality " + display;
    // dev_ip stays bare: the CrealityPrint host is built from it.
    device_info.port     = moonraker_port_for(model_code, port, use_ssl);
    device_info.base_url = normalize_base_url(use_ssl, dev_ip, device_info.port);
    return true;
}

// Only a match that names a preset counts: the matcher's last resort, the library generic id,
// names none, and sync's fallbacks for it can end on a preset of another material.  An empty
// result is treated as a spool the printer could not name.
FilamentMatcher::FilamentMatchResult CrealityPrintAgent::match_filament_preset(const PresetCollection* filaments,
                                                                               const std::string&      vendor,
                                                                               const std::string&      brand_name,
                                                                               const std::string&      base_type,
                                                                               const std::string&      color)
{
    if (base_type.empty())
        return {};

    FilamentMatchInput input;
    input.vendor_name   = vendor;
    input.filament_name = brand_name;
    input.tray_type     = base_type;
    input.color         = color;
    auto match = FilamentMatcher::resolve(filaments, input);
    if (match.preset_name.empty())
        return {};
    return match;
}

CrealityPrintAgent::CrealityPrintAgent(std::string log_dir)
    : MoonrakerPrinterAgent(std::move(log_dir))
{
}

AgentInfo CrealityPrintAgent::get_agent_info_static()
{
    return AgentInfo{
        CREALITYPRINT_PRINTER_AGENT_ID,
        "CrealityPrint",
        CrealityPrintAgent_VERSION,
        "Creality K-series printer agent (CFS-aware filament sync)"
    };
}

std::string CrealityPrintAgent::normalize_filament_type(const std::string& filament_type)
{
    static const std::vector<std::string> bases = {
        "PETG", "PET", "PLA", "ABS", "ASA", "TPU", "PC", "PA", "PVA", "HIPS"
    };
    for (const auto& base : bases) {
        if (filament_type.rfind(base, 0) == 0) return base;
    }
    return filament_type;
}

// Parse the boxsInfo JSON returned by CrealityPrint::query_boxes_info().
// Schema (verified 2026-05-06 against K2 Combo F021 firmware v1.1.260206):
//   { "boxsInfo": { "materialBoxs": [
//     { "id": int, "state": int, "type": int,    // type 0 = CFS, 1 = single-spool external
//       "materials": [
//         { "id": int, "state": int,             // state 1 = loaded
//           "vendor": str, "type": str, "name": str, // all "" for an unknown RFID tag
//           "color": "#dRRGGBB" }, ...
//       ]}, ...
//   ]}}
bool CrealityPrintAgent::parse_cfs_response(const std::string&    response,
                                            std::vector<CFSSlot>& slots,
                                            int&                  box_count,
                                            std::string&          error)
{

    slots.clear();
    box_count = 0;

    if (response.empty()) {
        error = "empty response";
        return false;
    }

    json resp;
    try {
        resp = json::parse(response);
    } catch (const std::exception& e) {
        error = std::string("JSON parse error: ") + e.what();
        return false;
    }

    if (!resp.contains("boxsInfo") || !resp["boxsInfo"].contains("materialBoxs")) {
        error = "invalid schema (missing boxsInfo.materialBoxs)";
        return false;
    }

    // Sequential AMS-style index for accepted CFS boxes. The K2's raw box.id has
    // gaps (id 0 is the external spool holder, type=1, skipped) — using the raw id
    // would publish phantom slots for the gap. Renumber accepted boxes 0,1,2,...
    int cfs_count = 0;
    for (const auto& box : resp["boxsInfo"]["materialBoxs"]) {
        const int box_st   = safe_json_int(box, "state");
        const int box_type = safe_json_int(box, "type");
        if (box_st != 1)   continue; // inactive boxes
        if (box_type != 0) continue; // non-CFS (external spool holder, handled separately by upload dialog)

        const int cfs_index = cfs_count++;

        if (!box.contains("materials") || !box["materials"].is_array())
            continue;

        for (const auto& mat : box["materials"]) {
            // CFS slot state encoding observed across K2 family firmwares:
            //   * K2 (base) / K2 Pro    : 0 = empty, 1 = loaded.
            //   * K2 Plus (1.1.5.5/CFS 1.4.2 onwards): 0 = empty,
            //                                          1 = loaded AND currently
            //                                              selected as the active
            //                                              spool for printing,
            //                                          2 = loaded but not selected.
            // We treat anything non-zero as loaded. A loaded spool with an unknown RFID
            // tag reports only its colour, so only an entry with no colour either is blank.
            const int s_state = safe_json_int(mat, "state");
            const std::string s_vendor = safe_json_string(mat, "vendor");
            const std::string s_type   = safe_json_string(mat, "type");
            const std::string s_color  = safe_json_string(mat, "color");
            if (s_state == 0)                                          continue; // explicitly empty
            if (s_vendor.empty() && s_type.empty() && s_color.empty()) continue; // blank entry

            CFSSlot s;
            s.box_id        = cfs_index;
            s.slot_id       = safe_json_int(mat, "id");
            s.vendor        = s_vendor;
            s.brand_name    = safe_json_string(mat, "name");
            s.filament_type = s_type;
            s.color_hex     = s_color;

            // Percentage left on the spool. The CFS works it out from the spool length in the
            // RFID tag: a holder with no tag (rfid all zeros) reports a default 100, and a tag
            // the firmware cannot name gives an impossible length. Those, like a box that does
            // not report a level, stay at -1 so the UI shows an unknown level.
            const std::string s_rfid  = safe_json_string(mat, "rfid");
            const bool        no_tag  = mat.contains("rfid") && s_rfid.find_first_not_of('0') == std::string::npos;
            const bool        unnamed = s_vendor.empty() && s_type.empty();
            if (const auto percent = mat.find("percent");
                !no_tag && !unnamed && percent != mat.end() && percent->is_number())
                s.remain = percent->get<int>();

            // Creality reports colour as "#" + a digit + "RRGGBB". Drop the digit,
            // as Creality Print does, to get a standard "#RRGGBB".
            if (s.color_hex.size() == 8 && s.color_hex[0] == '#')
                s.color_hex = "#" + s.color_hex.substr(2);

            slots.push_back(std::move(s));
        }
    }

    box_count = cfs_count;
    return true;
}

bool CrealityPrintAgent::upload_gcode(const std::string& local_path,
                                      const std::string& filename,
                                      const std::string& /*directory*/,
                                      const std::string& /*base_url*/,
                                      const std::string& api_key,
                                      OnUpdateStatusFn update_fn,
                                      WasCancelledFn cancel_fn)
{
    namespace fs = boost::filesystem;

    fs::path source_path(local_path);
    if (!fs::exists(source_path)) {
        BOOST_LOG_TRIVIAL(error) << "CrealityPrintAgent: File does not exist: " << local_path;
        return false;
    }

    // Creality's own web server serves /upload/. The base URL names Moonraker, so the host
    // is built from the bare device IP instead. print_uploaded_file starts the job once this
    // returns.
    auto host = make_creality_host(device_info.dev_ip, api_key);

    PrintHostUpload upload_data;
    upload_data.source_path = source_path;
    upload_data.upload_path = fs::path(filename); // CrealityPrint::upload applies safe_filename()
    upload_data.post_action = PrintHostPostUploadAction::None;

    bool result = true;
    std::string error;
    host->upload(
        upload_data,
        [&](Http::Progress progress, bool& cancel) {
            if (cancel_fn && cancel_fn()) {
                cancel = true;
                result = false;
                return;
            }
            if (update_fn && progress.ultotal > 0)
                update_fn(PrintingStageUpload, static_cast<int>((progress.ulnow * 100) / progress.ultotal), _u8L("Uploading..."));
        },
        [&](wxString err) {
            error  = err.ToStdString();
            result = false;
        },
        [](wxString /*tag*/, wxString /*status*/) {});

    if (!result) {
        BOOST_LOG_TRIVIAL(error) << "CrealityPrintAgent: upload failed: " << error;
        return false;
    }
    return true;
}

bool CrealityPrintAgent::print_uploaded_file(const PrintParams& params, const std::string& filename)
{
    if (device_info.dev_ip.empty()) {
        BOOST_LOG_TRIVIAL(error) << "CrealityPrintAgent::print_uploaded_file: no device IP";
        return false;
    }

    // K2 firmware starts a print over the port-9999 CuraPrint WebSocket.
    auto host = make_creality_host(device_info.dev_ip, device_info.api_key);

    // Build the tool-to-slot mapping the firmware needs to feed from the CFS. Keys are
    // written densely (colorMatch_0..n) so the command builder never drops a mapped
    // tool, while each entry's id carries its own filament's extruder name.
    std::map<std::string, std::string> extended_info;
    extended_info["enableSelfTest"] = "0";
    if (!params.ams_mapping_info.empty()) {
        try {
            const nlohmann::json mapping = nlohmann::json::parse(params.ams_mapping_info);
            int next = 0;
            for (size_t idx = 0; idx < mapping.size(); ++idx) {
                const int tray = mapping[idx].value("ams", -1);
                if (tray < 0)
                    continue;
                std::string color = mapping[idx].value("targetColor", std::string());
                if (color.empty())
                    color = mapping[idx].value("sourceColor", std::string());
                if (!color.empty() && color[0] != '#')
                    color.insert(color.begin(), '#');
                if (color.size() == 9)
                    color.resize(7); // #RRGGBBAA
                else if (color.size() == 8 && color[1] == '0')
                    color = "#" + color.substr(2); // #0RRGGBB
                const std::string type = mapping[idx].value("filamentType", std::string());
                const int box          = tray >= 250 ? 0 : tray / 4 + 1;
                const int slot         = tray >= 250 ? 0 : tray % 4;
                // Creality Print derives the tool name from the 1-based extruder index.
                const int extruder          = static_cast<int>(idx) + 1;
                const int box_index         = (extruder - 1) / 4 + 1;
                const char slot_char        = static_cast<char>('A' + (extruder - 1) % 4);
                const std::string tool_name = "T" + std::to_string(box_index) + std::string(1, slot_char);
                extended_info["colorMatch_" + std::to_string(next++)] =
                    tool_name + "\t" + type + "\t" + color + "\t" + std::to_string(box) + "\t" + std::to_string(slot);
            }
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(warning) << "CrealityPrintAgent: cannot parse ams_mapping_info: " << e.what();
        }
    }

    wxString error;
    if (!host->start_print_file(filename, error, extended_info)) {
        BOOST_LOG_TRIVIAL(error) << "CrealityPrintAgent: start print failed: " << error.ToStdString();
        return false;
    }
    return true;
}

bool CrealityPrintAgent::fetch_filament_info(std::string dev_id, FilamentSyncMode /*sync_mode*/)
{
    if (device_info.dev_ip.empty()) {
        BOOST_LOG_TRIVIAL(warning)
            << "CrealityPrintAgent::fetch_filament_info: no device IP, falling back to base agent";
        return MoonrakerPrinterAgent::fetch_filament_info(std::move(dev_id));
    }

    // CrealityPrint's model detection and WS helpers (added in upstream PR #13291).
    auto                host = make_creality_host(device_info.dev_ip, device_info.api_key);
    const CrealityPrinterInfo info = host->read_printer_info();

    // Defer to base if this isn't a K-series board with CFS firmware support.
    if (!info.multi_color) {
        BOOST_LOG_TRIVIAL(info)
            << "CrealityPrintAgent: " << (info.reachable ? info.model_name : std::string("unreachable"))
            << " is not CFS-capable, deferring to base Moonraker agent";
        return MoonrakerPrinterAgent::fetch_filament_info(std::move(dev_id));
    }

    if (info.no_cfs) {
        BOOST_LOG_TRIVIAL(info) << "CrealityPrintAgent: " << info.model_name << " reports no CFS connected, deferring to base agent";
        return MoonrakerPrinterAgent::fetch_filament_info(std::move(dev_id));
    }

    BOOST_LOG_TRIVIAL(info)
        << "CrealityPrintAgent: read CFS slots from " << info.model_name;

    std::vector<CFSSlot> slots;
    int                  box_count = 0;
    std::string          parse_err;
    if (!parse_cfs_response(info.boxes_json, slots, box_count, parse_err)) {
        BOOST_LOG_TRIVIAL(warning)
            << "CrealityPrintAgent: CFS query failed (" << parse_err << "), "
            << "falling back to base agent";
        return MoonrakerPrinterAgent::fetch_filament_info(std::move(dev_id));
    }

    if (box_count == 0) {
        // No active CFS boxes attached — printer is in direct-spool mode. Let the
        // base agent take over so the user still gets whatever filament info
        // Moonraker exposes.
        BOOST_LOG_TRIVIAL(info)
            << "CrealityPrintAgent: no active CFS boxes, deferring to base agent";
        return MoonrakerPrinterAgent::fetch_filament_info(std::move(dev_id));
    }

    BOOST_LOG_TRIVIAL(info)
        << "CrealityPrintAgent: " << box_count << " CFS box(es), "
        << slots.size() << " loaded slot(s)";

    // Index loaded slots by (box, slot) for O(1) lookup as we walk the full
    // box_count * 4 grid, emitting an AmsTrayData entry for each physical slot.
    std::map<std::pair<int, int>, const CFSSlot*> by_position;
    for (const auto& s : slots)
        by_position[{s.box_id, s.slot_id}] = &s;

    auto* bundle = GUI::wxGetApp().preset_bundle;

    const int max_slots = box_count * 4;
    std::vector<AmsTrayData> trays;
    trays.reserve(max_slots);

    for (int box = 0; box < box_count; ++box) {
        for (int idx = 0; idx < 4; ++idx) {
            AmsTrayData tray;
            tray.slot_index = box * 4 + idx;

            auto it = by_position.find({box, idx});
            if (it == by_position.end()) {
                tray.has_filament = false;
                trays.push_back(std::move(tray));
                continue;
            }

            const CFSSlot& s = *it->second;
            tray.has_filament = true;
            // The matcher gets no colour rather than this white, which would rank as one.
            tray.tray_color   = s.color_hex.empty() ? "#FFFFFF" : s.color_hex;
            tray.remain       = s.remain;

            // A type the profiles define keeps a composite ("PLA-CF") from collapsing onto PLA.
            tray.tray_type = bundle ? FilamentMatcher::resolve_filament_type(
                                          bundle->filaments, s.filament_type)
                                    : std::string();
            if (tray.tray_type.empty())
                tray.tray_type = normalize_filament_type(s.filament_type);

            const auto match = match_filament_preset(bundle ? &bundle->filaments : nullptr, s.vendor,
                                                     s.brand_name, tray.tray_type, s.color_hex);
            tray.tray_info_idx       = match.filament_id;
            tray.matched_preset_name = match.preset_name;

            trays.push_back(std::move(tray));
        }
    }

    // A CFS is a four-slot box like the AMS, and the AMS view draws each spool's level, which
    // the AMS-Lite view does not.
    build_ams_payload(box_count, max_slots - 1, trays, nullptr, DevAmsType::AMS);
    return true;
}

} // namespace Slic3r
