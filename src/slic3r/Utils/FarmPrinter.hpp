#ifndef slic3r_FarmPrinter_hpp_
#define slic3r_FarmPrinter_hpp_

// The Klipper printers of the Farm tab and what they report. No wxWidgets and no network here,
// so that it can be unit tested; FarmPage.cpp does the requests and the display.
// See docs/HLSD/farm-tab.md.

#include <string>
#include <vector>

namespace Slic3r {

class PresetBundle;

// One physical printer: every printer preset that names the same Moonraker host.
struct FarmPrinter
{
    struct NozzlePreset
    {
        std::string preset;
        double      nozzle { 0. };
    };

    std::string               key;     // normalized host, stable between runs
    std::string               name;    // what its presets are called, without the nozzle size
    std::string               api_url; // no trailing slash
    std::string               web_url; // Mainsail / Fluidd, no trailing slash
    std::string               api_key;
    std::string               ca_file;
    std::vector<NozzlePreset> presets;

    bool                has_preset(const std::string &preset) const;
    double              nozzle_of(const std::string &preset) const; // 0 when unknown
    std::vector<double> nozzles() const;                            // distinct, ascending
};

// "http://192.168.1.5:80/" -> "192.168.1.5". Another port stays, as one machine may run several printers.
std::string farm_host_key(const std::string &print_host);
std::string farm_api_url(const std::string &print_host);
// The preset's own web interface address, else the host on its standard web port.
std::string farm_web_url(const std::string &print_host, const std::string &print_host_webui);
// "Voron 0.4 nozzle", "Voron 0.6 nozzle" -> "Voron".
std::string farm_printer_name(const std::vector<std::string> &preset_names);
// "0.4", "0.15": how a nozzle size is shown and stored.
std::string farm_nozzle_text(double nozzle);

// The visible printer presets with a Moonraker host, grouped by host and sorted by name.
std::vector<FarmPrinter> collect_farm_printers(const PresetBundle &bundle);
// The process preset for a plate moved to `printer_preset`: `current` when it is compatible, else the
// printer's default process, else the first compatible one. Empty when there is none.
std::string farm_process_for_printer(const PresetBundle &bundle, const std::string &printer_preset, const std::string &current);

struct FarmStatus
{
    bool        online { false };
    std::string state;    // print_stats.state, or "error" when Klipper is not ready
    std::string filename;
    std::string message;  // why it is offline or in error
    double      progress { 0. }; // 0..1
    double      nozzle { 0. }, nozzle_target { 0. };
    double      bed { 0. }, bed_target { 0. };
    double      print_seconds { 0. };
    int         layer { 0 }, total_layers { 0 };

    bool printing() const { return online && state == "printing"; }
    bool paused() const { return online && state == "paused"; }
    // Klipper accepts a new print. The last part may still be on the bed.
    bool can_start() const { return online && (state == "standby" || state == "complete" || state == "cancelled"); }
    // Estimated seconds left, or -1 while it is too early to tell.
    double seconds_left() const;
};

// The path and query FarmStatus is read from.
extern const char *const FARM_STATUS_QUERY;
FarmStatus  parse_farm_status(const std::string &body);
// The snapshot address of the first enabled camera in a /server/webcams/list reply, or empty.
std::string parse_farm_camera(const std::string &body, const std::string &web_url);

} // namespace Slic3r

#endif
