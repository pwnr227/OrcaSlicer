#include "PresetNameDialog.hpp"

#include <boost/algorithm/string/trim.hpp>

#include <string>
#include <utility>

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
#include "MainFrame.hpp"
#include "slic3r/GUI/Widgets/Button.hpp"
#include "slic3r/GUI/Widgets/DialogButtons.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/GUI/Widgets/TextInput.hpp"

namespace Slic3r { namespace GUI {

static const int DIALOG_TEXT_WIDTH = 400;

PresetNameDialog::PresetNameDialog(wxWindow *parent, const wxString &title, const wxString &description, const wxString &name_label,
                                   const std::string &suggested_name, Validator validator)
    : DPIDialog(parent ? parent : static_cast<wxWindow *>(wxGetApp().mainframe), wxID_ANY, title, wxDefaultPosition,
                wxDefaultSize, wxCAPTION | wxCLOSE_BOX)
    , m_validator(std::move(validator))
{
    SetBackgroundColour(*wxWHITE);
    SetFont(::Label::Body_14);

    auto *sizer = new wxBoxSizer(wxVERTICAL);

    m_description = new ::Label(this, ::Label::Body_14, description);
    m_description->Wrap(FromDIP(DIALOG_TEXT_WIDTH));
    sizer->Add(m_description, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(16));

    sizer->Add(new ::Label(this, ::Label::Body_14, name_label), 0, wxLEFT | wxRIGHT | wxTOP, FromDIP(16));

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

std::string PresetNameDialog::preset_name() const { return boost::trim_copy(into_u8(m_name->GetTextCtrl()->GetValue())); }

void PresetNameDialog::validate()
{
    const wxString problem = m_validator(preset_name());
    const bool     valid   = problem.empty();

    m_ok->Enable(valid);
    m_problem->SetLabel(problem);
    m_problem->Wrap(FromDIP(DIALOG_TEXT_WIDTH));
    m_problem->Show(!valid);
    GetSizer()->SetSizeHints(this);
    Layout();
}

void PresetNameDialog::on_dpi_changed(const wxRect &)
{
    m_description->Wrap(-1);
    m_description->Wrap(FromDIP(DIALOG_TEXT_WIDTH));
    m_name->SetMinSize(wxSize(FromDIP(DIALOG_TEXT_WIDTH), FromDIP(28)));
    m_name->Rescale();
    validate();
    Refresh();
}

}} // namespace Slic3r::GUI
