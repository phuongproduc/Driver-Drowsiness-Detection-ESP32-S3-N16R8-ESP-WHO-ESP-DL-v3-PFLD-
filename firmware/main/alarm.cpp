#include "alarm.hpp"

namespace {

// Wrap-safe "now >= deadline" for uint32 millisecond timestamps.
bool reached(uint32_t now, uint32_t deadline)
{
    return (int32_t)(now - deadline) >= 0;
}

// Wrap-safe "now < deadline".
bool before(uint32_t now, uint32_t deadline)
{
    return (int32_t)(deadline - now) > 0;
}

bool alarming(Level l)
{
    return l == Level::Drowsy || l == Level::Microsleep;
}

} // namespace

const char *alarm_pattern_name(AlarmPattern p)
{
    switch (p) {
    case AlarmPattern::Silent: return "SILENT";
    case AlarmPattern::Prompt: return "PROMPT";
    case AlarmPattern::SlowBeep: return "SLOW_BEEP";
    case AlarmPattern::Continuous: return "CONTINUOUS";
    }
    return "?";
}

void AlarmController::reset()
{
    m_s = AlarmState{};
    m_active = false;
    m_start_ms = 0;
    m_worst = Level::Awake;
    m_quiet = false;
    m_quiet_ms = 0;
    m_acked = false;
    m_ack_ms = 0;
    m_ack_unv_only = false;
    m_prompt_seen = false;
    m_prompt_until_ms = 0;
}

void AlarmController::update(uint32_t now_ms, Level level, bool ack_pressed,
                             UnverifiedStage unverified)
{
    const bool bad = alarming(level);
    const bool unv_live = unverified != UnverifiedStage::Idle;

    // ---- drowsiness episode bookkeeping ----
    if (bad) {
        if (!m_active) {
            m_active = true;
            m_start_ms = now_ms;
            m_worst = level;
        } else if (level == Level::Microsleep || m_worst == Level::Microsleep) {
            m_worst = Level::Microsleep;
        } else {
            m_worst = Level::Drowsy;
        }
        m_quiet = false;
    } else if (m_active && !m_quiet) {
        m_quiet = true;
        m_quiet_ms = now_ms;
    }

    // ---- acknowledge ----
    // The unverified timer can be acknowledged too; the reminder is meant to
    // be dismissible. Acknowledging never resets the timer, so a driver who is
    // really asleep hears the continuous alarm again when ack_ms expires.
    if (ack_pressed && (m_active || unv_live)) {
        m_acked = true;
        m_ack_ms = now_ms + m_p.ack_ms;
        m_ack_unv_only = unv_live && !bad;
    }
    // A real drowsiness alarm starting inside an unverified-only ack window
    // must not be silenced by it.
    if (m_acked && m_ack_unv_only && bad) {
        m_acked = false;
        m_ack_unv_only = false;
    }
    if (m_acked && reached(now_ms, m_ack_ms)) {
        m_acked = false; // ack expired: re-arm while still in an episode
        m_ack_unv_only = false;
    }

    // ---- prompt: one short tone on the Idle -> Prompt edge ----
    if (unverified == UnverifiedStage::Prompt) {
        if (!m_prompt_seen) {
            m_prompt_seen = true;
            m_prompt_until_ms = now_ms + m_p.prompt_on_ms;
        }
    } else {
        m_prompt_seen = false;
        m_prompt_until_ms = 0;
    }

    // ---- release ----
    if (m_active && m_quiet) {
        const uint32_t quiet_for = now_ms - m_quiet_ms;
        const uint32_t total = now_ms - m_start_ms;
        if (quiet_for >= m_p.release_ms && total >= m_p.hold_ms) {
            m_active = false;
            m_acked = false;
            m_ack_unv_only = false;
            m_worst = Level::Awake;
        }
    }

    // ---- outputs ----
    // Precedence: MICROSLEEP > UNVERIFIED alarm > DROWSY > UNVERIFIED prompt.
    // The unverified alarm outranks DROWSY because "I have not been able to
    // verify the driver for 30 s" is the more urgent statement, and because
    // DROWSY cannot latch while coverage is low, which is exactly this state.
    m_s.acknowledged = m_acked;
    m_s.reason = m_active ? m_worst : Level::Awake;
    m_s.sounding_ms = m_active ? (now_ms - m_start_ms) : 0;
    m_s.unverified = unverified;

    if (m_acked) {
        m_s.pattern = AlarmPattern::Silent;
        m_s.buzzer = false;
    } else if (m_active && m_worst == Level::Microsleep) {
        m_s.pattern = AlarmPattern::Continuous;
        m_s.buzzer = true;
    } else if (unverified == UnverifiedStage::Alarm) {
        m_s.pattern = AlarmPattern::Continuous;
        m_s.buzzer = true;
    } else if (m_active) {
        m_s.pattern = AlarmPattern::SlowBeep;
        const uint32_t phase = (now_ms - m_start_ms) % m_p.slow_period_ms;
        m_s.buzzer = phase < m_p.beep_on_ms;
    } else if (unverified == UnverifiedStage::Prompt &&
               before(now_ms, m_prompt_until_ms)) {
        m_s.pattern = AlarmPattern::Prompt;
        m_s.buzzer = true;
    } else {
        m_s.pattern = AlarmPattern::Silent;
        m_s.buzzer = false;
    }

    m_s.led_red = m_s.pattern != AlarmPattern::Silent ||
                  (unv_live && !m_acked);
    m_s.led_green = (level == Level::Awake) && !unv_live;
}
