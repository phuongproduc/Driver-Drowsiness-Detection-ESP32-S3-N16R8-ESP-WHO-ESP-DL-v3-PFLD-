#pragma once

#include <cstdint>

/// Maps MQTT packet ids back to event sequence numbers.
///
/// A QoS1 publish gets a `msg_id`; the event carries a `seq`. The reporter may
/// only forget an event once the broker has acknowledged the *publish that
/// carried it*, so something has to remember the pairing. That something is
/// this small FIFO, and it is the part of the transport that is worth testing
/// on a host: an off-by-one here either loses an alarm event or re-sends it
/// forever, and neither shows up in a serial log.
///
/// `msg_id` is a `uint16_t` that wraps, so comparisons use the same signed
/// difference trick as the millisecond clock — otherwise the tracker would
/// consider everything acknowledged the moment the counter rolls over.
class AckTracker {
public:
    static constexpr int CAP = 16;

    void clear();

    /// Remember that `seq` was published as `msg_id`.
    /// Returns false when the tracker is full; the caller must stop publishing
    /// until acknowledgements drain it, or the pairing would be lost.
    bool note(uint16_t msg_id, uint32_t seq);

    /// A PUBACK arrived for `msg_id`. Drops that entry and anything older, and
    /// returns the highest `seq` now acknowledged, or -1 if nothing matched.
    int32_t ack(uint16_t msg_id);

    int size() const { return m_count; }
    bool full() const { return m_count == CAP; }

    /// Wrap-safe `a` is not after `b`.
    static bool not_after(uint16_t a, uint16_t b);

private:
    struct Entry {
        uint16_t msg_id = 0;
        uint32_t seq = 0;
    };

    Entry m_e[CAP];
    int m_count = 0;
};
