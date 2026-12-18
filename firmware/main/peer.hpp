#pragma once

#include <cstdint>

/// Where the server is, discovered at run time.
///
/// The destination used to be `CONFIG_DROWSY_SERVER_HOST`, which is only safe
/// when the server owns a fixed address. On a DHCP network the laptop's address
/// changes, and a build-time constant then points at nobody — the board keeps
/// detecting and buzzing but its telemetry lands nowhere.
///
/// So the board learns the address instead: it broadcasts telemetry until a
/// client shows up, the client (the desktop app) announces itself with
/// `POST /api/peer`, and the caller's own source address becomes the
/// destination. The value survives a reboot in NVS, and is replaced whenever a
/// different client announces itself.
///
/// `CONFIG_DROWSY_SERVER_HOST` is kept only as the pre-discovery fallback.
namespace peer {

/// Read the remembered address from NVS. Call once, after `nvs_flash_init()`.
void load();

/// Dotted quad currently in use. Never null, but may be empty when the build
/// has no fallback and nothing has been learned yet.
const char *host();

/// True once a real client has announced itself (now or in a previous boot).
bool learned();

/// Bumped on every change, so the main loop can retarget the transports once.
uint32_t generation();

/// Record the address a client connected from. Called from the HTTP handlers;
/// writes NVS only when the value actually changes.
void learn(const char *ip);

} // namespace peer
