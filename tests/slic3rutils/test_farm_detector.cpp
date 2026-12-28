#include <catch2/catch_all.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include "slic3r/Utils/FarmDetector.hpp"

using namespace Slic3r;
using Catch::Matchers::WithinAbs;
using Kind  = FarmDetection::Kind;
using Event = FarmFailureWatch::Event;

namespace {

// The scenes are made of this instead of a random generator, so that klipperfarm's Python detector could
// be given the very same pictures: the expected numbers below are what it answered.
int pattern(uint32_t a, uint32_t b, uint32_t c, uint32_t range)
{
    uint32_t v = (a * 73856093u) ^ (b * 19349663u) ^ ((c + 1) * 83492791u);
    v ^= v >> 13;
    v *= 0x5bd1e995u;
    return int((v ^ (v >> 15)) % range);
}

struct Scene
{
    int    height { 0 };  // of the part
    int    shift { 0 };   // of the part, sideways
    int    strands { 0 };
    int    head { -1 };   // where the toolhead is, or none
    double light { 1. };
};

cv::Mat picture(const Scene &scene)
{
    cv::Mat img(360, 640, CV_8UC3);
    for (int y = 0; y < img.rows; ++y)
        for (int x = 0; x < img.cols; ++x)
            for (int c = 0; c < 3; ++c)
                img.at<cv::Vec3b>(y, x)[c] = uint8_t(108 + pattern(x, y, c, 25));
    const cv::Scalar filament(40, 160, 230);
    if (scene.height > 0)
        cv::rectangle(img, cv::Point(290 + scene.shift, 280 - scene.height), cv::Point(350 + scene.shift, 280), filament, -1);
    for (int s = 0; s < scene.strands; ++s) {
        cv::Point              at(80 + pattern(s, 0, 7, 480), 120 + pattern(s, 1, 7, 210));
        std::vector<cv::Point> points;
        for (int p = 0; p < 12; ++p) {
            at += cv::Point(pattern(s, p, 8, 41) - 20, pattern(s, p, 9, 41) - 20);
            points.push_back(at);
        }
        cv::polylines(img, points, false, filament, 2);
    }
    if (scene.head >= 0) {
        const cv::Point at(100 + pattern(scene.head, 0, 5, 400), 20 + pattern(scene.head, 1, 5, 100));
        cv::rectangle(img, at, at + cv::Point(70, 50), cv::Scalar(20, 20, 20), -1);
    }
    if (scene.light != 1.)
        cv::convertScaleAbs(img, img, scene.light);
    return img;
}

std::vector<Scene> growing_part()
{
    std::vector<Scene> out;
    for (int i = 0; i < 8; ++i)
        out.push_back({ 4 + 2 * i, 0, 0, i });
    return out;
}

FarmDetection last_of(const std::vector<Scene> &scenes, const cv::Rect2d &region, bool detached = true, bool spaghetti = true)
{
    FarmDetector detector(region);
    REQUIRE(detector.set_baseline(picture({})));
    FarmDetection last;
    for (size_t i = 0; i < scenes.size(); ++i) {
        last = detector.analyze(picture(scenes[i]), detached, spaghetti);
        if (i < 8)
            CHECK(last.score < 0.01); // every scene starts as a good print
    }
    return last;
}

const cv::Rect2d WHOLE(0., 0., 1., 1.), PART(.1, .2, .8, .75);

void check(const FarmDetection &d, Kind kind, double score, double coverage, double shrink, double outside, double thin)
{
    CHECK(d.kind == kind);
    CHECK_THAT(d.score, WithinAbs(score, 0.02));
    CHECK_THAT(d.coverage, WithinAbs(coverage, 0.02));
    CHECK_THAT(d.shrink, WithinAbs(shrink, 0.02));
    CHECK_THAT(d.outside, WithinAbs(outside, 0.02));
    CHECK_THAT(d.thin, WithinAbs(thin, 0.02));
}

} // namespace

TEST_CASE("Farm detector leaves a good print alone", "[Farm]")
{
    std::vector<Scene> scenes;
    for (int i = 0; i < 20; ++i)
        scenes.push_back({ 4 + 3 * i, 0, 0, i });
    check(last_of(scenes, WHOLE), Kind::None, 0., 1., 0., 0., 0.001);
    check(last_of(scenes, PART), Kind::None, 0., 1., 0., 0., 0.014);
}

TEST_CASE("Farm detector finds spaghetti", "[Farm]")
{
    std::vector<Scene> piling_up = growing_part(), some = growing_part();
    for (int k = 1; k < 9; ++k) {
        piling_up.push_back({ 20, 0, 6 * k, 100 + k });
        some.push_back({ 20, 0, 5, 100 + k });
    }
    check(last_of(piling_up, WHOLE), Kind::Spaghetti, 0.8717, 1., 0., 0.766, 0.622);
    check(last_of(piling_up, PART), Kind::Spaghetti, 0.7975, 1., 0., 0.765, 0.547);
    check(last_of(some, WHOLE), Kind::Spaghetti, 0.5275, 1., 0., 0.845, 0.706);
    check(last_of(some, PART), Kind::Spaghetti, 0.7523, 1., 0.009, 0.835, 0.586);
    CHECK(last_of(piling_up, WHOLE, true, false).score == 0.);
}

TEST_CASE("Farm detector finds a detached part", "[Farm]")
{
    std::vector<Scene> gone = growing_part(), moved = growing_part();
    for (int k = 0; k < 5; ++k) {
        gone.push_back({ 0, 0, 0, 200 + k });
        moved.push_back({ 20, 120, 0, 300 + k });
    }
    check(last_of(gone, WHOLE), Kind::Detached, 1., 0., 1., 0., 0.);
    check(last_of(gone, PART), Kind::Detached, 1., 0., 1., 0., 0.);
    check(last_of(moved, WHOLE), Kind::Detached, 1., 0., 0.253, 1., 0.026);
    check(last_of(moved, PART), Kind::Detached, 1., 0., 0.198, 1., 0.027);
    CHECK(last_of(gone, WHOLE, false, true).score == 0.);
}

TEST_CASE("Farm detector ignores a change of light", "[Farm]")
{
    std::vector<Scene> scenes;
    for (int i = 0; i < 12; ++i)
        scenes.push_back({ 4 + 2 * i, 0, 0, i, i > 6 ? 1.25 : 1. });
    CHECK(last_of(scenes, WHOLE).score < 0.05);
    CHECK(last_of(scenes, PART).score < 0.05);
}

TEST_CASE("Farm detector reads camera pictures", "[Farm]")
{
    std::vector<uchar> jpeg;
    REQUIRE(cv::imencode(".jpg", picture({}), jpeg));
    CHECK(FarmDetector::decode(std::string(jpeg.begin(), jpeg.end())).size() == cv::Size(640, 360));
    CHECK(FarmDetector::decode("").empty());
    CHECK(FarmDetector::decode("<html>502 Bad Gateway</html>").empty());

    FarmDetector detector;
    CHECK_FALSE(detector.set_baseline({}));
    CHECK(detector.analyze({}).score == 0.);
    CHECK_FALSE(detector.has_baseline());
}

TEST_CASE("Farm failure watch", "[Farm]")
{
    const FarmDetection bad { Kind::Spaghetti, 1. }, good;
    FarmFailureWatch    watch;

    // Nothing is judged during the first layers.
    for (int i = 0; i < 20; ++i)
        CHECK(watch.add(bad, 0.02) == Event::None);

    SECTION("one bad picture is not a failure")
    {
        CHECK(watch.add(bad, 0.5) == Event::None);
        for (int i = 0; i < 20; ++i)
            CHECK(watch.add(good, 0.5) == Event::None);
        CHECK(watch.score() < 0.01);
    }
    SECTION("a lasting problem warns once, then fails once")
    {
        std::vector<Event> events;
        for (int i = 0; i < 12; ++i)
            events.push_back(watch.add(bad, 0.5));
        CHECK(events[1] == Event::Warning); // 0.51
        CHECK(events[5] == Event::Failure); // third score in a row over 0.7
        CHECK(std::count(events.begin(), events.end(), Event::Warning) == 1);
        CHECK(std::count(events.begin(), events.end(), Event::Failure) == 1);
        CHECK(watch.failed());
        watch.reset();
        CHECK_FALSE(watch.failed());
    }
}
