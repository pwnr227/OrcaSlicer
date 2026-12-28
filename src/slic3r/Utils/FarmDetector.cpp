#include "FarmDetector.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

namespace Slic3r {

namespace {

constexpr int    WORK_WIDTH    = 320;
constexpr float  PRINTED_DIFF  = 22.f; // Lab distance from the empty bed
constexpr size_t MEDIAN_FRAMES = 5;
constexpr size_t FOOTPRINT_VOTES = 3;

double ramp(double value, double low, double high) { return std::clamp((value - low) / (high - low), 0., 1.); }

float median(std::vector<float> &values) // reorders them
{
    const auto middle = values.begin() + values.size() / 2;
    std::nth_element(values.begin(), middle, values.end());
    return values.size() % 2 != 0 ? *middle : (*middle + *std::max_element(values.begin(), middle)) / 2.f;
}

struct ChannelStats
{
    float median { 0.f };
    float spread { 0.f }; // median distance from the median
};

ChannelStats channel_stats(const cv::Mat &lab, int channel)
{
    std::vector<float> values;
    values.reserve(lab.total());
    for (int y = 0; y < lab.rows; ++y)
        for (int x = 0; x < lab.cols; ++x)
            values.push_back(lab.at<cv::Vec3f>(y, x)[channel]);
    ChannelStats out;
    out.median = median(values);
    for (float &v : values)
        v = std::abs(v - out.median);
    out.spread = median(values) + 1e-3f;
    return out;
}

cv::Mat median_frame(const std::deque<cv::Mat> &frames)
{
    cv::Mat                          out(frames.front().size(), CV_32FC3);
    std::array<float, MEDIAN_FRAMES> values;
    const auto                       middle = values.begin() + MEDIAN_FRAMES / 2;
    for (int y = 0; y < out.rows; ++y)
        for (int x = 0; x < out.cols; ++x)
            for (int c = 0; c < 3; ++c) {
                for (size_t i = 0; i < MEDIAN_FRAMES; ++i)
                    values[i] = frames[i].at<cv::Vec3f>(y, x)[c];
                std::nth_element(values.begin(), middle, values.end());
                out.at<cv::Vec3f>(y, x)[c] = *middle;
            }
    return out;
}

} // namespace

cv::Mat FarmDetector::decode(const std::string &bytes)
{
    if (bytes.empty())
        return {};
    try {
        return cv::imdecode(cv::Mat(1, int(bytes.size()), CV_8UC1, const_cast<char *>(bytes.data())), cv::IMREAD_COLOR);
    } catch (const cv::Exception &) {
        return {};
    }
}

void FarmDetector::reset()
{
    m_baseline.release();
    m_footprint.release();
    m_footprint_votes.clear();
    m_recent.clear();
    m_peak_area = m_last_area = 0.;
}

bool FarmDetector::set_baseline(const cv::Mat &bgr)
{
    const cv::Mat frame = prepare(bgr);
    if (frame.empty())
        return false;
    reset();
    m_baseline = frame;
    return true;
}

cv::Mat FarmDetector::prepare(const cv::Mat &bgr) const
{
    if (bgr.empty() || bgr.type() != CV_8UC3)
        return {};
    const cv::Point from(int(m_region.x * bgr.cols), int(m_region.y * bgr.rows));
    const cv::Point to(int((m_region.x + m_region.width) * bgr.cols), int((m_region.y + m_region.height) * bgr.rows));
    const cv::Rect  crop = cv::Rect(from, to) & cv::Rect(0, 0, bgr.cols, bgr.rows);
    if (crop.empty())
        return {};
    cv::Mat out;
    cv::resize(bgr(crop), out, cv::Size(WORK_WIDTH, std::max(1, int(crop.height * (double(WORK_WIDTH) / crop.width)))), 0., 0., cv::INTER_AREA);
    cv::GaussianBlur(out, out, cv::Size(5, 5), 0.);
    // Lab separates brightness from colour, so filament as bright as the bed still stands out.
    cv::cvtColor(out, out, cv::COLOR_BGR2Lab);
    out.convertTo(out, CV_32FC3);
    return out;
}

cv::Mat FarmDetector::printed(const cv::Mat &frame) const
{
    // The bed fills most of the picture, so matching the median of each channel, and the spread of the
    // brightness, cancels a change of exposure or white balance.
    std::array<float, 3> frame_median, base_median, gain;
    for (int c = 0; c < 3; ++c) {
        const ChannelStats f = channel_stats(frame, c), b = channel_stats(m_baseline, c);
        frame_median[c] = f.median;
        base_median[c]  = b.median;
        gain[c]         = c == 0 ? std::clamp(b.spread / f.spread, 0.5f, 2.f) : 1.f;
    }
    cv::Mat out(frame.size(), CV_8UC1);
    for (int y = 0; y < frame.rows; ++y)
        for (int x = 0; x < frame.cols; ++x) {
            const cv::Vec3f &f = frame.at<cv::Vec3f>(y, x), &b = m_baseline.at<cv::Vec3f>(y, x);
            float            sum = 0.f;
            for (int c = 0; c < 3; ++c) {
                const float d = (f[c] - frame_median[c]) * gain[c] + base_median[c] - b[c];
                sum += d * d;
            }
            out.at<uint8_t>(y, x) = std::sqrt(sum) > PRINTED_DIFF ? 1 : 0;
        }
    cv::morphologyEx(out, out, cv::MORPH_OPEN, cv::Mat::ones(2, 2, CV_8UC1));
    return out;
}

FarmDetection FarmDetector::analyze(const cv::Mat &bgr, bool detect_detached, bool detect_spaghetti)
{
    FarmDetection out;
    const cv::Mat frame = prepare(bgr);
    if (frame.empty())
        return out;
    if (m_baseline.empty() || m_baseline.size() != frame.size()) {
        reset();
        m_baseline = frame;
        return out;
    }

    m_recent.push_back(frame);
    if (m_recent.size() > MEDIAN_FRAMES)
        m_recent.pop_front();
    if (m_recent.size() < MEDIAN_FRAMES)
        return out;

    const cv::Mat now   = printed(median_frame(m_recent));
    const double  total = double(now.total());
    out.area            = cv::countNonZero(now) / total;
    m_peak_area         = std::max(m_peak_area, std::min(out.area, m_last_area)); // seen twice, so not a glitch
    m_last_area         = out.area;

    // The footprint is learned from the first pictures that show a part.
    if (m_footprint.empty()) {
        if (out.area > 0.002)
            m_footprint_votes.push_back(now);
        if (m_footprint_votes.size() >= FOOTPRINT_VOTES) {
            cv::Mat votes = cv::Mat::zeros(now.size(), CV_8UC1);
            for (const cv::Mat &vote : m_footprint_votes)
                votes += vote;
            cv::Mat footprint = (votes >= 2) / 255;
            if (cv::countNonZero(footprint) / total > 0.001)
                m_footprint = footprint;
            m_footprint_votes.clear();
        }
        return out;
    }

    out.coverage          = double(cv::countNonZero(now & m_footprint)) / std::max(1, cv::countNonZero(m_footprint));
    out.shrink            = m_peak_area > 0. ? std::max(0., 1. - out.area / m_peak_area) : 0.;
    const double detached = detect_detached ? std::max(ramp(1. - out.coverage, 0.35, 0.75), ramp(out.shrink, 0.45, 0.8)) : 0.;

    // Parts grow upward in the picture, so everything above the footprint belongs to the part.
    const cv::Rect part   = cv::boundingRect(m_footprint);
    const int      margin = std::max(6, int(0.04 * now.cols));
    const cv::Rect envelope =
        cv::Rect(cv::Point(part.x - margin, 0), cv::Point(part.br().x - 1 + margin, part.br().y - 1 + margin)) & cv::Rect(cv::Point(), now.size());
    cv::Mat added = now & (1 - m_footprint);
    if (const double added_px = cv::countNonZero(added); added_px > 0.) {
        cv::Mat solid;
        cv::morphologyEx(added, solid, cv::MORPH_OPEN, cv::Mat::ones(5, 5, CV_8UC1));
        out.thin    = 1. - cv::countNonZero(solid) / added_px;
        out.outside = 1. - cv::countNonZero(added(envelope)) / added_px;
        if (detect_spaghetti)
            out.score = ramp(added_px / total, 0.004, 0.03) * (0.6 * ramp(out.outside, 0.15, 0.5) + 0.4 * ramp(out.thin, 0.35, 0.75));
    }
    out.kind = out.score > 0. ? FarmDetection::Kind::Spaghetti : FarmDetection::Kind::None;
    if (detached > 0. && detached >= out.score) {
        out.score = detached;
        out.kind  = FarmDetection::Kind::Detached;
    }
    return out;
}

FarmFailureWatch::Event FarmFailureWatch::add(const FarmDetection &detection, double progress)
{
    if (m_failed || progress < WARMUP_PROGRESS)
        return Event::None;
    m_score = SMOOTHING * detection.score + (1. - SMOOTHING) * m_score;
    m_over  = m_score >= FAILURE_SCORE ? m_over + 1 : 0;
    if (m_over >= FAILURES_IN_A_ROW) {
        m_failed = true;
        return Event::Failure;
    }
    if (m_score >= WARNING_SCORE && !m_warned) {
        m_warned = true;
        return Event::Warning;
    }
    return Event::None;
}

} // namespace Slic3r
