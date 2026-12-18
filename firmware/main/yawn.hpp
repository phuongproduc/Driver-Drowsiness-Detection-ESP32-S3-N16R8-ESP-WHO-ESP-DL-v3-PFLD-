#pragma once

#include <cstdint>

/// Yawn detection from the mouth-opening ratio, as a pure state machine.
///
/// Why MAR and not a classifier: the clips show a closed mouth at MAR 0.04-0.09
/// and a yawn at 0.15-0.58 (PFLD-68 output, device-domain frames). A threshold
/// in that gap needs no training data at all, which matters because there is no
/// public mouth dataset available and one subject cannot train one.
///
/// The threshold alone is not enough: speech opens the mouth too, and so does
/// laughing. What separates a yawn is *duration* - the measured episodes are
/// 1.5-2.3 s of near-maximum opening - so the rule is "open, continuously, for
/// at least min_ms", with hysteresis so a 1-frame dip does not split one yawn
/// into two.
struct YawnParams {
    /// Enter above this. Measured: closed frames max 0.092, open frames min
    /// 0.145 (PFLD-68, device domain). 0.20 leaves margin on both sides.
    float mar_enter = 0.20f;
    /// Leave below this. Hysteresis: must sit above the closed-mouth maximum
    /// (0.092) so a real closure always ends the episode.
    float mar_exit = 0.12f;
    /// How long the mouth must stay open before it counts as a yawn.
    uint32_t min_ms = 800;
    /// After a counted yawn, ignore new starts for this long: one yawn seen
    /// twice as the mouth wobbles is worse than two yawns merged.
    uint32_t refractory_ms = 2000;
    /// Trailing window used for "repeated yawning" (a drowsiness cue).
    uint32_t window_ms = 60000;
    /// No valid landmarks for this long ends the current episode. A long
    /// inference gap must not be credited as mouth-open time.
    uint32_t stale_ms = 1500;
};

struct YawnState {
    bool mouth_open = false; ///< hysteresis state
    bool yawning = false;    ///< open long enough to be called a yawn right now
    uint32_t open_ms = 0;    ///< current episode length (observed time, dt-capped)
    uint32_t yawns = 0;      ///< counted since reset
    uint32_t recent = 0;     ///< counted inside the trailing window
    uint32_t last_yawn_ms = 0;
    bool has_last = false;
};

class YawnMonitor {
public:
    YawnMonitor() = default;
    explicit YawnMonitor(const YawnParams &p) : m_p(p) {}

    void reset();
    void update(uint32_t now_ms, float mar, bool valid);

    const YawnState &state() const { return m_s; }
    const YawnParams &params() const { return m_p; }

private:
    static constexpr int HISTORY = 8;

    void end_episode();
    void refresh_recent(uint32_t now_ms);

    YawnParams m_p{};
    YawnState m_s{};

    /// Time accumulates between *usable* samples only, so a run of frames
    /// without landmarks neither extends nor shortens the episode.
    bool m_have_sample = false;
    uint32_t m_last_valid_ms = 0;
    /// Already counted this episode (so a 3 s yawn is one yawn, not three).
    bool m_counted = false;
    uint32_t m_blocked_until_ms = 0;

    uint32_t m_history[HISTORY] = {0};
    int m_history_n = 0;
    int m_history_head = 0;
};
