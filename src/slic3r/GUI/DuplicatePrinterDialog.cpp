#include "DuplicatePrinterDialog.hpp"

#include <boost/algorithm/string/trim.hpp>

#include <string>

#include <wx/colour.h>
#include <wx/defs.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/sizer.h>
#include <wx/string.h>
#include <wx/textctrl.h>
#include <wx/toplevel.h>

#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "SavePresetDialog.hpp"
#include "format.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/GUI/Widgets/Button.hpp"
#include "slic3r/GUI/Widgets/DialogButtons.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/GUI/Widgets/TextInput.hpp"

namespace Slic3r { namespace GUI {

static const int DIALOG_TEXT_WIDTH = 400;

DuplicatePrinterDialog::DuplicatePrinterDialog(wxWindow *parent, const std::string &source_name, const std::string &suggested_name)
    : DPIDialog(parent ? parent : static_cast<wxWindow *>(wxGetApp().mainframe), wxID_ANY, _L("Duplicate printer"), wxDefaultPosition,
                wxDefaultSize, wxCAPTION | wxCLOSE_BOX)
{
    SetBackgroundColour(*wxWHITE);
    SetFont(::Label::Body_14);

    auto *sizer = new wxBoxSizer(wxVERTICAL);

    m_description = new ::Label(this, ::Label::Body_14,
                                // TRN %1% is the name of a printer preset.
                                format_wxstr(_L("This copies \"%1%\" with every nozzle size, its processes and the printer-specific filaments "
                                                "that you have turned on. The copy no longer follows the built-in profile."),
                                             source_name));
    m_description->Wrap(FromDIP(DIALOG_TEXT_WIDTH));
    sizer->Add(m_description, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(16));

    auto *name_label = new ::Label(this, ::Label::Body_14, _L("Name of the new printer"));
    sizer->Add(name_label, 0, wxLEFT | wxRIGHT | wxTOP, FromDIP(16));

    m_name = new ::TextInput(this, from_u8(suggested_name), "", "", wxDefaultPosition, wxSize(FromDIP(DIALOG_TEXT_WIDTH), FromDIP(28)),
                             wxTE_PROCESS_ENTER);
    sizer->Add(m_name, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(16));

    m_problem = new ::Label(this, ::Label::Body_13, wxEmptyString);
    m_problem->SetForegroundColour(wxColour("#E14747"));
    sizer->Add(m_problem, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(16));

    auto *buttons = new DialogButtons(this, {"OK", "Cancel"});
    m_ok          = buttons->GetOK();
    m_ok->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { EndModal(wxID_OK); });
    buttons->GetCANCEL()->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { EndModal(wxID_CANCEL); });
    sizer->Add(buttons, 0, wxEXPAND);

    m_name->GetTextCtrl()->Bind(wxEVT_TEXT, [this](wxCommandEvent &e) {
        validate();
        e.Skip();
    });
    m_name->Bind(wxEVT_TEXT_ENTER, [this](wxCommandEvent &) {
        if (m_ok->IsEnabled())
            EndModal(wxID_OK);
    });

    SetSizerAndFit(sizer);
    CenterOnParent();
    wxGetApp().UpdateDlgDarkUI(this);
    validate();

    m_name->GetTextCtrl()->SetFocus();
    m_name->GetTextCtrl()->SelectAll();
}

std::string DuplicatePrinterDialog::printer_name() const { return boost::trim_copy(into_u8(m_name->GetTextCtrl()->GetValue())); }

void DuplicatePrinterDialog::validate()
{
    // Characters that separate names in lists of presets, or a preset from its printer.
    static const char *separators = "@;,";

    const std::string name = printer_name();
    wxString          problem;
    bool              valid = check_preset_name(wxGetApp().preset_bundle->printers, name, problem) == PresetNameStatus::Valid;
    if (valid && name.find_first_of(separators) != std::string::npos) {
        valid   = false;
        problem = format_wxstr(_L("The name can't contain any of these characters: %1%"), separators);
    } else if (!valid && wxGetApp().preset_bundle->printers.find_preset(name, false) != nullptr)
        problem = _L("A printer with this name already exists.");

    m_ok->Enable(valid);
    m_problem->SetLabel(valid ? wxString() : problem);
    m_problem->Wrap(FromDIP(DIALOG_TEXT_WIDTH));
    m_problem->Show(!valid);
    GetSizer()->SetSizeHints(this);
    Layout();
}

void DuplicatePrinterDialog::on_dpi_changed(const wxRect &)
{
    m_description->Wrap(-1);
    m_description->Wrap(FromDIP(DIALOG_TEXT_WIDTH));
    m_name->SetMinSize(wxSize(FromDIP(DIALOG_TEXT_WIDTH), FromDIP(28)));
    m_name->Rescale();
    validate();
    Refresh();
}

}} // namespace Slic3r::GUI
