#include "yawn.hpp"

namespace {

/// Landmarks arrive at ~1 Hz, so one sample must be able to represent ~1 s of
/// mouth-open time. The cap is what stops a long stall (or a dropped frame)
/// from being credited as a continuous yawn: two samples at most count as
/// 2 x the cap, never as the wall-clock gap between them.
constexpr uint32_t MAX_SAMPLE_GAP_MS = 600;

/// Wrap-safe "now has reached deadline" for uint32 millisecond clocks.
bool reached(uint32_t now, uint32_t deadline)
{
    return (int32_t)(now - deadline) >= 0;
}

} // namespace

void YawnMonitor::reset()
{
    m_s = YawnState{};
    m_have_sample = false;
    m_last_valid_ms = 0;
    m_counted = false;
    m_blocked_until_ms = 0;
    m_history_n = 0;
    m_history_head = 0;
    for (int i = 0; i < HISTORY; ++i) {
        m_history[i] = 0;
    }
}

void YawnMonitor::end_episode()
{
    if (m_counted) {
        // One yawn must not be counted twice if the mouth dips and re-opens
        // immediately (a shallow second closure mid-yawn).
        m_blocked_until_ms = m_s.last_yawn_ms + m_p.refractory_ms;
    }
    m_counted = false;
}

void YawnMonitor::refresh_recent(uint32_t now_ms)
{
    uint32_t n = 0;
    for (int i = 0; i < m_history_n; ++i) {
        if (!reached(now_ms, m_history[i] + m_p.window_ms)) {
            ++n;
        }
    }
    m_s.recent = n;
}

void YawnMonitor::update(uint32_t now_ms, float mar, bool valid)
{
    const bool mar_ok = valid && mar >= 0.0f;

    if (!mar_ok) {
        if (m_s.mouth_open && m_have_sample && (now_ms - m_last_valid_ms) > m_p.stale_ms) {
            // Landmarks stopped being usable: end the episode, but do not count
            // a yawn whose duration was never observed.
            end_episode();
            m_s.mouth_open = false;
            m_s.open_ms = 0;
            m_s.yawning = false;
            m_have_sample = false;
        }
        refresh_recent(now_ms);
        return;
    }

    // Time since the previous *usable* sample, not since the previous call:
    // invalid frames in between must not inflate or deflate the open time.
    uint32_t gap = m_have_sample ? (now_ms - m_last_valid_ms) : 0;
    if (gap > MAX_SAMPLE_GAP_MS) {
        gap = MAX_SAMPLE_GAP_MS;
    }
    m_last_valid_ms = now_ms;
    m_have_sample = true;

    if (m_s.mouth_open) {
        m_s.open_ms += gap;
        if (mar <= m_p.mar_exit) {
            end_episode();
            m_s.mouth_open = false;
            m_s.open_ms = 0;
            m_s.yawning = false;
        }
    } else if (mar >= m_p.mar_enter && reached(now_ms, m_blocked_until_ms)) {
        m_s.mouth_open = true;
        m_s.open_ms = gap;
        m_counted = false;
        m_s.yawning = false;
    }

    if (m_s.mouth_open && !m_counted && m_s.open_ms >= m_p.min_ms) {
        m_counted = true;
        m_s.yawning = true;
        ++m_s.yawns;
        m_s.last_yawn_ms = now_ms;
        m_s.has_last = true;
        m_history[m_history_head] = now_ms;
        m_history_head = (m_history_head + 1) % HISTORY;
        if (m_history_n < HISTORY) {
            ++m_history_n;
        }
    }

    refresh_recent(now_ms);
}
