#include "FavoritePresets.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

#include <wx/string.h>

#include "GUI.hpp"
#include "GUI_App.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"

namespace Slic3r { namespace GUI {

static const char *favorites_key(Preset::Type type)
{
    return type == Preset::TYPE_PRINTER ? "favorite_printer_presets" : "favorite_filament_presets";
}

FavoritePresets load_favorite_presets(Preset::Type type)
{
    std::vector<std::string> names;
    if (!unescape_strings_cstyle(wxGetApp().app_config->get(favorites_key(type)), names))
        return {};
    return FavoritePresets(names.begin(), names.end());
}

void toggle_favorite_preset(Preset::Type type, const std::string &name)
{
    FavoritePresets favorites = load_favorite_presets(type);
    if (favorites.erase(name) == 0)
        favorites.insert(name);
    wxGetApp().app_config->set(favorites_key(type), escape_strings_cstyle(std::vector<std::string>(favorites.begin(), favorites.end())));
}

bool is_favorite_printer(const FavoritePresets &favorites, const Preset &printer)
{
    return favorites.count(printer.name) > 0 || (printer.is_system && favorites.count(printer.config.opt_string("printer_model")) > 0);
}

size_t move_favorites_first(const PrinterPresetCollection &printers, std::vector<std::string> &names)
{
    const FavoritePresets favorites = load_favorite_presets(Preset::TYPE_PRINTER);
    const auto            others    = std::stable_partition(names.begin(), names.end(), [&](const std::string &name) {
        const Preset *printer = printers.find_preset(name, false);
        return printer != nullptr && is_favorite_printer(favorites, *printer);
    });
    return size_t(others - names.begin());
}

wxString favorite_label(const std::string &name) { return from_u8("\xE2\x98\x85 " + name); }

}} // namespace Slic3r::GUI
