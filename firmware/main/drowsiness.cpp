#include "drowsiness.hpp"

#include <cmath>

const char *obs_name(Obs o)
{
    switch (o) {
    case Obs::Warmup: return "WARMUP";
    case Obs::Observable: return "OBSERVABLE";
    case Obs::EyesHidden: return "EYES_HIDDEN";
    case Obs::FaceLost: return "FACE_LOST";
    case Obs::TooSmall: return "TOO_SMALL";
    case Obs::TooClose: return "TOO_CLOSE";
    }
    return "?";
}

const char *level_name(Level l)
{
    switch (l) {
    case Level::Init: return "INIT";
    case Level::Awake: return "AWAKE";
    case Level::Drowsy: return "DROWSY";
    case Level::Microsleep: return "MICROSLEEP";
    case Level::Unreliable: return "UNRELIABLE";
    }
    return "?";
}

void DrowsinessMonitor::reset()
{
    m_v = Verdict{};
    for (int i = 0; i < BUCKETS; i++) {
        m_b[i] = Bucket{};
    }
    m_started = false;
    m_start_ms = 0;
    m_last_ms = 0;
    m_closed_run = 0;
    m_run_obs = 0;
    m_run_span = 0;
    m_strong_run = 0;
    m_strong_run_obs = 0;
    m_strong_run_span = 0;
    m_strong_witness = false;
    m_micro_latch = false;
    m_p_ema = -1.0f;
    m_unobs_run = 0;
    m_drowsy_latch = false;
    m_open_run = 0;
    m_recovered = false;
    m_span_reached = false;
}

void DrowsinessMonitor::update(uint32_t now_ms, Obs obs, float p_left,
                               float p_right, bool frontal)
{
    if (!m_started) {
        m_started = true;
        m_start_ms = now_ms;
        m_last_ms = now_ms;
    }

    const uint32_t real_dt = now_ms - m_last_ms;
    uint32_t dt = real_dt;
    if (dt > m_p.max_dt_ms) {
        // A long gap (dropped frames, stalled pipeline) is not observation
        // time. Time still moves on, which is what makes coverage fall.
        dt = m_p.max_dt_ms;
    }
    m_last_ms = now_ms;

    // ---- decide whether this frame tells us anything ----
    bool observed = false;
    bool closed = false;
    bool microsleep_closed = false;
    bool left_valid = false;
    bool right_valid = false;
    if (obs == Obs::Observable) {
        float sum = 0.0f;
        int n = 0;
        left_valid = p_left >= 0.0f && p_left <= 1.0f &&
                      std::fabs(p_left - 0.5f) >= m_p.confident_edge;
        right_valid = p_right >= 0.0f && p_right <= 1.0f &&
                      std::fabs(p_right - 0.5f) >= m_p.confident_edge;
        // Only a real probability counts. -1 means "the crop was unusable and
        // the classifier was never asked"; without this range check such a
        // value would pass the |p - 0.5| test and be averaged in as a very
        // confident "closed".
        if (left_valid) {
            sum += p_left;
            n++;
        }
        if (right_valid) {
            sum += p_right;
            n++;
        }
        if (n > 0) {
            observed = true;
            const float mean_p = sum / (float)n;
            closed = mean_p > m_p.closed_p;
            // The fast alarm runs on a smoothed crop mean, not on a per-frame
            // per-eye AND. Measured on this rig (2026-12-07) during five real
            // closures: the crop mean was closed on 46-86 % of frames but both
            // crops read >= 0.85 on only 0-16 % of them, because the two crops
            // flicker asynchronously. The raw AND reset the run almost every
            // frame, so MICROSLEEP never fired at the user's normal posture.
            // The EMA bridges those one-frame dips; an alarm still needs
            // microsleep_ms of sustained closure plus the two-eye witness below.
            if (m_p_ema < 0.0f) {
                m_p_ema = mean_p;
            } else if (dt > 0) {
                const float alpha = (float)dt / (m_p.closure_ema_tau_ms + (float)dt);
                m_p_ema += (mean_p - m_p_ema) * alpha;
            }
            microsleep_closed = closed || (m_p_ema > m_p.closed_p);
        }
    }
    m_v.last_observed = observed;
    m_v.last_closed = closed;

    // Continuous observed wakefulness: grows only while the eyes are actually
    // seen open on this frame. A closed OR unobservable frame proves nothing
    // about being awake, so it breaks the run.
    if (observed && !closed) {
        m_open_run += dt;
    } else {
        m_open_run = 0;
    }

    if (observed && dt > 0) {
        const uint32_t sec = now_ms / 1000u;
        Bucket &b = m_b[sec % BUCKETS];
        if (b.sec != sec) {
            b.sec = sec;
            b.obs_ms = 0;
            b.closed_ms = 0;
        }
        b.obs_ms += dt;
        if (closed) {
            b.closed_ms += dt;
        }
    }

    // ---- window sums ----
    uint32_t span = now_ms - m_start_ms;
    if (span > m_p.window_ms) {
        span = m_p.window_ms;
    }
    if (span >= m_p.window_ms) {
        m_span_reached = true;
    }

    const uint32_t now_sec = now_ms / 1000u;
    const uint32_t win_secs = (m_p.window_ms + 999u) / 1000u;
    uint32_t obs_ms = 0;
    uint32_t closed_ms = 0;
    for (int i = 0; i < BUCKETS; i++) {
        const Bucket &b = m_b[i];
        if (b.sec == EMPTY_SEC || b.sec > now_sec) {
            continue;
        }
        if (now_sec - b.sec >= win_secs) {
            continue;
        }
        obs_ms += b.obs_ms;
        closed_ms += b.closed_ms;
    }

    // A ratio over a few frames is not a measurement. Reporting 1.00 from
    // 200 ms of observation while the face is gone is how "cannot see" turns
    // into a stored drowsiness sample; hold it at 0 until the sample is large
    // enough to mean anything. The level gate (coverage) already prevents the
    // alarm; this keeps the number itself honest.
    m_v.perclos =
        obs_ms >= m_p.min_obs_ms ? (float)closed_ms / (float)obs_ms : 0.0f;
    m_v.observed_ms = obs_ms;
    m_v.span_ms = span;
    m_v.coverage = span > 0 ? (float)obs_ms / (float)span : 0.0f;
    m_v.window_full = m_span_reached;
    m_v.reliable = span >= m_p.warmup_ms && m_v.coverage >= m_p.min_coverage;

    // A long PERCLOS window keeps a real closure in view for up to a minute.
    // That is right for measuring drowsiness, but it must not keep the buzzer
    // on after the driver is demonstrably awake again. Sustained observed
    // wakefulness therefore marks "recovered" and holds the drowsy latch off
    // until PERCLOS has actually drained back below the enter threshold - by
    // then the window no longer contains the old closure, so a fresh rise is
    // trustworthy again. Microsleep is checked before this and is unaffected.
    if (m_open_run >= m_p.wake_reset_ms && m_v.perclos > m_p.perclos_enter) {
        m_recovered = true;
    }
    if (m_recovered && m_v.perclos <= m_p.perclos_enter) {
        m_recovered = false;
    }

    // ---- continuous closure ----
    // Frozen (not reset) while unobservable: a hidden eye may well still be
    // closed, but we refuse to credit unobserved time to an alarm. It is only
    // reset once the blindness lasts longer than the grace period, because
    // beyond that "continuous" is no longer something we observed.
    if (observed) {
        m_unobs_run = 0;
        if (closed) {
            if (m_closed_run == 0) {
                m_run_obs = 0;
                m_run_span = 0;
            }
            m_closed_run += dt;
            m_run_obs += dt;
            m_run_span += dt;
        } else {
            m_closed_run = 0;
            m_run_obs = 0;
            m_run_span = 0;
        }
        // The strong run is a subset of observation, driven by the SMOOTHED
        // crop mean so that a single one-frame dip does not reset it. It still
        // only grows on frontal frames - a foreshortened crop on a turned head
        // must never accumulate into alarm evidence (P0-2b: both eyes read
        // 0.99/0.98 at yaw 25 deg).
        if (frontal && microsleep_closed) {
            if (m_strong_run == 0) {
                m_strong_run_obs = 0;
                m_strong_run_span = 0;
                m_strong_witness = false;
            }
            m_strong_run += dt;
            m_strong_run_obs += dt;
            m_strong_run_span += dt;
            // The P0-2a occlusion pair was 0.731/0.971 on open eyes: one
            // confident eye and one occluded one. A genuine closure reaches
            // >= strong_witness_p on both at least once, so requiring one such
            // frame in the run keeps that shape out of the alarm without
            // making every asymmetric frame reset the run.
            if (left_valid && right_valid &&
                p_left >= m_p.strong_witness_p &&
                p_right >= m_p.strong_witness_p) {
                m_strong_witness = true;
            }
        } else {
            m_strong_run = 0;
            m_strong_run_obs = 0;
            m_strong_run_span = 0;
            m_strong_witness = false;
        }
    } else {
        m_unobs_run += real_dt;
        if (m_unobs_run > m_p.grace_unobserved_ms) {
            m_closed_run = 0;
            m_run_obs = 0;
            m_run_span = 0;
            m_strong_run = 0;
            m_strong_run_obs = 0;
            m_strong_run_span = 0;
            m_strong_witness = false;
            // A stale closure must not survive a look away either.
            m_p_ema = -1.0f;
        } else {
            if (m_closed_run > 0) {
                // A gap short enough to be bridged still happened in real time, so
                // it must appear in the run's span. Otherwise the density check
                // would not notice a run stitched together across missing frames.
                m_run_span += dt;
            }
            if (m_strong_run > 0) {
                m_strong_run_span += dt;
            }
        }
    }
    m_v.closed_run_ms = m_closed_run;
    m_v.closed_run_obs_ms = m_run_obs;
    m_v.closed_run_strong_ms = m_strong_run;

    // ---- level ----
    if (span < m_p.warmup_ms) {
        m_v.level = Level::Init;
        return;
    }
    // Microsleep is direct evidence and is allowed through before the coverage
    // gate - but only if the run was actually seen in one piece. A run that was
    // frozen across gaps represents separated closures, and at 5 fps with a
    // moving crop that is exactly how one second of closed frames covers two
    // seconds of real time. Requiring dense observation inside the run keeps
    // "cannot see" out of the alarm without touching a genuine closure.
    //
    // Both sides of this ratio must use the same capped dt. Comparing credited
    // observation against raw wall-clock time made the threshold unreachable at
    // the achieved frame rate: the old max_dt_ms=250 against ~290 ms frames
    // credited only ~0.80 of real time, so a genuine 9.4 s closure scored 0.79
    // and never became a microsleep.
    //
    // The density gate applies to the strong run: it is built from the
    // smoothed crop mean, which a sustained closure drives high, but the alarm
    // additionally needs a two-eye witness (m_strong_witness) so the P0-2a
    // one-eye occlusion shape cannot stitch an alarm out of weak evidence.
    const bool strong_dense = m_strong_run_obs >= m_p.microsleep_ms &&
                              m_strong_run_span > 0 &&
                              (float)m_strong_run_obs >=
                                  m_p.min_run_density * (float)m_strong_run_span;
    if (strong_dense && m_strong_run >= m_p.microsleep_ms &&
        m_strong_witness) {
        m_micro_latch = true;
    }

    // ---- microsleep latch ----
    // The condition above is a measurement of the last microsleep_ms. Once the
    // alarm has fired it must not flicker because the evidence momentarily
    // became unobservable: on 2026-12-07 a single EYES_HIDDEN frame blanked a
    // fresh MICROSLEEP, the buzzer sounded for 0-240 ms, and the desktop voice
    // cue was stopped 0.24 s after it started. Release on proof of
    // wakefulness - sustained observed OPEN eyes - or when the face has been
    // unobservable long enough that this is no longer an alarm about a seen
    // closure (the head-down / unverified path owns that case).
    if (m_micro_latch &&
        (m_open_run >= m_p.micro_release_open_ms ||
         m_unobs_run >= m_p.micro_release_unobs_ms)) {
        m_micro_latch = false;
    }
    if (m_micro_latch) {
        m_v.level = Level::Microsleep;
        return;
    }
    if (!m_v.reliable) {
        m_v.level = Level::Unreliable;
        return;
    }
    if (span < m_p.min_span_ms) {
        // Enough coverage, but not enough history for PERCLOS to mean anything
        // yet. Microsleep above is direct evidence and already allowed through.
        m_v.level = Level::Awake;
        return;
    }

    if (m_recovered) {
        // Awake for long enough that the stale window no longer applies: force
        // the latch off instead of re-arming from a closure the driver has
        // already recovered from.
        m_drowsy_latch = false;
    } else if (m_v.perclos >= m_p.perclos_enter) {
        m_drowsy_latch = true;
    } else if (m_v.perclos <= m_p.perclos_exit) {
        m_drowsy_latch = false;
    }
    m_v.level = m_drowsy_latch ? Level::Drowsy : Level::Awake;
}
