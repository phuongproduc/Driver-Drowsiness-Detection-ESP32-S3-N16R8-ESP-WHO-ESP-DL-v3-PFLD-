#include "ack_tracker.hpp"

void AckTracker::clear()
{
    m_count = 0;
}

bool AckTracker::not_after(uint16_t a, uint16_t b)
{
    // Signed 16-bit difference: true for a == b, and for a 5 behind b across
    // the 65535 -> 0 wrap. A plain `a <= b` would call every id "older" right
    // after the rollover.
    return (int16_t)(a - b) <= 0;
}

bool AckTracker::note(uint16_t msg_id, uint32_t seq)
{
    if (m_count == CAP) {
        return false;
    }
    m_e[m_count].msg_id = msg_id;
    m_e[m_count].seq = seq;
    ++m_count;
    return true;
}

int32_t AckTracker::ack(uint16_t msg_id)
{
    int drop = 0;
    while (drop < m_count && not_after(m_e[drop].msg_id, msg_id)) {
        ++drop;
    }
    if (drop == 0) {
        // Either a duplicate acknowledgement or one for a publish that has
        // already been dropped: nothing to do, and definitely no rewinding.
        return -1;
    }
    int32_t highest = (int32_t)m_e[drop - 1].seq;
    for (int i = drop; i < m_count; ++i) {
        m_e[i - drop] = m_e[i];
    }
    m_count -= drop;
    return highest;
}
