// Host-side tests for the head-down "cannot verify the eyes" timer.
//
//   python -m ziglang c++ -std=c++17 -O1 -o build/unverified_test.exe \
//       test/unverified_test.cpp
//
// The timer is the answer to a measured limitation: when the head is down far
// enough that neither the eye crops nor the lid landmarks can be read, no model
// can say whether the eyes are shut. Time is the only evidence left, so it must
// be counted honestly - and it must never be reported as DROWSY.

#include <cstdio>

#include "../main/unverified.hpp"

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

struct Rig {
    UnverifiedTimer timer;
    uint32_t t = 0;

    void feed(uint32_t at_ms, bool face, bool geo_ok, bool head_down,
              bool eyes_verified, bool warmup = false, bool dip = false)
    {
        t = at_ms;
        UnverifiedInput in;
        in.now_ms = at_ms;
        in.warmup = warmup;
        in.face = face;
        in.geo_ok = geo_ok;
        in.head_down = head_down;
        in.dip_confirmed = dip;
        in.eyes_verified = eyes_verified;
        timer.update(in);
    }

    /// A frame of the state under test, every `period` ms, for `dur` ms.
    void run(uint32_t at_ms, uint32_t dur_ms, uint32_t period, bool face,
             bool geo_ok, bool head_down, bool eyes_verified, bool dip = false)
    {
        for (uint32_t e = 0; e < dur_ms; e += period) {
            feed(at_ms + e, face, geo_ok, head_down, eyes_verified, false, dip);
        }
    }
};

void test_verified_upright_never_starts()
{
    std::printf("test_verified_upright_never_starts\n");
    Rig r;
    r.run(0, 60000, 100, /*face=*/true, /*geo=*/true, /*down=*/false,
          /*eyes=*/true);
    CHECK(!r.timer.active());
    CHECK(r.timer.stage() == UnverifiedStage::Idle);
    CHECK(r.timer.unverified_ms() == 0);
}

void test_head_down_unverified_escalates()
{
    std::printf("test_head_down_unverified_escalates\n");
    Rig r;
    r.feed(0, true, true, true, false);
    CHECK(r.timer.active());
    CHECK(r.timer.stage() == UnverifiedStage::Idle);

    r.run(100, 9900, 100, true, true, true, false);
    CHECK(r.timer.stage() == UnverifiedStage::Idle);   // 9.9 s
    CHECK(r.timer.unverified_ms() == 9900);

    r.feed(10000, true, true, true, false);
    CHECK(r.timer.stage() == UnverifiedStage::Prompt);
    CHECK(r.timer.unverified_ms() == 10000);

    r.feed(29999, true, true, true, false);
    CHECK(r.timer.stage() == UnverifiedStage::Prompt);

    r.feed(30000, true, true, true, false);
    CHECK(r.timer.stage() == UnverifiedStage::Alarm);
    CHECK(r.timer.unverified_ms() == 30000);
}

void test_one_measured_frame_before_prompt_resets()
{
    std::printf("test_one_measured_frame_before_prompt_resets\n");
    Rig r;
    r.feed(0, true, true, true, false);
    r.feed(5000, true, true, true, false);
    CHECK(r.timer.unverified_ms() == 5000);
    // The eyes were measured: this was a brief blind spot, not a sustain.
    r.feed(5000, true, true, true, true);
    CHECK(!r.timer.active());
    CHECK(r.timer.unverified_ms() == 0);
    // A new episode starts from zero, not from the old clock.
    r.feed(6000, true, true, true, false);
    CHECK(r.timer.unverified_ms() == 0);
    r.feed(15999, true, true, true, false);
    CHECK(r.timer.stage() == UnverifiedStage::Idle);
    r.feed(16000, true, true, true, false);
    CHECK(r.timer.stage() == UnverifiedStage::Prompt);
}

void test_after_prompt_a_single_frame_does_not_cancel()
{
    std::printf("test_after_prompt_a_single_frame_does_not_cancel\n");
    Rig r;
    r.feed(0, true, true, true, false);
    r.feed(10000, true, true, true, false);
    CHECK(r.timer.stage() == UnverifiedStage::Prompt);

    // One lucky crop frame must not silence an announced episode...
    r.feed(11000, true, true, true, true);
    CHECK(r.timer.active());
    CHECK(r.timer.stage() == UnverifiedStage::Prompt);
    r.feed(11200, true, true, true, false);
    CHECK(r.timer.active());

    // ...but a full second of measured eyes does.
    r.feed(12000, true, true, true, true);
    CHECK(r.timer.active());
    r.feed(12999, true, true, true, true);
    CHECK(r.timer.active());
    r.feed(13000, true, true, true, true);
    CHECK(!r.timer.active());
    CHECK(r.timer.stage() == UnverifiedStage::Idle);
    CHECK(r.timer.unverified_ms() == 0);
}

void test_head_back_up_clears_even_with_unreadable_eyes()
{
    std::printf("test_head_back_up_clears_even_with_unreadable_eyes\n");
    Rig r;
    r.feed(0, true, true, true, false);
    r.feed(12000, true, true, true, false);
    CHECK(r.timer.stage() == UnverifiedStage::Prompt);
    // The head is up (face and geometry present, no dip) but the crop still
    // cannot read the eyes: that is no longer a head-down blind spot.
    r.feed(13000, true, true, false, false);
    CHECK(r.timer.active());
    r.feed(14000, true, true, false, false);
    CHECK(!r.timer.active());
}

void test_face_lost_while_upright_never_starts()
{
    std::printf("test_face_lost_while_upright_never_starts\n");
    Rig r;
    // No head-down was ever confirmed, so leaving the frame is not a slump.
    r.run(0, 60000, 100, /*face=*/false, /*geo=*/false, /*down=*/false,
          /*eyes=*/false);
    CHECK(!r.timer.active());
    CHECK(r.timer.stage() == UnverifiedStage::Idle);
}

void test_face_lost_after_a_dip_keeps_counting()
{
    std::printf("test_face_lost_after_a_dip_keeps_counting\n");
    Rig r;
    // Head down, eyes unreadable, then the face disappears (a slump out of
    // frame is the failure this timer exists for).
    r.feed(0, true, true, true, false, false, /*dip=*/true);
    r.feed(3000, true, true, true, false, false, /*dip=*/true);
    CHECK(r.timer.active());
    r.feed(4000, false, false, false, false);
    CHECK(r.timer.active());
    r.feed(12000, false, false, false, false);
    CHECK(r.timer.stage() == UnverifiedStage::Prompt);
    r.feed(31000, false, false, false, false);
    CHECK(r.timer.stage() == UnverifiedStage::Alarm);
}

void test_shallow_noise_does_not_arm_the_face_lost_grace()
{
    std::printf("test_shallow_noise_does_not_arm_the_face_lost_grace\n");
    Rig r;
    // nm dipped a little below the median while the eyes were clearly open:
    // that is the ordinary upright noise band, not a slump.
    r.feed(0, true, true, true, true, false, /*dip=*/false);
    r.feed(1000, false, false, false, false);
    CHECK(!r.timer.active());

    // The same loss within 2 s of a DEFINITE dip (a real head-down that the
    // gate confirmed, even with open eyes) does start: that is the slump the
    // grace exists for.
    Rig d;
    d.feed(0, true, true, true, true, false, /*dip=*/true);
    d.feed(1000, false, false, false, false);
    CHECK(d.timer.active());
}

void test_warmup_never_starts()
{
    std::printf("test_warmup_never_starts\n");
    Rig w;
    for (uint32_t t = 0; t < 5000; t += 100) {
        w.feed(t, true, true, true, false, /*warmup=*/true);
    }
    CHECK(!w.timer.active());
}

void test_head_down_fusion()
{
    std::printf("test_head_down_fusion\n");
    // Either signal alone is enough.
    CHECK(is_head_down(true, 0.34f, 0.38f, false, 0.0f, 0.03f, 15.0f));
    CHECK(is_head_down(true, 0.39f, 0.38f, true, 31.0f, 0.03f, 15.0f));

    // Neither signal is not.
    CHECK(!is_head_down(true, 0.39f, 0.38f, false, 0.0f, 0.03f, 15.0f));
    CHECK(!is_head_down(true, 0.39f, 0.38f, true, 14.9f, 0.03f, 15.0f));

    // The measured positive-control frame: the baseline ring still held the
    // 0.28 floor against an upright nm of 0.45-0.52, so the nm test was
    // unreachable, while the fresh PnP fit read 30.7 deg of chin-down.
    CHECK(is_head_down(true, 0.44f, 0.28f, true, 30.7f, 0.03f, 15.0f));
    // Without fresh landmarks that angle is a memory, not evidence. PnP is
    // 2 Hz and pose_held is never invalidated, so this is the common case
    // between solves.
    CHECK(!is_head_down(true, 0.44f, 0.28f, false, 30.7f, 0.03f, 15.0f));

    // Geometry is required for the ratio: a missing face must not pass as a
    // low nose-mouth distance (geo.nose_mouth is 0 on face loss).
    CHECK(!is_head_down(false, 0.00f, 0.40f, false, 0.0f, 0.03f, 15.0f));
    CHECK(!is_head_down(true, 0.00f, 0.40f, false, 0.0f, 0.03f, 15.0f));

    // The stricter gate that arms the face-lost grace: 18 deg is a look-down
    // at the keyboard, not a slump, so it must not arm a 2 s grace.
    CHECK(!is_head_down(true, 0.36f, 0.40f, true, 18.0f, 0.06f, 20.0f));
    CHECK(is_head_down(true, 0.36f, 0.40f, true, 21.0f, 0.06f, 20.0f));
    // And the nm branch of it is strict at the gate itself.
    CHECK(!is_head_down(true, 0.340f, 0.40f, false, 0.0f, 0.06f, 20.0f));
    CHECK(is_head_down(true, 0.339f, 0.40f, false, 0.0f, 0.06f, 20.0f));
}

void test_reset()
{
    std::printf("test_reset\n");
    Rig r;
    r.feed(0, true, true, true, false);
    r.feed(20000, true, true, true, false);
    CHECK(r.timer.active());
    r.timer.reset();
    CHECK(!r.timer.active());
    CHECK(r.timer.stage() == UnverifiedStage::Idle);
    CHECK(r.timer.unverified_ms() == 0);
}

} // namespace

int main()
{
    test_verified_upright_never_starts();
    test_head_down_unverified_escalates();
    test_one_measured_frame_before_prompt_resets();
    test_after_prompt_a_single_frame_does_not_cancel();
    test_head_back_up_clears_even_with_unreadable_eyes();
    test_face_lost_while_upright_never_starts();
    test_face_lost_after_a_dip_keeps_counting();
    test_shallow_noise_does_not_arm_the_face_lost_grace();
    test_warmup_never_starts();
    test_head_down_fusion();
    test_reset();

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
