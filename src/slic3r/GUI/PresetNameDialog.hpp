#pragma once

#include <functional>
#include <string>

#include <wx/string.h>

#include "GUI_Utils.hpp"

class Button;
class Label;
class TextInput;
class wxRect;
class wxWindow;

namespace Slic3r { namespace GUI {

// Asks for the name of a preset to create, such as the copy of a printer.
class PresetNameDialog : public DPIDialog
{
public:
    // Returns why a name cannot be used, or an empty string when it can.
    using Validator = std::function<wxString(const std::string &name)>;

    PresetNameDialog(wxWindow *parent, const wxString &title, const wxString &description, const wxString &name_label,
                     const std::string &suggested_name, Validator validator);

    std::string preset_name() const;

protected:
    void on_dpi_changed(const wxRect &suggested_rect) override;

private:
    Validator    m_validator;
    void validate();

    ::Label     *m_description{nullptr};
    ::Label     *m_problem{nullptr};
    ::TextInput *m_name{nullptr};
    Button      *m_ok{nullptr};
};

}} // namespace Slic3r::GUI
