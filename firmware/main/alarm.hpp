#pragma once

#include <cstdint>

#include "drowsiness.hpp"
#include "unverified.hpp"

/// What the buzzer should be doing this frame.
enum class AlarmPattern : uint8_t {
    Silent,
    Prompt,     ///< one short tone: the head-down timer's 10 s reminder
    SlowBeep,   ///< 1 Hz beep for DROWSY: noticeable, not panic-inducing
    Continuous, ///< steady tone for MICROSLEEP / UNVERIFIED: the emergency
};

const char *alarm_pattern_name(AlarmPattern p);

struct AlarmParams {
    /// Once the alarm starts it stays on at least this long, even if the level
    /// clears. Replaying the two clips showed 13-16 level changes per minute;
    /// sounding on the level directly makes the buzzer chatter at every blink.
    uint32_t hold_ms = 1500;
    /// The level must be non-alarming this long before the alarm is allowed to
    /// end, so a single open-eye frame cannot silence a real episode.
    uint32_t release_ms = 3000;
    /// Acknowledge silences the buzzer for this long, then it re-arms if the
    /// driver is still drowsy. Acknowledging is not a fix.
    uint32_t ack_ms = 10000;
    uint32_t slow_period_ms = 1000;
    uint32_t fast_period_ms = 250;
    uint32_t beep_on_ms = 120;
    /// Length of the single UNVERIFIED reminder tone. Deliberately one short
    /// beep, not a duty-cycled one: repeating it for 20 s would read as an
    /// alarm and defeat the difference between Prompt and Alarm.
    uint32_t prompt_on_ms = 400;
};

struct AlarmState {
    AlarmPattern pattern = AlarmPattern::Silent;
    bool buzzer = false;      ///< instantaneous buzzer line
    bool led_red = false;
    bool led_green = false;
    Level reason = Level::Init; ///< worst level behind the current episode
    bool acknowledged = false;
    uint32_t sounding_ms = 0;   ///< how long the episode has been running
    /// The head-down/unverifiable timer. Kept apart from `reason` on purpose:
    /// it is not a drowsiness level and must never be stored as one.
    UnverifiedStage unverified = UnverifiedStage::Idle;
};

/// Turns the drowsiness level into buzzer/LED output without ever deciding
/// drowsiness itself. Keeping the two apart is what lets the alarm hold and
/// latch while the detector stays free to say "I cannot see the eyes".
class AlarmController {
public:
    AlarmController() = default;
    explicit AlarmController(const AlarmParams &p) : m_p(p) {}

    void reset();
    /// `unverified` is the head-down timer's stage, independent of the
    /// drowsiness level. It may sound the buzzer on its own, but it never
    /// changes `reason`, so an UNVERIFIED episode cannot be recorded as
    /// DROWSY.
    void update(uint32_t now_ms, Level level, bool ack_pressed,
                UnverifiedStage unverified = UnverifiedStage::Idle);

    const AlarmState &state() const { return m_s; }
    const AlarmParams &params() const { return m_p; }
    bool active() const { return m_active; }

private:
    AlarmParams m_p{};
    AlarmState m_s{};

    bool m_active = false;
    uint32_t m_start_ms = 0;
    Level m_worst = Level::Awake;

    bool m_quiet = false;
    uint32_t m_quiet_ms = 0;

    bool m_acked = false;
    uint32_t m_ack_ms = 0;
    /// The acknowledgement arrived while ONLY the unverified timer was active.
    /// If a real drowsiness alarm starts inside the ack window, the narrower
    /// acknowledgement must not silence it - the driver acknowledged "I am
    /// looking down", not "I am asleep".
    bool m_ack_unv_only = false;

    bool m_prompt_seen = false;
    uint32_t m_prompt_until_ms = 0;
};
