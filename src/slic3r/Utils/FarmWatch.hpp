#ifndef slic3r_FarmWatch_hpp_
#define slic3r_FarmWatch_hpp_

// What happens to the print of one farm printer, and the Discord message about it. No wxWidgets and
// no network here, so that it can be unit tested. See docs/HLSD/farm-tab.md.

#include <chrono>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

#include "FarmDetector.hpp"
#include "FarmPrinter.hpp"

namespace Slic3r {

class FarmPrintWatch
{
public:
    using Time = std::chrono::steady_clock::time_point;
    enum class News { None, Finished, Cancelled, Failed, Ended, Paused };

    // Call with every status. Reports each change of the print once. An unreachable printer is not
    // news: the print may well go on.
    News update(const FarmStatus &status, Time now);

    const std::string &file() const { return m_file; }       // the current print's, or the last one's
    double             seconds() const { return m_seconds; } // how long it has been printing

    // A pause asked for here is not reported.
    void expect_pause(Time now) { m_pause_asked = now; }
    void pause_refused() { m_pause_asked = {}; }

    // The bed right before `file` is started, known to be empty.
    void set_empty_bed(const cv::Mat &bgr, const std::string &file);

    struct Judgement
    {
        FarmFailureWatch::Event event { FarmFailureWatch::Event::None };
        FarmDetection::Kind     kind { FarmDetection::Kind::None };
        double                  score { 0. };
    };
    bool      wants_picture(bool loose_part, bool spaghetti, Time now) const;
    Judgement judge(const cv::Mat &bgr, bool loose_part, bool spaghetti, Time now);

    // A failure was found in this print and not answered.
    bool                failed() const { return m_judge.failed(); }
    FarmDetection::Kind failure() const { return m_kind; }
    // It was a false alarm.
    void keep_printing(Time now);

private:
    void begin(const std::string &file);

    std::string         m_state; // the last one while reachable, empty before the first
    std::string         m_file;
    double              m_seconds { 0. };
    double              m_progress { 0. };
    Time                m_pause_asked {};
    FarmDetector        m_detector;
    FarmFailureWatch    m_judge;
    FarmDetection::Kind m_kind { FarmDetection::Kind::None };
    std::string         m_empty_bed_file; // the print set_empty_bed() was for, until it starts
    bool                m_empty_bed { false };
    Time                m_next_picture {};
    Time                m_quiet_until {};
};

// The printer's last console messages that may explain a pause, from a /server/gcode_store reply.
std::vector<std::string> parse_farm_console(const std::string &body);

struct FarmDiscordMessage
{
    std::string title, text, link; // the link is optional
    int         color { 0 };
    std::string picture;           // JPEG bytes, optional
};

bool        is_discord_webhook(const std::string &url);
// The multipart/form-data body Discord expects, with the picture inside the message.
std::string discord_body(const FarmDiscordMessage &message, const std::string &boundary);

} // namespace Slic3r

#endif
