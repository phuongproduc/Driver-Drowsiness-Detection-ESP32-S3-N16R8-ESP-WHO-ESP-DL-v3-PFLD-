#include "reporter.hpp"

#include <cstring>

#include "drowsiness.hpp"
#include "json_writer.hpp"

namespace {

/// Wrap-safe "now has reached deadline" for uint32 millisecond clocks.
bool reached(uint32_t now, uint32_t deadline)
{
    return (int32_t)(now - deadline) >= 0;
}

const char *level_str(uint8_t v)
{
    // The wire format is the enum's own name, so a new level cannot silently
    // arrive as an unknown number on the server.
    switch ((Level)v) {
    case Level::Init: return level_name(Level::Init);
    case Level::Awake: return level_name(Level::Awake);
    case Level::Drowsy: return level_name(Level::Drowsy);
    case Level::Microsleep: return level_name(Level::Microsleep);
    case Level::Unreliable: return level_name(Level::Unreliable);
    }
    return "unknown";
}

const char *obs_str(uint8_t v)
{
    switch ((Obs)v) {
    case Obs::Warmup: return obs_name(Obs::Warmup);
    case Obs::Observable: return obs_name(Obs::Observable);
    case Obs::EyesHidden: return obs_name(Obs::EyesHidden);
    case Obs::FaceLost: return obs_name(Obs::FaceLost);
    case Obs::TooSmall: return obs_name(Obs::TooSmall);
    case Obs::TooClose: return obs_name(Obs::TooClose);
    }
    return "unknown";
}

/// MAR is -1 when PFLD had nothing usable; JSON should say so rather than
/// send a convincing-looking negative ratio.
void write_mar(JsonWriter &w, float mar)
{
    w.key("mar");
    if (mar < 0.0f) {
        w.null_value();
    } else {
        w.number(mar, 3);
    }
}

/// Head pose, in degrees, or null when the six-point fit did not converge to a
/// face. A signed angle cannot use -1 as "unknown", hence the explicit flag.
void write_pose(JsonWriter &w, const Snapshot &s)
{
    w.key("nod");
    if (s.pose_valid) {
        w.number(s.nod, 2);
    } else {
        w.null_value();
    }
    w.key("yaw");
    if (s.pose_valid) {
        w.number(s.yaw, 2);
    } else {
        w.null_value();
    }
}

} // namespace

const char *event_kind_name(EventKind k)
{
    switch (k) {
    case EventKind::Boot: return "boot";
    case EventKind::AlarmOn: return "alarm_on";
    case EventKind::AlarmOff: return "alarm_off";
    case EventKind::Yawn: return "yawn";
    case EventKind::ObsChange: return "obs_change";
    }
    return "unknown";
}

void Reporter::begin(uint32_t now_ms)
{
    m_head = 0;
    m_count = 0;
    m_next_seq = 0;
    m_dropped = 0;
    m_have_state = false;
    m_last_level = 0;
    m_last_obs = 0;
    m_last_yawns = 0;
    m_last_alarm = false;
    m_started = true;
    m_last_telemetry_ms = now_ms;
    m_telemetry_due = true;
    m_telemetry_sent = 0;
    m_telemetry_seq = 0;
    push(now_ms, EventKind::Boot, 0, 0, 0);
}

void Reporter::push(uint32_t now_ms, EventKind kind, uint8_t level, uint8_t obs, uint32_t aux)
{
    if (m_count == RING) {
        // The ring is full of *unacknowledged* events: drop the oldest and be
        // honest about it. Renumbering would make the server's log look
        // complete when it is not.
        m_head = (m_head + 1) % RING;
        --m_count;
        ++m_dropped;
    }
    Event &e = m_events[(m_head + m_count) % RING];
    e.seq = m_next_seq++;
    e.uptime_ms = now_ms;
    e.kind = kind;
    e.level = level;
    e.obs = obs;
    e.aux = aux;
    ++m_count;
}

void Reporter::on_frame(const Snapshot &s)
{
    if (!m_started) {
        begin(s.uptime_ms);
    }

    if (!m_have_state) {
        // First frame is a baseline, not a transition: booting into a drowsy
        // state should not fabricate an alarm event at t=0.
        m_have_state = true;
        m_last_level = s.level;
        m_last_obs = s.obs;
        m_last_yawns = s.yawns;
        m_last_alarm = s.alarm_active;
        if (s.alarm_active) {
            push(s.uptime_ms, EventKind::AlarmOn, s.level, s.obs, s.sounding_ms);
        }
    } else {
        if (s.alarm_active != m_last_alarm) {
            push(s.uptime_ms, s.alarm_active ? EventKind::AlarmOn : EventKind::AlarmOff,
                 s.level, s.obs, s.sounding_ms);
            m_last_alarm = s.alarm_active;
        }
        if (s.yawns > m_last_yawns) {
            // One event per counted yawn carrying the running total; a jump of
            // more than one (a long stall) must not become N MQTT messages.
            push(s.uptime_ms, EventKind::Yawn, s.level, s.obs, s.yawns);
        }
        if (s.obs != m_last_obs) {
            push(s.uptime_ms, EventKind::ObsChange, s.level, s.obs, m_last_obs);
            m_last_obs = s.obs;
        }
        m_last_yawns = s.yawns;
        m_last_level = s.level;
    }

    if (!m_telemetry_sent || reached(s.uptime_ms, m_last_telemetry_ms + m_cfg.telemetry_period_ms)) {
        m_telemetry_due = true;
        m_last_telemetry_ms = s.uptime_ms;
    }
}

bool Reporter::take_telemetry()
{
    if (!m_telemetry_due) {
        return false;
    }
    m_telemetry_due = false;
    ++m_telemetry_sent;
    ++m_telemetry_seq;
    return true;
}

const Event *Reporter::event(std::size_t i) const
{
    if (i >= (std::size_t)m_count) {
        return nullptr;
    }
    return &m_events[(m_head + (int)i) % RING];
}

void Reporter::ack_through(uint32_t seq)
{
    while (m_count > 0) {
        const Event &e = m_events[m_head];
        if (e.seq > seq) {
            break;
        }
        m_head = (m_head + 1) % RING;
        --m_count;
    }
}

// --- payloads ---------------------------------------------------------------

bool telemetry_json(char *buf, std::size_t cap, const char *device_id,
                    uint32_t boot_id, uint32_t telemetry_seq, const Snapshot &s)
{
    JsonWriter w(buf, cap);
    w.begin_object();
    w.key("v"); w.integer(1);
    w.key("dev"); w.str(device_id);
    w.key("boot"); w.integer(boot_id);
    w.key("seq"); w.integer(telemetry_seq);
    w.key("t"); w.integer(s.uptime_ms);
    w.key("st"); w.str(level_str(s.level));
    w.key("obs"); w.str(obs_str(s.obs));
    w.key("unv"); w.str(unverified_stage_name(s.unv));
    w.key("pcl"); w.number(s.perclos, 3);
    w.key("cov"); w.number(s.coverage, 2);
    w.key("iod"); w.number(s.iod, 1);
    w.key("pl"); w.number(s.p_left, 3);
    w.key("pr"); w.number(s.p_right, 3);
    write_mar(w, s.mar);
    w.key("yw"); w.integer(s.yawns);
    w.key("yw60"); w.integer(s.yawns_recent);
    w.key("alm"); w.boolean(s.alarm_active);
    w.key("snd"); w.integer(s.sounding_ms);
    write_pose(w, s);
    w.end_object();
    return w.finish();
}

bool event_json(char *buf, std::size_t cap, const char *device_id,
                uint32_t boot_id, const Event &e)
{
    JsonWriter w(buf, cap);
    w.begin_object();
    w.key("v"); w.integer(1);
    w.key("dev"); w.str(device_id);
    w.key("boot"); w.integer(boot_id);
    w.key("seq"); w.integer(e.seq);
    w.key("t"); w.integer(e.uptime_ms);
    w.key("kind"); w.str(event_kind_name(e.kind));
    w.key("st"); w.str(level_str(e.level));
    w.key("obs"); w.str(obs_str(e.obs));
    w.key("aux"); w.integer(e.aux);
    w.end_object();
    return w.finish();
}

bool lwt_json(char *buf, std::size_t cap, const char *device_id,
              uint32_t boot_id, const char *reason)
{
    JsonWriter w(buf, cap);
    w.begin_object();
    w.key("v"); w.integer(1);
    w.key("dev"); w.str(device_id);
    w.key("boot"); w.integer(boot_id);
    w.key("kind"); w.str("offline");
    w.key("reason"); w.str(reason == nullptr ? "link_lost" : reason);
    w.end_object();
    return w.finish();
}
