#pragma once

#include <cstdint>

/// Head-nod detection from the PnP pitch, as a pure state machine.
///
/// Why a *duration band* and not a threshold alone: the same pitch excursion
/// above ~20 deg means two different things depending on how long it lasts. A
/// driver who tips their head forward for 0.5-2 s and snaps back has nodded
/// (a drowsiness cue); a head held down for many seconds is a *posture*, which
/// the head-down timer already covers and which is not a nod. A single peak
/// threshold cannot tell them apart, so a nod is defined as a dip-and-recovery
/// whose duration falls inside [min_ms, max_ms].
///
/// Measured (PFLD-68 pitch, device domain, `docs/results.md` section 7.6):
/// upright sits at roughly -14..-3 deg, a real nod peaks at +20..+42 deg and
/// recovers inside 1.2-1.6 s, while a held head-down posture lasts 6.5-10 s.
/// The baseline is an online median of recent pitch, so the threshold follows
/// the seated pose instead of a fixed number.
///
/// It is deliberately not wired into the alarm: a nod is reported and counted,
/// never fed into PERCLOS or DROWSY, until a nod rule has been validated
/// against drowsy driving rather than deliberate nods.
struct NodParams {
    /// Enter a dip when pitch rises to at least baseline + this. Measured nod
    /// peaks are baseline + 28..+50; upright peaks never reach baseline + 20.
    float enter_deg = 20.0f;
    /// Leave the dip when pitch falls back below baseline + this. Hysteresis
    /// so one wobble at the top does not split a single nod in two.
    float exit_deg = 10.0f;
    /// A dip this short is a glitch, not a nod. The pose solves at 2 Hz, so a
    /// single spurious frame spans ~500 ms; a real nod lasts at least ~1 s.
    uint32_t min_ms = 700;
    /// A head held down this long is a posture, not a nod: stop counting it
    /// and wait for recovery before a new dip can start.
    uint32_t max_ms = 3000;
    /// After a counted nod, ignore new starts for this long.
    uint32_t refractory_ms = 1500;
    /// Trailing window used for "repeated nodding" (a drowsiness cue).
    uint32_t window_ms = 60000;
    /// No usable pose for this long ends the current dip without counting it.
    uint32_t stale_ms = 1500;
    /// Samples of pitch kept for the upright-baseline median (32 s at 2 Hz).
    int baseline_ring = 64;
    /// Baseline is the floor until this many samples exist.
    int baseline_min = 16;
    /// Baseline used before the ring is full.
    float baseline_floor_deg = 0.0f;
};

struct NodState {
    bool in_dip = false;       ///< currently above the enter threshold
    bool posture = false;      ///< held past max_ms: waiting for recovery
    uint32_t dip_ms = 0;       ///< current dip length (observed time, dt-capped)
    float peak_deg = 0.0f;     ///< deepest pitch of the current dip
    uint32_t nods = 0;         ///< counted since reset
    uint32_t recent = 0;       ///< counted inside the trailing window
    uint32_t last_nod_ms = 0;
    bool has_last = false;
    float baseline_deg = 0.0f; ///< current upright baseline
};

/// How a dip ended. Reported once per completed dip so the device can prove its
/// own counter against real hardware: the 1 Hz status log cannot resolve a 1-2 s
/// event, but a per-dip record carries the exact duration and the decision.
enum class NodEnd : uint8_t {
    None = 0,
    Counted,   ///< recovered inside [min_ms, max_ms]
    TooShort,  ///< recovered below min_ms (glitch)
    TooLong,   ///< held past max_ms (posture)
    Blocked,   ///< recovered but inside the refractory window
    Stale,     ///< pose went unusable mid-dip
};

/// One completed dip. `seq` increments per event, so the consumer can log each
/// dip exactly once.
struct NodEvent {
    uint32_t seq = 0;
    NodEnd kind = NodEnd::None;
    uint32_t duration_ms = 0;
    float peak_deg = 0.0f;
    float base_deg = 0.0f;
};

inline const char *nod_end_name(NodEnd k)
{
    switch (k) {
    case NodEnd::Counted: return "counted";
    case NodEnd::TooShort: return "too_short";
    case NodEnd::TooLong: return "too_long";
    case NodEnd::Blocked: return "refractory";
    case NodEnd::Stale: return "pose_stale";
    default: return "none";
    }
}

class NodMonitor {
public:
    NodMonitor() = default;
    explicit NodMonitor(const NodParams &p) : m_p(p) {}

    void reset();
    void update(uint32_t now_ms, float pitch_deg, bool valid);

    const NodState &state() const { return m_s; }
    const NodParams &params() const { return m_p; }
    /// The most recent completed dip (for the event log). `seq` changes once per
    /// dip, so the caller can log each exactly once.
    const NodEvent &last_event() const { return m_ev; }

private:
    static constexpr int RING = 64;
    static constexpr int HISTORY = 8;

    void push_baseline(float pitch_deg);
    float baseline() const;
    void refresh_recent(uint32_t now_ms);
    void count_nod(uint32_t now_ms);
    void record(NodEnd kind, uint32_t duration_ms);

    NodParams m_p{};
    NodState m_s{};
    NodEvent m_ev{};

    bool m_have_sample = false;
    uint32_t m_last_valid_ms = 0;
    /// When the current dip first crossed the enter threshold (wall-clock).
    uint32_t m_dip_start_ms = 0;
    /// Already counted or started while blocked, so recovery must not count.
    bool m_suppress = false;
    /// Refractory latch: a bool, not a sentinel deadline, so it is correct even
    /// when `now_ms` has its high bit set (uptime past ~24.8 days).
    bool m_blocked = false;
    uint32_t m_blocked_until_ms = 0;

    float m_ring[RING] = {0};
    int m_ring_len = 0;
    int m_ring_head = 0;

    uint32_t m_history[HISTORY] = {0};
    int m_history_n = 0;
    int m_history_head = 0;
};
