#pragma once

#include <cstdint>

#include "ack_tracker.hpp"

/// MQTT QoS1 event channel.
///
/// Events are the part of the stream that must not be lost, so they go out at
/// QoS1 and the reporter keeps them until the broker acknowledges the *publish*
/// (`AckTracker` maps the MQTT `msg_id` back to the event `seq`). A last-will is
/// registered at connect time, which is the only moment the broker will accept
/// one: that is what lets the server distinguish "device crashed" from "device
/// finished cleanly".
namespace mqtt_sink {

/// Called from the MQTT task with the highest event seq the broker has
/// acknowledged.
using AckFn = void (*)(void *ctx, uint32_t seq);

/// `uri` looks like `mqtt://192.168.1.100:1883`; `lwt_json` is the payload the
/// broker publishes if this client disappears without a DISCONNECT.
bool start(const char *uri, const char *device_id, const char *lwt_json,
           AckFn on_ack, void *ctx);

/// Tear the client down so `start()` can point it at another broker. Only used
/// when the announced server address changes; MQTT has no way to migrate.
void stop();

bool connected();

/// Publish one event at QoS1. Returns false when the link is down or the
/// tracker is full — the caller keeps the event pending and tries later.
bool publish_event(const char *json, uint32_t seq);

/// Publish a snapshot at QoS0. Telemetry normally travels over UDP; this is
/// used at 1 Hz while the alarm is sounding, so the server has the context of
/// an event even if the datagrams were lost.
bool publish_snapshot(const char *json);

uint32_t events_published();
uint32_t events_acked();

} // namespace mqtt_sink
