#ifndef slic3r_FarmPage_hpp_
#define slic3r_FarmPage_hpp_

// The Farm tab: every Klipper printer that has a printer preset with a Moonraker host, and the
// project's plates with the printer each one goes to. See docs/HLSD/farm-tab.md.

#include <map>
#include <memory>
#include <string>
#include <vector>

#include <wx/panel.h>
#include <wx/string.h>
#include <wx/timer.h>

#include "slic3r/GUI/Lazy.hpp"
#include "slic3r/Utils/FarmPrinter.hpp"

class Button;
class Label;
class wxBoxSizer;
class wxScrolledWindow;
class wxWrapSizer;

namespace Slic3r { namespace GUI {

class FarmWorker;

class FarmPage : public wxPanel, public LazyInstance<FarmPage>
{
public:
    explicit FarmPage(wxWindow *parent);
    ~FarmPage() override;

    // Requests run only while the page is shown, a printer has work queued, or this computer watches the farm.
    bool Show(bool show = true) override;

private:
    struct Card;

    void reload_printers();
    void build_card(Card &card);
    void update_card(Card &card);
    void update_cards();
    void apply_options(); // the settings, to the workers
    void edit_alerts();

    std::string plates_signature() const;
    void        rebuild_plates();
    void        on_plate_printer(int plate_index, const std::string &printer_preset);
    void        on_plate_process(int plate_index, const std::string &process_preset);
    void        slice_all();
    void        send_plates();

    // The printer a plate is sliced for, and its farm printer when it has one.
    std::string        plate_printer_preset(int plate_index) const;
    const FarmPrinter *printer_with_preset(const std::string &preset) const;
    // The nozzle the user says is fitted, 0 when not set.
    double             fitted_nozzle(const std::string &printer_key) const;

    std::vector<std::unique_ptr<Card>> m_cards;
    wxScrolledWindow                  *m_scroll { nullptr };
    wxWrapSizer                       *m_cards_sizer { nullptr };
    wxPanel                           *m_plates_panel { nullptr };
    Label                             *m_empty_hint { nullptr };
    Label                             *m_watch_hint { nullptr };
    Button                            *m_alerts_btn { nullptr };
    Button                            *m_slice_btn { nullptr };
    Button                            *m_send_btn { nullptr };
    wxTimer                            m_timer;
    std::string                        m_plates_signature;
};

}} // namespace Slic3r::GUI

#endif
