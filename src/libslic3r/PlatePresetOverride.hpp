#pragma once

// Per-plate printer / process presets ("multi-printer plates").
//
// A project normally slices every plate with the printer and process presets selected in the
// sidebar. A plate may instead name its own printer preset, and optionally its own process
// preset, so that one project can hold plates for different machines. The plate is then laid
// out with that printer's bed and sliced with that printer's settings.
//
// The override is applied on top of the project's full config (PresetBundle::full_config()),
// exactly where the plate's own settings are applied today. Filaments, the project config and
// the plate settings stay shared with the rest of the project. Because the per-filament and
// per-extruder vectors in the full config are sized for the project's printer, an override
// printer must use the same printer technology and the same number of extruders (and, for
// multi-extruder printers, the same extruder variants) as the project's printer.

#include <string>
#include <vector>

namespace Slic3r {

class DynamicPrintConfig;
class Preset;
class PresetBundle;

struct PlatePresetOverride
{
    // Name of the printer preset the plate uses. Empty means "the project's printer".
    std::string printer;
    // Name of the process preset the plate uses. Empty means "the project's process".
    // A process override without a printer override is allowed.
    std::string process;

    bool empty() const { return printer.empty() && process.empty(); }
    bool operator==(const PlatePresetOverride &rhs) const { return printer == rhs.printer && process == rhs.process; }
    bool operator!=(const PlatePresetOverride &rhs) const { return !(*this == rhs); }
};

enum class PlatePresetOverrideStatus
{
    None,                   // the plate has no override
    Ok,                     // the override resolves and can be applied
    PrinterNotFound,        // no printer preset with that name
    ProcessNotFound,        // no process preset with that name
    TechnologyMismatch,     // the printer is not an FFF printer like the project's printer
    ExtruderCountMismatch,  // the printer has a different number of extruders
    ExtruderVariantMismatch // a multi-extruder printer with different extruder variants
};

// The printer preset a plate override names, or nullptr. The edited copy is returned for the
// currently selected printer, so unsaved edits are honoured.
const Preset *find_plate_printer_preset(const PresetBundle &bundle, const std::string &name);
// The process preset a plate override names, or nullptr.
const Preset *find_plate_process_preset(const PresetBundle &bundle, const std::string &name);

// Whether `override_` can be applied on top of `project_full_config`, the project's full config.
PlatePresetOverrideStatus check_plate_preset_override(const PresetBundle       &bundle,
                                                      const PlatePresetOverride &override_,
                                                      const DynamicPrintConfig &project_full_config);

// Overlays the override's printer and process settings onto `full_config`, the project's full
// config, and returns the check result. `full_config` is changed only when the result is Ok.
// Precedence follows PresetBundle::full_fff_config(): process < filament < printer < project, so
// project-level keys are never replaced and a process override does not replace filament or
// printer keys. `process_edits` holds the process settings changed for this plate only.
PlatePresetOverrideStatus apply_plate_preset_override(const PresetBundle       &bundle,
                                                      const PlatePresetOverride &override_,
                                                      DynamicPrintConfig       &full_config,
                                                      const DynamicPrintConfig *process_edits = nullptr);

// The process preset the plate's process settings start from: the one the plate names, or the
// project's with its unsaved edits. Null when the plate has no override, or names a missing process.
const Preset *plate_process_base(const PresetBundle &bundle, const PlatePresetOverride &override_);

// Names of the visible process presets that are compatible with `printer`.
std::vector<std::string> compatible_process_names(const PresetBundle &bundle, const Preset &printer);

// Writes the values in `edits` over `config`. An entry of a vector that is nil in `edits` is kept.
void apply_process_edits(DynamicPrintConfig &config, const DynamicPrintConfig &edits);

// The plate's process edits as text for the project file, empty without edits. Loading leaves out
// settings that are unknown to this version.
std::string        store_process_edits(const DynamicPrintConfig &edits);
DynamicPrintConfig load_process_edits(const std::string &text);

// A user-facing message for a failed check, naming the preset. Empty for None and Ok.
std::string plate_preset_override_error(PlatePresetOverrideStatus status, const PlatePresetOverride &override_);

// Where the G-code of a plate is sent: the machine of the plate's printer preset.
enum class PlateSendStatus
{
    Ok,
    PrinterNotFound,  // no printer preset with that name
    NoConnection,     // the printer preset has no address
    BambuNetwork,     // a Bambu Lab printer, which is not reached through a print host
    DifferentPrinters // the plates to send belong to different machines
};

struct PlateSendTarget
{
    PlateSendStatus status { PlateSendStatus::Ok };
    // The printer preset whose connection is used. Set when status is Ok.
    const Preset   *printer { nullptr };
    // The name of the preset a failure is about.
    std::string     name;
    // Whether this is the machine of the project's printer, the one the Device tab shows.
    bool            project_machine { true };
};

// Whether two printer presets are one machine: the same preset, or the same host type and address,
// as for presets of several nozzle sizes.
bool is_same_machine(const Preset &a, const Preset &b);

// Whether any of the plates is for another machine than the project's printer.
bool uses_other_machines(const PresetBundle &bundle, const std::vector<PlatePresetOverride> &plates);

// The machine for the plates sent together. The project's printer is not checked for a connection,
// as some of the ways to send to it do not use the one in its preset.
PlateSendTarget find_plate_send_target(const PresetBundle &bundle, const std::vector<PlatePresetOverride> &plates);

// A user-facing message for a target that cannot be sent to. Empty for Ok.
std::string plate_send_error(const PlateSendTarget &target);

// True when `printer_model` belongs to the BBL vendor bundle (see PresetBundle::is_bbl_vendor()).
bool is_bbl_printer_model(const PresetBundle &bundle, const std::string &printer_model);

} // namespace Slic3r
