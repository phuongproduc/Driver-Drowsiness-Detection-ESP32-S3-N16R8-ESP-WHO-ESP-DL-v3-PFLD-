#include "tcp_link.hpp"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "netdb.h"
#include "unistd.h"

namespace {

const char *TAG = "tcp";

constexpr int LINE_CAP = 400;
constexpr int QUEUE_LEN = 4;
constexpr uint32_t RECONNECT_MIN_MS = 2000;
constexpr uint32_t RECONNECT_MAX_MS = 30000;

struct Line {
    char kind;          // 'S' or 'E'
    char text[LINE_CAP];
};

QueueHandle_t g_queue = nullptr;
std::atomic<bool> g_connected{false};
std::atomic<uint32_t> g_sent{0};
std::atomic<uint32_t> g_failed{0};
std::atomic<uint32_t> g_dropped{0};
std::atomic<int32_t> g_backfill_from{-1};
std::atomic<int32_t> g_ack_seq{-1};

char g_host[64] = {0};
uint16_t g_port = 0;
char g_device_id[16] = {0};
uint32_t g_boot_id = 0;

/// A new destination handed in by the main loop. Copied into `g_host` by the
/// link task itself, so the string it is connecting with never changes under it.
char g_pending_host[64] = {0};
std::atomic<bool> g_retarget{false};

int connect_to(const char *host, uint16_t port)
{
    struct addrinfo hints = {};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    char port_str[6];
    std::snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);

    struct addrinfo *res = nullptr;
    if (::getaddrinfo(host, port_str, &hints, &res) != 0 || res == nullptr) {
        return -1;
    }
    const int fd = ::socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) {
        ::freeaddrinfo(res);
        return -1;
    }
    if (::connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
        ::close(fd);
        ::freeaddrinfo(res);
        return -1;
    }
    ::freeaddrinfo(res);
    return fd;
}

bool write_all(int fd, const char *p, size_t n)
{
    while (n > 0) {
        const int w = ::send(fd, p, n, 0);
        if (w <= 0) {
            return false;
        }
        p += w;
        n -= (size_t)w;
    }
    return true;
}

bool write_line(int fd, char kind, const char *json)
{
    char buf[LINE_CAP + 3];
    // 'J' is a raw JSON line (hello / backfill_end); 'S' and 'E' are prefixed
    // so the server can tell a snapshot from a backfilled event without
    // guessing from the field names.
    const int n = (kind == 'J')
                      ? std::snprintf(buf, sizeof(buf), "%s\n", json)
                      : std::snprintf(buf, sizeof(buf), "%c%s\n", kind, json);
    if (n <= 0 || n >= (int)sizeof(buf)) {
        return false;
    }
    return write_all(fd, buf, (size_t)n);
}

/// Parse one complete line from the server. Only two commands exist, both
/// "<op> <seq>"; anything else is ignored rather than fatal, so a server that
/// grows new commands does not break an old device.
void handle_line(char *line)
{
    while (*line == ' ' || *line == '\r') {
        ++line;
    }
    if (*line == '\0') {
        return;
    }
    const char op = *line++;
    if (*line == ' ') {
        ++line;
    }
    if (op != 'A' && op != 'B') {
        return;
    }
    char *end = nullptr;
    const unsigned long v = std::strtoul(line, &end, 10);
    if (end == line) {
        return;
    }
    if (op == 'A') {
        g_ack_seq.store((int32_t)v);
    } else {
        g_backfill_from.store((int32_t)v);
    }
}

void link_task(void *)
{
    char rx[LINE_CAP];
    int rx_len = 0;
    uint32_t backoff_ms = RECONNECT_MIN_MS;
    int fd = -1;

    while (true) {
        if (g_retarget.exchange(false)) {
            std::strncpy(g_host, g_pending_host, sizeof(g_host) - 1);
            if (fd >= 0) {
                ::close(fd);
                fd = -1;
            }
            backoff_ms = RECONNECT_MIN_MS;
            ESP_LOGI(TAG, "retarget -> %s:%u", g_host, (unsigned)g_port);
        }
        if (fd < 0) {
            fd = connect_to(g_host, g_port);
            if (fd < 0) {
                vTaskDelay(pdMS_TO_TICKS(backoff_ms));
                backoff_ms = backoff_ms * 2 > RECONNECT_MAX_MS ? RECONNECT_MAX_MS : backoff_ms * 2;
                continue;
            }
            backoff_ms = RECONNECT_MIN_MS;
            rx_len = 0;

            char hello[192];
            std::snprintf(hello, sizeof(hello),
                          "{\"v\":1,\"type\":\"hello\",\"dev\":\"%s\",\"boot\":%u,"
                          "\"uptime_ms\":%u,\"dropped\":%u}",
                          g_device_id, (unsigned)g_boot_id,
                          (unsigned)(esp_timer_get_time() / 1000),
                          (unsigned)g_dropped.load());
            if (!write_line(fd, 'J', hello)) {
                ::close(fd);
                fd = -1;
                continue;
            }
            g_connected.store(true);
            ESP_LOGI(TAG, "connected to %s:%u", g_host, (unsigned)g_port);
        }

        Line item;
        if (xQueueReceive(g_queue, &item, pdMS_TO_TICKS(100)) == pdTRUE) {
            if (!write_line(fd, item.kind, item.text)) {
                ++g_failed;
                g_connected.store(false);
                ::close(fd);
                fd = -1;
                continue;
            }
            ++g_sent;
        }

        // Drain whatever the server has said. Non-blocking: the loop must stay
        // responsive to queued snapshots even when the server is silent.
        const int n = ::recv(fd, rx + rx_len, sizeof(rx) - 1 - rx_len, MSG_DONTWAIT);
        if (n == 0) {
            ESP_LOGW(TAG, "server closed the connection");
            g_connected.store(false);
            ::close(fd);
            fd = -1;
            continue;
        }
        if (n < 0) {
            if (errno != EAGAIN && errno != EWOULDBLOCK) {
                g_connected.store(false);
                ::close(fd);
                fd = -1;
            }
            continue;
        }
        rx_len += n;
        rx[rx_len] = '\0';
        char *start = rx;
        char *nl = nullptr;
        while ((nl = std::strchr(start, '\n')) != nullptr) {
            *nl = '\0';
            handle_line(start);
            start = nl + 1;
        }
        // Keep the incomplete tail for the next read.
        const size_t left = (size_t)(rx + rx_len - start);
        if (left >= sizeof(rx) - 1) {
            rx_len = 0; // a line longer than the buffer: discard it
        } else {
            std::memmove(rx, start, left);
            rx_len = (int)left;
        }
    }
}

bool enqueue(char kind, const char *json)
{
    if (g_queue == nullptr || json == nullptr) {
        return false;
    }
    Line item = {};
    item.kind = kind;
    std::strncpy(item.text, json, sizeof(item.text) - 1);
    if (xQueueSend(g_queue, &item, 0) != pdTRUE) {
        ++g_failed;
        return false;
    }
    return true;
}

} // namespace

namespace tcp_link {

bool start(const char *host, uint16_t port, const char *device_id, uint32_t boot_id)
{
    if (g_queue != nullptr) {
        return true;
    }
    if (host == nullptr || device_id == nullptr || host[0] == '\0') {
        return false;
    }
    std::strncpy(g_host, host, sizeof(g_host) - 1);
    std::strncpy(g_device_id, device_id, sizeof(g_device_id) - 1);
    g_port = port;
    g_boot_id = boot_id;

    g_queue = xQueueCreate(QUEUE_LEN, sizeof(Line));
    if (g_queue == nullptr) {
        return false;
    }
    if (xTaskCreate(&link_task, "tcp_link", 4096, nullptr, 4, nullptr) != pdPASS) {
        vQueueDelete(g_queue);
        g_queue = nullptr;
        return false;
    }
    ESP_LOGI(TAG, "backfill channel -> %s:%u", g_host, (unsigned)g_port);
    return true;
}

bool connected()
{
    return g_connected.load();
}

void retarget(const char *host)
{
    if (host == nullptr || host[0] == '\0' || g_queue == nullptr) {
        return;
    }
    std::strncpy(g_pending_host, host, sizeof(g_pending_host) - 1);
    g_retarget.store(true);
}

bool send_snapshot(const char *json)
{
    return enqueue('S', json);
}

bool send_event(const char *json)
{
    return enqueue('E', json);
}

bool send_backfill_end(uint32_t sent)
{
    char line[64];
    std::snprintf(line, sizeof(line), "{\"v\":1,\"type\":\"backfill_end\",\"sent\":%u}",
                  (unsigned)sent);
    return enqueue('J', line);
}

bool take_backfill_from(uint32_t *seq)
{
    const int32_t v = g_backfill_from.exchange(-1);
    if (v < 0 || seq == nullptr) {
        return false;
    }
    *seq = (uint32_t)v;
    return true;
}

bool take_ack(uint32_t *seq)
{
    const int32_t v = g_ack_seq.exchange(-1);
    if (v < 0 || seq == nullptr) {
        return false;
    }
    *seq = (uint32_t)v;
    return true;
}

void set_dropped(uint32_t n)
{
    g_dropped.store(n);
}

uint32_t sent()
{
    return g_sent.load();
}

uint32_t failed()
{
    return g_failed.load();
}

} // namespace tcp_link
