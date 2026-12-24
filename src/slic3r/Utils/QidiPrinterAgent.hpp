#ifndef __QIDI_PRINTER_AGENT_HPP__
#define __QIDI_PRINTER_AGENT_HPP__

#include "FilamentMatcher.hpp"
#include "IPrinterAgent.hpp"
#include "MoonrakerPrinterAgent.hpp"
#include "bambu_networking.hpp"

#include <map>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace Slic3r {

class PresetCollection;

class QidiPrinterAgent final : public MoonrakerPrinterAgent
{
public:
    explicit QidiPrinterAgent(std::string log_dir);
    ~QidiPrinterAgent() override = default;

    static AgentInfo get_agent_info_static();
    AgentInfo        get_agent_info() override { return get_agent_info_static(); }

    // Override filament sync (Qidi-specific implementation)
    bool fetch_filament_info(std::string dev_id, FilamentSyncMode sync_mode = FilamentSyncMode::pull) override;

    // Builds the SAVE_VARIABLE lines that turn the printer's Use QIDI Box on or off for the print dialog's mapping
    // and make each T<n> macro load the Box slot picked for filament n.
    // ams_mapping holds each filament's Box slot, ams_mapping2 the ams_id and slot_id that mark the external spool
    static std::string build_tool_slot_script(const std::string& ams_mapping, const std::string& ams_mapping2);
    // Builds the body of Moonraker's print start for an uploaded file, naming the plate to print when it is a 3MF
    static nlohmann::json print_start_request(const PrintParams& params, const std::string& filename);

    // The printer's officiall_filas_list.cfg
    struct QidiFilamentDict
    {
        std::map<int, std::string> colors;    // [colordict]
        std::map<int, std::string> filaments; // [filaN] -> "filament" value
        std::map<int, std::string> vendors;   // [vendor_list]
    };
    static QidiFilamentDict parse_filament_dict(const std::string& content);

    // What Box slot `slot` tells the filament matcher, read from the printer's save_variables and status
    // objects.  Its tray_type and color are also the slot's type and color as reported to sync.
    static FilamentMatchInput slot_match_input(const QidiFilamentDict& dict,
                                               const std::string&      series_id,
                                               const nlohmann::json&   variables,
                                               const nlohmann::json&   status,
                                               int                     slot,
                                               const PresetCollection* filaments);
    // The slot's type: one the profiles define, else the static ladder's.
    static std::string slot_tray_type(const PresetCollection* filaments, const std::string& filament_name);

    // The filament newer firmware reports for the external spool
    struct ExternalSpool
    {
        std::string              vendor;  // e.g. "QIDI"; empty when not reported
        std::string              product; // e.g. "ABS Rapido"; empty when not reported
        std::string              type;    // Raw type, e.g. "ABS" or "PETG-CF"
        std::vector<std::string> colors;  // "#RRGGBB" values, in order
    };
    // Reads the external spool from a printer objects query that includes multi_color_controller's "extra" object.
    // Returns false when the firmware reports no external spool or no material for it.
    static bool parse_external_spool(const nlohmann::json& status, ExternalSpool& spool);
    // What the external spool tells the filament matcher. Its tray_type and color are also the spool's as reported to sync.
    static FilamentMatchInput external_spool_match_input(const ExternalSpool& spool, const PresetCollection* filaments);

protected:
    // Saves the Box slot picked for each filament in the print dialog, then starts the print through Moonraker
    bool print_uploaded_file(const PrintParams& params, const std::string& filename) override;
    std::string ams_unit_name(int ams_id) const override { return "Qidi Box " + std::to_string(ams_id + 1); }

private:
    // Qidi-specific methods
    bool fetch_slot_info(const std::string&          base_url,
                         const std::string&          api_key,
                         const QidiFilamentDict&     dict,
                         const std::string&          series_id,
                         std::vector<AmsTrayData>&   trays,
                         std::optional<AmsTrayData>& external_spool,
                         int&                        box_count,
                         std::string&                error);
    bool fetch_filament_dict(const std::string& base_url, const std::string& api_key, QidiFilamentDict& dict, std::string& error) const;
    static std::string normalize_filament_type(const std::string& filament_type);
    std::string infer_series_id(const std::string& model_id, const std::string& dev_name);
    std::string normalize_model_key(std::string value);

    // Static helpers
    static void parse_ini_section(const std::string& content, const std::string& section_name, std::map<int, std::string>& result);
    static void parse_filament_sections(const std::string& content, std::map<int, std::string>& result);
};

} // namespace Slic3r

#endif
