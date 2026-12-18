#pragma once

#include <cstdint>

/// A head-down episode in which the eyes cannot be verified is not drowsiness
/// evidence, and must never feed PERCLOS. It is still a hazard: the driver may
/// be asleep with the head so far down that neither crop nor lids can be read,
/// and then no model can answer "are the eyes shut". Time is the only evidence
/// left, so it gets its own verdict, UNVERIFIED, deliberately separate from
/// DROWSY.
///
/// The policy (chosen 2026-11-24) is two stages, because "glanced at the
/// keyboard" and "stopped responding with the head down" need different
/// reactions:
///
///     Idle  --10 s-->  Prompt  --30 s-->  Alarm
///
/// * Prompt is one short tone, not a repeating beep: it is a reminder.
/// * Alarm is continuous, like MICROSLEEP: at that point the driver has been
///   unverifiable for half a minute.
///
/// The state is reset only by evidence, never by the absence of evidence:
/// a full second of measured eyes, or a full second of a face that is back up.
/// Losing the face after a confirmed head-down keeps the timer running,
/// because a slump out of frame is exactly the failure this covers.
enum class UnverifiedStage : uint8_t {
    Idle,
    Prompt,
    Alarm,
};

inline const char *unverified_stage_name(UnverifiedStage s)
{
    switch (s) {
    case UnverifiedStage::Idle: return "IDLE";
    case UnverifiedStage::Prompt: return "PROMPT";
    case UnverifiedStage::Alarm: return "ALARM";
    }
    return "?";
}

struct UnverifiedParams {
    /// First reminder. Below this the head-down may still be a glance.
    uint32_t prompt_ms = 10000;
    /// Continuous alarm. Chosen in the same 2026-11-24 review.
    uint32_t alarm_ms = 30000;
    /// How long "the eyes are measurable again" must hold before an announced
    /// episode is cancelled. One lucky crop must not silence a real one.
    uint32_t clear_ms = 1000;
    /// A lost face counts as the same episode only this long after a confirmed
    /// head-down. This is what stops a driver who simply walked away while
    /// upright from being alarmed at.
    uint32_t face_lost_grace_ms = 2000;
};

struct UnverifiedInput {
    uint32_t now_ms = 0;
    bool warmup = false;         ///< nothing is judged before the models settle
    bool face = false;           ///< detector found a face this frame
    bool geo_ok = false;         ///< keypoints usable, so `head_down` is real
    /// nose-mouth distance below this session's upright baseline. The caller
    /// owns the baseline; the timer only consumes the boolean.
    bool head_down = false;
    /// A deeper, unambiguous dip (the monitor's own gate). Only this arms the
    /// face-lost grace: upright nm hovers around its median, so using the
    /// shallow `head_down` would let an ordinary walk-away within 2 s of a
    /// noise frame look like a slump.
    bool dip_confirmed = false;
    /// obs == Observable on this frame: the eye state was actually measured
    /// (open, or shut with landmark evidence). That is verification, whether
    /// the answer is "open" or "closed"; unverified is the third case.
    bool eyes_verified = false;
};

/// Fuse the two independent head-down signals.
///
/// The nose-mouth ratio is the calibrated signal, but it needs a session
/// baseline and that baseline is unusable until the ring has enough samples.
/// Measured 2026-11-24 (`t_unv_pos.log`): the upright nm was 0.45-0.52 while
/// the not-yet-filled ring held the 0.28 floor, so `nm < base - 0.03` was
/// mathematically unreachable - and a real 30.7 deg slump produced no timer at
/// all. Pitch from the PnP fit is independent of the baseline, and the same
/// frame logged 30.7 deg. Either signal is enough; each is gated:
///   * nm only where the geometry exists and the value is real (> 0.1);
///   * pitch only while the fit is FRESH. `pose_held` is never invalidated, so
///     a stale 30 deg angle would otherwise keep claiming the head is down for
///     minutes after the face left the frame.
inline bool is_head_down(bool geo_ok, float nose_mouth, float nm_base,
                         bool pose_fresh, float pitch_deg,
                         float nm_delta, float pitch_limit_deg)
{
    const bool nm_down = geo_ok && nose_mouth > 0.1f &&
                         nose_mouth < nm_base - nm_delta;
    const bool pitch_down = pose_fresh && pitch_deg >= pitch_limit_deg;
    return nm_down || pitch_down;
}

class UnverifiedTimer {
public:
    UnverifiedTimer() = default;
    explicit UnverifiedTimer(const UnverifiedParams &p) : m_p(p) {}

    void reset();
    void update(const UnverifiedInput &in);

    UnverifiedStage stage() const { return m_stage; }
    /// Elapsed unverifiable time in the current episode, 0 when idle.
    uint32_t unverified_ms() const { return m_running ? m_ms : 0; }
    /// True for the whole episode, including the first 10 s where the stage is
    /// still Idle. The caller uses this to stop re-learning the head-down
    /// baseline: rebasing to the dropped posture would erase the very geometry
    /// that started the timer and disarm it mid-episode.
    bool active() const { return m_running; }
    const UnverifiedParams &params() const { return m_p; }

private:
    UnverifiedParams m_p{};

    UnverifiedStage m_stage = UnverifiedStage::Idle;
    bool m_running = false;
    uint32_t m_start_ms = 0;
    uint32_t m_ms = 0;

    bool m_clearing = false;
    uint32_t m_clear_start_ms = 0;

    bool m_have_down = false;
    uint32_t m_last_down_ms = 0;
};

inline void UnverifiedTimer::reset()
{
    m_stage = UnverifiedStage::Idle;
    m_running = false;
    m_start_ms = 0;
    m_ms = 0;
    m_clearing = false;
    m_clear_start_ms = 0;
    m_have_down = false;
    m_last_down_ms = 0;
}

inline void UnverifiedTimer::update(const UnverifiedInput &in)
{
    const uint32_t now = in.now_ms;

    if (in.dip_confirmed) {
        m_last_down_ms = now;
        m_have_down = true;
    }

    const bool down_recent =
        m_have_down && (now - m_last_down_ms) <= m_p.face_lost_grace_ms;
    const bool unmeasurable = !in.warmup && !in.eyes_verified;
    const bool enter =
        unmeasurable && (in.head_down ||
                         ((!in.face || !in.geo_ok) && down_recent));
    // Exactly the evidence that ends the episode: measured eyes, or a face
    // whose head is demonstrably back up (nm at/above this session's baseline).
    const bool clear_now =
        in.eyes_verified || (in.face && in.geo_ok && !in.head_down);

    if (!m_running) {
        if (enter) {
            m_running = true;
            m_start_ms = now;
            m_ms = 0;
            m_clearing = false;
            m_stage = UnverifiedStage::Idle;
        }
        return;
    }

    if (clear_now) {
        // Before anything has been announced, one measured frame is enough:
        // the eyes WERE verifiable, so this was a brief blind spot, not a
        // sustained one. Requiring the full second here let a noisy look-down
        // with occasional readable frames accumulate towards the prompt.
        if (m_ms < m_p.prompt_ms) {
            m_running = false;
            m_ms = 0;
            m_clearing = false;
            m_stage = UnverifiedStage::Idle;
            return;
        }
        // After the prompt, hold: a single good frame cannot cancel an episode
        // that is already sounding.
        if (!m_clearing) {
            m_clearing = true;
            m_clear_start_ms = now;
        }
        if (now - m_clear_start_ms >= m_p.clear_ms) {
            m_running = false;
            m_ms = 0;
            m_clearing = false;
            m_stage = UnverifiedStage::Idle;
        }
        return;
    }
    m_clearing = false;

    m_ms = now - m_start_ms;
    if (m_ms >= m_p.alarm_ms) {
        m_stage = UnverifiedStage::Alarm;
    } else if (m_ms >= m_p.prompt_ms) {
        m_stage = UnverifiedStage::Prompt;
    } else {
        m_stage = UnverifiedStage::Idle;
    }
}
