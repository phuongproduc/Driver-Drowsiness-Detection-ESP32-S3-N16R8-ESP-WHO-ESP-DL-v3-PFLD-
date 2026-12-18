// Host-side tests for the protocol payload layer: the JSON writer and the
// reporter that decides what is sent when.
//
//   python -m ziglang c++ -std=c++17 -O1 -o build/reporter_test.exe \
//       test/reporter_test.cpp main/reporter.cpp main/json_writer.cpp \
//       main/drowsiness.cpp
//
// The reason this layer is tested on a host at all: a malformed payload is
// invisible in a serial log and only shows up as a MySQL insert failure once
// the server exists. The pacing and ring-buffer behaviour is likewise invisible
// until a link goes down for a minute.

#include <cstdio>
#include <cstring>

#include "../main/drowsiness.hpp"
#include "../main/json_writer.hpp"
#include "../main/reporter.hpp"
#include "../main/ack_tracker.hpp"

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

void check_str(const char *got, const char *want, int line)
{
    ++g_checks;
    if (std::strcmp(got, want) != 0) {
        ++g_failures;
        std::printf("    FAIL line %d:\n      got  %s\n      want %s\n", line, got, want);
    }
}

#define CHECK_STR(g, w) check_str((g), (w), __LINE__)

/// Balanced braces/brackets and an even number of unescaped quotes: a cheap
/// structural check that still catches the mistakes this writer can make.
bool looks_like_json(const char *s)
{
    int braces = 0;
    int brackets = 0;
    bool in_str = false;
    bool escaped = false;
    for (const char *p = s; *p != '\0'; ++p) {
        if (in_str) {
            if (escaped) {
                escaped = false;
            } else if (*p == '\\') {
                escaped = true;
            } else if (*p == '"') {
                in_str = false;
            }
            continue;
        }
        switch (*p) {
        case '"': in_str = true; break;
        case '{': ++braces; break;
        case '}': --braces; break;
        case '[': ++brackets; break;
        case ']': --brackets; break;
        default: break;
        }
        if (braces < 0 || brackets < 0) {
            return false;
        }
    }
    return braces == 0 && brackets == 0 && !in_str;
}

// ---------------------------------------------------------------- json writer

void test_json_scalars()
{
    std::printf("test_json_scalars\n");
    char buf[160];
    JsonWriter w(buf, sizeof(buf));
    w.begin_object();
    w.key("a"); w.integer(42);
    w.key("b"); w.number(1.5, 2);
    w.key("c"); w.boolean(true);
    w.key("d"); w.null_value();
    w.key("e"); w.str("ok");
    w.end_object();
    CHECK(w.finish());
    CHECK_STR(buf, "{\"a\":42,\"b\":1.50,\"c\":true,\"d\":null,\"e\":\"ok\"}");
    CHECK(looks_like_json(buf));
}

void test_json_nested()
{
    std::printf("test_json_nested\n");
    char buf[192];
    JsonWriter w(buf, sizeof(buf));
    w.begin_object();
    w.key("pts"); w.begin_array();
    w.integer(1); w.integer(2); w.integer(3);
    w.end_array();
    w.key("o"); w.begin_object(); w.key("x"); w.number(0.25, 2); w.end_object();
    w.end_object();
    CHECK(w.finish());
    CHECK_STR(buf, "{\"pts\":[1,2,3],\"o\":{\"x\":0.25}}");
    CHECK(looks_like_json(buf));
}

void test_json_escapes()
{
    std::printf("test_json_escapes\n");
    char buf[128];
    JsonWriter w(buf, sizeof(buf));
    w.begin_object();
    w.key("s"); w.str("a\"b\\c\nd\te\x01");
    w.end_object();
    CHECK(w.finish());
    CHECK_STR(buf, "{\"s\":\"a\\\"b\\\\c\\nd\\te\\u0001\"}");
    CHECK(looks_like_json(buf));
}

void test_json_non_finite()
{
    std::printf("test_json_non_finite\n");
    char buf[96];
    JsonWriter w(buf, sizeof(buf));
    w.begin_object();
    w.key("a"); w.number(0.0 / 0.0, 2); // NaN
    w.key("b"); w.number(1.0 / 0.0, 2); // +Inf
    w.end_object();
    CHECK(w.finish());
    CHECK_STR(buf, "{\"a\":null,\"b\":null}");
    CHECK(looks_like_json(buf));
}

void test_json_overflow_is_detected()
{
    std::printf("test_json_overflow_is_detected\n");
    struct {
        char buf[24];
        char guard[8];
    } mem;
    std::memset(&mem, 'X', sizeof(mem));

    JsonWriter w(mem.buf, sizeof(mem.buf));
    w.begin_object();
    w.key("long_key"); w.str("a value that will not fit");
    w.end_object();
    CHECK(!w.finish());
    CHECK(!w.ok());
    CHECK(mem.buf[0] == '\0'); // nothing half-written is handed out
    for (int i = 0; i < 8; ++i) {
        CHECK(mem.guard[i] == 'X'); // the bytes past `cap` are untouched
    }
}

void test_json_rejects_misuse()
{
    std::printf("test_json_rejects_misuse\n");
    char buf[64];

    JsonWriter a(buf, sizeof(buf));
    a.begin_object();
    a.key("x"); a.integer(1);
    CHECK(!a.finish()); // object never closed

    JsonWriter b(buf, sizeof(buf));
    b.integer(1);
    CHECK(!b.integer(2)); // two roots

    JsonWriter c(buf, sizeof(buf));
    CHECK(!c.key("x")); // key outside an object

    JsonWriter d(buf, sizeof(buf));
    d.begin_object();
    CHECK(!d.end_array()); // type mismatch

    JsonWriter e(buf, sizeof(buf));
    e.integer(1);
    CHECK(e.finish());
    CHECK_STR(buf, "1");
}

// ---------------------------------------------------------------- payloads

Snapshot sample_snapshot()
{
    Snapshot s;
    s.uptime_ms = 12345;
    s.level = (uint8_t)Level::Drowsy;
    s.obs = (uint8_t)Obs::Observable;
    s.perclos = 0.2134f;
    s.coverage = 0.97f;
    s.iod = 61.53f;
    s.p_left = 0.912f;
    s.p_right = 0.104f;
    s.mar = 0.456f;
    s.nod = 12.25f;
    s.yaw = -3.5f;
    s.pose_valid = true;
    s.yawns = 3;
    s.yawns_recent = 2;
    s.alarm_active = true;
    s.sounding_ms = 1500;
    return s;
}

void test_telemetry_payload()
{
    std::printf("test_telemetry_payload\n");
    char buf[384];
    const Snapshot s = sample_snapshot();
    CHECK(telemetry_json(buf, sizeof(buf), "esp32-a1b2", 7, 42, s));
    CHECK(looks_like_json(buf));
    CHECK(std::strstr(buf, "\"dev\":\"esp32-a1b2\"") != nullptr);
    CHECK(std::strstr(buf, "\"boot\":7") != nullptr);
    CHECK(std::strstr(buf, "\"seq\":42") != nullptr);
    CHECK(std::strstr(buf, "\"st\":\"DROWSY\"") != nullptr);
    CHECK(std::strstr(buf, "\"obs\":\"OBSERVABLE\"") != nullptr);
    CHECK(std::strstr(buf, "\"pcl\":0.213") != nullptr);
    CHECK(std::strstr(buf, "\"mar\":0.456") != nullptr);
    CHECK(std::strstr(buf, "\"alm\":true") != nullptr);
    CHECK(std::strstr(buf, "\"yw\":3") != nullptr);
    // Head pose is degrees, and a negative angle is a real value, so
    // "unknown" has to be null rather than a sentinel number.
    CHECK(std::strstr(buf, "\"nod\":12.25") != nullptr);
    CHECK(std::strstr(buf, "\"yaw\":-3.50") != nullptr);

    // No MAR means null, not a plausible-looking negative value.
    char buf2[384];
    Snapshot no_mar = s;
    no_mar.mar = -1.0f;
    CHECK(telemetry_json(buf2, sizeof(buf2), "esp32-a1b2", 7, 43, no_mar));
    CHECK(std::strstr(buf2, "\"mar\":null") != nullptr);
    CHECK(looks_like_json(buf2));

    // A failed six-point fit must not send an angle of zero.
    char buf3[384];
    Snapshot no_pose = s;
    no_pose.pose_valid = false;
    CHECK(telemetry_json(buf3, sizeof(buf3), "esp32-a1b2", 7, 44, no_pose));
    CHECK(std::strstr(buf3, "\"nod\":null") != nullptr);
    CHECK(std::strstr(buf3, "\"yaw\":null") != nullptr);
    CHECK(looks_like_json(buf3));

    // The close-range state must be serialized by name like every other obs.
    char buf4[384];
    Snapshot close = s;
    close.obs = (uint8_t)Obs::TooClose;
    CHECK(telemetry_json(buf4, sizeof(buf4), "esp32-a1b2", 7, 45, close));
    CHECK(std::strstr(buf4, "\"obs\":\"TOO_CLOSE\"") != nullptr);
    CHECK(looks_like_json(buf4));

    // Payload fits in a UDP datagram with room to spare.
    CHECK(std::strlen(buf) < 300);
}

void test_event_and_lwt_payloads()
{
    std::printf("test_event_and_lwt_payloads\n");
    char buf[256];
    Event e;
    e.seq = 41;
    e.uptime_ms = 45000;
    e.kind = EventKind::AlarmOn;
    e.level = (uint8_t)Level::Microsleep;
    e.obs = (uint8_t)Obs::Observable;
    e.aux = 1500;
    CHECK(event_json(buf, sizeof(buf), "esp32-a1b2", 7, e));
    CHECK(looks_like_json(buf));
    CHECK(std::strstr(buf, "\"kind\":\"alarm_on\"") != nullptr);
    CHECK(std::strstr(buf, "\"st\":\"MICROSLEEP\"") != nullptr);
    CHECK(std::strstr(buf, "\"aux\":1500") != nullptr);
    CHECK(std::strstr(buf, "\"seq\":41") != nullptr);

    CHECK(lwt_json(buf, sizeof(buf), "esp32-a1b2", 7, "link_lost"));
    CHECK(looks_like_json(buf));
    CHECK(std::strstr(buf, "\"kind\":\"offline\"") != nullptr);
    CHECK(std::strstr(buf, "\"reason\":\"link_lost\"") != nullptr);

    CHECK(lwt_json(buf, sizeof(buf), "esp32-a1b2", 7, nullptr));
    CHECK(std::strstr(buf, "\"reason\":\"link_lost\"") != nullptr);

    // A quote in the device id must not break the payload.
    CHECK(event_json(buf, sizeof(buf), "bad\"id", 7, e));
    CHECK(looks_like_json(buf));
}

// ---------------------------------------------------------------- reporter

Snapshot snap(uint32_t t, Level level = Level::Awake, Obs obs = Obs::Observable)
{
    Snapshot s;
    s.uptime_ms = t;
    s.level = (uint8_t)level;
    s.obs = (uint8_t)obs;
    return s;
}

void test_boot_event()
{
    std::printf("test_boot_event\n");
    Reporter r;
    r.begin(0);
    CHECK(r.pending() == 1);
    CHECK(r.next_seq() == 1);
    CHECK(r.event(0) != nullptr);
    CHECK(r.event(0)->kind == EventKind::Boot);
    CHECK(r.event(0)->seq == 0);
    CHECK(r.event(1) == nullptr);
}

void test_first_frame_is_a_baseline()
{
    std::printf("test_first_frame_is_a_baseline\n");
    Reporter r;
    r.begin(0);
    Snapshot s = snap(100);
    s.alarm_active = false;
    r.on_frame(s);
    CHECK(r.pending() == 1); // boot only
}

void test_telemetry_pacing()
{
    std::printf("test_telemetry_pacing\n");
    Reporter r;
    r.begin(0);
    CHECK(r.take_telemetry()); // the first send is immediate
    CHECK(!r.take_telemetry());

    // 10 Hz frames for one second: exactly five telemetry packets.
    int sent = 0;
    for (uint32_t t = 100; t <= 1000; t += 100) {
        r.on_frame(snap(t));
        if (r.take_telemetry()) {
            ++sent;
        }
    }
    CHECK(sent == 5);
    CHECK(r.telemetry_sent() == 6);
}

void test_no_catch_up_burst()
{
    std::printf("test_no_catch_up_burst\n");
    Reporter r;
    r.begin(0);
    CHECK(r.take_telemetry());

    // A one-second stall must produce one packet, not five.
    r.on_frame(snap(1000));
    int sent = 0;
    if (r.take_telemetry()) {
        ++sent;
    }
    r.on_frame(snap(1050));
    if (r.take_telemetry()) {
        ++sent;
    }
    CHECK(sent == 1);

    r.on_frame(snap(1250));
    if (r.take_telemetry()) {
        ++sent;
    }
    CHECK(sent == 2);
}

void test_alarm_events()
{
    std::printf("test_alarm_events\n");
    Reporter r;
    r.begin(0);
    r.on_frame(snap(100)); // baseline, silent

    Snapshot on = snap(200, Level::Drowsy);
    on.alarm_active = true;
    on.sounding_ms = 120;
    r.on_frame(on);
    CHECK(r.pending() == 2);
    CHECK(r.event(1)->kind == EventKind::AlarmOn);
    CHECK(r.event(1)->aux == 120);

    // Same state again: no duplicate event.
    on.uptime_ms = 300;
    on.sounding_ms = 220;
    r.on_frame(on);
    CHECK(r.pending() == 2);

    Snapshot off = snap(400);
    off.alarm_active = false;
    off.sounding_ms = 0;
    r.on_frame(off);
    CHECK(r.pending() == 3);
    CHECK(r.event(2)->kind == EventKind::AlarmOff);
}

void test_yawn_and_obs_events()
{
    std::printf("test_yawn_and_obs_events\n");
    Reporter r;
    r.begin(0);
    Snapshot s = snap(100);
    s.yawns = 0;
    r.on_frame(s);

    s.uptime_ms = 200;
    s.yawns = 3; // a jump (e.g. after a stall) is still one event
    r.on_frame(s);
    CHECK(r.pending() == 2);
    CHECK(r.event(1)->kind == EventKind::Yawn);
    CHECK(r.event(1)->aux == 3);

    // Unchanged count, no event.
    s.uptime_ms = 300;
    r.on_frame(s);
    CHECK(r.pending() == 2);

    s.uptime_ms = 400;
    s.obs = (uint8_t)Obs::FaceLost;
    r.on_frame(s);
    CHECK(r.pending() == 3);
    CHECK(r.event(2)->kind == EventKind::ObsChange);
    CHECK(r.event(2)->obs == (uint8_t)Obs::FaceLost);
    CHECK(r.event(2)->aux == (uint32_t)Obs::Observable);
}

void test_ack_is_resumable_and_forward_only()
{
    std::printf("test_ack_is_resumable_and_forward_only\n");
    Reporter r;
    r.begin(0);
    for (uint32_t t = 100; t <= 300; t += 100) {
        Snapshot s = snap(t);
        s.alarm_active = (t % 200) == 0;
        r.on_frame(s);
    }
    CHECK(r.pending() == 3); // boot + on + off

    const uint32_t first_alarm = r.event(1)->seq;
    r.ack_through(first_alarm);
    CHECK(r.pending() == 1);
    CHECK(r.event(0)->seq == first_alarm + 1);

    // A stale acknowledgement must not move the watermark backwards.
    r.ack_through(0);
    CHECK(r.pending() == 1);

    r.ack_through(UINT32_MAX);
    CHECK(r.pending() == 0);
    CHECK(r.dropped() == 0);

    // And new events still work after a full ack.
    Snapshot s = snap(400);
    s.alarm_active = true;
    r.on_frame(s);
    CHECK(r.pending() == 1);
}

void test_ring_overflow_is_counted()
{
    std::printf("test_ring_overflow_is_counted\n");
    Reporter r;
    r.begin(0);
    // Alternate the alarm state so every frame is a transition.
    for (int i = 0; i < Reporter::RING + 20; ++i) {
        Snapshot s = snap(100 + (uint32_t)i * 100);
        s.alarm_active = (i % 2) == 0;
        r.on_frame(s);
    }
    CHECK(r.pending() == (std::size_t)Reporter::RING);
    // 68 frames, but frame 0 is the baseline and boots into `alarm_active`,
    // so it emits one too: boot + 68 = 69 events, 48 kept.
    CHECK(r.dropped() == 21);
    CHECK(r.next_seq() == (uint32_t)(Reporter::RING + 21));
    // The oldest surviving event is newer than the first one emitted.
    CHECK(r.event(0)->seq == 21);
    CHECK(r.event(Reporter::RING - 1)->seq == 68);
}

void test_boot_into_alarm_is_one_event()
{
    std::printf("test_boot_into_alarm_is_one_event\n");
    Reporter r;
    r.begin(0);
    Snapshot s = snap(100, Level::Drowsy);
    s.alarm_active = true;
    s.sounding_ms = 500;
    r.on_frame(s);
    CHECK(r.pending() == 2);
    CHECK(r.event(1)->kind == EventKind::AlarmOn);
}

// ---------------------------------------------------------------- ack tracker

void test_ack_tracker_order()
{
    std::printf("test_ack_tracker_order\n");
    AckTracker t;
    CHECK(t.size() == 0);
    CHECK(t.note(7, 100));
    CHECK(t.note(8, 101));
    CHECK(t.note(9, 102));
    CHECK(t.size() == 3);

    // ACKing the middle one also retires the one before it: the broker
    // acknowledges in order, so nothing older can still be in flight.
    CHECK(t.ack(8) == 101);
    CHECK(t.size() == 1);

    // A duplicate or stale acknowledgement must not rewind anything.
    CHECK(t.ack(8) == -1);
    CHECK(t.ack(7) == -1);
    CHECK(t.size() == 1);

    CHECK(t.ack(9) == 102);
    CHECK(t.size() == 0);
    CHECK(t.ack(9) == -1);
}

void test_ack_tracker_wraps()
{
    std::printf("test_ack_tracker_wraps\n");
    // A plain `a <= b` would fail here: 0 is *after* 65534.
    CHECK(AckTracker::not_after(5, 5));
    CHECK(AckTracker::not_after(4, 5));
    CHECK(!AckTracker::not_after(6, 5));
    // 0 arrives *after* 65534 once the counter rolls over.
    CHECK(!AckTracker::not_after(0, 65534));
    CHECK(AckTracker::not_after(65534, 0));

    AckTracker t;
    CHECK(t.note(65534, 10));
    CHECK(t.note(65535, 11));
    CHECK(t.note(0, 12));
    // The message id rolled over; the ack for id 0 must retire all three.
    CHECK(t.ack(0) == 12);
    CHECK(t.size() == 0);
}

void test_ack_tracker_is_bounded()
{
    std::printf("test_ack_tracker_is_bounded\n");
    AckTracker t;
    for (int i = 0; i < AckTracker::CAP; ++i) {
        CHECK(t.note((uint16_t)(i + 1), (uint32_t)i));
    }
    CHECK(t.full());
    CHECK(!t.note(99, 99)); // refuses rather than silently overwriting
    CHECK(t.size() == AckTracker::CAP);

    CHECK(t.ack(AckTracker::CAP) == (int32_t)AckTracker::CAP - 1);
    CHECK(t.size() == 0);
    CHECK(!t.full());
    CHECK(t.note(100, 100));
}

void test_ack_tracker_finds_the_newest_dropped()
{
    std::printf("test_ack_tracker_finds_the_newest_dropped\n");
    AckTracker t;
    // Out-of-order acknowledgements still move the reporter's watermark
    // forward, never backward, because the seqs are in publish order.
    CHECK(t.note(1, 50));
    CHECK(t.note(2, 51));
    CHECK(t.note(3, 52));
    CHECK(t.ack(3) == 52);
    CHECK(t.ack(1) == -1);
    CHECK(t.size() == 0);

    // After clearing (a disconnect) nothing can be acknowledged any more.
    AckTracker c;
    CHECK(c.note(1, 5));
    c.clear();
    CHECK(c.size() == 0);
    CHECK(c.ack(1) == -1);
}

} // namespace

int main()
{
    test_json_scalars();
    test_json_nested();
    test_json_escapes();
    test_json_non_finite();
    test_json_overflow_is_detected();
    test_json_rejects_misuse();

    test_telemetry_payload();
    test_event_and_lwt_payloads();

    test_boot_event();
    test_first_frame_is_a_baseline();
    test_telemetry_pacing();
    test_no_catch_up_burst();
    test_alarm_events();
    test_yawn_and_obs_events();
    test_ack_is_resumable_and_forward_only();
    test_ring_overflow_is_counted();
    test_boot_into_alarm_is_one_event();

    test_ack_tracker_order();
    test_ack_tracker_wraps();
    test_ack_tracker_is_bounded();
    test_ack_tracker_finds_the_newest_dropped();

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
