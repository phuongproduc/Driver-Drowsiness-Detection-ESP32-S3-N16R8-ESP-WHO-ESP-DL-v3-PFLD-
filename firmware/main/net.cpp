#include "net.hpp"

#include <cstdio>
#include <cstring>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "sdkconfig.h"

namespace {

const char *TAG = "net";
constexpr EventBits_t ONLINE_BIT = BIT0;

EventGroupHandle_t g_events = nullptr;
esp_timer_handle_t g_retry_timer = nullptr;

bool g_started = false;
bool g_configured = false;
bool g_ap = false;
uint32_t g_failures = 0; ///< consecutive disconnects, for the backoff
uint32_t g_reconnects = 0;
int g_last_reason = 0;
char g_ip[16] = "0.0.0.0";
char g_bcast[16] = "0.0.0.0";

void retry_now(void *)
{
    esp_wifi_connect();
}

/// Backoff so a wrong password does not turn into a console flood or a full
/// CPU reconnect loop: 500 ms, 1 s, 2 s, 4 s, then every 8 s.
void schedule_retry()
{
    uint32_t shift = g_failures > 4 ? 4 : g_failures;
    uint64_t delay_us = (uint64_t)500000 << shift;
    esp_timer_stop(g_retry_timer); // not running is not an error here
    esp_timer_start_once(g_retry_timer, delay_us);
    ++g_reconnects;
}

void on_wifi_event(void *, esp_event_base_t, int32_t id, void *data)
{
    if (id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
        return;
    }
    if (id == WIFI_EVENT_STA_DISCONNECTED) {
        const auto *e = static_cast<wifi_event_sta_disconnected_t *>(data);
        g_last_reason = e != nullptr ? e->reason : 0;
        xEventGroupClearBits(g_events, ONLINE_BIT);
        std::snprintf(g_ip, sizeof(g_ip), "0.0.0.0");
        std::snprintf(g_bcast, sizeof(g_bcast), "0.0.0.0");
        if (g_failures < 1000) {
            ++g_failures;
        }
        // LOGW, not LOGE: an AP going away is normal in a car.
        ESP_LOGW(TAG, "disconnected (reason %d), retry %u", g_last_reason,
                 (unsigned)g_reconnects + 1);
        schedule_retry();
    }
}

void on_got_ip(void *, esp_event_base_t, int32_t, void *data)
{
    const auto *e = static_cast<ip_event_got_ip_t *>(data);
    if (e == nullptr) {
        return;
    }
    std::snprintf(g_ip, sizeof(g_ip), IPSTR, IP2STR(&e->ip_info.ip));
    esp_ip4_addr_t bc;
    bc.addr = e->ip_info.ip.addr | ~e->ip_info.netmask.addr;
    std::snprintf(g_bcast, sizeof(g_bcast), IPSTR, IP2STR(&bc));
    g_failures = 0;
    xEventGroupSetBits(g_events, ONLINE_BIT);
    ESP_LOGI(TAG, "online: ip=%s bcast=%s", g_ip, g_bcast);
}

/// No credentials: stand up our own AP so the preview page is reachable.
/// Deliberately not part of `online()`: there is no server to talk to here.
bool start_ap()
{
    ESP_LOGI(TAG, "ap: netif init");
    if (esp_netif_init() != ESP_OK) {
        ESP_LOGE(TAG, "ap: esp_netif_init failed");
        return false;
    }
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "ap: event loop: %s", esp_err_to_name(err));
        return false;
    }
    if (esp_netif_create_default_wifi_ap() == nullptr) {
        ESP_LOGE(TAG, "ap: create_default_wifi_ap failed");
        return false;
    }
    ESP_LOGI(TAG, "ap: netif ready, heap=%u", (unsigned)esp_get_free_heap_size());

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&init_cfg);
    ESP_LOGI(TAG, "ap: wifi_init -> %s (heap=%u)", esp_err_to_name(err),
             (unsigned)esp_get_free_heap_size());
    if (err != ESP_OK) {
        return false;
    }

    wifi_config_t wc = {};
    std::strncpy(reinterpret_cast<char *>(wc.ap.ssid), CONFIG_DROWSY_AP_SSID, sizeof(wc.ap.ssid));
    wc.ap.ssid_len = (uint8_t)std::strlen(CONFIG_DROWSY_AP_SSID);
    std::strncpy(reinterpret_cast<char *>(wc.ap.password), CONFIG_DROWSY_AP_PASSWORD,
                 sizeof(wc.ap.password) - 1);
    wc.ap.channel = 6;
    wc.ap.max_connection = 4;
    wc.ap.authmode = std::strlen(CONFIG_DROWSY_AP_PASSWORD) >= 8 ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;

    err = esp_wifi_set_mode(WIFI_MODE_AP);
    ESP_LOGI(TAG, "ap: set_mode -> %s", esp_err_to_name(err));
    if (err != ESP_OK) {
        return false;
    }
    err = esp_wifi_set_config(WIFI_IF_AP, &wc);
    ESP_LOGI(TAG, "ap: set_config -> %s", esp_err_to_name(err));
    if (err != ESP_OK) {
        return false;
    }
    err = esp_wifi_start();
    ESP_LOGI(TAG, "ap: wifi_start -> %s", esp_err_to_name(err));
    if (err != ESP_OK) {
        return false;
    }
    esp_wifi_set_ps(WIFI_PS_NONE); // an AP must answer beacons on time

    // The board is powered from the same USB port as the camera, and the AP
    // only has to reach a phone in the same room. The default 20 dBm PA spike
    // at the start of every beacon/association is what tips a marginal cable
    // into brownout (reset reason 9 at ~1.4 s, right after `wifi:mode : softAP`).
    // 8 dBm = 32 in the driver's 0.25 dBm units.
    esp_err_t tx = esp_wifi_set_max_tx_power(8);
    ESP_LOGI(TAG, "ap: max tx power -> %s", esp_err_to_name(tx));
    std::snprintf(g_ip, sizeof(g_ip), "192.168.4.1");
    g_ap = true;
    ESP_LOGI(TAG, "SoftAP \"%s\" up (%s): http://192.168.4.1/", CONFIG_DROWSY_AP_SSID,
             wc.ap.authmode == WIFI_AUTH_OPEN ? "open" : "WPA2");
    return true;
}

} // namespace

namespace net {

bool configured()
{
    return std::strlen(CONFIG_DROWSY_WIFI_SSID) > 0;
}

bool ap_mode()
{
    return g_ap;
}

bool start()
{
    if (g_started) {
        return true;
    }
    g_configured = configured();
    if (!g_configured) {
#if CONFIG_DROWSY_WIFI_AP_FALLBACK
        if (start_ap()) {
            g_started = true;
            return true;
        }
        ESP_LOGW(TAG, "SoftAP failed to start");
#endif
        ESP_LOGW(TAG, "no SSID configured - running offline (alarm is unaffected)");
        return true;
    }

    g_events = xEventGroupCreate();
    if (g_events == nullptr) {
        return false;
    }

    if (esp_netif_init() != ESP_OK) {
        ESP_LOGE(TAG, "esp_netif_init failed");
        return false;
    }
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "event loop: %s", esp_err_to_name(err));
        return false;
    }
    if (esp_netif_create_default_wifi_sta() == nullptr) {
        ESP_LOGE(TAG, "esp_netif_create_default_wifi_sta failed");
        return false;
    }

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&init_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_init: %s", esp_err_to_name(err));
        return false;
    }

    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &on_wifi_event, nullptr, nullptr);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &on_got_ip, nullptr, nullptr);

    const esp_timer_create_args_t targs = {
        .callback = &retry_now,
        .arg = nullptr,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "wifi_retry",
        .skip_unhandled_events = true,
    };
    if (esp_timer_create(&targs, &g_retry_timer) != ESP_OK) {
        ESP_LOGE(TAG, "retry timer create failed");
        return false;
    }

    wifi_config_t wc = {};
    std::strncpy(reinterpret_cast<char *>(wc.sta.ssid), CONFIG_DROWSY_WIFI_SSID, sizeof(wc.sta.ssid) - 1);
    std::strncpy(reinterpret_cast<char *>(wc.sta.password), CONFIG_DROWSY_WIFI_PASSWORD,
                 sizeof(wc.sta.password) - 1);
    // Accept whatever the AP offers: a WPA3-only threshold would refuse an open
    // AP, which is exactly the kind of thing that fails in a classroom.
    wc.sta.threshold.authmode = WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable = true;

    if ((err = esp_wifi_set_mode(WIFI_MODE_STA)) != ESP_OK ||
        (err = esp_wifi_set_config(WIFI_IF_STA, &wc)) != ESP_OK ||
        (err = esp_wifi_start()) != ESP_OK) {
        ESP_LOGE(TAG, "wifi start: %s", esp_err_to_name(err));
        return false;
    }
    // Same marginal-USB-rail reason as the AP path above: the default 20 dBm PA
    // spike tips this board into a brownout reset, and a brownout during the
    // PHY-calibration NVS write leaves the stored calibration corrupt - which
    // is exactly the boot loop seen on 2026-12-06 (reset reason 9 every 1.46 s
    // at phy_init, cleared only by erasing the NVS partition). 8 dBm = 32 in
    // the driver's 0.25 dBm units; the link only has to reach a router in the
    // same room, and the telemetry is a few hundred bytes at 3 Hz.
    const esp_err_t tx = esp_wifi_set_max_tx_power(32);
    ESP_LOGI(TAG, "sta: max tx power -> %s", esp_err_to_name(tx));
    // Modem sleep keeps the radio off between beacons; at 5 Hz telemetry the
    // added latency is invisible and the current draw is not.
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);

    g_started = true;
    ESP_LOGI(TAG, "station started, ssid=\"%s\"", CONFIG_DROWSY_WIFI_SSID);
    return true;
}

bool wait_online(uint32_t timeout_ms)
{
    if (!g_configured) {
        return false;
    }
    if (g_events == nullptr) {
        return false;
    }
    const EventBits_t bits = xEventGroupWaitBits(g_events, ONLINE_BIT, pdFALSE, pdFALSE,
                                                 pdMS_TO_TICKS(timeout_ms));
    return (bits & ONLINE_BIT) != 0;
}

bool online()
{
    return g_events != nullptr && (xEventGroupGetBits(g_events) & ONLINE_BIT) != 0;
}

const char *ip_str()
{
    return g_ip;
}

const char *broadcast_str()
{
    return g_bcast;
}

uint32_t reconnects()
{
    return g_reconnects;
}

int last_disconnect_reason()
{
    return g_last_reason;
}

} // namespace net
