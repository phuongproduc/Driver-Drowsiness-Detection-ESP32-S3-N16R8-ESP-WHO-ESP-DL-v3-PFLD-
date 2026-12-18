#pragma once

#include <cstdint>

/// Per-driver threshold calibration, as a pure function.
///
/// The shipped firmware decides "closed" at P >= 0.50.  That is a policy
/// point, but the P(closed) scale moves when the driver, glasses, exposure or
/// camera distance change.  This module fits ONE threshold from a short
/// instructed session (eyes open / eyes closed) and refuses the fit when
/// either class has too few frames, when the ranking is poor, or when the
/// resulting operating point is unsafe.
///
/// It deliberately does not fit a two-parameter Platt curve: that was tested
/// on the recorded clips and was unstable on short sessions.  One parameter is
/// easier to audit, easier to bound, and it recovered 8 points of balanced
/// accuracy on a subject whose ranking was good but whose 0.50 point was
/// wrong.
///
/// No heap, no ESP-IDF, no globals.  The caller provides up to
/// `kMaxSamples` scored frames; one sample per frame is enough.
namespace calib {

constexpr int kMaxSamples = 256;

struct Sample {
    float p;        ///< P(closed) from the eye classifier, in [0, 1]
    uint8_t closed; ///< 1 if the calibration protocol said "eyes closed"
};

struct Config {
    float min_auc = 0.90f;     ///< ranking gate: below this, no threshold can help
    float min_recall = 0.95f;  ///< safety gate: at least this many closures must read closed
    float max_fpr = 0.05f;     ///< alarm-fatigue gate: at most this many open frames read closed
    int min_samples = 20;      ///< fewer than this is not a calibration session
    int min_per_class = 20;    ///< each class needs enough frames to place the threshold
    float min_gain = 0.05f;    ///< required balanced-accuracy gain over fixed 0.50
};

struct Result {
    bool valid = false;
    float threshold = 1.0f;      ///< use `p >= threshold` as "closed"
    float auc = 0.0f;
    float closed_recall = 0.0f;
    float fpr = 1.0f;
    float balanced = 0.0f;
    float fixed_balanced = 0.0f; ///< balanced accuracy at the shipped 0.50 point
    float gain = 0.0f;           ///< balanced - fixed_balanced
    const char *reason = "unset"; ///< stable string, safe to log
};

/// Fit a threshold and apply the gates.  Deterministic; no allocation.
Result fit(const Sample *samples, int n, const Config &cfg = Config{});

} // namespace calib
