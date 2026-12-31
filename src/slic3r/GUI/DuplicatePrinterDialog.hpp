#pragma once

#include <string>

#include "GUI_Utils.hpp"

class Button;
class Label;
class TextInput;
class wxRect;
class wxWindow;

namespace Slic3r { namespace GUI {

// Asks for the name of a copy of the selected printer. See docs/HLSD/duplicate-printer.md.
class DuplicatePrinterDialog : public DPIDialog
{
public:
    DuplicatePrinterDialog(wxWindow *parent, const std::string &source_name, const std::string &suggested_name);

    std::string printer_name() const;

protected:
    void on_dpi_changed(const wxRect &suggested_rect) override;

private:
    void validate();

    ::Label     *m_description{nullptr};
    ::Label     *m_problem{nullptr};
    ::TextInput *m_name{nullptr};
    Button      *m_ok{nullptr};
};

}} // namespace Slic3r::GUI
