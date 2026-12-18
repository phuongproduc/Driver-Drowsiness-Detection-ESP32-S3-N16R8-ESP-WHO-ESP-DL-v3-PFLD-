// Host-side tests for the head-nod rule.
//
//   python -m ziglang c++ -std=c++17 -O1 -o build/nod_test.exe \
//       test/nod_test.cpp main/nod.cpp
//
// A nod is a *dip-and-recovery* whose duration falls inside [min_ms, max_ms].
// The cases below are mostly about that band, because it is what separates a
// real nod from a held posture and from a single glitch frame: a pitch that
// stays high too long is a posture (no count), one that returns too quickly is
// a glitch (no count), and only a rise that comes back inside the band counts.

#include <cstdio>

#include "../main/nod.hpp"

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

// The pose is refreshed at 2 Hz, which is the rate the firmware requests.
constexpr uint32_t PERIOD = 500;

constexpr float UPRIGHT = -10.0f; // seated, well below any threshold
constexpr float NOD = 30.0f;      // a clear nod peak
constexpr float POSTURE = 35.0f;  // a held head-down
constexpr float BAD = 0.0f;       // placeholder value for invalid frames

struct Rig {
    NodMonitor m;
    uint32_t t = 0;

    void step(uint32_t dt, float pitch, bool valid = true)
    {
        t += dt;
        m.update(t, pitch, valid);
    }

    void samples(int n, float pitch, bool valid = true)
    {
        for (int i = 0; i < n; ++i) {
            step(PERIOD, pitch, valid);
        }
    }

    /// Enough upright samples (30 s) that the rolling baseline is the seated
    /// pose and a following posture cannot drag the median up with it.
    void prime()
    {
        samples(60, UPRIGHT);
    }

    /// One dip: enter, hold `hold` more samples, then recover.
    void nod(int hold)
    {
        step(PERIOD, NOD);
        samples(hold, NOD);
        step(PERIOD, UPRIGHT);
    }

    const NodState &s() const { return m.state(); }
};

void test_upright_never_counts()
{
    std::printf("test_upright_never_counts\n");
    Rig r;
    r.prime();
    r.samples(60, UPRIGHT);
    CHECK(r.s().nods == 0);
    CHECK(!r.s().in_dip);
    CHECK(!r.s().posture);
    CHECK(r.s().baseline_deg == UPRIGHT);
}

void test_single_frame_glitch_not_a_nod()
{
    std::printf("test_single_frame_glitch_not_a_nod\n");
    Rig r;
    r.prime();
    // One sample above the threshold, then straight back: 500 ms, under
    // min_ms, so it must not count.
    r.step(PERIOD, NOD);
    r.step(PERIOD, UPRIGHT);
    CHECK(r.s().nods == 0);
    CHECK(!r.s().in_dip);
}

void test_real_nod_counts_once()
{
    std::printf("test_real_nod_counts_once\n");
    Rig r;
    r.prime();
    r.nod(2); // 1500 ms dip-and-recovery
    CHECK(r.s().nods == 1);
    CHECK(r.s().has_last);
    CHECK(!r.s().in_dip);
    // Settling back to upright does not add more.
    r.samples(6, UPRIGHT);
    CHECK(r.s().nods == 1);
}

void test_posture_never_counts()
{
    std::printf("test_posture_never_counts\n");
    Rig r;
    r.prime();
    // Head held down for 10 s: a posture, not a nod.
    r.samples(20, POSTURE);
    CHECK(r.s().nods == 0);
    CHECK(!r.s().in_dip);
    CHECK(r.s().posture);
    // Coming back up clears the posture without a count.
    r.samples(2, UPRIGHT);
    CHECK(!r.s().posture);
    CHECK(r.s().nods == 0);
    // A genuine nod afterwards still counts.
    r.nod(2);
    CHECK(r.s().nods == 1);
}

void test_refractory_blocks_second_count()
{
    std::printf("test_refractory_blocks_second_count\n");
    Rig r;
    r.prime();
    r.nod(2);
    CHECK(r.s().nods == 1);
    // A second dip that starts inside the 1.5 s refractory window is tracked
    // but must not be counted.
    r.nod(2);
    CHECK(r.s().nods == 1);
    // After the window, a new nod counts.
    r.samples(8, UPRIGHT); // 4 s
    r.nod(2);
    CHECK(r.s().nods == 2);
}

void test_stale_pose_abandons_dip()
{
    std::printf("test_stale_pose_abandons_dip\n");
    Rig r;
    r.prime();
    r.step(PERIOD, NOD); // in a dip
    CHECK(r.s().in_dip);
    r.step(PERIOD, BAD, false); // 500 ms since last valid
    CHECK(r.s().in_dip);
    r.step(PERIOD, BAD, false); // 1000 ms
    r.step(PERIOD, BAD, false); // 1500 ms, not > stale_ms yet
    CHECK(r.s().in_dip);
    r.step(PERIOD, BAD, false); // 2000 ms -> stale
    CHECK(!r.s().in_dip);
    CHECK(r.s().nods == 0);
    // The unobserved time is not credited: a fresh dip needs its own duration.
    r.step(PERIOD, NOD); // restart
    CHECK(r.s().in_dip);
    CHECK(r.s().dip_ms == 0);
    r.samples(2, NOD);
    r.step(PERIOD, UPRIGHT);
    CHECK(r.s().nods == 1);
}

void test_min_and_max_duration_edges()
{
    std::printf("test_min_and_max_duration_edges\n");
    Rig r;
    r.prime();
    // Exactly 500 ms: below min_ms -> no count.
    r.step(PERIOD, NOD);
    r.step(PERIOD, UPRIGHT);
    CHECK(r.s().nods == 0);
    r.samples(4, UPRIGHT); // clear refractory (none set) / settle
    // Exactly 3000 ms: at max_ms -> counts (<=).
    r.step(PERIOD, NOD);       // start
    r.samples(5, NOD);         // +2500
    r.step(PERIOD, UPRIGHT);   // exit at +3000
    CHECK(r.s().nods == 1);
    r.samples(4, UPRIGHT);
    // 3500 ms: past max_ms -> posture, no count.
    r.samples(20, POSTURE);
    CHECK(r.s().nods == 1);
    CHECK(r.s().posture);
}

void test_threshold_edges()
{
    std::printf("test_threshold_edges\n");
    Rig r;
    r.prime();
    const NodParams p = r.m.params();
    const float enter = UPRIGHT + p.enter_deg;
    const float exit = UPRIGHT + p.exit_deg;
    // Exactly at enter must open (>=).
    r.step(PERIOD, enter);
    CHECK(r.s().in_dip);
    // Just above exit stays in the dip.
    r.step(PERIOD, exit + 0.001f);
    CHECK(r.s().in_dip);
    // Exactly at exit must close (<=).
    r.step(PERIOD, exit);
    CHECK(!r.s().in_dip);
}

void test_baseline_follows_pose()
{
    std::printf("test_baseline_follows_pose\n");
    Rig r;
    r.samples(60, -5.0f);
    CHECK(r.s().baseline_deg == -5.0f);
    // A nod is judged against the learned baseline, not a fixed zero.
    r.step(PERIOD, -5.0f + r.m.params().enter_deg); // exactly at enter
    CHECK(r.s().in_dip);
}

void test_recent_window()
{
    std::printf("test_recent_window\n");
    Rig r;
    r.prime();
    for (int k = 0; k < 3; ++k) {
        r.nod(2);
        r.samples(4, UPRIGHT); // 2 s, past the 1.5 s refractory
    }
    CHECK(r.s().nods == 3);
    CHECK(r.s().recent == 3);
    // Still inside the 60 s window after 30 s of quiet.
    r.samples(60, UPRIGHT);
    CHECK(r.s().recent == 3);
    // Past it: the total stays, the recent window empties.
    r.samples(70, UPRIGHT); // 35 s more -> 65 s
    CHECK(r.s().recent == 0);
    CHECK(r.s().nods == 3);
}

void test_reset()
{
    std::printf("test_reset\n");
    Rig r;
    r.prime();
    r.nod(2);
    CHECK(r.s().nods == 1);
    r.m.reset();
    CHECK(r.s().nods == 0);
    CHECK(r.s().recent == 0);
    CHECK(!r.s().in_dip);
    CHECK(!r.s().has_last);
    // Starts cleanly again.
    r.prime();
    r.nod(2);
    CHECK(r.s().nods == 1);
}

void test_clock_wrap()
{
    std::printf("test_clock_wrap\n");
    Rig r;
    r.t = 0xFFFFFF00u; // ~256 ms before the uint32 wrap
    r.samples(60, UPRIGHT); // prime, crossing the wrap
    CHECK(r.t < 0x8000u);   // really wrapped
    r.nod(2);
    CHECK(r.s().nods == 1);
    CHECK(r.s().has_last);
}

void test_event_log()
{
    std::printf("test_event_log\n");
    Rig r;
    r.prime();
    const uint32_t s0 = r.m.last_event().seq;
    // A counted nod emits Counted with a duration inside the band.
    r.nod(2);
    CHECK(r.m.last_event().seq == s0 + 1);
    CHECK(r.m.last_event().kind == NodEnd::Counted);
    CHECK(r.m.last_event().duration_ms >= r.m.params().min_ms);
    CHECK(r.m.last_event().duration_ms <= r.m.params().max_ms);
    // A one-frame dip emits TooShort.
    r.samples(4, UPRIGHT);
    r.step(PERIOD, NOD);
    r.step(PERIOD, UPRIGHT);
    CHECK(r.m.last_event().kind == NodEnd::TooShort);
    CHECK(r.s().nods == 1); // and it did not count
    // A held posture emits TooLong.
    r.samples(4, UPRIGHT);
    r.samples(20, POSTURE);
    CHECK(r.m.last_event().kind == NodEnd::TooLong);
    r.samples(2, UPRIGHT);
    // A dip abandoned by a stale pose emits Stale.
    r.step(PERIOD, NOD);
    r.step(PERIOD, BAD, false);
    r.step(PERIOD, BAD, false);
    r.step(PERIOD, BAD, false);
    r.step(PERIOD, BAD, false); // > stale_ms
    CHECK(r.m.last_event().kind == NodEnd::Stale);
    // A dip that recovers on the sample just PAST max_ms (never hit the during-
    // dip posture branch) must be labelled TooLong, not TooShort. This is the
    // exact hardware case: recovered at 3073 ms and was mislabelled.
    Rig r3;
    r3.prime();
    r3.step(PERIOD, NOD);      // start at +0
    r3.samples(5, NOD);        // +500 .. +2500
    r3.step(PERIOD, NOD);      // +3000 (dip_ms == max, not > max)
    r3.step(PERIOD, UPRIGHT);  // +3500 recovery, dur=3500 > max
    CHECK(r3.m.last_event().kind == NodEnd::TooLong);
    CHECK(r3.s().nods == 0);
    // A dip that recovers inside the refractory window emits Blocked.
    Rig r2;
    r2.prime();
    r2.nod(2); // counted, starts the refractory
    r2.step(PERIOD, NOD);
    r2.samples(2, NOD);
    r2.step(PERIOD, UPRIGHT);
    CHECK(r2.m.last_event().kind == NodEnd::Blocked);
    CHECK(r2.s().nods == 1); // still only the first one
}

} // namespace

int main()
{
    test_upright_never_counts();
    test_single_frame_glitch_not_a_nod();
    test_real_nod_counts_once();
    test_posture_never_counts();
    test_refractory_blocks_second_count();
    test_stale_pose_abandons_dip();
    test_min_and_max_duration_edges();
    test_threshold_edges();
    test_baseline_follows_pose();
    test_recent_window();
    test_reset();
    test_clock_wrap();
    test_event_log();

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
