#pragma once

#include <cstddef>
#include <cstdint>

/// Fire-and-forget UDP telemetry.
///
/// UDP is the right transport for the 5 Hz state stream: the next packet is
/// 200 ms away, so retransmitting a stale one is worse than losing it. There is
/// deliberately no queue here — the reporter decides what is due, and a send
/// that fails is counted and forgotten.
class UdpSink {
public:
    ~UdpSink();

    /// Resolve and connect the socket. Safe to call again after a failure; a
    /// successful call is a no-op.
    bool open(const char *host, uint16_t port);

    /// Send one datagram. False means it was not handed to the network - the
    /// caller counts it, it does not retry.
    bool send(const char *data, std::size_t len);

    bool ready() const { return m_fd >= 0; }
    uint32_t sent() const { return m_sent; }
    uint32_t failed() const { return m_failed; }

    /// Forget the socket, e.g. after the IP changed. The next `open()` rebuilds
    /// it.
    void close();

private:
    int m_fd = -1;
    uint16_t m_port = 0;
    char m_host[16] = {0}; ///< the destination `m_fd` is connected to
    uint32_t m_sent = 0;
    uint32_t m_failed = 0;
    int64_t m_next_retry_us = 0; ///< rate-limits reconnect attempts
    bool can_retry(int64_t now_us);
};
