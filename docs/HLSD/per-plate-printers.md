# Per-plate printers - High Level Design

## Purpose and scope

A project normally slices every plate with the printer and process presets selected in the
sidebar. Per-plate printers let a plate name its own printer preset, and optionally its own
process preset, so one project can hold plates for different machines: a plate for a
256 x 256 mm printer next to a plate for a 180 x 180 mm one, each sliced with its own bed,
limits, start and end G-code and firmware flavor.

The plate's printer and process are chosen in the Plate Settings dialog ("Printer" and
"Process"). Choosing "Same as project printer" / "Same as project process" removes the
override. A plate with its own presets shows the plate settings icon as changed, and its
tooltip names the plate's printer.

Filaments, the project config (filament colours, flush volumes, ...) and the other plate
settings stay shared with the rest of the project.

## Data model

`PartPlate` holds a `PlatePresetOverride` (`libslic3r/PlatePresetOverride.hpp`): two preset
names, empty meaning "the project's". The plate's settings in `PartPlate::m_config` are not used
for it, because every key there must be a `PrintConfig` option, and a preset name is a project
reference rather than a print setting.

The override is saved in the plate's metadata in `Metadata/model_settings.config` as
`orca_printer_preset` and `orca_process_preset`, written only when set. Versions without the
feature ignore those keys and slice the plate with the project's presets. Only the names are
saved: a project that names a user preset the receiving machine does not have reports the
missing preset when that plate is sliced. The names are also part of the plate's undo/redo
snapshot.

## Slicing

`BackgroundSlicingProcess::apply()` already layers the plate's own settings over the project's
full config (`PresetBundle::full_config()`). The override is applied at the same point, before
the plate settings, by `apply_plate_preset_override()`:

- the process preset's `print_options()` are copied over, except keys that are printer,
  filament or project keys;
- the printer preset's `printer_options()` are copied over, except project keys;
- `print_settings_id` / `printer_settings_id` name the plate's presets.

This mirrors the precedence of `PresetBundle::full_fff_config()` (process < filament < printer
< project), so a plate with its own presets gets the config the project would get with those
presets selected, for the keys a preset owns.

The full config's per-filament and per-extruder vectors are sized and resolved for the
project's printer, so the plate's printer must be an FFF printer with the same number of
extruders and, for a multi-extruder printer, the same extruder variants. The Plate Settings
dialog only offers printers with the project's extruder count. When an override cannot be
applied (a missing preset, or a printer that no longer matches after the project's printer
changed), `apply()` keeps the project's config and remembers the reason, and
`BackgroundSlicingProcess::validate()` reports it as the plate's slicing error.

`Print::is_BBL_printer()` follows the printer the plate is sliced for.

## Sending

A plate goes to the machine of its own printer preset. `find_plate_send_target()` finds it, and
every way of sending from the plater asks it first. Two presets are one machine when they have the
same host type, address and key, as the nozzle sizes of one printer do.

- A single plate is uploaded through the connection of its printer preset. The dialog names that
  printer and its address.
- Nothing is sent, and the reason is shown, when the printer preset is missing or has no address,
  when the plate was not sliced for that printer, or when the plates sent together are for
  different machines. The Farm tab sends such plates, each to its own printer.
- The Device tab shows only the project's printer. While any plate is for another machine, the Farm
  tab takes its place, and whatever opens the Device tab opens Farm. Device returns when all plates
  are for the project's printer. A Bambu project printer keeps Device, which Farm cannot replace.

## Process settings of a plate

The sidebar shows the process settings of the selected plate. For a plate without an override
that is the project's process, edited as always. For a plate with one, `TabPrintPlateProcess`
takes the place of the project's tab: a header names the plate, its printer and its process, and
the pages show that process.

- A changed setting is kept with the plate (`PartPlate::process_edits()`), over its process preset,
  and is saved in the project file as `orca_process_edits`. The preset and the other plates do not
  change. `apply_plate_preset_override()` applies the edits after the process preset and before the
  printer preset, limited to process settings.
- The save button makes a process preset of them, which the plate then uses. Choosing another
  printer or process for the plate drops the edits, as they belong to the previous presets.
- A plate that names a printer but no process starts from the project's process, with its unsaved
  changes.
- Settings of objects, parts and layers are laid over the process settings of the selected plate.

A plate and its settings change in many ways, such as selection, undo and saving a preset, so
`ParamsPanel::sync_with_plate()` compares them when the app is idle.

## Plate layout

Each plate is drawn and checked with its own bed: `PartPlateList::refresh_plate_beds()`
resolves each plate's printer into a `PlateBed` (printable area, excluded areas, extruder areas,
printable height, clearances) and `shape_plate()` / `place_plate()` give the plate that shape
and size instead of the project's. Object containment, the "outside the plate" state,
arrangement of a single plate and the printable height checks read the plate's own bed.

Plates sit on a grid whose stride is the plate size plus a gap. With every plate on the
project's bed the stride is the project's plate size, exactly as without the feature. When a
plate has its own bed, the grid cell becomes the extents of every bed on the grid (the
project's included), so beds of different sizes or origins never overlap. Changing the cell
moves each plate, with its objects, to its new place; a bed that changes size re-centers the
plate's objects, as a printer change does.

As with the project's printer, only the selected plate shows its printer's 3D bed model and bed
picture. `PlateBed` names both files and the plate keeps its own `Bed3D`, which loads the model
when it is first drawn.

`refresh_plate_beds()` runs when a plate's presets change, when the project's bed changes
(from `set_shapes()`), after a project is loaded and after undo/redo. In the last two the
objects are already where the saved layout put them, so the plates are moved without them.

## Arranging

"Arrange all" moves objects between plates to fill as few as it can. A plate with presets of its
own is left out of that: its objects stay on it, as on another plate they would print on another
machine, and it takes none from the others. `ArrangeJob` arranges each such plate separately, with
its own bed, excluded areas and printer settings, and leaves an object that does not fit where it
was. Arranging one plate and "Fill bed" use the plate's own bed in the same way.

## Limitations

- Bambu's bed type textures belong to the project's printer, and are not drawn on a plate with its
  own printer.
- The Device tab, AMS mapping and the dialogs that send through a printer agent or the Bambu
  network use the project's printer. They refuse a plate that is for another machine.
- The command line ignores per-plate presets and slices every plate with the project's presets.
