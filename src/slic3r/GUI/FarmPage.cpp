#include "FarmPage.hpp"
#include "FavoritePresets.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <set>
#include <thread>

#include <boost/algorithm/string.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>

#include <wx/checkbox.h>
#include <wx/dcmemory.h>
#include <wx/image.h>
#include <wx/mstream.h>
#include <wx/scrolwin.h>
#include <wx/sizer.h>
#include <wx/statbmp.h>
#include <wx/utils.h>
#include <wx/wrapsizer.h>
#include <wx/wupdlock.h>

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/PlatePresetOverride.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GLToolbar.hpp"
#include "slic3r/GUI/GUI_Utils.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/MsgDialog.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/PostProcessor.hpp"
#include "slic3r/GUI/Widgets/Button.hpp"
#include "slic3r/GUI/Widgets/ComboBox.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/GUI/Widgets/ProgressBar.hpp"
#include "slic3r/GUI/Widgets/TextInput.hpp"
#include "slic3r/GUI/format.hpp"
#include "slic3r/Utils/ASCIIFolding.hpp"
#include "slic3r/Utils/FarmWatch.hpp"
#include "slic3r/Utils/Http.hpp"
#include "slic3r/Utils/Moonraker.hpp"

namespace fs = boost::filesystem;

namespace Slic3r { namespace GUI {

namespace {

constexpr auto POLL_INTERVAL   = std::chrono::seconds(3);
constexpr auto CAMERA_INTERVAL = std::chrono::seconds(6);
constexpr auto ALERT_RETRY     = std::chrono::seconds(60);
constexpr int  ALERT_TRIES     = 10;
constexpr int  CARD_WIDTH      = 340;
constexpr int  CAMERA_HEIGHT   = 191;
constexpr int  HIDDEN_RELOAD_MS = 60000;

const char *const CONFIG_NOZZLE   = "farm_nozzle";   // printer key -> fitted nozzle size
const char *const CONFIG_BED_TYPE = "farm_bed_type"; // printer key -> BedType number
const char *const CONFIG_SPAGHETTI  = "farm_find_spaghetti";  // printer key -> "1" when on
const char *const CONFIG_LOOSE_PART = "farm_find_loose_part"; // printer key -> "1" when on
// Section "farm": watch and send alerts from this computer.
const char *const CONFIG_FARM  = "farm";
const char *const KEY_WATCH    = "watch";
const char *const KEY_PAUSE    = "pause_on_failure";
const char *const KEY_WEBHOOK  = "discord_webhook";

constexpr int COLOR_GOOD = 0x009688, COLOR_NOTICE = 0xF0A020, COLOR_BAD = 0xD01B1B;

bool config_on(const char *section, const std::string &key) { return wxGetApp().app_config->get(section, key) == "1"; }
bool farm_watching() { return config_on(CONFIG_FARM, KEY_WATCH); }

// An empty string when Discord took the message, else why not. The address is a secret: it is never logged.
std::string send_to_discord(const std::string &webhook, const FarmDiscordMessage &message, const std::atomic<bool> *stop = nullptr)
{
    if (!is_discord_webhook(webhook))
        return _u8L("This is not a Discord webhook address.");
    const std::string boundary = "----OrcaSlicerFarm7d9f3b1c5e";
    std::string       problem;
    Http              http = Http::post(webhook);
    http.header("Content-Type", "multipart/form-data; boundary=" + boundary)
        .set_post_body(discord_body(message, boundary))
        .timeout_connect(5)
        .timeout_max(20)
        .on_error([&](std::string, std::string error, unsigned status) { problem = status != 0 ? "HTTP " + std::to_string(status) : error; })
        .on_progress([stop](Http::Progress, bool &cancel) { cancel = stop != nullptr && *stop; })
        .perform_sync();
    return problem;
}

wxString failure_text(FarmDetection::Kind kind)
{
    return kind == FarmDetection::Kind::Detached ? _L("Possible loose part") : _L("Possible spaghetti");
}

wxString duration_text(double seconds)
{
    const int minutes = int(std::lround(seconds / 60.));
    return minutes >= 60 ? wxString::Format("%dh %02dm", minutes / 60, minutes % 60) : wxString::Format("%dm", minutes);
}

wxString state_text(const FarmStatus &st)
{
    if (!st.online)
        return _L("Offline");
    if (st.state == "printing")
        return _L("Printing");
    if (st.state == "paused")
        return _L("Paused");
    if (st.state == "complete")
        return _L("Print finished");
    if (st.state == "cancelled")
        return _L("Print cancelled");
    if (st.state == "error")
        return _L("Error");
    return _L("Idle");
}

} // namespace

// Everything that talks to one printer runs on this thread, one request at a time, so an unreachable
// printer delays only itself.
class FarmWorker
{
public:
    struct Upload
    {
        fs::path           source; // a private copy, removed after the upload
        std::string        name;
        bool               start { false };
        bool               post_process { false };
        DynamicPrintConfig config;    // the plate's, for the post-processing scripts
        DynamicPrintConfig host;      // the printer preset's
    };

    struct Options
    {
        bool        watch { false }; // also while the tab is hidden, and send alerts
        bool        spaghetti { false };
        bool        loose_part { false };
        bool        pause_on_failure { false };
        std::string webhook;
    };

    struct View
    {
        FarmStatus               status;
        bool                     polled { false };
        std::string              snapshot;
        unsigned                 snapshot_id { 0 };
        int                      upload_percent { -1 }; // -1 when nothing is being sent
        std::string              upload_name;
        int                      waiting { 0 }; // tasks not started yet
        std::vector<std::string> ready;         // files sent and waiting for Start
        wxString                 note;          // the last failure
        wxString                 suspect;       // what looks wrong with the print, until answered
    };

    FarmWorker(FarmPrinter printer, std::function<void()> changed)
        : m_printer(std::move(printer)), m_changed(std::move(changed)), m_thread([this] { run(); })
    {}

    ~FarmWorker()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_stop = true;
        }
        m_wake.notify_all();
        m_thread.join();
        for (const Task &task : m_tasks)
            if (task.upload)
                remove_file(task.upload->source);
    }

    View view() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        View out    = m_view;
        out.waiting = int(m_tasks.size());
        return out;
    }

    void set_shown(bool shown)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_shown = shown;
        }
        m_wake.notify_all();
    }

    void set_options(Options options)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_options = std::move(options);
        }
        m_wake.notify_all();
    }

    // action: "pause", "resume", "cancel", or "keep" for a false alarm
    void control(const std::string &action) { push({ action, {}, {} }); }
    void start(const std::string &file) { push({ "start", file, {} }); }
    void forget(const std::string &file)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        remove_ready(file);
    }
    void upload(Upload job) { push({ "upload", job.name, std::make_shared<Upload>(std::move(job)) }); }

private:
    struct Task
    {
        std::string             kind;
        std::string             file;
        std::shared_ptr<Upload> upload;
    };

    struct Alert
    {
        FarmDiscordMessage                    message;
        int                                   tries { 0 };
        std::chrono::steady_clock::time_point next_try {};
    };

    struct Reply
    {
        bool        ok { false };
        std::string body;
        std::string error;
    };

    static void remove_file(const fs::path &path)
    {
        boost::system::error_code ec;
        fs::remove(path, ec);
    }

    void push(Task task)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_view.note.clear();
            m_tasks.push_back(std::move(task));
        }
        m_wake.notify_all();
        m_changed();
    }

    void remove_ready(const std::string &file) // m_mutex held
    {
        auto &ready = m_view.ready;
        ready.erase(std::remove(ready.begin(), ready.end(), file), ready.end());
    }

    void run()
    {
        auto next_poll = std::chrono::steady_clock::now();
        for (;;) {
            std::optional<Task> task;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                while (!m_stop && m_tasks.empty() &&
                       !((m_shown || m_options.watch) && std::chrono::steady_clock::now() >= next_poll)) {
                    if (m_shown || m_options.watch)
                        m_wake.wait_until(lock, next_poll);
                    else
                        m_wake.wait(lock);
                }
                if (m_stop)
                    return;
                if (!m_tasks.empty()) {
                    task = std::move(m_tasks.front());
                    m_tasks.pop_front();
                }
            }
            try {
                if (task)
                    perform(*task);
                poll();
                send_alerts();
            } catch (const std::exception &ex) {
                set_note(from_u8(ex.what()));
            }
            next_poll = std::chrono::steady_clock::now() + POLL_INTERVAL;
            if (!m_stop)
                m_changed();
        }
    }

    Reply request(Http http, bool with_key = true)
    {
        Reply out;
        if (with_key && !m_printer.api_key.empty())
            http.header("X-Api-Key", m_printer.api_key);
        if (with_key && !m_printer.ca_file.empty())
            http.ca_file(m_printer.ca_file);
        http.timeout_connect(3)
            .timeout_max(15)
            .on_complete([&](std::string body, unsigned) {
                out.ok   = true;
                out.body = std::move(body);
            })
            .on_error([&](std::string body, std::string error, unsigned status) {
                // Moonraker explains itself in {"error":{"message":...}}.
                const auto reply = nlohmann::json::parse(body, nullptr, false);
                if (reply.is_object() && reply.contains("error") && reply["error"].is_object() &&
                    reply["error"].contains("message") && reply["error"]["message"].is_string())
                    out.error = reply["error"]["message"].get<std::string>();
                else
                    out.error = !error.empty() ? error : "HTTP " + std::to_string(status);
            })
            .on_progress([this](Http::Progress, bool &cancel) { cancel = m_stop; })
            .perform_sync();
        return out;
    }

    Reply post(const std::string &path, const std::string &body = "{}")
    {
        Http http = Http::post(m_printer.api_url + path);
        http.header("Content-Type", "application/json").set_post_body(body);
        return request(std::move(http));
    }

    FarmStatus read_status()
    {
        const Reply reply = request(Http::get(m_printer.api_url + FARM_STATUS_QUERY));
        FarmStatus  st;
        if (reply.ok)
            st = parse_farm_status(reply.body);
        else
            st.message = reply.error;
        return st;
    }

    Options options() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_options;
    }

    // The camera's picture now, or empty.
    std::string read_picture()
    {
        if (!m_camera) {
            const Reply cams = request(Http::get(m_printer.api_url + "/server/webcams/list"));
            if (!cams.ok)
                return {};
            m_camera = parse_farm_camera(cams.body, m_printer.web_url);
        }
        if (m_camera->empty())
            return {};
        // No key: the camera may be another server.
        Reply image = request(Http::get(*m_camera), false);
        return image.ok ? std::move(image.body) : std::string();
    }

    void poll()
    {
        const auto       now  = std::chrono::steady_clock::now();
        const Options    opts = options();
        const FarmStatus st   = read_status();
        const auto       news = m_watch.update(st, now);
        bool             shown;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_view.status = st;
            m_view.polled = true;
            shown         = m_shown;
            if (!m_watch.failed())
                m_view.suspect.clear();
        }
        if (!st.online) {
            m_camera.reset(); // ask again once it is back
            return;
        }
        if (opts.watch && news != FarmPrintWatch::News::None)
            report(news, st, opts);

        const bool judge = opts.watch && m_watch.wants_picture(opts.loose_part, opts.spaghetti, now);
        if (m_stop || !(judge || (shown && now >= m_next_camera)))
            return;
        m_next_camera       = now + CAMERA_INTERVAL;
        std::string picture = read_picture();
        if (picture.empty())
            return;
        if (judge)
            judge_picture(picture, st, opts, now);
        std::lock_guard<std::mutex> lock(m_mutex);
        m_view.snapshot = std::move(picture);
        ++m_view.snapshot_id;
    }

    void judge_picture(const std::string &picture, const FarmStatus &st, const Options &opts, FarmPrintWatch::Time now)
    {
        const auto found = m_watch.judge(FarmDetector::decode(picture), opts.loose_part, opts.spaghetti, now);
        if (found.event == FarmFailureWatch::Event::None)
            return;
        const wxString what = failure_text(found.kind);
        BOOST_LOG_TRIVIAL(warning) << "Farm: " << m_printer.name << ": " << into_u8(what) << ", score " << found.score;
        if (found.event != FarmFailureWatch::Event::Failure)
            return;
        wxString outcome = _L("It is still printing.");
        if (opts.pause_on_failure) {
            m_watch.expect_pause(now);
            const Reply reply = post("/printer/print/pause");
            outcome           = reply.ok ? _L("The print was paused.") : format_wxstr(_L("The printer refused to pause: %1%"), reply.error);
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_view.suspect = what;
        }
        alert(format_wxstr(_L("%1% on %2%"), what, m_printer.name), print_text(st) + "\n" + outcome, COLOR_BAD, opts, picture);
    }

    // "part.gcode, 45%, layer 12/80"
    static wxString print_text(const FarmStatus &st)
    {
        wxString out = from_u8(st.filename) + wxString::Format(", %d%%", int(std::lround(st.progress * 100.)));
        if (st.total_layers > 0)
            out += ", " + format_wxstr(_L("layer %1%/%2%"), st.layer, st.total_layers);
        return out;
    }

    void report(FarmPrintWatch::News news, const FarmStatus &st, const Options &opts)
    {
        using News = FarmPrintWatch::News;
        wxString title;
        wxString text = from_u8(m_watch.file()) + ", " + duration_text(m_watch.seconds());
        int      color = COLOR_NOTICE;
        switch (news) {
        case News::Finished:
            title = _L("Print finished on %1%");
            color = COLOR_GOOD;
            break;
        case News::Cancelled: title = _L("Print cancelled on %1%"); break;
        case News::Failed:
            title = _L("Print failed on %1%");
            color = COLOR_BAD;
            break;
        case News::Paused:
            title = _L("Print paused on %1%");
            text  = print_text(st);
            break;
        default: title = _L("Print ended on %1%"); break;
        }
        if ((news == News::Failed || news == News::Paused) && !st.message.empty())
            text += "\n" + from_u8(st.message);
        if (news == News::Paused)
            if (const Reply console = request(Http::get(m_printer.api_url + "/server/gcode_store?count=40")); console.ok)
                for (const std::string &line : parse_farm_console(console.body))
                    text += "\n> " + from_u8(line);
        alert(format_wxstr(title, m_printer.name), text, color, opts, read_picture());
    }

    void alert(const wxString &title, const wxString &text, int color, const Options &opts, std::string picture)
    {
        if (!opts.webhook.empty())
            m_alerts.push_back({ { into_u8(title), into_u8(text), m_printer.web_url, color, std::move(picture) } });
    }

    // A message that did not get through is tried again for a while.
    void send_alerts()
    {
        const auto now = std::chrono::steady_clock::now();
        if (m_alerts.empty() || m_stop || now < m_alerts.front().next_try)
            return;
        Alert            &first = m_alerts.front();
        const std::string problem = send_to_discord(options().webhook, first.message, &m_stop);
        if (!problem.empty() && ++first.tries < ALERT_TRIES) {
            first.next_try = now + ALERT_RETRY;
            return;
        }
        if (!problem.empty())
            set_note(format_wxstr(_L("The Discord alert was not sent: %1%"), problem));
        m_alerts.pop_front();
    }

    void set_note(const wxString &note)
    {
        BOOST_LOG_TRIVIAL(warning) << "Farm: " << m_printer.name << ": " << into_u8(note);
        std::lock_guard<std::mutex> lock(m_mutex);
        m_view.note = note;
    }

    void perform(const Task &task)
    {
        if (task.kind == "upload")
            perform_upload(*task.upload);
        else if (task.kind == "start")
            perform_start(task.file);
        else if (task.kind == "keep")
            m_watch.keep_printing(std::chrono::steady_clock::now());
        else if (task.kind == "pause") {
            m_watch.expect_pause(std::chrono::steady_clock::now());
            if (const Reply reply = post("/printer/print/pause"); !reply.ok) {
                m_watch.pause_refused();
                set_note(format_wxstr(_L("The printer refused: %1%"), reply.error));
            }
        } else if (const Reply reply = post("/printer/print/" + task.kind); !reply.ok)
            set_note(format_wxstr(_L("The printer refused: %1%"), reply.error));
    }

    void perform_start(const std::string &file)
    {
        // Asked now, not from the last poll: something else may have started a print meanwhile.
        const FarmStatus st = read_status();
        if (!st.can_start()) {
            set_note(format_wxstr(_L("Not started, the printer is not ready: %1%"), st.online ? state_text(st) : from_u8(st.message)));
            return;
        }
        // The user has just said that the bed is empty.
        if (const Options opts = options(); opts.watch && opts.loose_part)
            m_watch.set_empty_bed(FarmDetector::decode(read_picture()), file);
        const Reply reply = post("/printer/print/start", nlohmann::json{ { "filename", file } }.dump());
        if (!reply.ok) {
            set_note(format_wxstr(_L("The print did not start: %1%"), reply.error));
            return;
        }
        BOOST_LOG_TRIVIAL(info) << "Farm: started " << file << " on " << m_printer.name;
        std::lock_guard<std::mutex> lock(m_mutex);
        remove_ready(file);
    }

    void perform_upload(Upload &job)
    {
        struct Cleanup
        {
            FarmWorker &self;
            fs::path    path;
            ~Cleanup()
            {
                remove_file(path);
                std::lock_guard<std::mutex> lock(self.m_mutex);
                self.m_view.upload_percent = -1;
            }
        } cleanup { *this, job.source };

        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_view.upload_percent = 0;
            m_view.upload_name    = job.name;
        }
        m_changed();

        if (job.post_process) {
            std::string source = job.source.string();
            std::string name   = job.name;
            if (run_post_process_scripts(source, false, "Moonraker", name, job.config))
                job.name = name;
        }

        PrintHostUpload data;
        data.source_path = job.source;
        data.upload_path = job.name;
        wxString  error;
        const bool sent = Moonraker(&job.host).upload(
            std::move(data),
            [this](Http::Progress progress, bool &cancel) {
                cancel            = m_stop;
                const int percent = progress.ultotal > 0 ? int(100. * progress.ulnow / progress.ultotal) : 0;
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    if (m_view.upload_percent == percent)
                        return;
                    m_view.upload_percent = percent;
                }
                if (!m_stop)
                    m_changed();
            },
            [&error](wxString message) { error = std::move(message); }, [](wxString, wxString) {});
        if (!sent) {
            set_note(format_wxstr(_L("%1% was not sent: %2%"), job.name, error));
            return;
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            remove_ready(job.name);
            m_view.ready.push_back(job.name);
        }
        if (job.start)
            perform_start(job.name);
    }

    const FarmPrinter                     m_printer;
    const std::function<void()>           m_changed;
    mutable std::mutex                    m_mutex;
    std::condition_variable               m_wake;
    std::deque<Task>                      m_tasks;
    View                                  m_view;
    Options                               m_options;
    bool                                  m_shown { false };
    std::atomic<bool>                     m_stop { false };
    // Used by the thread only.
    FarmPrintWatch                        m_watch;
    std::deque<Alert>                     m_alerts;
    std::optional<std::string>            m_camera;
    std::chrono::steady_clock::time_point m_next_camera {};
    std::thread                           m_thread; // last: starts when everything else is ready
};

struct FarmPage::Card
{
    FarmPrinter                 printer;
    std::unique_ptr<FarmWorker> worker;
    unsigned                    snapshot_id { 0 };

    wxPanel        *panel { nullptr };
    Label          *state { nullptr };
    wxStaticBitmap *camera { nullptr };
    Label          *file { nullptr };
    ProgressBar    *progress { nullptr };
    Label          *detail { nullptr };
    Label          *temps { nullptr };
    Label          *note { nullptr };
    Label          *ready { nullptr };
    Button         *pause { nullptr };
    Button         *cancel { nullptr };
    Button         *start { nullptr };
    std::vector<wxCheckBox *> checks; // work only while this computer watches
    Button         *keep { nullptr }; // in the place of start while something looks wrong
};

namespace {

// What to do with each plate, and the reminder to clear the beds.
class FarmSendDialog : public DPIDialog
{
public:
    enum Action { Skip, UploadOnly, UploadAndStart };

    struct Row
    {
        wxString plate, printer, note;
        bool     can_send { false };
        bool     can_start { false };
        Action   action { Skip };
    };

    FarmSendDialog(wxWindow *parent, std::vector<Row> rows)
        : DPIDialog(parent, wxID_ANY, _L("Send plates to their printers"), wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX)
        , m_rows(std::move(rows))
    {
        SetBackgroundColour(*wxWHITE);
        auto *grid = new wxFlexGridSizer(4, FromDIP(8), FromDIP(16));
        for (Row &row : m_rows) {
            grid->Add(new Label(this, Label::Body_14, row.plate), 0, wxALIGN_CENTER_VERTICAL);
            grid->Add(new Label(this, Label::Body_14, row.printer), 0, wxALIGN_CENTER_VERTICAL);
            auto *choice = new ComboBox(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(FromDIP(170), -1), 0, nullptr, wxCB_READONLY);
            choice->Append(_L("Do not send"));
            if (row.can_send)
                choice->Append(_L("Send only"));
            if (row.can_send && row.can_start)
                choice->Append(_L("Send and start"));
            choice->SetSelection(int(row.action));
            choice->Enable(row.can_send);
            choice->Bind(wxEVT_COMBOBOX, [this, choice, &row](wxCommandEvent &) {
                row.action = Action(std::max(0, choice->GetSelection()));
                update();
            });
            grid->Add(choice, 0, wxALIGN_CENTER_VERTICAL);
            auto *note = new Label(this, Label::Body_12, row.note);
            note->SetForegroundColour(wxColour("#D01B1B"));
            grid->Add(note, 0, wxALIGN_CENTER_VERTICAL);
        }

        m_clear = new wxCheckBox(this, wxID_ANY, _L("The beds of the printers that start now are empty"));
        m_clear->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent &) { update(); });

        auto *buttons = new wxBoxSizer(wxHORIZONTAL);
        auto *cancel  = new Button(this, _L("Cancel"));
        cancel->SetStyle(ButtonStyle::Regular, ButtonType::Choice);
        cancel->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { EndModal(wxID_CANCEL); });
        m_send = new Button(this, _L("Send"));
        m_send->SetStyle(ButtonStyle::Confirm, ButtonType::Choice);
        m_send->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { EndModal(wxID_OK); });
        buttons->AddStretchSpacer();
        buttons->Add(cancel, 0, wxRIGHT, FromDIP(10));
        buttons->Add(m_send);

        auto *sizer = new wxBoxSizer(wxVERTICAL);
        sizer->Add(grid, 1, wxEXPAND | wxALL, FromDIP(20));
        sizer->Add(m_clear, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(20));
        sizer->Add(buttons, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(20));
        SetSizerAndFit(sizer);
        update();
        CentreOnParent();
        wxGetApp().UpdateDlgDarkUI(this);
    }

    const std::vector<Row> &rows() const { return m_rows; }

protected:
    void on_dpi_changed(const wxRect &) override { Fit(); }

private:
    void update()
    {
        const bool any    = std::any_of(m_rows.begin(), m_rows.end(), [](const Row &r) { return r.action != Skip; });
        const bool starts = std::any_of(m_rows.begin(), m_rows.end(), [](const Row &r) { return r.action == UploadAndStart; });
        m_clear->Enable(starts);
        m_send->Enable(any && (!starts || m_clear->GetValue()));
    }

    std::vector<Row> m_rows;
    wxCheckBox      *m_clear { nullptr };
    Button          *m_send { nullptr };
};

// Whether this computer watches the printers, and where it sends what it sees.
class FarmAlertsDialog : public DPIDialog
{
public:
    explicit FarmAlertsDialog(wxWindow *parent)
        : DPIDialog(parent, wxID_ANY, _L("Farm alerts"), wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX)
    {
        SetBackgroundColour(*wxWHITE);
        const AppConfig &config = *wxGetApp().app_config;
        auto            *sizer  = new wxBoxSizer(wxVERTICAL);
        auto            *body   = new wxBoxSizer(wxVERTICAL);
        const int        gap    = FromDIP(20);

        m_watch = new wxCheckBox(this, wxID_ANY, _L("Watch the printers on this computer while OrcaSlicer is open"));
        m_watch->SetValue(farm_watching());
        body->Add(m_watch);
        body->Add(new Label(this, Label::Body_12, _L("Turn this on for one computer only, or every alert arrives twice.")), 0, wxTOP, gap / 4);

        body->Add(new Label(this, Label::Body_14, _L("Discord webhook address")), 0, wxTOP, gap);
        m_webhook = new TextInput(this, from_u8(config.get(CONFIG_FARM, KEY_WEBHOOK)), wxEmptyString, wxEmptyString, wxDefaultPosition,
                                  wxSize(FromDIP(460), -1));
        body->Add(m_webhook, 0, wxEXPAND | wxTOP, gap / 4);
        body->Add(new Label(this, Label::Body_12, _L("Sends a message when a print finishes, fails, is cancelled or pauses by itself.")), 0, wxTOP,
                  gap / 4);

        m_pause = new wxCheckBox(this, wxID_ANY, _L("Pause the print when a camera check finds a failure"));
        m_pause->SetValue(config_on(CONFIG_FARM, KEY_PAUSE));
        body->Add(m_pause, 0, wxTOP, gap);

        m_result = new Label(this, Label::Body_12, wxEmptyString, wxST_ELLIPSIZE_END | wxST_NO_AUTORESIZE, wxSize(FromDIP(460), -1));
        body->Add(m_result, 0, wxEXPAND | wxTOP, gap);

        auto *buttons = new wxBoxSizer(wxHORIZONTAL);
        auto  add     = [&](const wxString &text, ButtonStyle style, auto action) {
            auto *button = new Button(this, text);
            button->SetStyle(style, ButtonType::Choice);
            button->Bind(wxEVT_BUTTON, [action](wxCommandEvent &) { action(); });
            buttons->Add(button, 0, wxLEFT, FromDIP(10));
        };
        buttons->AddStretchSpacer();
        add(_L("Send a test"), ButtonStyle::Regular, [this] { test(); });
        add(_L("Cancel"), ButtonStyle::Regular, [this] { EndModal(wxID_CANCEL); });
        add(_L("Save"), ButtonStyle::Confirm, [this] { save(); });
        body->Add(buttons, 0, wxEXPAND | wxTOP, gap);
        sizer->Add(body, 1, wxEXPAND | wxALL, gap);
        SetSizerAndFit(sizer);
        CentreOnParent();
        wxGetApp().UpdateDlgDarkUI(this);
    }

protected:
    void on_dpi_changed(const wxRect &) override { Fit(); }

private:
    std::string webhook() const { return into_u8(m_webhook->GetTextCtrl()->GetValue().Strip(wxString::both)); }

    void test()
    {
        wxBusyCursor      busy;
        const std::string problem = send_to_discord(webhook(), { _u8L("Test alert"), _u8L("OrcaSlicer can send farm alerts here."), "", COLOR_GOOD, "" });
        m_result->SetLabel(problem.empty() ? _L("Sent. Check your Discord channel.") : format_wxstr(_L("Not sent: %1%"), problem));
    }

    void save()
    {
        if (const std::string url = webhook(); !url.empty() && !is_discord_webhook(url)) {
            m_result->SetLabel(_L("This is not a Discord webhook address."));
            return;
        }
        AppConfig &config = *wxGetApp().app_config;
        config.set(CONFIG_FARM, KEY_WATCH, m_watch->GetValue() ? "1" : "");
        config.set(CONFIG_FARM, KEY_PAUSE, m_pause->GetValue() ? "1" : "");
        config.set(CONFIG_FARM, KEY_WEBHOOK, webhook());
        EndModal(wxID_OK);
    }

    wxCheckBox *m_watch { nullptr };
    wxCheckBox *m_pause { nullptr };
    TextInput  *m_webhook { nullptr };
    Label      *m_result { nullptr };
};

Button *make_button(wxWindow *parent, const wxString &label, ButtonStyle style = ButtonStyle::Regular)
{
    auto *button = new Button(parent, label);
    button->SetStyle(style, ButtonType::Window);
    return button;
}

} // namespace

FarmPage::FarmPage(wxWindow *parent) : wxPanel(parent), m_timer(this)
{
    SetBackgroundColour(*wxWHITE);
    m_scroll = new wxScrolledWindow(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxVSCROLL);
    m_scroll->SetScrollRate(0, FromDIP(16));
    m_scroll->SetBackgroundColour(*wxWHITE);

    auto *content = new wxBoxSizer(wxVERTICAL);
    auto *printers_title = new wxBoxSizer(wxHORIZONTAL);
    printers_title->Add(new Label(m_scroll, Label::Head_16, _L("Printers")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(20));
    m_alerts_btn = make_button(m_scroll, _L("Alerts..."));
    m_alerts_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { edit_alerts(); });
    printers_title->Add(m_alerts_btn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(12));
    m_watch_hint = new Label(m_scroll, Label::Body_12, wxEmptyString);
    printers_title->Add(m_watch_hint, 0, wxALIGN_CENTER_VERTICAL);
    content->Add(printers_title, 0, wxALL, FromDIP(12));
    m_empty_hint = new Label(m_scroll, Label::Body_14,
                             _L("No Klipper printers yet. Edit a printer preset's connection, choose Moonraker as the host type and enter its address."));
    content->Add(m_empty_hint, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(12));
    m_cards_sizer = new wxWrapSizer(wxHORIZONTAL, wxREMOVE_LEADING_SPACES);
    content->Add(m_cards_sizer, 0, wxEXPAND | wxLEFT, FromDIP(4));

    auto *plates_title = new wxBoxSizer(wxHORIZONTAL);
    plates_title->Add(new Label(m_scroll, Label::Head_16, _L("Plates in this project")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(20));
    m_slice_btn = make_button(m_scroll, _L("Slice all plates"));
    m_slice_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { slice_all(); });
    m_send_btn = make_button(m_scroll, _L("Send plates..."), ButtonStyle::Confirm);
    m_send_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { send_plates(); });
    plates_title->Add(m_slice_btn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
    plates_title->Add(m_send_btn, 0, wxALIGN_CENTER_VERTICAL);
    content->Add(plates_title, 0, wxALL, FromDIP(12));

    m_plates_panel = new wxPanel(m_scroll);
    m_plates_panel->SetBackgroundColour(*wxWHITE);
    content->Add(m_plates_panel, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(12));
    m_scroll->SetSizer(content);

    auto *sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(m_scroll, 1, wxEXPAND);
    SetSizer(sizer);

    Bind(wxEVT_TIMER, [this](wxTimerEvent &) {
        if (!IsShown())
            reload_printers(); // presets may have changed since
        else if (plates_signature() != m_plates_signature)
            rebuild_plates();
    });
    if (farm_watching())
        CallAfter([this] {
            if (!IsShown()) {
                reload_printers();
                m_timer.Start(HIDDEN_RELOAD_MS);
            }
        });
}

FarmPage::~FarmPage()
{
    m_timer.Stop();
    // Joins the threads while the page can still take their events.
    m_cards.clear();
}

bool FarmPage::Show(bool show)
{
    const bool changed = wxPanel::Show(show);
    if (show) {
        reload_printers();
        rebuild_plates();
        m_timer.Start(1000);
    } else if (farm_watching())
        m_timer.Start(HIDDEN_RELOAD_MS);
    else
        m_timer.Stop();
    for (auto &card : m_cards)
        card->worker->set_shown(show);
    return changed;
}

double FarmPage::fitted_nozzle(const std::string &printer_key) const
{
    const std::string value = wxGetApp().app_config->get(CONFIG_NOZZLE, printer_key);
    return value.empty() ? 0. : string_to_double_decimal_point(value);
}

const FarmPrinter *FarmPage::printer_with_preset(const std::string &preset) const
{
    for (const auto &card : m_cards)
        if (card->printer.has_preset(preset))
            return &card->printer;
    return nullptr;
}

std::string FarmPage::plate_printer_preset(int plate_index) const
{
    PartPlate *plate = wxGetApp().plater()->get_partplate_list().get_plate(plate_index);
    if (plate != nullptr && plate->has_printer_override())
        return plate->preset_override().printer;
    return wxGetApp().preset_bundle->printers.get_selected_preset_name();
}

void FarmPage::reload_printers()
{
    std::vector<FarmPrinter> printers = collect_farm_printers(*wxGetApp().preset_bundle);

    auto same = [](const FarmPrinter &a, const FarmPrinter &b) {
        return a.key == b.key && a.name == b.name && a.api_url == b.api_url && a.web_url == b.web_url && a.api_key == b.api_key &&
               a.ca_file == b.ca_file && a.presets.size() == b.presets.size() &&
               std::equal(a.presets.begin(), a.presets.end(), b.presets.begin(),
                          [](const auto &x, const auto &y) { return x.preset == y.preset && x.nozzle == y.nozzle; });
    };
    const bool unchanged = printers.size() == m_cards.size() &&
                           std::equal(printers.begin(), printers.end(), m_cards.begin(),
                                      [&](const FarmPrinter &p, const std::unique_ptr<Card> &c) { return same(p, c->printer); });
    m_empty_hint->Show(printers.empty());
    if (!unchanged) {
        wxWindowUpdateLocker lock(m_scroll);
        // A printer that is still the same keeps its worker, with whatever it is sending.
        std::vector<std::unique_ptr<Card>> old = std::move(m_cards);
        m_cards.clear();
        for (auto &card : old)
            card->panel->Destroy();
        m_cards_sizer->Clear();
        for (FarmPrinter &printer : printers) {
            auto card = std::make_unique<Card>();
            for (auto &previous : old)
                if (previous->worker && previous->printer.api_url == printer.api_url && previous->printer.web_url == printer.web_url &&
                    previous->printer.api_key == printer.api_key && previous->printer.ca_file == printer.ca_file) {
                    card->worker = std::move(previous->worker);
                    break;
                }
            card->printer = std::move(printer);
            if (!card->worker)
                card->worker = std::make_unique<FarmWorker>(card->printer, [this] { CallAfter([this] { update_cards(); }); });
            build_card(*card);
            m_cards.push_back(std::move(card));
        }
    }
    apply_options();
    update_cards();
    m_scroll->FitInside();
    m_scroll->Layout();
}

void FarmPage::apply_options()
{
    const AppConfig &config = *wxGetApp().app_config;
    const bool       watch  = farm_watching();
    for (auto &card : m_cards) {
        const std::string &key = card->printer.key;
        card->worker->set_options({ watch, config_on(CONFIG_SPAGHETTI, key), config_on(CONFIG_LOOSE_PART, key), config_on(CONFIG_FARM, KEY_PAUSE),
                                    config.get(CONFIG_FARM, KEY_WEBHOOK) });
        for (wxCheckBox *box : card->checks)
            box->Enable(watch);
    }
    m_watch_hint->SetLabel(watch ? _L("This computer watches the printers while OrcaSlicer is open.") : wxString());
}

void FarmPage::edit_alerts()
{
    FarmAlertsDialog dlg(this);
    if (dlg.ShowModal() != wxID_OK)
        return;
    apply_options();
    m_scroll->Layout();
}

void FarmPage::build_card(Card &card)
{
    const std::string key    = card.printer.key;
    FarmWorker       *worker = card.worker.get(); // lives as long as the panel's buttons
    AppConfig        &config = *wxGetApp().app_config;

    card.panel = new wxPanel(m_scroll, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_SIMPLE);
    card.panel->SetBackgroundColour(*wxWHITE);
    auto *sizer = new wxBoxSizer(wxVERTICAL);
    const int gap = FromDIP(8);
    const wxSize wide(FromDIP(CARD_WIDTH), -1);

    auto *title = new wxBoxSizer(wxHORIZONTAL);
    title->Add(new Label(card.panel, Label::Head_14, from_u8(card.printer.name)), 1, wxALIGN_CENTER_VERTICAL);
    card.state = new Label(card.panel, Label::Body_13, _L("Connecting"));
    title->Add(card.state, 0, wxALIGN_CENTER_VERTICAL);
    sizer->Add(title, 0, wxEXPAND | wxALL, gap);

    wxBitmap blank(FromDIP(CARD_WIDTH), FromDIP(CAMERA_HEIGHT));
    {
        wxMemoryDC dc(blank);
        dc.SetBackground(wxBrush(wxColour("#3B4446")));
        dc.Clear();
    }
    card.camera = new wxStaticBitmap(card.panel, wxID_ANY, blank);
    sizer->Add(card.camera, 0, wxLEFT | wxRIGHT, gap);

    auto label = [&](const wxFont &font) {
        auto *l = new Label(card.panel, font, wxEmptyString, wxST_ELLIPSIZE_END | wxST_NO_AUTORESIZE, wide);
        l->SetMinSize(wide);
        sizer->Add(l, 0, wxLEFT | wxRIGHT | wxTOP, gap);
        return l;
    };
    card.file     = label(Label::Body_13);
    card.progress = new ProgressBar(card.panel, wxID_ANY, 100, wxDefaultPosition, wxSize(FromDIP(CARD_WIDTH), FromDIP(8)));
    sizer->Add(card.progress, 0, wxLEFT | wxRIGHT | wxTOP, gap);
    card.detail = label(Label::Body_12);
    card.temps  = label(Label::Body_12);
    card.ready  = label(Label::Body_12);
    card.note   = label(Label::Body_12);
    card.note->SetForegroundColour(wxColour("#D01B1B"));

    auto *buttons = new wxBoxSizer(wxHORIZONTAL);
    card.pause    = make_button(card.panel, _L("Pause"));
    card.pause->Bind(wxEVT_BUTTON, [worker](wxCommandEvent &) { worker->control(worker->view().status.paused() ? "resume" : "pause"); });
    card.cancel = make_button(card.panel, _L("Cancel print"), ButtonStyle::Alert);
    card.cancel->Bind(wxEVT_BUTTON, [this, worker, name = card.printer.name](wxCommandEvent &) {
        MessageDialog dlg(this, format_wxstr(_L("Cancel the print on %1%? It cannot be resumed."), name), _L("Cancel print"), wxYES_NO | wxICON_WARNING);
        if (dlg.ShowModal() == wxID_YES)
            worker->control("cancel");
    });
    card.start = make_button(card.panel, _L("Start next"), ButtonStyle::Confirm);
    card.start->Bind(wxEVT_BUTTON, [this, worker, name = card.printer.name](wxCommandEvent &) {
        const auto ready = worker->view().ready;
        if (ready.empty())
            return;
        MessageDialog dlg(this, format_wxstr(_L("Start %1% on %2%?\n\nMake sure the bed is empty."), ready.front(), name), _L("Start print"),
                          wxYES_NO | wxICON_QUESTION);
        if (dlg.ShowModal() == wxID_YES)
            worker->start(ready.front());
    });
    card.keep = make_button(card.panel, _L("Keep printing"), ButtonStyle::Confirm);
    card.keep->SetToolTip(_L("It is a false alarm. The print is not checked for 15 minutes."));
    card.keep->Bind(wxEVT_BUTTON, [worker](wxCommandEvent &) { worker->control("keep"); });
    card.keep->Hide();
    auto *open = make_button(card.panel, "Mainsail");
    open->SetToolTip(_L("Open this printer's own web page"));
    open->Bind(wxEVT_BUTTON, [url = card.printer.web_url](wxCommandEvent &) { wxLaunchDefaultBrowser(from_u8(url)); });
    for (Button *button : { card.pause, card.cancel, card.start, card.keep, open })
        buttons->Add(button, 0, wxRIGHT, FromDIP(6));
    sizer->Add(buttons, 0, wxALL, gap);

    // What is on the machine: the presets cannot know it.
    auto *setup  = new wxBoxSizer(wxHORIZONTAL);
    auto *nozzle = new ComboBox(card.panel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(FromDIP(90), -1), 0, nullptr, wxCB_READONLY);
    nozzle->Append(_L("Not set"));
    int                       selected = 0;
    const std::vector<double> sizes    = card.printer.nozzles();
    const double              fitted   = fitted_nozzle(key);
    for (double size : sizes) {
        nozzle->Append(from_u8(farm_nozzle_text(size)));
        if (std::abs(size - fitted) < 1e-6)
            selected = int(nozzle->GetCount()) - 1;
    }
    nozzle->SetSelection(selected);
    nozzle->Bind(wxEVT_COMBOBOX, [this, nozzle, sizes, key](wxCommandEvent &) {
        const int index = nozzle->GetSelection();
        wxGetApp().app_config->set(CONFIG_NOZZLE, key, index > 0 ? farm_nozzle_text(sizes[index - 1]) : std::string());
        CallAfter([this] { rebuild_plates(); });
    });

    auto *bed = new ComboBox(card.panel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(FromDIP(150), -1), 0, nullptr, wxCB_READONLY);
    bed->SetToolTip(_L("The plate type given to project plates you move to this printer"));
    bed->Append(_L("Not set"));
    for (const std::string &name : print_config_def.get("curr_bed_type")->enum_labels)
        bed->Append(_(from_u8(name)));
    const std::string saved_bed = config.get(CONFIG_BED_TYPE, key);
    bed->SetSelection(std::clamp(saved_bed.empty() ? 0 : std::atoi(saved_bed.c_str()), 0, int(btCount) - 1));
    bed->Bind(wxEVT_COMBOBOX, [bed, key](wxCommandEvent &) {
        const int index = std::max(0, bed->GetSelection());
        wxGetApp().app_config->set(CONFIG_BED_TYPE, key, index > 0 ? std::to_string(index) : std::string());
    });
    setup->Add(new Label(card.panel, Label::Body_12, _L("Nozzle")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(4));
    setup->Add(nozzle, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(12));
    setup->Add(new Label(card.panel, Label::Body_12, _L("Bed")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(4));
    setup->Add(bed, 0, wxALIGN_CENTER_VERTICAL);
    sizer->Add(setup, 0, wxLEFT | wxRIGHT | wxBOTTOM, gap);

    auto *checks = new wxBoxSizer(wxHORIZONTAL);
    checks->Add(new Label(card.panel, Label::Body_12, _L("Camera check")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
    auto add_check = [&](const wxString &text, const wxString &tip, const char *section) {
        auto *box = new wxCheckBox(card.panel, wxID_ANY, text);
        box->SetFont(Label::Body_12);
        box->SetToolTip(tip);
        box->SetValue(config_on(section, key));
        box->Bind(wxEVT_CHECKBOX, [this, box, section, key](wxCommandEvent &) {
            wxGetApp().app_config->set(section, key, box->GetValue() ? "1" : "");
            apply_options();
        });
        checks->Add(box, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(12));
        card.checks.push_back(box);
    };
    add_check(_L("Spaghetti"), _L("Look for strands next to the part. Needs a camera that sees the bed at the same place during the whole print."),
              CONFIG_SPAGHETTI);
    add_check(_L("Loose part"),
              _L("Look for a part that moved or came off. Works for prints started here, with a camera that sees the bed at the same place during the whole print."),
              CONFIG_LOOSE_PART);
    sizer->Add(checks, 0, wxLEFT | wxRIGHT | wxBOTTOM, gap);

    card.panel->SetSizerAndFit(sizer);
    m_cards_sizer->Add(card.panel, 0, wxALL, gap);
    wxGetApp().UpdateDarkUIWin(card.panel);
}

void FarmPage::update_cards()
{
    if (!IsShown())
        return;
    for (auto &card : m_cards)
        update_card(*card);
}

void FarmPage::update_card(Card &card)
{
    auto set = [](Label *label, wxString text) { // one line; Label skips a text it already shows
        text.Replace("\n", " ");
        label->SetLabel(text);
    };
    const FarmWorker::View view = card.worker->view();
    const FarmStatus      &st   = view.status;
    const bool             busy = st.printing() || st.paused();

    if (const wxString state = view.polled ? state_text(st) : _L("Connecting"); card.state->GetLabel() != state) {
        card.state->SetLabel(state);
        card.panel->Layout(); // the only label sized to its text
    }
    const bool     has_file = busy || st.state == "complete" || st.state == "cancelled";
    const wxString file     = from_u8(has_file ? st.filename : st.message);
    // Http's own errors are several lines of curl detail: that goes in the tooltip.
    set(card.file, !st.online && boost::starts_with(st.message, "curl:") ? _L("No answer from the printer") : file);
    if (card.file->GetToolTipText() != file)
        card.file->SetToolTip(file);
    card.progress->SetProgress(busy ? int(std::lround(st.progress * 100.)) : 0);

    wxString detail;
    if (busy) {
        detail = wxString::Format("%d%%", int(std::lround(st.progress * 100.)));
        if (st.total_layers > 0)
            detail += "  " + format_wxstr(_L("layer %1%/%2%"), st.layer, st.total_layers);
        if (const double left = st.seconds_left(); left >= 0)
            detail += "  " + format_wxstr(_L("about %1% left"), duration_text(left));
    }
    set(card.detail, detail);
    set(card.temps, st.online ? format_wxstr(_L("Nozzle %1% / %2%   Bed %3% / %4%"), int(std::lround(st.nozzle)), int(std::lround(st.nozzle_target)),
                                             int(std::lround(st.bed)), int(std::lround(st.bed_target))) :
                                wxString());

    wxString ready;
    if (view.upload_percent >= 0)
        ready = format_wxstr(_L("Sending %1%: %2%%%"), view.upload_name, view.upload_percent);
    else if (!view.ready.empty())
        ready = view.ready.size() == 1 ? format_wxstr(_L("Next: %1%"), view.ready.front()) :
                                         format_wxstr(_L("Next: %1% (and %2% more)"), view.ready.front(), view.ready.size() - 1);
    set(card.ready, ready);
    const wxString &note = view.suspect.empty() ? view.note : view.suspect;
    set(card.note, note);
    card.note->SetToolTip(note);

    if (const wxString label = st.paused() ? _L("Resume") : _L("Pause"); card.pause->GetLabel() != label)
        card.pause->SetLabel(label);
    card.pause->Enable(busy);
    card.cancel->Enable(busy);
    if (const bool suspect = !view.suspect.empty(); card.keep->IsShown() != suspect) {
        card.keep->Show(suspect);
        card.start->Show(!suspect);
        card.panel->Layout();
    }
    card.start->Enable(st.can_start() && !view.ready.empty() && view.upload_percent < 0 && view.waiting == 0);

    if (view.snapshot_id != card.snapshot_id) {
        card.snapshot_id = view.snapshot_id;
        wxMemoryInputStream stream(view.snapshot.data(), view.snapshot.size());
        wxLogNull           no_log; // a broken frame is not worth a message box
        wxImage             image;
        if (image.LoadFile(stream, wxBITMAP_TYPE_ANY) && image.IsOk()) {
            // Fit inside the card, on its background.
            const wxSize box(FromDIP(CARD_WIDTH), FromDIP(CAMERA_HEIGHT));
            const double scale = std::min(double(box.x) / image.GetWidth(), double(box.y) / image.GetHeight());
            const wxSize size(std::max(1, int(image.GetWidth() * scale)), std::max(1, int(image.GetHeight() * scale)));
            image.Rescale(size.x, size.y, wxIMAGE_QUALITY_BILINEAR);
            image.Resize(box, wxPoint((box.x - size.x) / 2, (box.y - size.y) / 2), 0x3B, 0x44, 0x46);
            card.camera->SetBitmap(wxBitmap(image));
        }
    }
}

std::string FarmPage::plates_signature() const
{
    PartPlateList &plates = wxGetApp().plater()->get_partplate_list();
    std::string    out    = wxGetApp().preset_bundle->printers.get_selected_preset_name() + "\n" +
                      wxGetApp().preset_bundle->prints.get_selected_preset_name();
    for (int i = 0; i < plates.get_plate_count(); ++i) {
        PartPlate *plate = plates.get_plate(i);
        out += "\n" + plate->get_plate_name() + "\t" + plate->preset_override().printer + "\t" + plate->preset_override().process + "\t" +
               (plate->empty() ? "e" : plate->is_slice_result_ready_for_print() ? "r" : plate->is_slice_result_valid() ? "x" : "n");
    }
    return out;
}

void FarmPage::rebuild_plates()
{
    m_plates_signature = plates_signature();
    wxWindowUpdateLocker lock(m_scroll);
    m_plates_panel->DestroyChildren();

    PresetBundle  &bundle = *wxGetApp().preset_bundle;
    PartPlateList &plates = wxGetApp().plater()->get_partplate_list();
    auto extruders = [](const Preset &printer) {
        const auto *nozzles = printer.config.option<ConfigOptionFloats>("nozzle_diameter");
        return nozzles != nullptr ? nozzles->size() : size_t(1);
    };
    const size_t project_extruders = extruders(bundle.printers.get_edited_preset());

    // The printers a plate can go to: with the fitted nozzle only, once that is known.
    std::vector<std::string> offered;
    for (const auto &card : m_cards) {
        const double fitted = fitted_nozzle(card->printer.key);
        for (const auto &p : card->printer.presets) {
            const Preset *preset = find_plate_printer_preset(bundle, p.preset);
            if (preset != nullptr && extruders(*preset) == project_extruders && (fitted <= 0. || std::abs(p.nozzle - fitted) < 1e-6))
                offered.push_back(p.preset);
        }
    }

    const size_t                favorite_count = move_favorites_first(bundle.printers, offered);
    const std::set<std::string> favorites(offered.begin(), offered.begin() + favorite_count);

    auto *grid = new wxFlexGridSizer(4, FromDIP(8), FromDIP(12));
    bool  any_sliced = false, any_objects = false;
    for (int i = 0; i < plates.get_plate_count(); ++i) {
        PartPlate                *plate    = plates.get_plate(i);
        const PlatePresetOverride override_ = plate->preset_override();

        wxString name = wxString::Format("%d", i + 1);
        if (!plate->get_plate_name().empty())
            name += "  " + from_u8(plate->get_plate_name());
        grid->Add(new Label(m_plates_panel, Label::Body_14, name), 0, wxALIGN_CENTER_VERTICAL);

        auto fill = [&](const wxString &project_label, std::vector<std::string> names, const std::string &current, int width) {
            if (!current.empty() && std::find(names.begin(), names.end(), current) == names.end())
                names.push_back(current);
            auto *choice = new ComboBox(m_plates_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(FromDIP(width), -1), 0, nullptr, wxCB_READONLY);
            choice->Append(project_label);
            int selection = 0;
            for (const std::string &n : names) {
                choice->Append(favorites.count(n) > 0 ? favorite_label(n) : from_u8(n));
                if (n == current)
                    selection = int(choice->GetCount()) - 1;
            }
            choice->SetSelection(selection);
            grid->Add(choice, 0, wxALIGN_CENTER_VERTICAL);
            return std::make_pair(choice, names);
        };

        auto [printer_choice, printer_names] =
            fill(format_wxstr(_L("Project: %1%"), bundle.printers.get_selected_preset_name()), offered, override_.printer, 330);
        // Rebuilt after the event: the handler's own control goes away.
        printer_choice->Bind(wxEVT_COMBOBOX, [this, i, choice = printer_choice, names = printer_names](wxCommandEvent &) {
            const int s = choice->GetSelection();
            CallAfter([this, i, name = s > 0 ? names[s - 1] : std::string()] { on_plate_printer(i, name); });
        });

        std::vector<std::string> processes;
        if (const Preset *printer = find_plate_printer_preset(bundle, plate_printer_preset(i))) {
            const PresetWithVendorProfile with_vendor = bundle.printers.get_preset_with_vendor_profile(*printer);
            for (const Preset &process : bundle.prints)
                if (process.is_visible && !process.is_default &&
                    is_compatible_with_printer(bundle.prints.get_preset_with_vendor_profile(process), with_vendor))
                    processes.push_back(process.name);
        }
        auto [process_choice, process_names] =
            fill(format_wxstr(_L("Project: %1%"), bundle.prints.get_selected_preset_name()), processes, override_.process, 330);
        process_choice->Bind(wxEVT_COMBOBOX, [this, i, choice = process_choice, names = process_names](wxCommandEvent &) {
            const int s = choice->GetSelection();
            CallAfter([this, i, name = s > 0 ? names[s - 1] : std::string()] { on_plate_process(i, name); });
        });

        const bool ready = plate->is_slice_result_ready_for_print();
        any_objects |= !plate->empty();
        any_sliced |= ready && !plate->empty();
        grid->Add(new Label(m_plates_panel, Label::Body_13,
                            plate->empty() ? _L("Empty") : ready ? _L("Sliced") : plate->is_slice_result_valid() ? _L("Sliced with errors") : _L("Not sliced")),
                  0, wxALIGN_CENTER_VERTICAL);
    }
    m_plates_panel->SetSizer(grid);
    m_slice_btn->Enable(any_objects);
    m_send_btn->Enable(any_sliced);
    wxGetApp().UpdateDarkUIWin(m_plates_panel);
    m_plates_panel->Layout();
    m_scroll->FitInside();
    m_scroll->Layout();
}

void FarmPage::on_plate_printer(int plate_index, const std::string &printer_preset)
{
    PartPlate *plate = wxGetApp().plater()->get_partplate_list().get_plate(plate_index);
    if (plate == nullptr)
        return;
    PresetBundle       &bundle = *wxGetApp().preset_bundle;
    PlatePresetOverride next;
    std::optional<BedType> bed;
    next.printer = printer_preset;
    if (!printer_preset.empty()) {
        // The project's process belongs to the project's printer, so name one that fits.
        const std::string current = plate->preset_override().process.empty() ? bundle.prints.get_selected_preset_name() : plate->preset_override().process;
        next.process = farm_process_for_printer(bundle, printer_preset, current);
        if (const FarmPrinter *printer = printer_with_preset(printer_preset))
            if (const int type = std::atoi(wxGetApp().app_config->get(CONFIG_BED_TYPE, printer->key).c_str()); type > 0 && type < int(btCount))
                bed = BedType(type);
    } else if (plate->has_printer_override())
        bed = btDefault;
    wxGetApp().plater()->set_plate_presets(plate_index, next, bed);
    rebuild_plates();
}

void FarmPage::on_plate_process(int plate_index, const std::string &process_preset)
{
    PartPlate *plate = wxGetApp().plater()->get_partplate_list().get_plate(plate_index);
    if (plate == nullptr)
        return;
    PlatePresetOverride next = plate->preset_override();
    next.process             = process_preset;
    wxGetApp().plater()->set_plate_presets(plate_index, next, std::nullopt);
    rebuild_plates();
}

void FarmPage::slice_all()
{
    wxPostEvent(wxGetApp().plater(), SimpleEvent(EVT_GLTOOLBAR_SLICE_ALL));
    wxGetApp().mainframe->request_select_tab(TAB_ID_PREVIEW);
}

void FarmPage::send_plates()
{
    Plater        *plater = wxGetApp().plater();
    PartPlateList &plates = plater->get_partplate_list();
    PresetBundle  &bundle = *wxGetApp().preset_bundle;

    std::vector<FarmSendDialog::Row> rows;
    std::vector<Card *>              targets;
    std::set<Card *>                 starting; // one print per printer
    for (int i = 0; i < plates.get_plate_count(); ++i) {
        PartPlate          *plate  = plates.get_plate(i);
        FarmSendDialog::Row row;
        Card               *target = nullptr;
        const std::string   preset = plate_printer_preset(i);
        row.plate                  = plate->get_plate_name().empty() ? format_wxstr(_L("Plate %1%"), i + 1) : from_u8(plate->get_plate_name());
        row.printer                = from_u8(preset);
        for (auto &card : m_cards)
            if (card->printer.has_preset(preset))
                target = card.get();

        if (plate->empty())
            row.note = _L("Empty");
        else if (target == nullptr)
            row.note = _L("Its printer has no Moonraker address");
        else if (!plate->is_slice_result_ready_for_print())
            row.note = _L("Not sliced");
        else {
            const FarmWorker::View view   = target->worker->view();
            const double           fitted = fitted_nozzle(target->printer.key), sliced = target->printer.nozzle_of(preset);
            row.can_send = true;
            row.action   = FarmSendDialog::UploadOnly;
            if (fitted <= 0.)
                row.note = _L("Set the fitted nozzle on the printer's card to start from here");
            else if (std::abs(fitted - sliced) > 1e-6) {
                row.note   = format_wxstr(_L("Sliced for a %1% nozzle, the printer has %2%"), farm_nozzle_text(sliced), farm_nozzle_text(fitted));
                row.action = FarmSendDialog::Skip;
            } else if (!view.status.online)
                row.note = _L("Offline");
            else if (!view.status.can_start())
                row.note = _L("Busy: start it from its card when the bed is empty");
            else if (!view.ready.empty() || view.waiting > 0 || view.upload_percent >= 0 || starting.count(target) != 0)
                row.note = _L("Waits behind another plate");
            else {
                row.can_start = true;
                row.action    = FarmSendDialog::UploadAndStart;
                starting.insert(target);
            }
        }
        rows.push_back(row);
        targets.push_back(target);
    }

    FarmSendDialog dlg(this, std::move(rows));
    if (dlg.ShowModal() != wxID_OK)
        return;

    std::set<std::string> used;
    wxString              errors;
    for (size_t i = 0; i < dlg.rows().size(); ++i) {
        const FarmSendDialog::Row &row   = dlg.rows()[i];
        PartPlate                 *plate = plates.get_plate(int(i));
        if (row.action == FarmSendDialog::Skip || targets[i] == nullptr || plate == nullptr)
            continue;
        try {
            Print *print = plate->fff_print();
            // The process preset's file name format, as for a single plate.
            std::string name = fs::path(print->output_filename(into_u8(plater->get_project_name()))).filename().string();
            name             = fold_utf8_to_ascii(print->print_statistics().finalize_output_path(name));
            for (char &c : name)
                if (std::string("\\/:*?\"<>|").find(c) != std::string::npos)
                    c = '_';
            if (!used.insert(targets[i]->printer.key + "/" + name).second) {
                const fs::path path(name);
                name = path.stem().string() + "_plate_" + std::to_string(i + 1) + path.extension().string();
                used.insert(targets[i]->printer.key + "/" + name);
            }

            FarmWorker::Upload job;
            job.name   = name;
            job.start  = row.action == FarmSendDialog::UploadAndStart;
            job.config = print->full_print_config();
            // finalize_gcode() already ran the scripts for Bambu printers.
            job.post_process = !print->is_BBL_printer();
            if (const Preset *printer = find_plate_printer_preset(bundle, plate_printer_preset(int(i))))
                job.host = printer->config;
            // A copy, so that slicing again does not change what is being sent.
            job.source = fs::temp_directory_path() / fs::unique_path("." SLIC3R_APP_KEY ".farm.%%%%-%%%%-%%%%-%%%%");
            fs::copy_file(plate->get_tmp_gcode_path(), job.source);
            targets[i]->worker->upload(std::move(job));
        } catch (const std::exception &ex) {
            errors += row.plate + ": " + from_u8(ex.what()) + "\n";
        }
    }
    if (!errors.empty())
        show_error(this, errors);
}

}} // namespace Slic3r::GUI
