#include "nod.hpp"

#include <algorithm>

namespace {

/// Wrap-safe "now has reached deadline" for uint32 millisecond clocks.
bool reached(uint32_t now, uint32_t deadline)
{
    return (int32_t)(now - deadline) >= 0;
}

} // namespace

void NodMonitor::reset()
{
    const uint32_t seq = m_ev.seq; // keep the event counter monotonic
    m_s = NodState{};
    m_ev = NodEvent{};
    m_ev.seq = seq;
    m_have_sample = false;
    m_last_valid_ms = 0;
    m_dip_start_ms = 0;
    m_suppress = false;
    m_blocked = false;
    m_blocked_until_ms = 0;
    m_ring_len = 0;
    m_ring_head = 0;
    for (int i = 0; i < RING; ++i) {
        m_ring[i] = 0.0f;
    }
    m_history_n = 0;
    m_history_head = 0;
    for (int i = 0; i < HISTORY; ++i) {
        m_history[i] = 0;
    }
}

void NodMonitor::push_baseline(float pitch_deg)
{
    m_ring[m_ring_head] = pitch_deg;
    m_ring_head = (m_ring_head + 1) % RING;
    if (m_ring_len < RING) {
        ++m_ring_len;
    }
}

float NodMonitor::baseline() const
{
    if (m_ring_len < m_p.baseline_min) {
        return m_p.baseline_floor_deg;
    }
    float scratch[RING];
    int n = m_ring_len;
    for (int i = 0; i < n; ++i) {
        scratch[i] = m_ring[i];
    }
    std::nth_element(scratch, scratch + n / 2, scratch + n);
    return scratch[n / 2];
}

void NodMonitor::refresh_recent(uint32_t now_ms)
{
    uint32_t n = 0;
    for (int i = 0; i < m_history_n; ++i) {
        if (!reached(now_ms, m_history[i] + m_p.window_ms)) {
            ++n;
        }
    }
    m_s.recent = n;
}

void NodMonitor::count_nod(uint32_t now_ms)
{
    ++m_s.nods;
    m_s.last_nod_ms = now_ms;
    m_s.has_last = true;
    m_blocked = true;
    m_blocked_until_ms = now_ms + m_p.refractory_ms;
    m_history[m_history_head] = now_ms;
    m_history_head = (m_history_head + 1) % HISTORY;
    if (m_history_n < HISTORY) {
        ++m_history_n;
    }
}

void NodMonitor::record(NodEnd kind, uint32_t duration_ms)
{
    ++m_ev.seq;
    m_ev.kind = kind;
    m_ev.duration_ms = duration_ms;
    m_ev.peak_deg = m_s.peak_deg;
    m_ev.base_deg = m_s.baseline_deg;
}

void NodMonitor::update(uint32_t now_ms, float pitch_deg, bool valid)
{
    if (m_blocked && reached(now_ms, m_blocked_until_ms)) {
        m_blocked = false;
    }
    if (!valid) {
        if ((m_s.in_dip || m_s.posture) && m_have_sample &&
            (now_ms - m_last_valid_ms) > m_p.stale_ms) {
            // The pose stopped being usable: abandon the dip without counting a
            // duration that was never observed.
            if (m_s.in_dip) {
                m_s.dip_ms = now_ms - m_dip_start_ms;
                record(NodEnd::Stale, m_s.dip_ms);
            }
            m_s.in_dip = false;
            m_s.posture = false;
            m_s.dip_ms = 0;
            m_suppress = false;
            m_have_sample = false;
        }
        refresh_recent(now_ms);
        return;
    }

    push_baseline(pitch_deg);
    const float base = baseline();
    m_s.baseline_deg = base;
    const float enter = base + m_p.enter_deg;
    const float exit = base + m_p.exit_deg;

    m_last_valid_ms = now_ms;
    m_have_sample = true;

    if (m_s.posture) {
        // A held head-down: no new dip until the head comes back up.
        if (pitch_deg <= exit) {
            m_s.posture = false;
        }
    } else if (m_s.in_dip) {
        // Duration is wall-clock from the first sample above `enter`: that is
        // how long the head was actually down, so a stalled frame cannot turn
        // a slow posture into a nod.
        m_s.dip_ms = now_ms - m_dip_start_ms;
        if (pitch_deg > m_s.peak_deg) {
            m_s.peak_deg = pitch_deg;
        }
        if (pitch_deg <= exit) {
            const uint32_t dur = m_s.dip_ms;
            if (m_suppress) {
                record(NodEnd::Blocked, dur);
            } else if (dur >= m_p.min_ms && dur <= m_p.max_ms) {
                count_nod(now_ms);
                record(NodEnd::Counted, dur);
            } else if (dur > m_p.max_ms) {
                // Recovered on the sample just past the cap: still a posture.
                record(NodEnd::TooLong, dur);
            } else {
                record(NodEnd::TooShort, dur);
            }
            m_s.in_dip = false;
            m_s.dip_ms = 0;
            m_suppress = false;
        } else if (m_s.dip_ms > m_p.max_ms) {
            // Held too long: this is a posture, not a nod.
            record(NodEnd::TooLong, m_s.dip_ms);
            m_s.in_dip = false;
            m_s.dip_ms = 0;
            m_suppress = false;
            m_s.posture = true;
        }
    } else if (pitch_deg >= enter) {
        m_s.in_dip = true;
        m_dip_start_ms = now_ms;
        m_s.dip_ms = 0;
        m_s.peak_deg = pitch_deg;
        // A dip that starts during the refractory window is tracked (so its
        // recovery is seen) but never counted.
        m_suppress = m_blocked;
    }

    refresh_recent(now_ms);
}
