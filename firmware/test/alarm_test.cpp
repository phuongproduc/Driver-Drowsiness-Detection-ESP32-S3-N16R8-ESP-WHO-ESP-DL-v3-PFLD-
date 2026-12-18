// Host-side tests for the alarm output logic.
//
//   python -m ziglang c++ -std=c++17 -O1 -o build/alarm_test.exe \
//       test/alarm_test.cpp main/alarm.cpp main/drowsiness.cpp
//
// The behaviour under test is the one the clip replay exposed: the drowsiness
// level flickers, so the alarm must hold, release slowly, and never chatter.

#include <cstdio>

#include "../main/alarm.hpp"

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
    AlarmController alarm;
    uint32_t t = 0;

    void step(uint32_t dt_ms, Level level, bool ack = false,
              UnverifiedStage unv = UnverifiedStage::Idle)
    {
        t += dt_ms;
        alarm.update(t, level, ack, unv);
    }

    void run(uint32_t dur_ms, uint32_t period, Level level)
    {
        for (uint32_t e = 0; e < dur_ms; e += period) {
            step(period, level);
        }
    }
};

void test_awake_is_silent()
{
    std::printf("test_awake_is_silent\n");
    Rig r;
    for (int i = 0; i < 100; i++) {
        r.step(100, Level::Awake);
        CHECK(!r.alarm.state().buzzer);
        CHECK(r.alarm.state().pattern == AlarmPattern::Silent);
        CHECK(r.alarm.state().led_green);
    }
    CHECK(!r.alarm.active());
}

void test_non_alarming_levels_never_start()
{
    std::printf("test_non_alarming_levels_never_start\n");
    const Level quiet[] = {Level::Init, Level::Unreliable, Level::Awake};
    for (Level l : quiet) {
        Rig r;
        r.run(10000, 100, l);
        CHECK(!r.alarm.active());
        CHECK(!r.alarm.state().led_red);
    }
}

void test_alarm_starts_and_holds()
{
    std::printf("test_alarm_starts_and_holds\n");
    Rig r;
    r.run(2000, 100, Level::Awake);
    r.step(100, Level::Drowsy);
    CHECK(r.alarm.active());
    CHECK(r.alarm.state().pattern == AlarmPattern::SlowBeep);
    CHECK(r.alarm.state().led_red);

    // Level clears immediately; the alarm must not. release_ms = 3000.
    r.run(2500, 100, Level::Awake);
    CHECK(r.alarm.active());
    r.run(1000, 100, Level::Awake);
    CHECK(!r.alarm.active());
    CHECK(r.alarm.state().pattern == AlarmPattern::Silent);
}

void test_flicker_does_not_chatter()
{
    std::printf("test_flicker_does_not_chatter\n");
    Rig r;
    r.run(1000, 100, Level::Awake);
    // 20 alternations of 100 ms: a real blink pattern, which the replay showed
    // toggling the level 13-16 times per minute.
    for (int i = 0; i < 20; i++) {
        r.step(100, Level::Drowsy);
        r.step(100, Level::Awake);
        CHECK(r.alarm.active());
        CHECK(r.alarm.state().pattern != AlarmPattern::Silent);
    }
}

void test_microsleep_dominates_episode()
{
    std::printf("test_microsleep_dominates_episode\n");
    Rig r;
    r.step(100, Level::Drowsy);
    CHECK(r.alarm.state().pattern == AlarmPattern::SlowBeep);
    r.step(100, Level::Microsleep);
    CHECK(r.alarm.state().pattern == AlarmPattern::Continuous);
    CHECK(r.alarm.state().buzzer); // continuous, no duty cycle
    // Even after the level clears, the episode keeps its worst level.
    r.run(1000, 100, Level::Awake);
    CHECK(r.alarm.state().pattern == AlarmPattern::Continuous);
}

void test_ack_silences_then_rearms()
{
    std::printf("test_ack_silences_then_rearms\n");
    Rig r;
    r.run(1000, 100, Level::Microsleep);
    CHECK(r.alarm.state().buzzer);

    r.step(100, Level::Microsleep, /*ack=*/true);
    CHECK(r.alarm.state().acknowledged);
    CHECK(!r.alarm.state().buzzer);
    CHECK(r.alarm.state().pattern == AlarmPattern::Silent);
    CHECK(r.alarm.active()); // acknowledged, not resolved

    r.run(5000, 100, Level::Microsleep);
    CHECK(!r.alarm.state().buzzer);

    // ack_ms = 10000: still drowsy, so it re-arms on its own.
    r.run(6000, 100, Level::Microsleep);
    CHECK(!r.alarm.state().acknowledged);
    CHECK(r.alarm.state().buzzer);
    CHECK(r.alarm.state().pattern == AlarmPattern::Continuous);
}

void test_ack_while_awake_is_ignored()
{
    std::printf("test_ack_while_awake_is_ignored\n");
    Rig r;
    r.step(100, Level::Awake, /*ack=*/true);
    CHECK(!r.alarm.state().acknowledged);
    CHECK(!r.alarm.active());
}

void test_ack_does_not_extend_episode_forever()
{
    std::printf("test_ack_does_not_extend_episode_forever\n");
    Rig r;
    r.step(100, Level::Drowsy);
    r.step(100, Level::Drowsy, /*ack=*/true);
    // Acknowledged and then the driver actually wakes up: episode ends.
    r.run(4000, 100, Level::Awake);
    CHECK(!r.alarm.active());
    CHECK(!r.alarm.state().acknowledged);
}

void test_beep_duty_cycle()
{
    std::printf("test_beep_duty_cycle\n");
    Rig r;
    r.step(100, Level::Drowsy); // episode starts at t=100, phase 0
    CHECK(r.alarm.state().buzzer);            // phase 0 < 120
    r.step(60, Level::Drowsy);                // phase 60
    CHECK(r.alarm.state().buzzer);
    r.step(140, Level::Drowsy);               // phase 200
    CHECK(!r.alarm.state().buzzer);
    r.step(400, Level::Drowsy);               // phase 600
    CHECK(!r.alarm.state().buzzer);
    r.step(500, Level::Drowsy);               // phase 100 of the next period
    CHECK(r.alarm.state().buzzer);
}

void test_reset()
{
    std::printf("test_reset\n");
    Rig r;
    r.run(1000, 100, Level::Microsleep);
    CHECK(r.alarm.active());
    r.alarm.reset();
    CHECK(!r.alarm.active());
    CHECK(r.alarm.state().pattern == AlarmPattern::Silent);
    CHECK(!r.alarm.state().buzzer);
    CHECK(r.alarm.state().reason == Level::Init);
}

void test_unverified_prompt_is_one_short_tone()
{
    std::printf("test_unverified_prompt_is_one_short_tone\n");
    Rig r;
    // Below the prompt the DROWSY path stays completely quiet: the monitor
    // says UNRELIABLE, not DROWSY.
    r.step(9900, Level::Unreliable, false, UnverifiedStage::Idle);
    CHECK(!r.alarm.state().buzzer);
    CHECK(r.alarm.state().pattern == AlarmPattern::Silent);
    // The Idle -> Prompt edge sounds one short tone...
    r.step(100, Level::Unreliable, false, UnverifiedStage::Prompt);
    CHECK(r.alarm.state().buzzer);
    CHECK(r.alarm.state().pattern == AlarmPattern::Prompt);
    CHECK(r.alarm.state().unverified == UnverifiedStage::Prompt);
    CHECK(r.alarm.state().reason == Level::Awake);
    // ...and then goes quiet while the stage stays Prompt.
    r.step(400, Level::Unreliable, false, UnverifiedStage::Prompt);
    CHECK(!r.alarm.state().buzzer);
    CHECK(r.alarm.state().pattern == AlarmPattern::Silent);
    r.step(5000, Level::Unreliable, false, UnverifiedStage::Prompt);
    CHECK(!r.alarm.state().buzzer);
    // The 30 s stage is continuous, and it still does not claim DROWSY.
    r.step(100, Level::Unreliable, false, UnverifiedStage::Alarm);
    CHECK(r.alarm.state().buzzer);
    CHECK(r.alarm.state().pattern == AlarmPattern::Continuous);
    CHECK(r.alarm.state().reason == Level::Awake);
    CHECK(!r.alarm.active());
}

void test_unverified_alarm_rearms_after_ack()
{
    std::printf("test_unverified_alarm_rearms_after_ack\n");
    Rig r;
    r.step(100, Level::Unreliable, false, UnverifiedStage::Alarm);
    CHECK(r.alarm.state().pattern == AlarmPattern::Continuous);
    r.step(100, Level::Unreliable, /*ack=*/true, UnverifiedStage::Alarm);
    CHECK(r.alarm.state().acknowledged);
    CHECK(!r.alarm.state().buzzer);
    // ack_ms = 10000, and the timer is still in Alarm: it re-arms by itself.
    r.step(9500, Level::Unreliable, false, UnverifiedStage::Alarm);
    CHECK(!r.alarm.state().buzzer);
    r.step(1000, Level::Unreliable, false, UnverifiedStage::Alarm);
    CHECK(r.alarm.state().buzzer);
    CHECK(r.alarm.state().pattern == AlarmPattern::Continuous);
}

void test_unverified_ack_does_not_silence_a_real_microsleep()
{
    std::printf("test_unverified_ack_does_not_silence_a_real_microsleep\n");
    Rig r;
    r.step(100, Level::Unreliable, false, UnverifiedStage::Alarm);
    r.step(100, Level::Unreliable, /*ack=*/true, UnverifiedStage::Alarm);
    CHECK(!r.alarm.state().buzzer);
    // Inside the ack window the monitor now proves a real closure. The narrow
    // acknowledgement was "the head is down", not "the eyes are open".
    r.step(100, Level::Microsleep, false, UnverifiedStage::Alarm);
    CHECK(!r.alarm.state().acknowledged);
    CHECK(r.alarm.state().buzzer);
    CHECK(r.alarm.state().pattern == AlarmPattern::Continuous);
    CHECK(r.alarm.state().reason == Level::Microsleep);
}

void test_unverified_stage_clears_to_silence()
{
    std::printf("test_unverified_stage_clears_to_silence\n");
    Rig r;
    r.step(100, Level::Unreliable, false, UnverifiedStage::Alarm);
    CHECK(r.alarm.state().buzzer);
    r.step(100, Level::Awake, false, UnverifiedStage::Idle);
    CHECK(!r.alarm.state().buzzer);
    CHECK(r.alarm.state().unverified == UnverifiedStage::Idle);
    CHECK(r.alarm.state().led_green);
}

void test_microsleep_outranks_unverified_alarm()
{
    std::printf("test_microsleep_outranks_unverified_alarm\n");
    Rig r;
    r.step(100, Level::Drowsy, false, UnverifiedStage::Alarm);
    CHECK(r.alarm.state().pattern == AlarmPattern::Continuous);
    CHECK(r.alarm.state().reason == Level::Drowsy);
}

} // namespace

int main()
{
    test_awake_is_silent();
    test_non_alarming_levels_never_start();
    test_alarm_starts_and_holds();
    test_flicker_does_not_chatter();
    test_microsleep_dominates_episode();
    test_ack_silences_then_rearms();
    test_ack_while_awake_is_ignored();
    test_ack_does_not_extend_episode_forever();
    test_beep_duty_cycle();
    test_reset();
    test_unverified_prompt_is_one_short_tone();
    test_unverified_alarm_rearms_after_ack();
    test_unverified_ack_does_not_silence_a_real_microsleep();
    test_unverified_stage_clears_to_silence();
    test_microsleep_outranks_unverified_alarm();

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
