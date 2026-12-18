#pragma once

#include <cstdint>

/// WiFi station bring-up, kept strictly optional.
///
/// The alarm is local by design, so this module never gates it: if the SSID is
/// empty, the credentials are wrong, or the access point is gone, the device
/// keeps detecting and buzzing and only the telemetry stops. `wait_online()` is
/// called once at boot with a timeout, and nothing else in the main loop ever
/// blocks on the network.
namespace net {

/// Configure and start the station. Returns false only for a *programming*
/// error (driver init failed); an unreachable AP is not a failure here.
bool start();

/// Block until an address is obtained, or the timeout expires. Called once,
/// before the first frame, so the first telemetry packet has somewhere to go.
bool wait_online(uint32_t timeout_ms);

bool online();
bool configured();

/// True when no station credentials were given and the board runs its own
/// 2.4 GHz access point instead. There is no server on that network, so
/// telemetry/MQTT/TCP stay off; only the local HTTP page is served.
bool ap_mode();

/// Dotted-quad of the current address, or "0.0.0.0".
const char *ip_str();

/// Dotted-quad of the subnet broadcast address, or "0.0.0.0" while offline.
/// Computed from the address and netmask the AP handed out, because the mask
/// is not guaranteed to be /24.
const char *broadcast_str();

/// Reconnects attempted since boot, and the last disconnect reason
/// (`wifi_err_reason_t`), for the status endpoint and the log.
uint32_t reconnects();
int last_disconnect_reason();

} // namespace net
