#include "FarmPrinter.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <regex>

#include <boost/algorithm/string.hpp>
#include <boost/format.hpp>
#include <nlohmann/json.hpp>

#include "libslic3r/PlatePresetOverride.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"

namespace Slic3r {

using nlohmann::json;

const char *const FARM_STATUS_QUERY =
    "/printer/objects/query?print_stats&virtual_sdcard&display_status&webhooks"
    "&extruder=temperature,target&heater_bed=temperature,target";

namespace {

struct HostParts
{
    std::string scheme { "http" }, host, port;
};

HostParts split_host(const std::string &print_host)
{
    HostParts   out;
    std::string rest = boost::trim_copy(print_host);
    if (const size_t pos = rest.find("://"); pos != std::string::npos) {
        out.scheme = boost::to_lower_copy(rest.substr(0, pos));
        rest       = rest.substr(pos + 3);
    }
    rest = boost::to_lower_copy(rest.substr(0, rest.find('/')));
    // A colon inside [..] belongs to an IPv6 address.
    const size_t colon = rest.rfind(':');
    if (colon != std::string::npos && (rest.find(']') == std::string::npos || colon > rest.find(']'))) {
        out.port = rest.substr(colon + 1);
        rest     = rest.substr(0, colon);
    }
    if (out.port == (out.scheme == "https" ? "443" : "80"))
        out.port.clear();
    out.host = rest;
    return out;
}

double number(const json &obj, const char *key)
{
    const auto it = obj.find(key);
    return it != obj.end() && it->is_number() ? it->get<double>() : 0.;
}

std::string text(const json &obj, const char *key)
{
    const auto it = obj.find(key);
    return it != obj.end() && it->is_string() ? it->get<std::string>() : std::string();
}

json object(const json &obj, const char *key)
{
    const auto it = obj.is_object() ? obj.find(key) : obj.end();
    return it != obj.end() && it->is_object() ? *it : json::object();
}

} // namespace

bool FarmPrinter::has_preset(const std::string &preset) const
{
    return std::any_of(presets.begin(), presets.end(), [&](const NozzlePreset &p) { return p.preset == preset; });
}

double FarmPrinter::nozzle_of(const std::string &preset) const
{
    for (const NozzlePreset &p : presets)
        if (p.preset == preset)
            return p.nozzle;
    return 0.;
}

std::vector<double> FarmPrinter::nozzles() const
{
    std::vector<double> out;
    for (const NozzlePreset &p : presets)
        out.push_back(p.nozzle);
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end(), [](double a, double b) { return std::abs(a - b) < 1e-6; }), out.end());
    return out;
}

std::string farm_host_key(const std::string &print_host)
{
    const HostParts p = split_host(print_host);
    return p.port.empty() ? p.host : p.host + ":" + p.port;
}

std::string farm_api_url(const std::string &print_host)
{
    const HostParts p = split_host(print_host);
    return p.host.empty() ? std::string() : p.scheme + "://" + p.host + (p.port.empty() ? "" : ":" + p.port);
}

std::string farm_web_url(const std::string &print_host, const std::string &print_host_webui)
{
    if (std::string webui = boost::trim_copy(print_host_webui); !webui.empty()) {
        boost::trim_right_if(webui, boost::is_any_of("/"));
        return webui.find("://") == std::string::npos ? "http://" + webui : webui;
    }
    const HostParts p = split_host(print_host);
    return p.host.empty() ? std::string() : "http://" + p.host;
}

std::string farm_printer_name(const std::vector<std::string> &preset_names)
{
    // The nozzle size, with whatever follows it: "Voron 0.4 nozzle - AFC" is a Voron.
    static const std::regex nozzle(R"(\s*[-(]?\s*\d+(\.\d+)?\s*(mm)?\s*nozzle.*$)", std::regex::icase);
    std::map<std::string, int> count;
    for (const std::string &name : preset_names) {
        const std::string base = boost::trim_copy(std::regex_replace(name, nozzle, ""));
        ++count[base.empty() ? name : base];
    }
    // The name most presets share; the first in order on a tie.
    std::string best;
    int         best_count = 0;
    for (const auto &[name, n] : count)
        if (n > best_count) {
            best       = name;
            best_count = n;
        }
    return best;
}

std::string farm_nozzle_text(double nozzle)
{
    std::string s = (boost::format("%.3f") % nozzle).str();
    boost::trim_right_if(s, boost::is_any_of("0"));
    return s.back() == '.' ? s + "0" : s;
}

std::vector<FarmPrinter> collect_farm_printers(const PresetBundle &bundle)
{
    std::map<std::string, FarmPrinter> found;
    for (const Preset &preset : bundle.printers) {
        if (!preset.is_visible || preset.is_default || preset.printer_technology() != ptFFF)
            continue;
        const auto *type = preset.config.option<ConfigOptionEnum<PrintHostType>>("host_type");
        const auto *host = preset.config.option<ConfigOptionString>("print_host");
        if (type == nullptr || type->value != htMoonraker || host == nullptr)
            continue;
        const std::string key = farm_host_key(host->value);
        if (key.empty())
            continue;

        auto string_opt = [&preset](const char *name) {
            const auto *opt = preset.config.option<ConfigOptionString>(name);
            return opt != nullptr ? opt->value : std::string();
        };
        FarmPrinter &printer = found[key];
        printer.key          = key;
        if (printer.api_url.empty())
            printer.api_url = farm_api_url(host->value);
        const std::string webui = string_opt("print_host_webui");
        if (printer.web_url.empty() || !webui.empty())
            printer.web_url = farm_web_url(host->value, webui);
        if (printer.api_key.empty())
            printer.api_key = string_opt("printhost_apikey");
        if (printer.ca_file.empty())
            printer.ca_file = string_opt("printhost_cafile");
        const auto *nozzles = preset.config.option<ConfigOptionFloats>("nozzle_diameter");
        printer.presets.push_back({ preset.name, nozzles != nullptr && !nozzles->values.empty() ? nozzles->values.front() : 0. });
    }

    std::vector<FarmPrinter> out;
    for (auto &[key, printer] : found) {
        std::vector<std::string> names;
        for (const auto &p : printer.presets)
            names.push_back(p.preset);
        printer.name = farm_printer_name(names);
        out.push_back(std::move(printer));
    }
    std::stable_sort(out.begin(), out.end(), [](const FarmPrinter &a, const FarmPrinter &b) { return a.name < b.name; });
    return out;
}

std::string farm_process_for_printer(const PresetBundle &bundle, const std::string &printer_preset, const std::string &current)
{
    const Preset *printer = find_plate_printer_preset(bundle, printer_preset);
    if (printer == nullptr)
        return {};
    const PresetWithVendorProfile with_vendor = bundle.printers.get_preset_with_vendor_profile(*printer);
    const auto *default_opt = printer->config.option<ConfigOptionString>("default_print_profile");

    std::string first, preferred;
    for (const Preset &process : bundle.prints) {
        if (!process.is_visible || process.is_default ||
            !is_compatible_with_printer(bundle.prints.get_preset_with_vendor_profile(process), with_vendor))
            continue;
        if (process.name == current)
            return current;
        if (first.empty())
            first = process.name;
        if (default_opt != nullptr && process.name == default_opt->value)
            preferred = process.name;
    }
    return preferred.empty() ? first : preferred;
}

double FarmStatus::seconds_left() const
{
    if ((state != "printing" && state != "paused") || progress < 0.02 || print_seconds <= 0.)
        return -1.;
    return print_seconds * (1. - std::min(progress, 1.)) / progress;
}

FarmStatus parse_farm_status(const std::string &body)
{
    FarmStatus out;
    const json reply  = json::parse(body, nullptr, false);
    const json status = object(object(reply, "result"), "status");
    if (reply.is_discarded() || status.empty()) {
        out.message = "unexpected reply";
        return out;
    }
    const json stats = object(status, "print_stats");
    const json hooks = object(status, "webhooks");
    out.online       = true;
    out.state        = text(stats, "state");
    if (out.state.empty())
        out.state = "standby";
    out.message  = text(stats, "message");
    out.filename = text(stats, "filename");
    if (const std::string klippy = text(hooks, "state"); !klippy.empty() && klippy != "ready") {
        out.state   = "error";
        out.message = text(hooks, "state_message");
    }
    // M73 progress when the G-code has it, else how much of the file has been read.
    const json display = object(status, "display_status");
    out.progress       = number(display, "progress");
    if (out.progress <= 0.)
        out.progress = number(object(status, "virtual_sdcard"), "progress");
    out.progress           = std::clamp(out.progress, 0., 1.);
    const json extruder    = object(status, "extruder");
    const json bed         = object(status, "heater_bed");
    out.nozzle             = number(extruder, "temperature");
    out.nozzle_target      = number(extruder, "target");
    out.bed                = number(bed, "temperature");
    out.bed_target         = number(bed, "target");
    out.print_seconds      = number(stats, "print_duration");
    const json info        = object(stats, "info");
    out.layer              = int(number(info, "current_layer"));
    out.total_layers       = int(number(info, "total_layer"));
    return out;
}

std::string parse_farm_camera(const std::string &body, const std::string &web_url)
{
    const json reply = json::parse(body, nullptr, false);
    const json result = object(reply, "result");
    const auto cams   = result.find("webcams");
    if (cams == result.end() || !cams->is_array())
        return {};
    for (const json &cam : *cams) {
        if (!cam.is_object())
            continue;
        if (const auto enabled = cam.find("enabled"); enabled != cam.end() && enabled->is_boolean() && !enabled->get<bool>())
            continue;
        const std::string url = text(cam, "snapshot_url");
        if (url.empty())
            continue;
        if (url.find("://") != std::string::npos)
            return url;
        return web_url + (url.front() == '/' ? "" : "/") + url;
    }
    return {};
}

} // namespace Slic3r
