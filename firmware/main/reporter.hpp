#pragma once

#include <cstddef>
#include <cstdint>

#include "unverified.hpp"

/// One sample of everything the device knows, ready to be serialised.
///
/// Deliberately a plain struct with no dependency on the monitor types: the
/// reporter decides *what to send and when*, and the transport decides how.
/// `level`/`obs` hold the numeric values of `Level`/`Obs`; the serialiser maps
/// them back to names so the wire format cannot drift from the enums.
struct Snapshot {
    uint32_t uptime_ms = 0;
    uint8_t level = 0;
    uint8_t obs = 0;
    float perclos = 0.0f;
    float coverage = 0.0f;
    float iod = 0.0f;
    float p_left = -1.0f;
    float p_right = -1.0f;
    float mar = -1.0f;
    /// Head pose from the PFLD-68 landmarks, in degrees (see `pnp.hpp`).
    /// `nod` is pitch: positive = chin towards the chest. Only valid when
    /// `pose_valid`; the serialiser sends null otherwise, because a signed angle
    /// has no spare value to mean "not computed".
    float nod = 0.0f;
    float yaw = 0.0f;
    bool pose_valid = false;
    uint32_t yawns = 0;
    uint32_t yawns_recent = 0;
    bool alarm_active = false;
    uint32_t sounding_ms = 0;
    /// The head-down timer. Separate from `level`: UNVERIFIED is not a
    /// drowsiness level and must not be stored as one.
    UnverifiedStage unv = UnverifiedStage::Idle;
};

enum class EventKind : uint8_t {
    Boot = 0,   ///< seq 0 of a boot; makes backfilled logs self-describing
    AlarmOn,    ///< the held alarm started sounding
    AlarmOff,   ///< the held alarm went quiet
    Yawn,       ///< a yawn was counted
    ObsChange,  ///< observability changed (eyes hidden, face lost, too small...)
};

const char *event_kind_name(EventKind k);

/// A state transition worth keeping. Telemetry is periodic and lossy; events
/// are rare and must survive a dropped link, hence the sequence number and the
/// resumable acknowledgement.
struct Event {
    uint32_t seq = 0;
    uint32_t uptime_ms = 0;
    EventKind kind = EventKind::Boot;
    uint8_t level = 0;
    uint8_t obs = 0;
    uint32_t aux = 0; ///< AlarmOn/Off: sounding_ms; Yawn: total count; ObsChange: previous obs
};

struct ReporterConfig {
    /// Telemetry period. 200 ms = 5 Hz, the UDP rate.
    uint32_t telemetry_period_ms = 200;
};

/// Paces telemetry and keeps a bounded ring of unacknowledged events.
///
/// Two behaviours are deliberate and host-tested:
///
///   * **No catch-up burst.** If a frame takes 300 ms, one packet is sent, not
///     two to "make up" for the lost slot. A burst after a stall would hit the
///     server with a spike exactly when the device was already struggling.
///   * **Events survive until acknowledged.** The ring holds the newest N; if
///     the link is down long enough to overflow it, `dropped()` counts what was
///     lost instead of silently renumbering. `ack_through()` only moves forward,
///     so a duplicated acknowledgement cannot resurrect old events.
class Reporter {
public:
    static constexpr int RING = 48;

    Reporter() = default;
    explicit Reporter(const ReporterConfig &cfg) : m_cfg(cfg) {}

    /// Start a session: emits the Boot event (seq 0).
    void begin(uint32_t now_ms);

    /// Call once per processed frame.
    void on_frame(const Snapshot &s);

    /// True once per telemetry period, and only once (the caller must consume
    /// it). The first call after `begin()` is always due, so the server sees
    /// the device immediately.
    bool take_telemetry();
    uint32_t telemetry_sent() const { return m_telemetry_sent; }
    uint32_t telemetry_seq() const { return m_telemetry_seq; }

    /// Number of events not yet acknowledged, oldest first.
    std::size_t pending() const { return m_count; }
    const Event *event(std::size_t i) const;
    /// Drop every unacknowledged event with seq <= `seq`. Never moves back.
    void ack_through(uint32_t seq);

    uint32_t next_seq() const { return m_next_seq; }
    uint32_t dropped() const { return m_dropped; }

    const ReporterConfig &config() const { return m_cfg; }

private:
    void push(uint32_t now_ms, EventKind kind, uint8_t level, uint8_t obs, uint32_t aux);

    ReporterConfig m_cfg{};

    Event m_events[RING];
    int m_head = 0;  ///< index of the oldest unacknowledged event
    int m_count = 0;
    uint32_t m_next_seq = 0;
    uint32_t m_dropped = 0;

    bool m_have_state = false;
    uint8_t m_last_level = 0;
    uint8_t m_last_obs = 0;
    uint32_t m_last_yawns = 0;
    bool m_last_alarm = false;

    bool m_started = false;
    uint32_t m_last_telemetry_ms = 0;
    bool m_telemetry_due = false;
    uint32_t m_telemetry_sent = 0;
    uint32_t m_telemetry_seq = 0;
};

// --- payloads ---------------------------------------------------------------
// Flat JSON: one row per packet, no nested objects, so both MySQL's JSON column
// and a plain column mapping can consume it without a schema walker.

/// Periodic telemetry (UDP datagram, and the body of a TCP snapshot).
bool telemetry_json(char *buf, std::size_t cap, const char *device_id,
                    uint32_t boot_id, uint32_t telemetry_seq, const Snapshot &s);

/// One event (MQTT QoS1 payload, and the body of a TCP backfill record).
bool event_json(char *buf, std::size_t cap, const char *device_id,
                uint32_t boot_id, const Event &e);

/// MQTT last-will. Sent by the broker when the device disappears, so it must
/// be pushed at connect time, not at death.
bool lwt_json(char *buf, std::size_t cap, const char *device_id,
              uint32_t boot_id, const char *reason);
