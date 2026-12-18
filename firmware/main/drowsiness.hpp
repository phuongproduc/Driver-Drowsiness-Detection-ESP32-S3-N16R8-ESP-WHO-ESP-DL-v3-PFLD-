#pragma once

#include <cstdint>

/// What the camera+models can currently see. Deliberately separate from the
/// drowsiness decision: "I cannot see the eyes" is not evidence of drowsiness,
/// and conflating the two is the classic source of false alarms.
enum class Obs : uint8_t {
    Warmup,     ///< first few frames, models still settling
    Observable, ///< face found, eyes big enough, classifier confident
    EyesHidden, ///< face found but the eye crops are uninformative (glare, occlusion, blur)
    FaceLost,   ///< no face in frame
    TooSmall,   ///< face found but the eye box is below the usable pixel budget
    TooClose,   ///< face is closer than the calibrated working range (IOD too large)
};

const char *obs_name(Obs o);

/// Do the two eyes contradict each other on one frame?
///
/// A person blinks with both eyes, so a real closure moves both probabilities
/// together. A frame where one crop reads 0.99 and the other 0.03 is not a
/// winking driver, it is one bad crop - a framing error, a shadow, or an eyelid
/// crease - and averaging the two is how a single mis-placed eye crop produced
/// a false CONTINUOUS alarm on real open eyes (measured on hardware: right
/// crop 0.99, left 0.03, same frame, both patches visibly open).
///
/// Returns false when either probability is not a probability, because then
/// there is nothing to compare and the caller's other gates decide.
inline bool eyes_disagree(float p_left, float p_right, float limit)
{
    if (p_left < 0.0f || p_left > 1.0f || p_right < 0.0f || p_right > 1.0f) {
        return false;
    }
    const float d = p_left - p_right;
    return (d < 0.0f ? -d : d) > limit;
}

/// Mean of the eye probabilities that are actually probabilities.
///
/// A crop that failed the pixel gate was never classified and its p is -1.
/// Averaging that sentinel in as if it were a reading drags the mean toward
/// open: a shut-lid frame with one unusable crop then looked like a
/// contradiction, and the down-gaze veto compared the crop against a number
/// that was half sentinel. Only real probabilities take part; with none the
/// result is -1, which every comparison treats as "no reading".
inline float mean_valid_p(float p_left, float p_right)
{
    float sum = 0.0f;
    int n = 0;
    if (p_left >= 0.0f && p_left <= 1.0f) {
        sum += p_left;
        ++n;
    }
    if (p_right >= 0.0f && p_right <= 1.0f) {
        sum += p_right;
        ++n;
    }
    return n > 0 ? sum / (float)n : -1.0f;
}

enum class Level : uint8_t {
    Init,       ///< less than warmup_ms of data
    Awake,
    Drowsy,     ///< PERCLOS above threshold over a long window
    Microsleep, ///< eyes continuously closed for >= microsleep_ms, observed
    Unreliable, ///< too little of the window was observable to say anything
};

const char *level_name(Level l);

/// Every number here is a decision that still has to be calibrated on
/// self-recorded video. Defaults follow the PERCLOS literature (0.15 over
/// ~60 s) and are *not* tuned for this camera.
struct Params {
    uint32_t window_ms = 60000;
    uint32_t min_span_ms = 20000;
    uint32_t warmup_ms = 3000;
    float perclos_enter = 0.15f;
    float perclos_exit = 0.10f;
    /// Deliberately NOT lowered to 800: the fast run keys on the EMA of the
    /// crop mean, and that average needs ~400 ms to fall back below closed_p
    /// after the lids open. A 600 ms blink therefore contributes ~900-1000 ms
    /// to the run, and an 800 ms microsleep window alarms on it (caught by
    /// test_blink_perclos_drowsy). The 2026-12-07 latency was not this number:
    /// it was max_dt_ms under-crediting real frames, plus the run resetting on
    /// a single dropout.
    uint32_t microsleep_ms = 1000;
    float min_coverage = 0.50f;
    /// Do not publish a PERCLOS fraction until at least this much observed
    /// time is in the window. Two closed frames at the moment the face leaves
    /// the frame are a 100 % closed sample of 200 ms, which reads as "perclos
    /// = 1.00" in the log and in telemetry while the level is correctly
    /// UNRELIABLE. A ratio over a handful of frames is not a measurement.
    uint32_t min_obs_ms = 1000;
    /// |p - 0.5| below this means the classifier recognised nothing in the
    /// crop. That eye does not contribute to PERCLOS at all.
    float confident_edge = 0.08f;
    float closed_p = 0.50f;
    /// Fast-alarm smoothing of the crop mean. The two crops do NOT flicker
    /// together: during a measured 4 s closure only 0-16 % of frames had both
    /// crops >= 0.85, while the crop mean was closed on 46-86 % of frames
    /// (rig, 2026-12-07). A raw per-eye AND therefore reset the run almost
    /// every frame and MICROSLEEP never fired at the user's normal posture.
    /// Smoothing the mean bridges those one-frame dips; the closure has to be
    /// sustained to reach the alarm, so a single bad frame cannot start it.
    float closure_ema_tau_ms = 400.0f;
    /// One frame in the smoothed run must also read at or above this on BOTH
    /// eyes. The P0-2a occlusion pair was 0.731 / 0.971, so this keeps a
    /// one-eye occlusion from building an alarm, while a real closure (which
    /// reaches >= 0.80 on both at least once per closure on this rig) still
    /// does. Unlike the old per-eye AND this is a witness, not a per-frame
    /// requirement, so an asymmetric frame no longer resets the run.
    float strong_witness_p = 0.80f;
    /// Sustained observed-open time that releases a MICROSLEEP latch. An alarm
    /// that has fired must survive the one-frame crop dropouts that are normal
    /// at 2-3.5 fps, but it must stop promptly once the driver is demonstrably
    /// awake again. Two consecutive observed open frames at this cadence are
    /// ~500-600 ms of proof, which a mis-read crop cannot produce (the crop's
    /// measured failure direction is false CLOSED, never false open).
    uint32_t micro_release_open_ms = 500;
    /// Release a MICROSLEEP latch when the face has been unobservable this
    /// long. Beyond it the alarm is no longer evidence about a seen closure;
    /// the separate head-down / eyes-not-visible path covers that case.
    uint32_t micro_release_unobs_ms = 3000;
    /// A single frame interval longer than this is treated as a gap: real time
    /// advances, observed time does not.
    ///
    /// 400 rather than the old 250: the 2026-12-07 test session ran at
    /// 2-3.5 fps with inter-frame intervals of 240-690 ms while the eyes were
    /// shut. Capping at 250 credited barely half of that observed time, so a
    /// 1 s closure needed 4-5 frames, and the two sustained closures of the
    /// session waited 5.3 s and 5.5 s because the strong run's density slipped
    /// under 0.80 while it waited. 400 is above the measured median interval
    /// (~380 ms) and still refuses to credit a two-frame stall (>= 570 ms at
    /// the nominal cadence).
    uint32_t max_dt_ms = 400;
    /// Continuous closure is only "continuous" while we can see it. An
    /// interruption longer than this resets the microsleep run, so a glance
    /// away while the eye is shut cannot bridge into an alarm.
    uint32_t grace_unobserved_ms = 300;
    /// Minimum fraction of the closed run's wall-clock span that must have been
    /// actually observed. The run is frozen - not reset - through gaps up to
    /// grace_unobserved_ms, which is right for a blink's worth of dropped
    /// frames but must not let 1 s of closed frames spread over 2 s of real time
    /// become a microsleep. Measured failure mode: at 5 fps the loop can lose
    /// every other frame while the box is moving, and the run then represents
    /// two disjoint closures rather than one continuous one. 0.80 rather than
    /// 0.85: at 3.5 fps a real closure still has one frame in five hidden by the
    /// weak-pair gate, and 0.85 dropped two of the five recorded closures on
    /// 2026-12-07 while 0.80 kept every true positive and no false one.
    float min_run_density = 0.80f;
    /// Continuous, confidently-open observation that counts as "awake again".
    /// The 60 s PERCLOS window is the right horizon for measuring drowsiness,
    /// but it also keeps a just-finished closure in view for up to a minute, so
    /// the drowsy latch re-arms the moment the coverage gate flickers back on.
    /// Hardware, 2026-11-23: after a 14 s closure the subject reopened his eyes
    /// and sat awake, yet DROWSY/SLOW_BEEP re-armed ~18 s later and beeped for
    /// ~29 s with both eyes clearly open. Sustained wakefulness proves the
    /// stale window no longer applies. Microsleep is direct evidence and is
    /// still allowed through regardless of this.
    uint32_t wake_reset_ms = 5000;
};

struct Verdict {
    Level level = Level::Init;
    float perclos = 0.0f;   ///< closed_ms / observed_ms over the window
    float coverage = 0.0f;  ///< observed_ms / span_ms over the window
    uint32_t observed_ms = 0;
    uint32_t span_ms = 0;
    uint32_t closed_run_ms = 0; ///< current continuous closure, observed only
    /// How much of closed_run_ms was actually observed (wall-clock span is
    /// measured from the first frame of the run). The two differ whenever a gap
    /// shorter than grace_unobserved_ms was bridged.
    uint32_t closed_run_obs_ms = 0;
    /// Observed ms of the current STRONG closure: frontal head AND the
    /// smoothed crop mean above closed_p. This is the run the microsleep alarm
    /// keys on; closed_run_ms above stays permissive for the measurement.
    uint32_t closed_run_strong_ms = 0;
    bool window_full = false;
    bool reliable = false;

    /// Did the update just applied contribute observation time, and did that
    /// observation count as closed? Kept for per-second accounting: a 1 Hz
    /// sample of a 10 fps classifier is aliased, and "PERCLOS is high" needs to
    /// be traceable to a number of frames, not to a lucky sample.
    bool last_observed = false;
    bool last_closed = false;
};

/// Sliding-window PERCLOS with an explicit "not observable" freeze.
///
/// Time is accumulated into one-second buckets in *milliseconds of observation*,
/// not frames, so the result does not depend on the achieved frame rate and a
/// dropped frame cannot masquerade as an open eye.
class DrowsinessMonitor {
public:
    DrowsinessMonitor() = default;
    explicit DrowsinessMonitor(const Params &p) : m_p(p) {}

    void reset();

    /// Call once per processed frame. p_left/p_right are P(closed) in [0,1];
    /// pass anything when obs != Obs::Observable.
    ///
    /// `frontal` says the head pose was solved and near enough to frontal that
    /// the eye crops are evidence-grade (the caller owns the angle limits).
    /// Non-frontal frames still feed PERCLOS, but never build the microsleep
    /// run: measured on hardware, a head turned 25-31 deg foreshortens both
    /// eye crops until the classifier reads "closed" at p >= 0.85 on open
    /// eyes, which is how a false CONTINUOUS alarm was produced (P0-2b).
    void update(uint32_t now_ms, Obs obs, float p_left, float p_right,
                bool frontal = true);

    const Verdict &verdict() const { return m_v; }
    const Params &params() const { return m_p; }

private:
    static constexpr int BUCKETS = 64;
    static constexpr uint32_t EMPTY_SEC = 0xFFFFFFFFu;

    struct Bucket {
        uint32_t sec = EMPTY_SEC;
        uint32_t obs_ms = 0;
        uint32_t closed_ms = 0;
    };

    Params m_p{};
    Verdict m_v{};
    Bucket m_b[BUCKETS];

    bool m_started = false;
    uint32_t m_start_ms = 0;
    uint32_t m_last_ms = 0;
    uint32_t m_closed_run = 0;
    uint32_t m_run_obs = 0;    ///< observed ms in the current closed run
    /// Strong-closure run: frames where the smoothed crop mean says closed AND
    /// the head is frontal. The PERCLOS run above stays permissive so a
    /// single-eye reading still contributes to the measurement; the alarm also
    /// requires a two-eye witness (m_strong_witness) somewhere in the run.
    uint32_t m_strong_run = 0;
    uint32_t m_strong_run_obs = 0;
    uint32_t m_strong_run_span = 0;
    /// Did any frame in the current strong run read >= strong_witness_p on BOTH
    /// usable eyes? Guards the P0-2a one-eye occlusion shape.
    bool m_strong_witness = false;
    /// MICROSLEEP is latched once the run condition is met, so a momentary
    /// crop dropout cannot cut the buzzer or the voice cue short. Released by
    /// sustained observed OPEN eyes, or a long unobservable gap.
    bool m_micro_latch = false;
    /// Exponential moving average of the crop mean p over observed frames.
    /// -1 means "no sample yet". Reset whenever the strong run is reset by a
    /// long gap, so a stale closure cannot survive a look away.
    float m_p_ema = -1.0f;
    /// Span of the current closed run measured with the same capped dt as
    /// m_run_obs. Comparing the two keeps the density check independent of the
    /// achieved frame rate; raw wall-clock span did not: with
    /// max_dt_ms=250 and ~290 ms frames, credited time grew at only ~0.80 of
    /// real time, so run_dense could never be true at 3.3 fps.
    uint32_t m_run_span = 0;
    uint32_t m_unobs_run = 0;
    bool m_drowsy_latch = false;
    /// Continuous observed-open time. Reset by any closed or unobservable
    /// frame, so it only grows while the eyes are actually seen open.
    uint32_t m_open_run = 0;
    /// Set by sustained wakefulness while PERCLOS is still stale-high; holds
    /// the drowsy latch off until the window has drained below perclos_enter.
    bool m_recovered = false;
    bool m_span_reached = false;
};
