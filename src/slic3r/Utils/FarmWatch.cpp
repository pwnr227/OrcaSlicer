#include "FarmWatch.hpp"

#include <algorithm>
#include <regex>

#include <boost/algorithm/string.hpp>
#include <nlohmann/json.hpp>

namespace Slic3r {

using nlohmann::json;
using namespace std::chrono_literals;

namespace {

constexpr auto PICTURE_INTERVAL = 10s;
constexpr auto OWN_PAUSE_WINDOW = 5min;  // a pause macro may finish some moves first
constexpr auto AFTER_RESUME     = 5min;  // someone just looked at the print
constexpr auto AFTER_KEEP       = 15min;

} // namespace

void FarmPrintWatch::begin(const std::string &file)
{
    m_empty_bed = !file.empty() && m_empty_bed_file == file;
    if (!m_empty_bed)
        m_detector.reset(); // the first picture has to do as the baseline
    m_empty_bed_file.clear();
    m_file = file;
    m_judge.reset();
    m_kind         = FarmDetection::Kind::None;
    m_quiet_until  = {};
    m_next_picture = {};
}

FarmPrintWatch::News FarmPrintWatch::update(const FarmStatus &status, Time now)
{
    if (!status.online)
        return News::None;
    const std::string before = m_state;
    const bool        was    = before == "printing" || before == "paused";
    const bool        busy   = status.printing() || status.paused();
    m_state                  = status.state;

    if (busy) {
        if (!was || status.filename != m_file)
            begin(status.filename);
        else if (before == "paused" && status.printing() && failed()) {
            m_judge.reset();
            m_quiet_until = now + AFTER_RESUME;
        }
        m_seconds  = status.print_seconds;
        m_progress = status.progress;
    }
    if (before == "printing" && status.paused()) {
        const bool asked = m_pause_asked != Time() && now - m_pause_asked < OWN_PAUSE_WINDOW;
        m_pause_asked    = {};
        return asked || failed() ? News::None : News::Paused; // failed: the alert is already out
    }
    if (!was || busy)
        return News::None;
    m_judge.reset();
    m_pause_asked = {};
    return status.state == "complete" ? News::Finished : status.state == "cancelled" ? News::Cancelled : status.state == "error" ? News::Failed : News::Ended;
}

void FarmPrintWatch::set_empty_bed(const cv::Mat &bgr, const std::string &file)
{
    m_empty_bed_file = m_detector.set_baseline(bgr) ? file : std::string();
}

bool FarmPrintWatch::wants_picture(bool loose_part, bool spaghetti, Time now) const
{
    return m_state == "printing" && !failed() && ((loose_part && m_empty_bed) || spaghetti) && now >= m_next_picture;
}

FarmPrintWatch::Judgement FarmPrintWatch::judge(const cv::Mat &bgr, bool loose_part, bool spaghetti, Time now)
{
    m_next_picture = now + PICTURE_INTERVAL;
    // A baseline from the middle of a print already contains the part, which cannot go missing from it.
    const FarmDetection seen = m_detector.analyze(bgr, loose_part && m_empty_bed, spaghetti);
    if (now < m_quiet_until)
        return {};
    if (seen.kind != FarmDetection::Kind::None)
        m_kind = seen.kind;
    const auto event = m_judge.add(seen, m_progress);
    return { event, m_kind, m_judge.score() };
}

void FarmPrintWatch::keep_printing(Time now)
{
    m_judge.reset();
    m_kind        = FarmDetection::Kind::None;
    m_quiet_until = now + AFTER_KEEP;
}

std::vector<std::string> parse_farm_console(const std::string &body)
{
    static const std::regex hint("runout|filament|jam|clog|tangle|spool|lane|afc|mmu|insert|load|error|fail|pause|timeout|stuck",
                                 std::regex::icase | std::regex::optimize);
    std::vector<std::string> out;
    const json               reply = json::parse(body, nullptr, false);
    if (!reply.is_object() || !reply.contains("result") || !reply["result"].is_object() || !reply["result"].contains("gcode_store") ||
        !reply["result"]["gcode_store"].is_array())
        return out;
    for (const json &line : reply["result"]["gcode_store"]) {
        if (!line.is_object() || !line.contains("message") || !line["message"].is_string() || line.value("type", "") == "command")
            continue; // what someone typed, not what the printer said
        std::string text = line["message"].get<std::string>();
        if (!boost::starts_with(text, "!!") && !std::regex_search(text.substr(0, 1000), hint))
            continue;
        boost::trim_left_if(text, boost::is_any_of("!/ "));
        boost::trim(text);
        out.erase(std::remove(out.begin(), out.end(), text), out.end());
        if (!text.empty())
            out.push_back(text.substr(0, 200));
    }
    if (out.size() > 3)
        out.erase(out.begin(), out.end() - 3);
    return out;
}

bool is_discord_webhook(const std::string &url)
{
    static const std::regex form(R"(https?://[^/\s@]+/api/(v\d+/)?webhooks/\d+/[\w-]+)");
    return std::regex_match(url, form);
}

std::string discord_body(const FarmDiscordMessage &message, const std::string &boundary)
{
    json embed { { "title", message.title }, { "description", message.text }, { "color", message.color } };
    if (!message.link.empty())
        embed["url"] = message.link;
    if (!message.picture.empty())
        embed["image"] = { { "url", "attachment://printer.jpg" } };
    // File names and printer messages must not be able to notify anyone.
    const json payload { { "username", "OrcaSlicer Farm" }, { "allowed_mentions", { { "parse", json::array() } } }, { "embeds", json::array({ embed }) } };

    std::string out = "--" + boundary + "\r\nContent-Disposition: form-data; name=\"payload_json\"\r\nContent-Type: application/json\r\n\r\n" +
                      payload.dump(-1, ' ', false, json::error_handler_t::replace) + "\r\n";
    if (!message.picture.empty())
        out += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"files[0]\"; filename=\"printer.jpg\"\r\nContent-Type: image/jpeg\r\n\r\n" +
               message.picture + "\r\n";
    return out + "--" + boundary + "--\r\n";
}

} // namespace Slic3r
