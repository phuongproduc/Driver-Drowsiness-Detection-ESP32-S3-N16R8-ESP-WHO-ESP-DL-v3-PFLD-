#include "mqtt_sink.hpp"

#include <cstdio>
#include <cstring>

#include "esp_event.h"
#include "esp_log.h"
#include "mqtt_client.h"

namespace {

const char *TAG = "mqtt";

esp_mqtt_client_handle_t g_client = nullptr;
AckTracker g_tracker;
mqtt_sink::AckFn g_ack_fn = nullptr;
void *g_ack_ctx = nullptr;

char g_topic_lwt[48] = {0};
char g_topic_event[48] = {0};
char g_topic_snapshot[48] = {0};

bool g_connected = false;
uint32_t g_published = 0;
uint32_t g_acked = 0;

void on_mqtt(void *, esp_event_base_t, int32_t id, void *data)
{
    auto *e = static_cast<esp_mqtt_event_handle_t>(data);
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        g_connected = true;
        ESP_LOGI(TAG, "connected");
        break;

    case MQTT_EVENT_DISCONNECTED:
        g_connected = false;
        g_tracker.clear(); // those publishes will never be acknowledged
        ESP_LOGW(TAG, "disconnected");
        break;

    case MQTT_EVENT_PUBLISHED: {
        // Not every PUBLISHED is ours (the LWT is registered, not published),
        // so an unmatched id is normal and returns -1.
        const int32_t seq = g_tracker.ack((uint16_t)e->msg_id);
        if (seq >= 0) {
            ++g_acked;
            if (g_ack_fn != nullptr) {
                g_ack_fn(g_ack_ctx, (uint32_t)seq);
            }
        }
        break;
    }

    case MQTT_EVENT_ERROR:
        ESP_LOGW(TAG, "transport error");
        break;

    default:
        break;
    }
}

} // namespace

namespace mqtt_sink {

bool start(const char *uri, const char *device_id, const char *lwt_json,
           AckFn on_ack, void *ctx)
{
    if (g_client != nullptr) {
        return true;
    }
    if (uri == nullptr || device_id == nullptr) {
        return false;
    }

    std::snprintf(g_topic_lwt, sizeof(g_topic_lwt), "%s/status", device_id);
    std::snprintf(g_topic_event, sizeof(g_topic_event), "%s/event", device_id);
    std::snprintf(g_topic_snapshot, sizeof(g_topic_snapshot), "%s/telemetry", device_id);

    g_ack_fn = on_ack;
    g_ack_ctx = ctx;

    esp_mqtt_client_config_t cfg = {};
    cfg.broker.address.uri = uri;
    cfg.session.keepalive = 20;
    cfg.session.last_will.topic = g_topic_lwt;
    cfg.session.last_will.msg = lwt_json;
    cfg.session.last_will.msg_len = lwt_json != nullptr ? (int)std::strlen(lwt_json) : 0;
    cfg.session.last_will.qos = 1;
    cfg.session.last_will.retain = 0;
    cfg.network.timeout_ms = 5000;
    // Auto-reconnect is the default; stating it documents that a dropped link
    // is expected in a car and must not need a reboot.
    cfg.network.disable_auto_reconnect = false;

    g_client = esp_mqtt_client_init(&cfg);
    if (g_client == nullptr) {
        ESP_LOGE(TAG, "esp_mqtt_client_init failed");
        return false;
    }
    esp_mqtt_client_register_event(g_client, MQTT_EVENT_ANY, &on_mqtt, nullptr);
    if (esp_mqtt_client_start(g_client) != ESP_OK) {
        ESP_LOGE(TAG, "esp_mqtt_client_start failed");
        return false;
    }
    ESP_LOGI(TAG, "event channel -> %s (%s)", uri, g_topic_event);
    return true;
}

bool connected()
{
    return g_connected;
}

void stop()
{
    if (g_client == nullptr) {
        return;
    }
    // The event task may still deliver a callback while this returns; both
    // handlers only touch atomics/flags, and `g_client` is nulled first so a
    // late publish is refused rather than sent on a dead handle.
    esp_mqtt_client_handle_t c = g_client;
    g_client = nullptr;
    g_connected = false;
    g_tracker.clear();
    esp_mqtt_client_stop(c);
    esp_mqtt_client_destroy(c);
}

bool publish_event(const char *json, uint32_t seq)
{
    if (!g_connected || g_client == nullptr || json == nullptr) {
        return false;
    }
    // Checked before publishing: a publish we cannot track must not happen,
    // because losing the pairing means the event could never be acked.
    if (g_tracker.full()) {
        return false;
    }
    const int id = esp_mqtt_client_publish(g_client, g_topic_event, json, 0, 1, 0);
    if (id < 0) {
        return false;
    }
    if (!g_tracker.note((uint16_t)id, seq)) {
        return false;
    }
    ++g_published;
    return true;
}

bool publish_snapshot(const char *json)
{
    if (!g_connected || g_client == nullptr || json == nullptr) {
        return false;
    }
    return esp_mqtt_client_publish(g_client, g_topic_snapshot, json, 0, 0, 0) >= 0;
}

uint32_t events_published()
{
    return g_published;
}

uint32_t events_acked()
{
    return g_acked;
}

} // namespace mqtt_sink
