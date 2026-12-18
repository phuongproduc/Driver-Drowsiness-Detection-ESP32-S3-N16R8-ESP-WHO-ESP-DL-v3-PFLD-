#pragma once

#include <cstddef>
#include <cstdint>

/// TCP snapshot/backfill channel.
///
/// The device connects **out** to the server (a car is behind NAT; the server
/// is not), and then speaks newline-delimited lines:
///
///     hello  {"v":1,"type":"hello","dev":"..","boot":..,"uptime_ms":..,"dropped":N}
///     S {snapshot json}      1 Hz, same bytes as the UDP datagram
///     E {event json}         only during a backfill
///     {"v":1,"type":"backfill_end","sent":N}
///
/// The server drives the backfill because it is the only side that knows what
/// it already stored:
///
///     B <seq>   "resend from seq"  -> `take_backfill_from()`
///     A <seq>   "I have everything through seq" -> `take_ack()`
///
/// The main loop applies both to the `Reporter`, so the ring is only ever
/// mutated by one task. The link itself never writes to it.
namespace tcp_link {

bool start(const char *host, uint16_t port, const char *device_id, uint32_t boot_id);
bool connected();

/// Move the channel to another server without restarting the task. The learn
/// loop closes its socket and reconnects, so an announced address takes effect
/// even if the previous connection is healthy.
void retarget(const char *host);

/// Queue one line for the link. Never blocks: a full queue means the link is
/// behind and the line is dropped (`failed()` counts it).
bool send_snapshot(const char *json);
bool send_event(const char *json);
/// Close the backfill with the `backfill_end` marker.
bool send_backfill_end(uint32_t sent);

/// Consumed once each; false when nothing is pending.
bool take_backfill_from(uint32_t *seq);
bool take_ack(uint32_t *seq);

/// Number reported in the next `hello`, so the server can tell a complete
/// replay from one that has a hole.
void set_dropped(uint32_t n);

uint32_t sent();
uint32_t failed();

} // namespace tcp_link
