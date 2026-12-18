// Host-side tests for the PERCLOS / observability core.
//
// The point of these tests is the one behaviour that cannot be checked on a
// desk: eyes that cannot be observed must never turn into a drowsiness alarm.
//
// Build & run (no ESP32 needed):
//   python -m ziglang c++ -std=c++17 -O1 -o build/monitor_test.exe \
//       test/monitor_test.cpp main/drowsiness.cpp
//   build/monitor_test.exe

#include <cmath>
#include <cstdio>
#include <string>

#include "../main/drowsiness.hpp"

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

void check_near(float got, float want, float tol, const char *expr, int line)
{
    ++g_checks;
    if (std::fabs(got - want) > tol) {
        ++g_failures;
        std::printf("    FAIL line %d: %s = %.4f, want %.4f +/- %.4f\n", line, expr, got, want, tol);
    }
}

#define CHECK(e) check((e), #e, __LINE__)
#define CHECK_NEAR(g, w, t) check_near((g), (w), (t), #g " ~= " #w, __LINE__)

constexpr float OPEN = 0.02f;
constexpr float CLOSED = 0.98f;
constexpr float UNSURE = 0.5f;

struct Rig {
    DrowsinessMonitor mon;
    uint32_t t = 0;

    void step(uint32_t dt_ms, Obs o, float pl, float pr, bool frontal = true)
    {
        t += dt_ms;
        mon.update(t, o, pl, pr, frontal);
    }

    void run(uint32_t dur_ms, uint32_t period, Obs o, float pl, float pr,
             bool frontal = true)
    {
        for (uint32_t e = 0; e < dur_ms; e += period) {
            step(period, o, pl, pr, frontal);
        }
    }

    // Alternate closed/open blocks: closed_ms shut out of every period_ms.
    void cycle(uint32_t total_ms, uint32_t step_ms, uint32_t closed_ms, uint32_t period_ms, Obs obs_open,
               Obs obs_closed, float p_open, float p_closed)
    {
        for (uint32_t e = 0; e < total_ms; e += step_ms) {
            const bool shut = (e % period_ms) < closed_ms;
            step(step_ms, shut ? obs_closed : obs_open, shut ? p_closed : p_open, shut ? p_closed : p_open);
        }
    }
};

void test_alert_60s()
{
    std::printf("test_alert_60s\n");
    Rig r;
    r.run(61000, 100, Obs::Observable, OPEN, OPEN);
    const Verdict &v = r.mon.verdict();
    CHECK(v.level == Level::Awake);
    CHECK_NEAR(v.perclos, 0.0f, 0.001f);
    CHECK(v.coverage > 0.95f);
    CHECK(v.window_full);
    CHECK(v.reliable);
    CHECK(v.closed_run_ms == 0);
}

void test_blink_perclos_drowsy()
{
    std::printf("test_blink_perclos_drowsy\n");
    Rig r;
    // 60% duty cycle of 600 ms closures: high PERCLOS, no single microsleep.
    r.cycle(21000, 100, 600, 1000, Obs::Observable, Obs::Observable, OPEN, CLOSED);
    const Verdict &v = r.mon.verdict();
    CHECK_NEAR(v.perclos, 0.6f, 0.05f);
    CHECK(v.closed_run_ms < 1000); // must not have latched microsleep
    CHECK(v.level == Level::Drowsy);
}

void test_microsleep()
{
    std::printf("test_microsleep\n");
    Rig r;
    r.run(5000, 100, Obs::Observable, OPEN, OPEN);
    CHECK(r.mon.verdict().level == Level::Awake);
    r.run(1200, 100, Obs::Observable, CLOSED, CLOSED);
    const Verdict &v = r.mon.verdict();
    CHECK(v.level == Level::Microsleep);
    CHECK(v.closed_run_ms >= 1000);
}

/// Hardware P0-2a regression: an occluding hand produced apparently
/// observable pairs whose average was "closed" (0.731 / 0.971 and worse), and
/// the averaged gate credited 1463 ms of run into a false CONTINUOUS alarm.
/// PERCLOS may still record those frames as closed samples - the measurement
/// is permissive on purpose - but the microsleep alarm requires both eyes
/// strongly closed, which occlusion never produced on this rig.
void test_occlusion_pair_does_not_trigger_microsleep()
{
    std::printf("test_occlusion_pair_does_not_trigger_microsleep\n");
    Rig r;
    r.run(5000, 100, Obs::Observable, OPEN, OPEN);
    // The exact shape of the failure: weak-left pairs for 2.4 s.
    r.run(1200, 100, Obs::Observable, 0.363f, 0.719f);
    r.run(1200, 100, Obs::Observable, 0.731f, 0.971f);
    const Verdict &v = r.mon.verdict();
    CHECK(v.level != Level::Microsleep);
    CHECK(v.perclos > 0.0f);       // the frames still count for the measurement
    CHECK(v.closed_run_ms >= 1000); // the permissive run did grow

    // A genuinely strong pair still alarms, so the gate did not just go deaf.
    Rig s;
    s.run(5000, 100, Obs::Observable, OPEN, OPEN);
    s.run(1500, 100, Obs::Observable, 0.90f, 0.97f);
    CHECK(s.mon.verdict().level == Level::Microsleep);
}

/// Hardware P0-2b regression: with the head turned 25-31 deg, BOTH
/// foreshortened eye crops read "closed" at p >= 0.85 on open eyes (measured
/// L=0.993 R=0.984 at yaw 25.2), and the strong run built 1591 ms of "evidence"
/// into a false CONTINUOUS alarm. Eye-state evidence is only evidence-grade
/// while the aperture faces the lens: a non-frontal frame still feeds PERCLOS,
/// but must never build the microsleep run - and a head turn in the middle of
/// a real closure must restart it.
void test_turned_head_blocks_microsleep_evidence()
{
    std::printf("test_turned_head_blocks_microsleep_evidence\n");
    Rig r;
    r.run(5000, 100, Obs::Observable, OPEN, OPEN);
    // The P0-2b shape: strong pairs for 2 s while the head is turned.
    r.run(2000, 100, Obs::Observable, 0.99f, 0.98f, false);
    const Verdict &v = r.mon.verdict();
    CHECK(v.level != Level::Microsleep);
    CHECK(v.closed_run_strong_ms == 0);
    CHECK(v.closed_run_ms >= 1000); // the measurement still saw "closed" frames

    // The same pairs with the head frontal are genuine evidence.
    Rig s;
    s.run(5000, 100, Obs::Observable, OPEN, OPEN);
    s.run(1500, 100, Obs::Observable, 0.99f, 0.98f, true);
    CHECK(s.mon.verdict().level == Level::Microsleep);

    // A head turn in the middle of a real closure restarts the strong run,
    // while the permissive measurement run keeps growing.
    Rig t;
    t.run(5000, 100, Obs::Observable, OPEN, OPEN);
    t.run(600, 100, Obs::Observable, CLOSED, CLOSED, true);
    t.run(600, 100, Obs::Observable, CLOSED, CLOSED, false);
    t.run(600, 100, Obs::Observable, CLOSED, CLOSED, true);
    const Verdict &w = t.mon.verdict();
    CHECK(w.closed_run_ms >= 1000);
    CHECK(w.closed_run_strong_ms <= 600);
    CHECK(w.level != Level::Microsleep);
}

void test_face_lost_is_not_drowsy()
{
    std::printf("test_face_lost_is_not_drowsy\n");
    Rig r;
    r.run(10000, 100, Obs::Observable, OPEN, OPEN);
    r.run(50000, 100, Obs::FaceLost, 0, 0);
    const Verdict &v = r.mon.verdict();
    CHECK(v.level == Level::Unreliable);
    CHECK_NEAR(v.perclos, 0.0f, 0.001f);
    CHECK(v.coverage < 0.20f);
    CHECK(v.level != Level::Drowsy);
}

void test_hidden_eyes_is_not_drowsy()
{
    std::printf("test_hidden_eyes_is_not_drowsy\n");
    Rig r;
    // 0.8 s of "eyes closed" then 1.2 s where we cannot see them at all.
    // PERCLOS among observed frames is 1.0, but only 40% of the window was
    // observed, so the correct answer is "cannot tell", never "drowsy".
    for (uint32_t e = 0; e < 60000; e += 100) {
        const bool visible = (e % 2000) < 800;
        if (visible) {
            r.step(100, Obs::Observable, CLOSED, CLOSED);
        } else {
            r.step(100, Obs::EyesHidden, UNSURE, UNSURE);
        }
    }
    const Verdict &v = r.mon.verdict();
    CHECK_NEAR(v.perclos, 1.0f, 0.01f);
    CHECK(v.coverage < 0.5f);
    CHECK(v.level == Level::Unreliable);
    CHECK(v.level != Level::Drowsy);
}

/// Hardware, 2026-11-27: at ~20 cm with the eyes open, the classifier read
/// closed and the board raised MICROSLEEP. The close-range gate must make that
/// frame non-observable, and it must not leave a strong run that a later frame
/// can finish; a genuine closure after moving back must still alarm.
void test_too_close_is_not_drowsy()
{
    std::printf("test_too_close_is_not_drowsy\n");
    Rig r;
    r.run(5000, 100, Obs::Observable, OPEN, OPEN);
    r.run(3000, 100, Obs::TooClose, CLOSED, CLOSED);
    const Verdict &v = r.mon.verdict();
    CHECK(v.level != Level::Microsleep);
    CHECK(v.closed_run_ms == 0);
    CHECK(v.closed_run_strong_ms == 0);

    r.run(1500, 100, Obs::Observable, CLOSED, CLOSED);
    CHECK(r.mon.verdict().level == Level::Microsleep);
}

void test_stale_gap_does_not_pad_coverage()
{
    std::printf("test_stale_gap_does_not_pad_coverage\n");
    Rig r;
    r.run(20000, 100, Obs::Observable, OPEN, OPEN);
    const uint32_t obs_before = r.mon.verdict().observed_ms;

    // 40 s with no frames at all, then one lone frame.
    r.t += 40000;
    r.mon.update(r.t, Obs::Observable, OPEN, OPEN);
    const Verdict &v = r.mon.verdict();

    CHECK(v.observed_ms <= obs_before + 400); // the gap was not credited
    CHECK(v.coverage < 0.40f);
    CHECK(v.level == Level::Unreliable);
}

void test_one_eye_suffices()
{
    std::printf("test_one_eye_suffices\n");
    Rig m;
    for (uint32_t e = 0; e < 21000; e += 100) {
        const bool shut = (e % 1000) < 600;
        m.step(100, Obs::Observable, shut ? CLOSED : OPEN, UNSURE);
    }
    const Verdict &v = m.mon.verdict();
    CHECK(v.observed_ms > 19000);
    CHECK_NEAR(v.perclos, 0.6f, 0.05f);
    CHECK(v.level == Level::Drowsy);
}

/// One eye reading "closed" while the other reads "open" is a bad crop, not a
/// wink: a blink closes both. Averaging the pair would have counted the bad
/// crop as half a closure, which is exactly how a false CONTINUOUS alarm was
/// produced on a pair of open eyes on hardware.
void test_eyes_disagree_is_a_bad_crop()
{
    std::printf("test_eyes_disagree_is_a_bad_crop\n");
    CHECK(eyes_disagree(0.99f, 0.03f, 0.5f));
    CHECK(eyes_disagree(0.02f, 0.98f, 0.5f));
    // A real blink, a real open pair, and one unsure eye are all fine.
    CHECK(!eyes_disagree(0.93f, 0.97f, 0.5f));
    CHECK(!eyes_disagree(0.02f, 0.06f, 0.5f));
    CHECK(!eyes_disagree(0.99f, 0.55f, 0.5f));
    CHECK(eyes_disagree(0.99f, 0.45f, 0.5f));
    // No measurement to compare: the other gates decide, not this one.
    CHECK(!eyes_disagree(-1.0f, 0.99f, 0.5f));
    CHECK(!eyes_disagree(0.99f, -1.0f, 0.5f));
}

void test_both_eyes_unsure_counts_as_unobserved()
{
    std::printf("test_both_eyes_unsure_counts_as_unobserved\n");
    Rig r;
    r.run(60000, 100, Obs::Observable, UNSURE, UNSURE);
    const Verdict &v = r.mon.verdict();
    CHECK(v.observed_ms == 0);
    CHECK(v.level == Level::Unreliable);
}

/// -1 is the "no measurement" sentinel the frame loop hands over when the crop
/// was too dark or too flat to classify. It must not be read as a very
/// confident "closed" (which is what |p - 0.5| alone would make of it).
void test_missing_measurement_is_ignored()
{
    std::printf("test_missing_measurement_is_ignored\n");
    Rig r;
    r.run(60000, 100, Obs::Observable, -1.0f, -1.0f);
    const Verdict &v = r.mon.verdict();
    CHECK(v.observed_ms == 0);
    CHECK(v.closed_run_ms == 0);
    CHECK(v.level == Level::Unreliable);

    // One real eye still counts, and a missing one must not drag the average.
    Rig s;
    s.run(21000, 100, Obs::Observable, CLOSED, -1.0f);
    const Verdict &w = s.mon.verdict();
    CHECK(w.observed_ms > 19000);
    CHECK_NEAR(w.perclos, 1.0f, 0.02f);
    // Continuous closure is direct evidence, so the level is Microsleep
    // rather than Drowsy; what matters here is that the missing eye did not
    // zero out the observation.
    CHECK(w.level == Level::Drowsy || w.level == Level::Microsleep);
    CHECK(w.closed_run_ms > 1000);
}

void test_hysteresis_release()
{
    std::printf("test_hysteresis_release\n");
    Rig r;
    r.cycle(21000, 100, 600, 1000, Obs::Observable, Obs::Observable, OPEN, CLOSED);
    CHECK(r.mon.verdict().level == Level::Drowsy);
    r.run(60000, 100, Obs::Observable, OPEN, OPEN);
    const Verdict &v = r.mon.verdict();
    CHECK(v.perclos <= 0.10f);
    CHECK(v.level == Level::Awake);
}

void test_reset()
{
    std::printf("test_reset\n");
    Rig r;
    r.cycle(21000, 100, 600, 1000, Obs::Observable, Obs::Observable, OPEN, CLOSED);
    CHECK(r.mon.verdict().level == Level::Drowsy);
    r.mon.reset();
    const Verdict &v = r.mon.verdict();
    CHECK(v.level == Level::Init);
    CHECK(v.observed_ms == 0);
    CHECK_NEAR(v.perclos, 0.0f, 0.0001f);
}

/// Real capture, 2026-11-20: the face left the frame right after two closed
/// frames and the 1 Hz line printed perclos=1.000 with L=-1 R=-1 while the
/// subject was awake. The level was UNRELIABLE, so nothing alarmed, but a
/// 100 % ratio over 200 ms of observation must not be published as PERCLOS:
/// it lands in telemetry and on the server as a drowsiness sample.
void test_tiny_observation_reports_no_perclos()
{
    std::printf("test_tiny_observation_reports_no_perclos\n");
    Rig r;
    r.run(6000, 100, Obs::Observable, OPEN, OPEN);
    r.run(200, 100, Obs::Observable, CLOSED, CLOSED);
    r.run(4000, 100, Obs::FaceLost, -1.0f, -1.0f);
    const Verdict &v = r.mon.verdict();
    CHECK(v.observed_ms >= 1000); // the 6 s of open frames is still in the window
    CHECK_NEAR(v.perclos, 0.0f, 0.05f); // 200 ms closed out of ~6 s observed
    CHECK(v.level != Level::Drowsy);

    // Same thing from a standing start: only two closed frames were ever seen.
    Rig s;
    s.run(200, 100, Obs::Observable, CLOSED, CLOSED);
    s.run(4000, 100, Obs::FaceLost, -1.0f, -1.0f);
    const Verdict &sv = s.mon.verdict();
    CHECK(sv.observed_ms < 1000);
    CHECK_NEAR(sv.perclos, 0.0f, 0.0001f);
    CHECK(sv.level == Level::Unreliable);
}

/// A closed run is frozen, not reset, through a gap shorter than
/// grace_unobserved_ms. That is right for one dropped frame during a blink, but
/// the frozen frame also lets a run span much more real time than it observed:
/// at 5 fps with a moving crop, 1 s of closed frames spread over 2.4 s becomes
/// MICROSLEEP while the eye was only seen for 40 % of the run. Continuous
/// closure has to be continuously observed.
void test_microsleep_needs_a_dense_run()
{
    std::printf("test_microsleep_needs_a_dense_run\n");
    Rig r;
    r.run(5000, 100, Obs::Observable, OPEN, OPEN);
    for (int i = 0; i < 14; ++i) {
        r.step(100, Obs::Observable, CLOSED, CLOSED);
        r.step(150, Obs::EyesHidden, -1.0f, -1.0f);
    }
    r.step(100, Obs::Observable, CLOSED, CLOSED);
    const Verdict &v = r.mon.verdict();
    CHECK(v.closed_run_ms >= 1000); // the run survived every gap
    CHECK(v.closed_run_obs_ms >= 1000);
    CHECK(v.level != Level::Microsleep);

    // The same cadence, observed throughout, is a genuine microsleep: the gate
    // rejects the stitching, not long closures.
    Rig s;
    s.run(5000, 100, Obs::Observable, OPEN, OPEN);
    for (int i = 0; i < 14; ++i) {
        s.step(100, Obs::Observable, CLOSED, CLOSED);
        s.step(150, Obs::Observable, CLOSED, CLOSED);
    }
    CHECK(s.mon.verdict().level == Level::Microsleep);
}

/// Hardware, 2026-11-21: 9.4 s of genuinely closed eyes at ~3.3 fps produced
/// run=9440 ms but never MICROSLEEP. run_dense compared credited observation
/// against raw wall-clock time; the old max_dt_ms=250 against ~300 ms frames
/// credited only ~0.82 of real time, below the then-0.85 min_run_density, so no
/// closure at this frame rate could ever pass. Both sides of the ratio must use
/// the same capped dt, and the cap must not sit under the nominal interval.
void test_microsleep_at_low_frame_rate()
{
    std::printf("test_microsleep_at_low_frame_rate\n");
    Rig r;
    r.run(5000, 300, Obs::Observable, OPEN, OPEN);
    // 10 s of closed frames at the measured cadence and jitter. Every interval
    // is below max_dt_ms (400), so credited time tracks the real cadence.
    const uint32_t gaps[] = {300, 320, 290, 310, 285, 330, 295, 300};
    uint32_t elapsed = 0;
    int i = 0;
    while (elapsed < 10000) {
        const uint32_t d = gaps[i++ % 8];
        r.step(d, Obs::Observable, CLOSED, CLOSED);
        elapsed += d;
    }
    const Verdict &v = r.mon.verdict();
    CHECK(v.closed_run_ms >= 1000);
    CHECK(v.level == Level::Microsleep);
}

/// 2026-12-07, 387.6-389.4 s, replayed: a real sustained closure whose weaker
/// crop dips under the gate on alternating frames. With the old max_dt_ms=250
/// each frame credited 250 ms, so the run needed four admitted frames and the
/// dropout ladder pushed run_density to ~0.67 - the alarm only fired 5.3 s
/// after the lids shut, on a later dropout-free window. Crediting the measured
/// 240-690 ms frame intervals (max_dt_ms=400) reaches microsleep_ms on the
/// third admitted frame and fires inside the closure instead.
void test_sustained_closure_with_crop_dropouts_fires()
{
    std::printf("test_sustained_closure_with_crop_dropouts_fires\n");
    Rig r;
    r.run(5000, 100, Obs::Observable, OPEN, OPEN);
    const uint32_t t0 = r.t;
    r.step(290, Obs::Observable, 0.92f, 0.81f);   // 387.64
    r.step(390, Obs::Observable, 0.96f, 0.98f);   // 388.03, witness
    r.step(230, Obs::EyesHidden, -1.0f, -1.0f);   // 388.26, one bad crop
    r.step(410, Obs::Observable, 0.92f, 0.84f);   // 388.67
    const Verdict &v = r.mon.verdict();
    CHECK(v.level == Level::Microsleep);
    CHECK(r.t - t0 <= 1400); // not the old 5 s wait for a clean window
}

/// 2026-12-07, 302.09 s: MICROSLEEP held for exactly one frame (0 ms of
/// buzzer) because the next frame was EYES_HIDDEN, and the desktop voice cue
/// was stopped 0.24 s after it started. The latch must keep the alarm through
/// a short dropout and release only on sustained observed-open eyes.
void test_hidden_frame_does_not_blank_microsleep()
{
    std::printf("test_hidden_frame_does_not_blank_microsleep\n");
    Rig r;
    r.run(5000, 100, Obs::Observable, OPEN, OPEN);
    r.run(1200, 300, Obs::Observable, CLOSED, CLOSED);
    CHECK(r.mon.verdict().level == Level::Microsleep);

    r.step(300, Obs::EyesHidden, -1.0f, -1.0f);
    CHECK(r.mon.verdict().level == Level::Microsleep);

    r.step(300, Obs::Observable, OPEN, OPEN); // 300 ms open: not proof yet
    CHECK(r.mon.verdict().level == Level::Microsleep);

    r.step(300, Obs::Observable, OPEN, OPEN); // 600 ms open: released
    CHECK(r.mon.verdict().level == Level::Awake);
}

/// Hardware, 2026-11-23: after a 14 s closure the subject reopened both eyes and
/// sat awake. PERCLOS kept the closure in its 60 s window (~0.44), and the level
/// dropped to UNRELIABLE only because coverage dipped under 0.60. When coverage
/// climbed back to 0.60 the stale PERCLOS re-latched DROWSY, and SLOW_BEEP
/// sounded for ~29 s with both eyes clearly open. Sustained wakefulness must
/// clear that latch and hold it off until PERCLOS has drained; microsleep, being
/// direct evidence, must still fire on the next real closure.
void test_no_rearm_while_awake_after_recovery()
{
    std::printf("test_no_rearm_while_awake_after_recovery\n");
    Rig r;
    r.run(8000, 100, Obs::Observable, OPEN, OPEN);
    r.run(8000, 100, Obs::Observable, CLOSED, CLOSED);
    CHECK(r.mon.verdict().level == Level::Microsleep);

    // Eyes open, awake. The old 8 s closure is still ~1/3 of the window, so
    // PERCLOS is well above perclos_enter - but the driver is awake, so the
    // latch must not re-arm.
    r.run(6000, 100, Obs::Observable, OPEN, OPEN);
    const Verdict &v = r.mon.verdict();
    CHECK(v.perclos > 0.30f);
    CHECK(v.level == Level::Awake);

    // Staying awake must drain PERCLOS without ever flipping back to Drowsy.
    r.run(40000, 100, Obs::Observable, OPEN, OPEN);
    const Verdict &w = r.mon.verdict();
    CHECK(w.level == Level::Awake);
    CHECK(w.perclos <= 0.15f);

    // A genuinely new closure is still direct evidence.
    r.run(1500, 100, Obs::Observable, CLOSED, CLOSED);
    CHECK(r.mon.verdict().level == Level::Microsleep);
}

/// The 2026-12-07 failure, replayed frame for frame. The subject closed both
/// eyes while sitting upright and the crop stream flickered: the weaker eye
/// sat at 0.72-0.83 on frame after frame, so the old "BOTH >= 0.85" test never
/// held for a single frame and MICROSLEEP never fired (0/5 closures). The crop
/// MEAN was closed on every frame below, which is what the alarm now keys on.
/// Values are the logged p_left/p_right at 300 ms spacing (attempt 1, t ~ 59.4
/// -61.8 s); the leading frame is the recovery from a one-frame dip.
void test_flickering_closure_fires()
{
    std::printf("test_flickering_closure_fires\n");
    Rig r;
    r.run(5000, 100, Obs::Observable, OPEN, OPEN);
    const float pairs[][2] = {
        {0.68f, 0.94f}, {0.97f, 0.83f}, {0.47f, 0.88f},
        {0.82f, 0.98f}, {0.72f, 0.94f}, {0.62f, 0.82f},
        {0.94f, 0.80f},
    };
    for (const auto &p : pairs) {
        r.step(300, Obs::Observable, p[0], p[1]);
    }
    CHECK(r.mon.verdict().level == Level::Microsleep);
}

/// The P0-2a guard, restated for the smoothed path: an occluding hand read
/// 0.731 / 0.971 on open eyes. Sustained one-eye evidence must not alarm, so
/// the run needs at least one frame where the WEAKER eye also reaches
/// strong_witness_p (0.80). A real closure supplies that witness; an occlusion
/// does not.
void test_weak_pair_never_alarms()
{
    std::printf("test_weak_pair_never_alarms\n");
    Rig r;
    r.run(5000, 100, Obs::Observable, OPEN, OPEN);
    r.run(4000, 300, Obs::Observable, 0.75f, 0.95f);
    CHECK(r.mon.verdict().level != Level::Microsleep);
    CHECK(r.mon.verdict().closed_run_strong_ms >= 3000); // the run did build
}

} // namespace

int main()
{
    test_alert_60s();
    test_blink_perclos_drowsy();
    test_microsleep();
    test_occlusion_pair_does_not_trigger_microsleep();
    test_flickering_closure_fires();
    test_weak_pair_never_alarms();
    test_turned_head_blocks_microsleep_evidence();
    test_microsleep_needs_a_dense_run();
    test_microsleep_at_low_frame_rate();
    test_sustained_closure_with_crop_dropouts_fires();
    test_hidden_frame_does_not_blank_microsleep();
    test_no_rearm_while_awake_after_recovery();
    test_face_lost_is_not_drowsy();
    test_hidden_eyes_is_not_drowsy();
    test_too_close_is_not_drowsy();
    test_tiny_observation_reports_no_perclos();
    test_stale_gap_does_not_pad_coverage();
    test_one_eye_suffices();
    test_eyes_disagree_is_a_bad_crop();
    test_both_eyes_unsure_counts_as_unobserved();
    test_missing_measurement_is_ignored();
    test_hysteresis_release();
    test_reset();

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
