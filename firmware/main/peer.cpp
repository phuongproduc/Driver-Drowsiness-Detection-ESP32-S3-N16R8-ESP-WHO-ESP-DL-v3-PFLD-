#include "peer.hpp"

#include <cstdio>
#include <cstring>

#include "esp_log.h"
#include "nvs.h"
#include "sdkconfig.h"

namespace {

const char *TAG = "peer";

constexpr const char *NVS_NAMESPACE = "drowsy";
constexpr const char *NVS_KEY = "peer";

char g_host[16] = {0};
bool g_learned = false;
uint32_t g_generation = 0;

/// Four decimal octets, or nothing. `getpeername` already yields a real address,
/// but a corrupted NVS string must never reach `getaddrinfo`.
bool parse_octets(const char *s, unsigned out[4])
{
    if (s == nullptr) {
        return false;
    }
    const char *p = s;
    for (int i = 0; i < 4; ++i) {
        unsigned value = 0;
        int digits = 0;
        while (*p >= '0' && *p <= '9') {
            value = value * 10 + (unsigned)(*p - '0');
            if (++digits > 3 || value > 255) {
                return false;
            }
            ++p;
        }
        if (digits == 0) {
            return false;
        }
        out[i] = value;
        if (i < 3) {
            if (*p != '.') {
                return false;
            }
            ++p;
        }
    }
    return *p == '\0';
}

/// A destination the transports can actually use. 0.0.0.0 and 255.255.255.255
/// are what a failed `getpeername` parse or a bad NVS entry produce, and a
/// multicast or loopback address can never be the server.
bool usable(const char *s)
{
    unsigned o[4] = {0, 0, 0, 0};
    if (!parse_octets(s, o)) {
        return false;
    }
    if (o[0] == 0 || o[0] == 127 || o[0] >= 224) {
        return false;
    }
    return true;
}

} // namespace

namespace peer {

void load()
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(g_host);
        if (nvs_get_str(h, NVS_KEY, g_host, &len) == ESP_OK && usable(g_host)) {
            g_learned = true;
            ESP_LOGI(TAG, "remembered destination %s", g_host);
        }
        nvs_close(h);
    }
    if (!g_learned) {
        std::snprintf(g_host, sizeof(g_host), "%s", CONFIG_DROWSY_SERVER_HOST);
        ESP_LOGI(TAG, "no announced client yet, fallback %s",
                 g_host[0] != '\0' ? g_host : "(broadcast)");
    }
}

const char *host()
{
    return g_host;
}

bool learned()
{
    return g_learned;
}

uint32_t generation()
{
    return g_generation;
}

void learn(const char *ip)
{
    if (!usable(ip)) {
        ESP_LOGW(TAG, "ignoring unusable destination \"%s\"", ip != nullptr ? ip : "");
        return;
    }
    if (g_learned && std::strcmp(ip, g_host) == 0) {
        return; // the app polls at 1 Hz; only a real change costs a write
    }
    std::snprintf(g_host, sizeof(g_host), "%s", ip);
    g_learned = true;
    ++g_generation;

    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_set_str(h, NVS_KEY, g_host) == ESP_OK) {
            nvs_commit(h);
        }
        nvs_close(h);
    }
    ESP_LOGI(TAG, "destination now %s", g_host);
}

} // namespace peer
