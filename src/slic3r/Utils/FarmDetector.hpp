#ifndef slic3r_FarmDetector_hpp_
#define slic3r_FarmDetector_hpp_

// Camera based print failure detection for the Farm tab. No wxWidgets and no network here, so that
// it can be unit tested. See docs/HLSD/farm-tab.md.

#include <deque>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

namespace Slic3r {

struct FarmDetection
{
    enum class Kind { None, Spaghetti, Detached };

    Kind   kind { Kind::None };
    double score { 0. };    // 0 (fine) .. 1 (certainly failed)
    // What the score was made of, for the log.
    double area { 0. };     // printed part of the picture
    double coverage { 1. }; // of the first layers' footprint, how much still looks printed
    double shrink { 0. };   // printed area lost since its peak
    double outside { 0. };  // of the new material, how much is away from the part
    double thin { 0. };     // of the new material, how much is strands
};

// Compares the picture with an empty bed. The median of the last pictures hides the moving toolhead.
// Then two things count as a failure:
//  - detached: the footprint of the part no longer looks printed, or the printed area shrinks sharply;
//  - spaghetti: thin strands appear away from the part.
// It needs a fixed camera that sees the bed.
class FarmDetector
{
public:
    // The part of the picture that shows the bed, as fractions.
    explicit FarmDetector(cv::Rect2d region = { 0., 0., 1., 1. }) : m_region(region) {}

    void reset();
    // What the empty bed looks like. False when the picture cannot be used.
    bool set_baseline(const cv::Mat &bgr);
    bool has_baseline() const { return !m_baseline.empty(); }

    // Without a baseline, the first picture becomes the baseline.
    FarmDetection analyze(const cv::Mat &bgr, bool detect_detached = true, bool detect_spaghetti = true);

    // JPEG or PNG bytes to a BGR picture, empty when they cannot be read.
    static cv::Mat decode(const std::string &bytes);

private:
    cv::Mat prepare(const cv::Mat &bgr) const;
    cv::Mat printed(const cv::Mat &frame) const; // 1 where the frame differs from the empty bed

    cv::Rect2d           m_region;
    cv::Mat              m_baseline;
    cv::Mat              m_footprint;
    std::vector<cv::Mat> m_footprint_votes;
    std::deque<cv::Mat>  m_recent;
    double               m_peak_area { 0. };
    double               m_last_area { 0. };
};

// Turns the scores of one print into at most one warning and one failure.
class FarmFailureWatch
{
public:
    enum class Event { None, Warning, Failure };

    static constexpr double WARMUP_PROGRESS   = 0.03; // the first layers are not judged
    static constexpr double SMOOTHING         = 0.3;
    static constexpr double WARNING_SCORE     = 0.45;
    static constexpr double FAILURE_SCORE     = 0.7;
    static constexpr int    FAILURES_IN_A_ROW = 3;

    void   reset() { *this = FarmFailureWatch(); }
    Event  add(const FarmDetection &detection, double progress);
    double score() const { return m_score; }
    bool   failed() const { return m_failed; }

private:
    double m_score { 0. };
    int    m_over { 0 };
    bool   m_warned { false };
    bool   m_failed { false };
};

} // namespace Slic3r

#endif
