#pragma once

#include <cstddef>
#include <set>
#include <string>
#include <vector>

#include <wx/string.h>

#include "libslic3r/Preset.hpp"

namespace Slic3r { namespace GUI {

// The printer and filament presets the user has marked as favorites, kept in the app config. They are
// listed first where a preset is chosen. A built-in printer is kept by its model, as the sidebar lists
// one entry for all its nozzle sizes, and a filament by the name the sidebar shows, which its presets for
// the various printers share. Any other printer is kept by its name.
using FavoritePresets = std::set<std::string>;

FavoritePresets load_favorite_presets(Preset::Type type);
// Adds the preset to the favorites, or removes it. `name` is what the preset is kept by.
void toggle_favorite_preset(Preset::Type type, const std::string &name);

bool is_favorite_printer(const FavoritePresets &favorites, const Preset &printer);

// Moves the favorites among the named printers to the front, and returns how many there are.
size_t move_favorites_first(const PrinterPresetCollection &printers, std::vector<std::string> &names);

// The name of a favorite, marked as one, for a list without icons.
wxString favorite_label(const std::string &name);

}} // namespace Slic3r::GUI
