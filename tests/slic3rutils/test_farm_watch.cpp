#include <catch2/catch_all.hpp>

#include <chrono>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

#include "slic3r/Utils/FarmWatch.hpp"

using namespace Slic3r;
using namespace std::chrono_literals;
using News  = FarmPrintWatch::News;
using Event = FarmFailureWatch::Event;
using Catch::Matchers::ContainsSubstring;

namespace {

FarmStatus status(const std::string &state, const std::string &file = "a.gcode", double progress = 0.5)
{
    FarmStatus out;
    out.online        = true;
    out.state         = state;
    out.filename      = file;
    out.progress      = progress;
    out.print_seconds = 60;
    return out;
}

cv::Mat bed(int part_height)
{
    cv::Mat out(360, 640, CV_8UC3, cv::Scalar(120, 120, 120));
    cv::randn(out, cv::Scalar::all(120), cv::Scalar::all(6));
    if (part_height > 0)
        cv::rectangle(out, cv::Point(290, 280 - part_height), cv::Point(350, 280), cv::Scalar(40, 160, 230), -1);
    return out;
}

const FarmPrintWatch::Time T0 = FarmPrintWatch::Time() + 1h;

} // namespace

TEST_CASE("Farm watch reports each change of a print once", "[Farm]")
{
    FarmPrintWatch watch;
    // A print that is already running, or was already over, is not news.
    CHECK(watch.update(status("complete"), T0) == News::None);
    CHECK(watch.update(status("printing"), T0) == News::None);
    CHECK(watch.update(status("printing"), T0) == News::None);
    CHECK(watch.update({}, T0) == News::None); // unreachable for a moment

    SECTION("finished")
    {
        CHECK(watch.update(status("complete"), T0) == News::Finished);
        CHECK(watch.update(status("complete"), T0) == News::None);
        CHECK(watch.file() == "a.gcode");
        CHECK(watch.seconds() == 60);
    }
    SECTION("cancelled while paused")
    {
        CHECK(watch.update(status("paused"), T0) == News::Paused);
        CHECK(watch.update(status("paused"), T0) == News::None);
        CHECK(watch.update(status("cancelled"), T0) == News::Cancelled);
    }
    SECTION("Klipper stopped") { CHECK(watch.update(status("error"), T0) == News::Failed); }
    SECTION("the printer was switched off and on") { CHECK(watch.update(status("standby", ""), T0) == News::Ended); }
    SECTION("a pause asked for here is not reported, the next one is")
    {
        watch.expect_pause(T0);
        CHECK(watch.update(status("paused"), T0 + 20s) == News::None);
        CHECK(watch.update(status("printing"), T0 + 30s) == News::None);
        CHECK(watch.update(status("paused"), T0 + 40s) == News::Paused);
    }
    SECTION("a pause that never came does not hide a later one")
    {
        watch.expect_pause(T0);
        CHECK(watch.update(status("paused"), T0 + 10min) == News::Paused);
    }
}

TEST_CASE("Farm watch judges a loose part only against an empty bed", "[Farm]")
{
    FarmPrintWatch watch;
    auto           now = T0;
    // Prints a part for a while, then it is gone. Returns the first failure.
    auto run = [&] {
        FarmPrintWatch::Judgement found;
        for (int i = 0; i < 40 && found.event != Event::Failure; ++i, now += 10s) {
            watch.update(status("printing"), now);
            REQUIRE(watch.wants_picture(true, true, now));
            found = watch.judge(bed(i < 12 ? 20 : 0), true, false, now);
            CHECK_FALSE((i < 12 && found.event != Event::None));
        }
        return found;
    };

    SECTION("started here")
    {
        watch.set_empty_bed(bed(0), "a.gcode");
        const auto found = run();
        CHECK(found.event == Event::Failure);
        CHECK(found.kind == FarmDetection::Kind::Detached);
        CHECK(watch.failed());
        CHECK_FALSE(watch.wants_picture(true, true, now));
        // Pausing after the alert is an answer, not news.
        CHECK(watch.update(status("paused"), now) == News::None);
        // Resumed: quiet for a while, then judged again.
        watch.update(status("printing"), now);
        CHECK_FALSE(watch.failed());
        CHECK(watch.judge(bed(0), true, false, now + 1min).score == 0.);
    }
    SECTION("a false alarm is quiet for a while")
    {
        watch.set_empty_bed(bed(0), "a.gcode");
        run();
        watch.keep_printing(now);
        CHECK_FALSE(watch.failed());
        CHECK(watch.judge(bed(0), true, false, now + 14min).score == 0.);
        CHECK(watch.judge(bed(0), true, false, now + 16min).score > 0.);
    }
    SECTION("started somewhere else")
    {
        watch.set_empty_bed(bed(0), "other.gcode");
        watch.update(status("printing"), now);
        CHECK_FALSE(watch.wants_picture(true, false, now));
        CHECK(watch.wants_picture(true, true, now));
        CHECK_FALSE(watch.wants_picture(false, false, now));
    }
}

TEST_CASE("Farm pause reasons from the console", "[Farm]")
{
    CHECK(parse_farm_console("nope").empty());
    CHECK(parse_farm_console(R"({"result":{"gcode_store":[{"message":5},7]}})").empty());
    const auto lines = parse_farm_console(R"({"result":{"gcode_store":[
        {"message":"LOAD_FILAMENT","type":"command"},
        {"message":"B:60.0 /60.0 T0:210.0 /210.0","type":"response"},
        {"message":"// Filament Sensor extruder: insert detected","type":"response"},
        {"message":"!! Lane 1 is jammed","type":"response"},
        {"message":"// one error","type":"response"},
        {"message":"!! Lane 1 is jammed","type":"response"},
        {"message":"// runout","type":"response"}]}})");
    CHECK(lines == std::vector<std::string> { "one error", "Lane 1 is jammed", "runout" });
}

TEST_CASE("Farm Discord message", "[Farm]")
{
    CHECK(is_discord_webhook("https://discord.com/api/webhooks/123/aB-c_9"));
    CHECK(is_discord_webhook("https://ptb.discord.com/api/v10/webhooks/123/aB"));
    CHECK_FALSE(is_discord_webhook(""));
    CHECK_FALSE(is_discord_webhook("https://discord.com/channels/1/2"));
    CHECK_FALSE(is_discord_webhook("https://discord.com/api/webhooks/123/a b"));

    FarmDiscordMessage message { "Print finished", "a \"b\" @everyone\n\xff", "http://p", 5, std::string("\xff\xd8\0x", 4) };
    const std::string  body  = discord_body(message, "XX");
    const size_t       start = body.find("\r\n\r\n") + 4;
    const auto         json  = nlohmann::json::parse(body.substr(start, body.find("\r\n--XX") - start));
    CHECK(json["embeds"][0]["title"] == "Print finished");
    CHECK(json["embeds"][0]["url"] == "http://p");
    CHECK(json["embeds"][0]["image"]["url"] == "attachment://printer.jpg");
    CHECK(json["allowed_mentions"]["parse"].empty());
    CHECK_THAT(body, ContainsSubstring(std::string("\r\n\r\n\xff\xd8\0x\r\n--XX--\r\n", 18)));

    message.picture.clear();
    CHECK_THAT(discord_body(message, "XX"), !ContainsSubstring("printer.jpg"));
}
