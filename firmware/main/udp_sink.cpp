#include "udp_sink.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>

#include "esp_log.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include "netdb.h"
#include "unistd.h"

namespace {

const char *TAG = "udp";

constexpr int64_t RETRY_PERIOD_US = 5000000; // 5 s

} // namespace

UdpSink::~UdpSink()
{
    close();
}

void UdpSink::close()
{
    if (m_fd >= 0) {
        ::close(m_fd);
        m_fd = -1;
    }
}

bool UdpSink::can_retry(int64_t now_us)
{
    if (now_us < m_next_retry_us) {
        return false;
    }
    m_next_retry_us = now_us + RETRY_PERIOD_US;
    return true;
}

bool UdpSink::open(const char *host, uint16_t port)
{
    if (host == nullptr || host[0] == '\0') {
        return false;
    }
    if (m_fd >= 0 && port == m_port && std::strcmp(host, m_host) == 0) {
        return true;
    }
    if (m_fd >= 0) {
        // A connected UDP socket is pinned to the address it was built for, so
        // a new destination means a new socket. This is how the sink moves from
        // the subnet broadcast to the announced server, and back.
        close();
        m_next_retry_us = 0;
    }
    if (!can_retry(esp_timer_get_time())) {
        return false;
    }

    struct addrinfo hints = {};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;

    char port_str[6];
    std::snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);

    struct addrinfo *res = nullptr;
    const int rc = ::getaddrinfo(host, port_str, &hints, &res);
    if (rc != 0 || res == nullptr) {
        ESP_LOGW(TAG, "cannot resolve %s: %d", host, rc);
        return false;
    }

    const int fd = ::socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) {
        ESP_LOGW(TAG, "socket: %s", strerror(errno));
        ::freeaddrinfo(res);
        return false;
    }
    // Non-blocking: a UDP send must never hold up the eye loop, and a full ARP
    // queue would otherwise block for a second or more.
    int flags = ::fcntl(fd, F_GETFL, 0);
    ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    // The no-client case sends to the subnet broadcast address, so this has to
    // be permitted even though the common case is unicast.
    int yes = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));

    if (::connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
        ESP_LOGW(TAG, "connect %s:%u: %s", host, (unsigned)port, strerror(errno));
        ::close(fd);
        ::freeaddrinfo(res);
        return false;
    }
    ::freeaddrinfo(res);

    m_fd = fd;
    m_port = port;
    std::strncpy(m_host, host, sizeof(m_host) - 1);
    ESP_LOGI(TAG, "telemetry -> %s:%u", host, (unsigned)port);
    return true;
}

bool UdpSink::send(const char *data, std::size_t len)
{
    if (m_fd < 0 || data == nullptr || len == 0) {
        return false;
    }
    const ssize_t n = ::send(m_fd, data, len, 0);
    if (n != (ssize_t)len) {
        ++m_failed;
        // A dead route is not a programming error; do not log every packet.
        if (m_failed == 1 || (m_failed % 100) == 0) {
            ESP_LOGW(TAG, "send failed (%u so far): %s", (unsigned)m_failed,
                     n < 0 ? strerror(errno) : "short write");
        }
        if (n < 0 && (errno == ENETUNREACH || errno == EHOSTUNREACH || errno == ENOTCONN)) {
            // The address changed or the link dropped: rebuild on the next open.
            close();
            m_next_retry_us = 0;
        }
        return false;
    }
    ++m_sent;
    return true;
}
