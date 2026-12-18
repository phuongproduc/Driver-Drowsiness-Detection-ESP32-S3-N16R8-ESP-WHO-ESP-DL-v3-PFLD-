// Host-side tests for the yawn rule.
//
//   python -m ziglang c++ -std=c++17 -O1 -o build/yawn_test.exe \
//       test/yawn_test.cpp main/yawn.cpp
//
// The rule is "mouth open, continuously, for min_ms", so almost every case here
// is about the *duration* bookkeeping rather than the threshold: a dip that must
// not split one yawn, a re-open that must not double count, and a gap in the
// landmarks that must not be credited as open-mouth time.

#include <cstdio>

#include "../main/yawn.hpp"

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool ok, const char *expr, int line)
{
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("    FAIL line %d: %s\n", line, expr);
    }
}

#define CHECK(e) check((e), #e, __LINE__)

// Landmarks arrive at 2 Hz, which is the rate the firmware requests.
constexpr uint32_t PERIOD = 500;

constexpr float OPEN = 0.45f;   // clearly above mar_enter
constexpr float HALF = 0.15f;   // inside the hysteresis band
constexpr float CLOSED = 0.03f; // clearly below mar_exit
constexpr float BAD = -1.0f;    // "no usable landmarks"

struct Rig {
    YawnMonitor m;
    uint32_t t = 0;

    void step(uint32_t dt, float mar, bool valid = true)
    {
        t += dt;
        m.update(t, mar, valid);
    }

    /// `n` samples of the same value, one period apart.
    void samples(int n, float mar, bool valid = true)
    {
        for (int i = 0; i < n; ++i) {
            step(PERIOD, mar, valid);
        }
    }

    const YawnState &s() const { return m.state(); }
};

void test_closed_mouth_never_counts()
{
    std::printf("test_closed_mouth_never_counts\n");
    Rig r;
    r.samples(60, CLOSED); // 30 s
    CHECK(r.s().yawns == 0);
    CHECK(!r.s().mouth_open);
    CHECK(!r.s().yawning);
    CHECK(r.s().open_ms == 0);
}

void test_one_open_sample_is_not_a_yawn()
{
    std::printf("test_one_open_sample_is_not_a_yawn\n");
    Rig r;
    // The first sample starts the episode at 0 ms: there is nothing to measure
    // yet, so it must not count on its own.
    r.samples(1, OPEN);
    CHECK(r.s().mouth_open);
    CHECK(r.s().open_ms == 0);
    CHECK(r.s().yawns == 0);
    CHECK(!r.s().yawning);
}

void test_short_open_is_not_a_yawn()
{
    std::printf("test_short_open_is_not_a_yawn\n");
    Rig r;
    r.samples(1, OPEN);   // t=500, open_ms 0
    r.samples(1, OPEN);   // t=1000, open_ms 500
    r.samples(1, CLOSED); // t=1500 -> ends at 500 ms, under min_ms
    CHECK(r.s().yawns == 0);
    CHECK(!r.s().yawning);
    CHECK(!r.s().mouth_open);
    CHECK(r.s().open_ms == 0);
}

void test_open_for_min_ms_counts_once()
{
    std::printf("test_open_for_min_ms_counts_once\n");
    Rig r;
    r.samples(1, OPEN); // open_ms 0
    r.samples(1, OPEN); // 500
    CHECK(r.s().yawns == 0);
    r.samples(1, OPEN); // 1000 >= 800 -> counts
    CHECK(r.s().yawns == 1);
    CHECK(r.s().yawning);
    CHECK(r.s().has_last);
    CHECK(r.s().last_yawn_ms == r.t);

    // A long yawn is one yawn, not one per sample.
    r.samples(6, OPEN);
    CHECK(r.s().yawns == 1);
    CHECK(r.s().yawning);
    CHECK(r.s().open_ms == 4000);
}

void test_dip_inside_band_does_not_split()
{
    std::printf("test_dip_inside_band_does_not_split\n");
    Rig r;
    r.samples(1, OPEN);
    r.samples(1, OPEN);
    r.samples(1, HALF); // 1000 ms, still above mar_exit -> counts here
    CHECK(r.s().yawns == 1);
    CHECK(r.s().mouth_open);
    r.samples(1, OPEN);
    r.samples(1, HALF);
    r.samples(1, CLOSED); // the real end
    CHECK(r.s().yawns == 1);
    CHECK(!r.s().mouth_open);
}

void test_dip_below_exit_before_min_restarts()
{
    std::printf("test_dip_below_exit_before_min_restarts\n");
    Rig r;
    r.samples(1, OPEN);   // 0
    r.samples(1, OPEN);   // 500
    r.samples(1, CLOSED); // ends at 500: not a yawn
    CHECK(r.s().yawns == 0);
    CHECK(!r.s().mouth_open);

    // The next stretch has to earn its own min_ms.
    r.samples(1, OPEN); // restarts, open_ms 500
    CHECK(r.s().yawns == 0);
    r.samples(1, OPEN); // 1000
    CHECK(r.s().yawns == 1);
    r.samples(1, CLOSED);
    CHECK(r.s().yawns == 1);
}

void test_refractory_blocks_a_second_count()
{
    std::printf("test_refractory_blocks_a_second_count\n");
    Rig r;
    r.samples(3, OPEN); // counts at t=1500, refractory until 3500
    CHECK(r.s().yawns == 1);
    r.samples(1, CLOSED); // t=2000
    CHECK(!r.s().mouth_open);

    // Re-opens 500 ms after the closure: inside the 2 s refractory window.
    r.samples(3, OPEN); // t=2500, 3000 blocked; 3500 starts
    CHECK(r.s().yawns == 1);
    CHECK(!r.s().yawning);
    // A restart is credited one sampling interval, not the whole blocked time,
    // so 500 ms is still short of min_ms.
    CHECK(r.s().open_ms == 500);
    r.samples(1, OPEN); // t=4000 -> 1000 ms, now a second yawn
    CHECK(r.s().yawns == 2);
}

void test_stale_landmarks_end_episode_without_counting()
{
    std::printf("test_stale_landmarks_end_episode_without_counting\n");
    Rig r;
    r.samples(2, OPEN);        // t=1000, open_ms 500
    CHECK(r.s().open_ms == 500);
    r.samples(1, BAD, false);  // t=1500, 500 ms since the last usable sample
    CHECK(r.s().mouth_open);   // not stale yet
    r.samples(2, BAD, false);  // t=2000, 2500: 1500 ms, still not over the edge
    CHECK(r.s().mouth_open);
    r.samples(1, BAD, false);  // t=3000: 2000 ms -> stale
    CHECK(!r.s().mouth_open);
    CHECK(r.s().open_ms == 0);
    CHECK(r.s().yawns == 0);

    // The gap must not be credited: the new episode starts from 0, so the
    // first usable sample after 2.5 s of blindness is not a yawn.
    r.step(PERIOD, OPEN);
    CHECK(r.s().mouth_open);
    CHECK(r.s().open_ms == 0);
    CHECK(r.s().yawns == 0);
    r.samples(1, OPEN);
    CHECK(r.s().yawns == 0);
    r.samples(1, OPEN);
    CHECK(r.s().yawns == 1);
}

void test_invalid_frames_between_samples_do_not_inflate()
{
    std::printf("test_invalid_frames_between_samples_do_not_inflate\n");
    Rig r;
    r.samples(1, OPEN); // t=500, the yawn clock starts at 0
    // Eye frames keep arriving without landmarks. If the clock advanced per
    // call, these 400 ms would be enough to cross min_ms on their own.
    for (int i = 0; i < 4; ++i) {
        r.step(100, BAD, false);
    }
    CHECK(!r.s().yawns);
    // The next usable sample advances by the real gap (400 ms), not by the
    // number of calls, so the episode is at 400 ms and has not counted.
    r.step(0, OPEN);
    CHECK(r.s().open_ms == 400);
    CHECK(r.s().yawns == 0);
    // One period later it crosses 800 ms and counts, once.
    r.samples(1, OPEN);
    CHECK(r.s().yawns == 1);
}

void test_negative_mar_is_not_usable()
{
    std::printf("test_negative_mar_is_not_usable\n");
    Rig r;
    r.samples(10, -1.0f, true); // "valid" flag set, but geometry failed
    CHECK(r.s().yawns == 0);
    CHECK(!r.s().mouth_open);
}

void test_threshold_edges()
{
    std::printf("test_threshold_edges\n");
    Rig r;
    const YawnParams p = r.m.params();
    // Exactly at mar_enter must open (>=).
    r.samples(1, p.mar_enter);
    CHECK(r.s().mouth_open);
    // Exactly at mar_exit must close (<=).
    r.samples(1, p.mar_exit);
    CHECK(!r.s().mouth_open);
    // Just above mar_exit must stay open.
    r.samples(1, p.mar_enter);
    r.samples(1, p.mar_exit + 0.001f);
    CHECK(r.s().mouth_open);
}

void test_recent_window()
{
    std::printf("test_recent_window\n");
    Rig r;
    for (int k = 0; k < 3; ++k) {
        r.samples(3, OPEN);   // counts at the 3rd sample
        r.samples(4, CLOSED); // 2 s of quiet clears the refractory
    }
    CHECK(r.s().yawns == 3);
    CHECK(r.s().recent == 3);

    // Still inside the 60 s window.
    r.samples(80, CLOSED); // 40 s
    CHECK(r.s().recent == 3);
    CHECK(r.s().yawns == 3);

    // Past it: the count stays, the recent window empties.
    r.samples(60, CLOSED); // 30 s more -> 70 s
    CHECK(r.s().recent == 0);
    CHECK(r.s().yawns == 3);
}

void test_reset()
{
    std::printf("test_reset\n");
    Rig r;
    r.samples(3, OPEN);
    CHECK(r.s().yawns == 1);
    r.m.reset();
    CHECK(r.s().yawns == 0);
    CHECK(r.s().recent == 0);
    CHECK(!r.s().mouth_open);
    CHECK(!r.s().has_last);
    // And it starts cleanly again.
    r.samples(3, OPEN);
    CHECK(r.s().yawns == 1);
}

void test_clock_wrap()
{
    std::printf("test_clock_wrap\n");
    Rig r;
    r.t = 0xFFFFFF00u; // ~4.29e9 ms: wraps at boot+49 days
    r.samples(1, OPEN);
    r.samples(1, OPEN);
    CHECK(r.s().yawns == 0);
    r.samples(1, OPEN); // crosses the wrap
    CHECK(r.s().yawns == 1);
    CHECK(r.t < 0x1000u); // really wrapped
    r.samples(1, CLOSED);
    CHECK(!r.s().mouth_open);
    CHECK(r.s().yawns == 1);
}

} // namespace

int main()
{
    test_closed_mouth_never_counts();
    test_one_open_sample_is_not_a_yawn();
    test_short_open_is_not_a_yawn();
    test_open_for_min_ms_counts_once();
    test_dip_inside_band_does_not_split();
    test_dip_below_exit_before_min_restarts();
    test_refractory_blocks_a_second_count();
    test_stale_landmarks_end_episode_without_counting();
    test_invalid_frames_between_samples_do_not_inflate();
    test_negative_mar_is_not_usable();
    test_threshold_edges();
    test_recent_window();
    test_reset();
    test_clock_wrap();

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
