# Favorite presets

Printer and filament presets can be marked as favorites with the star at the right of their row in the
sidebar's lists. Favorites are listed again at the top of the list, under their own header, so the few
presets in daily use do not have to be looked up among all of them.

- The favorites belong to the user, not to a project or a preset. They are kept in the app config
  (`favorite_printer_presets`, `favorite_filament_presets`), so nothing in presets or project files
  changes, and a name without a preset is only not listed.
- A built-in printer is kept by its model, as the list has one entry for all its nozzle sizes. A
  filament is kept by the name the list shows, which its presets for the various printers share, so a
  favorite filament stays one when the printer changes.
- `PlaterPresetComboBox` changes only the stars while its list is open and lists the favorites again
  just before the next opening, so rows never move under the cursor.
- The printer lists of the plate settings and the Farm tab put the favorites first, marked with a star.
