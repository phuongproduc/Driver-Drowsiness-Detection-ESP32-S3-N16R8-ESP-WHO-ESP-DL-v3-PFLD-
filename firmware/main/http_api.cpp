#include "http_api.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>

#include "drowsiness.hpp"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "json_writer.hpp"
#include "lwip/sockets.h"
#include "net.hpp"
#include "peer.hpp"

namespace {

const char *TAG = "http";

httpd_handle_t g_server = nullptr;
portMUX_TYPE g_lock = portMUX_INITIALIZER_UNLOCKED;
http_api::View g_view;
std::atomic<bool> g_ack_requested{false};

/// Handlers run in the httpd task, one request at a time, so this buffer is
/// reused rather than allocated per request.
char g_buf[640];

// ---- live preview -----------------------------------------------------------
// Two buffers so the frame loop can publish into the idle one while a handler
// reads the active one. Every access is under g_frame_lock; a handler copies
// out and never holds the lock while sending.
uint8_t *g_frame[2] = {nullptr, nullptr};
size_t g_frame_cap[2] = {0, 0};
size_t g_frame_len[2] = {0, 0};
PreviewOverlay g_ov[2];
int g_frame_active = -1;
/// Slot filled by publish_frame() and not yet committed. Kept apart from
/// g_frame_active so a handler can never pair one frame's geometry with
/// another frame's pixels.
int g_frame_stage = -1;
bool g_stage_ready = false;
uint32_t g_frame_gen = 0;
SemaphoreHandle_t g_frame_lock = nullptr;
std::atomic<bool> g_streaming{false};

bool copy_latest(uint8_t **buf, size_t *cap, size_t *len)
{
    if (g_frame_lock == nullptr || xSemaphoreTake(g_frame_lock, pdMS_TO_TICKS(50)) != pdTRUE) {
        return false;
    }
    bool ok = g_frame_active >= 0;
    if (ok) {
        const size_t n = g_frame_len[g_frame_active];
        if (n > *cap) {
            uint8_t *p = (uint8_t *)heap_caps_realloc(*buf, n, MALLOC_CAP_SPIRAM);
            if (p == nullptr) {
                p = (uint8_t *)heap_caps_realloc(*buf, n, MALLOC_CAP_8BIT);
            }
            if (p == nullptr) {
                ok = false;
            } else {
                *buf = p;
                *cap = n;
            }
        }
        if (ok) {
            std::memcpy(*buf, g_frame[g_frame_active], n);
            *len = n;
        }
    }
    xSemaphoreGive(g_frame_lock);
    return ok;
}

esp_err_t snapshot_get(httpd_req_t *req)
{
    static uint8_t *buf = nullptr;
    static size_t cap = 0, len = 0;
    if (!copy_latest(&buf, &cap, &len)) {
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "no frame yet");
    }
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, (const char *)buf, (ssize_t)len);
}

/// Overlay block + the JPEG it describes, in one response. One request per
/// frame keeps the pairing exact, unlike asking for the numbers and the image
/// separately while the loop keeps producing frames.
bool copy_packet(uint8_t **buf, size_t *cap, size_t *len)
{
    if (g_frame_lock == nullptr || xSemaphoreTake(g_frame_lock, pdMS_TO_TICKS(50)) != pdTRUE) {
        return false;
    }
    bool ok = g_frame_active >= 0 && g_frame_len[g_frame_active] > 0;
    if (ok) {
        const size_t n = PREVIEW_OVERLAY_BYTES + g_frame_len[g_frame_active];
        if (n > *cap) {
            uint8_t *p = (uint8_t *)heap_caps_realloc(*buf, n, MALLOC_CAP_SPIRAM);
            if (p == nullptr) {
                p = (uint8_t *)heap_caps_realloc(*buf, n, MALLOC_CAP_8BIT);
            }
            if (p == nullptr) {
                ok = false;
            } else {
                *buf = p;
                *cap = n;
            }
        }
        if (ok) {
            std::memcpy(*buf, &g_ov[g_frame_active], PREVIEW_OVERLAY_BYTES);
            std::memcpy(*buf + PREVIEW_OVERLAY_BYTES, g_frame[g_frame_active],
                        g_frame_len[g_frame_active]);
            *len = n;
        }
    }
    xSemaphoreGive(g_frame_lock);
    return ok;
}

esp_err_t frame_get(httpd_req_t *req)
{
    static uint8_t *buf = nullptr;
    static size_t cap = 0, len = 0;
    if (!copy_packet(&buf, &cap, &len)) {
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "no frame yet");
    }
    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, (const char *)buf, (ssize_t)len);
}

esp_err_t stream_get(httpd_req_t *req)
{
    if (g_streaming.exchange(true)) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "a stream is already open");
    }
    // One preview client at a time keeps the per-handler buffer static.
    static uint8_t *buf = nullptr;
    static size_t cap = 0, len = 0;

    httpd_resp_set_type(req, "multipart/x-mixed-replace; boundary=frame");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    uint32_t last = 0;
    while (true) {
        if (g_frame_gen == last) {
            vTaskDelay(pdMS_TO_TICKS(15));
            continue;
        }
        if (!copy_latest(&buf, &cap, &len)) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        last = g_frame_gen;
        char hdr[112];
        const int n = snprintf(hdr, sizeof(hdr),
                               "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n",
                               (unsigned)len);
        if (httpd_resp_send_chunk(req, hdr, n) != ESP_OK ||
            httpd_resp_send_chunk(req, (const char *)buf, (ssize_t)len) != ESP_OK ||
            httpd_resp_send_chunk(req, "\r\n", 2) != ESP_OK) {
            break; // client went away
        }
    }
    g_streaming.store(false);
    return ESP_OK;
}

const char *level_str(uint8_t v)
{
    switch ((Level)v) {
    case Level::Init: return level_name(Level::Init);
    case Level::Awake: return level_name(Level::Awake);
    case Level::Drowsy: return level_name(Level::Drowsy);
    case Level::Microsleep: return level_name(Level::Microsleep);
    case Level::Unreliable: return level_name(Level::Unreliable);
    }
    return "UNKNOWN";
}

const char *obs_str(uint8_t v)
{
    switch ((Obs)v) {
    case Obs::Warmup: return obs_name(Obs::Warmup);
    case Obs::Observable: return obs_name(Obs::Observable);
    case Obs::EyesHidden: return obs_name(Obs::EyesHidden);
    case Obs::FaceLost: return obs_name(Obs::FaceLost);
    case Obs::TooSmall: return obs_name(Obs::TooSmall);
    case Obs::TooClose: return obs_name(Obs::TooClose);
    }
    return "UNKNOWN";
}

int rssi()
{
    wifi_ap_record_t ap = {};
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
        return 0; // not associated
    }
    return ap.rssi;
}

esp_err_t status_get(httpd_req_t *req)
{
    http_api::View v;
    portENTER_CRITICAL(&g_lock);
    v = g_view;
    portEXIT_CRITICAL(&g_lock);

    JsonWriter w(g_buf, sizeof(g_buf));
    w.begin_object();
    w.key("up_ms"); w.integer(v.uptime_ms);
    w.key("frames"); w.integer(v.frames);
    w.key("fps"); w.number(v.fps, 2);
    w.key("level"); w.str(level_str(v.level));
    w.key("obs"); w.str(obs_str(v.obs));
    w.key("perclos"); w.number(v.perclos, 3);
    w.key("coverage"); w.number(v.coverage, 2);
    w.key("iod"); w.number(v.iod, 1);
    w.key("mar"); if (v.mar < 0.0f) { w.null_value(); } else { w.number(v.mar, 3); }
    w.key("nod"); if (v.pose_valid) { w.number(v.nod, 1); } else { w.null_value(); }
    w.key("yawns"); w.integer(v.yawns);
    w.key("alarm"); w.boolean(v.alarm);
    w.key("sounding_ms"); w.integer(v.sounding_ms);
    w.key("events_pending"); w.integer(v.events_pending);
    w.key("events_dropped"); w.integer(v.events_dropped);
    w.key("telemetry_sent"); w.integer(v.telemetry_sent);
    w.key("ip"); w.str(net::ip_str());
    w.key("server"); w.str(peer::host());
    w.key("rssi"); w.integer(rssi());
    w.key("reconnects"); w.integer(net::reconnects());
    w.key("heap_internal"); w.integer(heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    w.end_object();

    if (!w.finish()) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "payload too large");
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, g_buf, (ssize_t)w.size());
}

esp_err_t ack_post(httpd_req_t *req)
{
    // POST, not GET: a page prefetch or a bookmark must never silence the
    // alarm. The physical button is still the primary way to acknowledge.
    g_ack_requested.store(true);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

/// Turn the peer address of a request into a dotted quad. `esp_http_server`
/// listens on an AF_INET6 socket whenever IPv6 is compiled in (it is), so a
/// plain `sockaddr_in` cast reads `sin6_flowinfo` — zero — and every caller
/// looks like 0.0.0.0. Handle both families and only accept an IPv4-mapped v6
/// address, which is what an IPv4 client arrives as.
bool client_ip(httpd_req_t *req, char *out, size_t n)
{
    const int fd = httpd_req_to_sockfd(req);
    struct sockaddr_storage ss = {};
    socklen_t sl = sizeof(ss);
    if (fd < 0 || ::getpeername(fd, (struct sockaddr *)&ss, &sl) != 0) {
        return false;
    }

    uint8_t raw[16] = {0};
    if (ss.ss_family == AF_INET) {
        const uint32_t a = ((struct sockaddr_in *)&ss)->sin_addr.s_addr;
        std::snprintf(out, n, "%u.%u.%u.%u", (unsigned)(a & 0xFFu), (unsigned)((a >> 8) & 0xFFu),
                      (unsigned)((a >> 16) & 0xFFu), (unsigned)((a >> 24) & 0xFFu));
        return true;
    }
#if LWIP_IPV6
    if (ss.ss_family == AF_INET6) {
        std::memcpy(raw, &((struct sockaddr_in6 *)&ss)->sin6_addr, sizeof(raw));
        const bool mapped = raw[10] == 0xFF && raw[11] == 0xFF;
        for (int i = 0; mapped && i < 10; ++i) {
            if (raw[i] != 0) {
                return false;
            }
        }
        if (!mapped) {
            return false;
        }
        std::snprintf(out, n, "%u.%u.%u.%u", raw[12], raw[13], raw[14], raw[15]);
        return true;
    }
#endif
    return false;
}

esp_err_t peer_post(httpd_req_t *req)
{
    // The desktop app calls this the moment it learns the device's address from
    // a broadcast datagram. The caller's own source address is the destination
    // the board must use, so no body is needed — and a phone that simply opens
    // the status page cannot redirect the stream, because that page never
    // posts here.
    char ip[16] = {0};
    if (client_ip(req, ip, sizeof(ip))) {
        peer::learn(ip);
        ESP_LOGI(TAG, "peer announced by %s -> %s", ip, peer::host());
    } else {
        ESP_LOGW(TAG, "peer request without a usable source address");
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

const char PAGE[] =
    "<!doctype html><meta charset=utf-8><title>drowsiness</title>"
    "<style>body{font:14px system-ui;margin:2rem;max-width:34rem}"
    "td{padding:.15rem .6rem}td:first-child{color:#666}"
    ".alarm{color:#b00;font-weight:700}</style>"
    "<h2>Driver drowsiness</h2>"
    "<p><img src=\"/stream\" style=\"width:100%;max-width:480px;background:#000\"></p>"
    "<table id=t></table>"
    "<p><button onclick=\"fetch('/api/ack',{method:'POST'})\">Acknowledge alarm</button></p>"
    "<script>"
    "const rows=['level','obs','perclos','coverage','iod','mar','yawns','alarm',"
    "'events_pending','events_dropped','fps','up_ms','ip','rssi','heap_internal'];"
    "async function tick(){try{const r=await fetch('/api/status',{cache:'no-store'});"
    "const j=await r.json();document.getElementById('t').innerHTML=rows.map(k=>"
    "`<tr><td>${k}</td><td class=\"${k==='alarm'&&j[k]?'alarm':''}\">${j[k]===null?'-':j[k]}</td></tr>`).join('');"
    "}catch(e){}}setInterval(tick,500);tick();"
    "</script>";

esp_err_t root_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, PAGE, (ssize_t)strlen(PAGE));
}

} // namespace

namespace http_api {

/// Bring-up diagnostic: give the caller a copy of the newest JPEG (the exact
/// frame the detector just classified). Returns false when no frame exists.
bool copy_frame(uint8_t **buf, size_t *cap, size_t *len)
{
    return copy_latest(buf, cap, len);
}

bool start(uint16_t port)
{
    if (g_server != nullptr) {
        return true;
    }
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = port;
    // Two sockets is plenty for a status page and keeps the httpd task's RAM
    // footprint small; this is a demo endpoint, not a web server.
    cfg.max_open_sockets = 3;
    cfg.lru_purge_enable = true;

    if (httpd_start(&g_server, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed");
        g_server = nullptr;
        return false;
    }
    if (g_frame_lock == nullptr) {
        g_frame_lock = xSemaphoreCreateMutex();
    }

    const httpd_uri_t status = {
        .uri = "/api/status", .method = HTTP_GET, .handler = &status_get, .user_ctx = nullptr};
    const httpd_uri_t ack = {
        .uri = "/api/ack", .method = HTTP_POST, .handler = &ack_post, .user_ctx = nullptr};
    const httpd_uri_t peer_uri = {
        .uri = "/api/peer", .method = HTTP_POST, .handler = &peer_post, .user_ctx = nullptr};
    const httpd_uri_t root = {
        .uri = "/", .method = HTTP_GET, .handler = &root_get, .user_ctx = nullptr};
    const httpd_uri_t snapshot = {
        .uri = "/snapshot", .method = HTTP_GET, .handler = &snapshot_get, .user_ctx = nullptr};
    const httpd_uri_t frame = {
        .uri = "/frame", .method = HTTP_GET, .handler = &frame_get, .user_ctx = nullptr};
    const httpd_uri_t stream = {
        .uri = "/stream", .method = HTTP_GET, .handler = &stream_get, .user_ctx = nullptr};

    httpd_register_uri_handler(g_server, &status);
    httpd_register_uri_handler(g_server, &ack);
    httpd_register_uri_handler(g_server, &peer_uri);
    httpd_register_uri_handler(g_server, &root);
    httpd_register_uri_handler(g_server, &snapshot);
    httpd_register_uri_handler(g_server, &frame);
    httpd_register_uri_handler(g_server, &stream);

    ESP_LOGI(TAG, "status page on http://%s:%u/", net::ip_str(), (unsigned)port);
    return true;
}

void update(const View &v)
{
    portENTER_CRITICAL(&g_lock);
    g_view = v;
    portEXIT_CRITICAL(&g_lock);
}

bool take_ack()
{
    return g_ack_requested.exchange(false);
}

void publish_frame(const uint8_t *jpeg, size_t len)
{
    if (jpeg == nullptr || len == 0 || g_frame_lock == nullptr) {
        return;
    }
    // Never wait: the preview is a convenience, the frame loop is the product.
    if (xSemaphoreTake(g_frame_lock, 0) != pdTRUE) {
        return;
    }
    const int dst = (g_frame_active == 0) ? 1 : 0;
    if (len > g_frame_cap[dst]) {
        uint8_t *p = (uint8_t *)heap_caps_realloc(g_frame[dst], len, MALLOC_CAP_SPIRAM);
        if (p == nullptr) {
            p = (uint8_t *)heap_caps_realloc(g_frame[dst], len, MALLOC_CAP_8BIT);
        }
        if (p == nullptr) {
            xSemaphoreGive(g_frame_lock);
            return;
        }
        g_frame[dst] = p;
        g_frame_cap[dst] = len;
    }
    std::memcpy(g_frame[dst], jpeg, len);
    g_frame_len[dst] = len;
    // Stage only: the overlay for these pixels is computed later in the same
    // iteration. Handlers keep serving the previous pair until commit_frame().
    g_frame_stage = dst;
    g_stage_ready = true;
    xSemaphoreGive(g_frame_lock);
}

void commit_frame(const PreviewOverlay &ov)
{
    if (g_frame_lock == nullptr) {
        return;
    }
    // Same rule as publish: a busy lock drops this frame, it does not slow the
    // loop. The staged slot is then simply overwritten by the next grab.
    if (xSemaphoreTake(g_frame_lock, 0) != pdTRUE) {
        return;
    }
    const int dst = g_frame_stage;
    if (g_stage_ready && dst >= 0 && g_frame_len[dst] > 0) {
        g_ov[dst] = ov;
        g_frame_active = dst;
        g_stage_ready = false;
        ++g_frame_gen;
    }
    xSemaphoreGive(g_frame_lock);
}

} // namespace http_api
