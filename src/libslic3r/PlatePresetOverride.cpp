#include "PlatePresetOverride.hpp"

#include <algorithm>
#include <exception>
#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <vector>

#include "Config.hpp"
#include "I18N.hpp"
#include "Preset.hpp"
#include "PresetBundle.hpp"
#include "PrintConfig.hpp"
#include "format.hpp"

namespace Slic3r {

namespace {

const std::set<std::string> &printer_keys()
{
    static const std::set<std::string> keys(Preset::printer_options().begin(), Preset::printer_options().end());
    return keys;
}

const std::set<std::string> &filament_keys()
{
    static const std::set<std::string> keys(Preset::filament_options().begin(), Preset::filament_options().end());
    return keys;
}

size_t nozzle_count(const DynamicPrintConfig &config)
{
    const auto *nozzles = config.option<ConfigOptionFloats>("nozzle_diameter");
    return nozzles == nullptr || nozzles->values.empty() ? 1 : nozzles->values.size();
}

std::vector<std::string> extruder_variants(const DynamicPrintConfig &config)
{
    const auto *variants = config.option<ConfigOptionStrings>("printer_extruder_variant");
    return variants == nullptr ? std::vector<std::string>() : variants->values;
}

// Copies the keys of `src` listed in `keys` into `dst`, except the ones `skip` rejects.
template<class Skip> void overlay(DynamicPrintConfig &dst, const DynamicPrintConfig &src, const std::vector<std::string> &keys, Skip skip)
{
    for (const std::string &key : keys) {
        if (skip(key))
            continue;
        if (const ConfigOption *opt = src.option(key); opt != nullptr)
            dst.set_key_value(key, opt->clone());
    }
}

// Sets `key` of `dst` to the value in `edits`, entry by entry where `edits` has nil entries.
void apply_edit(DynamicPrintConfig &dst, const DynamicPrintConfig &edits, const std::string &key)
{
    const ConfigOption *edit = edits.option(key);
    ConfigOption       *opt  = dst.option(key);
    const auto         *edit_vec = dynamic_cast<const ConfigOptionVectorBase *>(edit);
    auto               *opt_vec  = dynamic_cast<ConfigOptionVectorBase *>(opt);
    if (edit_vec == nullptr || opt_vec == nullptr || !edit_vec->nullable()) {
        dst.set_key_value(key, edit->clone());
        return;
    }
    for (size_t i = 0; i < edit_vec->size() && i < opt_vec->size(); ++i)
        if (!edit_vec->is_nil(i))
            opt_vec->set_at(edit, i, i);
}

} // namespace

const Preset *find_plate_printer_preset(const PresetBundle &bundle, const std::string &name)
{
    return name.empty() ? nullptr : bundle.printers.find_preset(name, false);
}

const Preset *find_plate_process_preset(const PresetBundle &bundle, const std::string &name)
{
    return name.empty() ? nullptr : bundle.prints.find_preset(name, false);
}

PlatePresetOverrideStatus check_plate_preset_override(const PresetBundle       &bundle,
                                                      const PlatePresetOverride &override_,
                                                      const DynamicPrintConfig &project_full_config)
{
    if (override_.empty())
        return PlatePresetOverrideStatus::None;

    if (!override_.printer.empty()) {
        const Preset *printer = find_plate_printer_preset(bundle, override_.printer);
        if (printer == nullptr)
            return PlatePresetOverrideStatus::PrinterNotFound;
        if (printer->printer_technology() != ptFFF)
            return PlatePresetOverrideStatus::TechnologyMismatch;
        const size_t extruders = nozzle_count(project_full_config);
        if (nozzle_count(printer->config) != extruders)
            return PlatePresetOverrideStatus::ExtruderCountMismatch;
        if (extruders > 1 && extruder_variants(printer->config) != extruder_variants(project_full_config))
            return PlatePresetOverrideStatus::ExtruderVariantMismatch;
    }
    if (!override_.process.empty() && find_plate_process_preset(bundle, override_.process) == nullptr)
        return PlatePresetOverrideStatus::ProcessNotFound;
    return PlatePresetOverrideStatus::Ok;
}

PlatePresetOverrideStatus apply_plate_preset_override(const PresetBundle       &bundle,
                                                      const PlatePresetOverride &override_,
                                                      DynamicPrintConfig       &full_config,
                                                      const DynamicPrintConfig *process_edits)
{
    const PlatePresetOverrideStatus status = check_plate_preset_override(bundle, override_, full_config);
    if (status != PlatePresetOverrideStatus::Ok)
        return status;

    // project_config holds exactly the project-level keys; they keep the project's values.
    auto is_project_key = [&bundle](const std::string &key) { return bundle.project_config.has(key); };
    auto is_not_process_key = [&](const std::string &key) {
        return is_project_key(key) || printer_keys().count(key) != 0 || filament_keys().count(key) != 0;
    };

    if (const Preset *process = find_plate_process_preset(bundle, override_.process); process != nullptr) {
        overlay(full_config, process->config, Preset::print_options(), is_not_process_key);
        full_config.set_key_value("print_settings_id", new ConfigOptionString(process->name));
    }

    if (process_edits != nullptr)
        for (const std::string &key : process_edits->keys())
            if (!is_not_process_key(key))
                apply_edit(full_config, *process_edits, key);

    if (const Preset *printer = find_plate_printer_preset(bundle, override_.printer); printer != nullptr) {
        overlay(full_config, printer->config, Preset::printer_options(), is_project_key);
        full_config.set_key_value("printer_settings_id", new ConfigOptionString(printer->name));
    }
    return status;
}

const Preset *plate_process_base(const PresetBundle &bundle, const PlatePresetOverride &override_)
{
    if (override_.empty())
        return nullptr;
    return override_.process.empty() ? &bundle.prints.get_edited_preset() : find_plate_process_preset(bundle, override_.process);
}

std::vector<std::string> compatible_process_names(const PresetBundle &bundle, const Preset &printer)
{
    std::vector<std::string>      names;
    const PresetWithVendorProfile printer_with_vendor = bundle.printers.get_preset_with_vendor_profile(printer);
    for (const Preset &process : bundle.prints)
        if (process.is_visible && is_compatible_with_printer(bundle.prints.get_preset_with_vendor_profile(process), printer_with_vendor))
            names.push_back(process.name);
    return names;
}

void apply_process_edits(DynamicPrintConfig &config, const DynamicPrintConfig &edits)
{
    for (const std::string &key : edits.keys())
        apply_edit(config, edits, key);
}

std::string store_process_edits(const DynamicPrintConfig &edits)
{
    if (edits.empty())
        return {};
    nlohmann::json values = nlohmann::json::object();
    for (const std::string &key : edits.keys())
        values[key] = edits.opt_serialize(key);
    return values.dump(-1, ' ', true, nlohmann::json::error_handler_t::replace);
}

DynamicPrintConfig load_process_edits(const std::string &text)
{
    DynamicPrintConfig edits;
    if (text.empty())
        return edits;
    const nlohmann::json values = nlohmann::json::parse(text, nullptr, false);
    if (!values.is_object())
        return edits;
    const std::vector<std::string> &process_keys = Preset::print_options();
    ConfigSubstitutionContext       substitutions(ForwardCompatibilitySubstitutionRule::EnableSilent);
    for (const auto &[key, value] : values.items()) {
        if (!value.is_string() || std::find(process_keys.begin(), process_keys.end(), key) == process_keys.end())
            continue;
        try {
            edits.set_deserialize(key, value.get<std::string>(), substitutions);
        } catch (const std::exception &) {
            edits.erase(key);
        }
    }
    return edits;
}

std::string plate_preset_override_error(PlatePresetOverrideStatus status, const PlatePresetOverride &override_)
{
    switch (status) {
    case PlatePresetOverrideStatus::PrinterNotFound:
        // TRN %1% is the name of a printer preset assigned to a plate.
        return format(_u8L("The printer preset \"%1%\" assigned to this plate was not found. Choose another printer in the plate settings."), override_.printer);
    case PlatePresetOverrideStatus::ProcessNotFound:
        // TRN %1% is the name of a process preset assigned to a plate.
        return format(_u8L("The process preset \"%1%\" assigned to this plate was not found. Choose another process in the plate settings."), override_.process);
    case PlatePresetOverrideStatus::TechnologyMismatch:
        // TRN %1% is the name of a printer preset assigned to a plate.
        return format(_u8L("The printer \"%1%\" assigned to this plate is not an FFF printer."), override_.printer);
    case PlatePresetOverrideStatus::ExtruderCountMismatch:
        // TRN %1% is the name of a printer preset assigned to a plate.
        return format(_u8L("The printer \"%1%\" assigned to this plate has a different number of extruders than the project's printer."), override_.printer);
    case PlatePresetOverrideStatus::ExtruderVariantMismatch:
        // TRN %1% is the name of a printer preset assigned to a plate.
        return format(_u8L("The printer \"%1%\" assigned to this plate has different extruder types than the project's printer."), override_.printer);
    case PlatePresetOverrideStatus::None:
    case PlatePresetOverrideStatus::Ok: break;
    }
    return {};
}

bool is_same_machine(const Preset &a, const Preset &b)
{
    if (a.name == b.name)
        return true;
    auto text = [](const Preset &preset, const char *key) {
        const auto *opt = preset.config.option<ConfigOptionString>(key);
        return opt == nullptr ? std::string() : opt->value;
    };
    const auto *type_a = a.config.option<ConfigOptionEnum<PrintHostType>>("host_type");
    const auto *type_b = b.config.option<ConfigOptionEnum<PrintHostType>>("host_type");
    return type_a != nullptr && type_b != nullptr && type_a->value == type_b->value && !text(a, "print_host").empty() &&
           text(a, "print_host") == text(b, "print_host") && text(a, "printhost_port") == text(b, "printhost_port") &&
           // One address can serve several printers, each with its own key or serial number.
           text(a, "printhost_apikey") == text(b, "printhost_apikey") &&
           text(a, "flashforge_serial_number") == text(b, "flashforge_serial_number");
}

bool uses_other_machines(const PresetBundle &bundle, const std::vector<PlatePresetOverride> &plates)
{
    const Preset &project = bundle.printers.get_edited_preset();
    return std::any_of(plates.begin(), plates.end(), [&](const PlatePresetOverride &plate) {
        if (plate.printer.empty())
            return false;
        const Preset *printer = find_plate_printer_preset(bundle, plate.printer);
        return printer == nullptr || !is_same_machine(*printer, project);
    });
}

PlateSendTarget find_plate_send_target(const PresetBundle &bundle, const std::vector<PlatePresetOverride> &plates)
{
    const Preset   &project = bundle.printers.get_edited_preset();
    PlateSendTarget target;
    for (const PlatePresetOverride &plate : plates) {
        const Preset *printer = plate.printer.empty() ? &project : find_plate_printer_preset(bundle, plate.printer);
        if (printer == nullptr)
            return { PlateSendStatus::PrinterNotFound, nullptr, plate.printer, false };
        if (target.printer == nullptr)
            target.printer = printer;
        else if (!is_same_machine(*target.printer, *printer))
            return { PlateSendStatus::DifferentPrinters, nullptr, printer->name, false };
    }
    if (target.printer == nullptr)
        target.printer = &project;
    target.name            = target.printer->name;
    target.project_machine = is_same_machine(*target.printer, project);
    if (target.project_machine)
        return target;

    const DynamicPrintConfig &config = target.printer->config;
    const auto               *model  = config.option<ConfigOptionString>("printer_model");
    const auto               *direct = config.option<ConfigOptionBool>("bbl_use_printhost");
    const auto               *host   = config.option<ConfigOptionString>("print_host");
    if (model != nullptr && is_bbl_printer_model(bundle, model->value) && (direct == nullptr || !direct->value))
        return { PlateSendStatus::BambuNetwork, nullptr, target.name, false };
    if (host == nullptr || host->value.empty())
        return { PlateSendStatus::NoConnection, nullptr, target.name, false };
    return target;
}

std::string plate_send_error(const PlateSendTarget &target)
{
    switch (target.status) {
    case PlateSendStatus::PrinterNotFound:
        return plate_preset_override_error(PlatePresetOverrideStatus::PrinterNotFound, { target.name, {} });
    case PlateSendStatus::NoConnection:
        // TRN %1% is the name of a printer preset assigned to a plate.
        return format(_u8L("Nothing was sent. This plate is for \"%1%\", which has no address. Set it in that printer's connection settings."), target.name);
    case PlateSendStatus::BambuNetwork:
        // TRN %1% is the name of a printer preset assigned to a plate.
        return format(_u8L("Nothing was sent. This plate is for \"%1%\". Select that printer in the sidebar to send to it."), target.name);
    case PlateSendStatus::DifferentPrinters:
        return _u8L("Nothing was sent. The plates are for different printers. Send them one at a time, or use \"Send plates...\" on the Farm tab.");
    case PlateSendStatus::Ok: break;
    }
    return {};
}

bool is_bbl_printer_model(const PresetBundle &bundle, const std::string &printer_model)
{
    if (printer_model.empty())
        return false;
    for (const auto &[vendor_name, vendor_profile] : bundle.vendors)
        for (const auto &model : vendor_profile.models)
            if (model.name == printer_model)
                return vendor_name == "BBL";
    return false;
}

} // namespace Slic3r
