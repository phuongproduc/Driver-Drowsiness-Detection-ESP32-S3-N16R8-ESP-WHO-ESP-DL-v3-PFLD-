#include "camera.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>

#include "dl_image_jpeg.hpp"
#include "esp_camera.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "camera";

// Bring-up aid: dump the first JPEG to the console as base64 so the host can
// save it and look at the actual sensor image. One frame only, ~12 KB of
// text at 115200 baud (~1 s of blocking UART). Set to false when done.
static constexpr bool DUMP_FIRST_JPEG = false;

static void (*g_frame_sink)(const uint8_t *, size_t) = nullptr;

// Bring-up aid: keep a copy of the newest JPEG so the frame that produced an
// eye dump can be printed next to the boxes and actually looked at. The eye
// crops alone cannot say *where* they came from; a 32x32 patch of a dark band
// is an eye, an eyebrow or a shadow, and the only way to tell is the frame.
// One copy, allocated in PSRAM, refreshed per frame (15 KB memcpy is free).
static uint8_t *g_keep = nullptr;
static size_t g_keep_len = 0;
static size_t g_keep_cap = 0;
static bool g_keep_on = false;

/// Exposure step that covers one mains period, in the sensor's 1/16-line units.
/// 0 means "not measured", in which case writes are not quantised.
static int g_mains_lines = 0;
/// One line time in microseconds, from the frame period measured at init.
static float g_line_period_us = 0.0f;

// Kept so the exposure helpers can talk SCCB without going through the camera
// driver's function table, which has no getters for the AEC/AGC registers.
static sensor_t *g_sensor = nullptr;

namespace {

void dump_base64(const uint8_t *data, size_t len)
{
    static const char tbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::printf("JPGDUMP_BEGIN %u\n", (unsigned)len);
    char line[81];
    size_t col = 0;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)data[i] << 16;
        if (i + 1 < len) v |= (uint32_t)data[i + 1] << 8;
        if (i + 2 < len) v |= data[i + 2];
        line[col++] = tbl[(v >> 18) & 0x3f];
        line[col++] = tbl[(v >> 12) & 0x3f];
        line[col++] = (i + 1 < len) ? tbl[(v >> 6) & 0x3f] : '=';
        line[col++] = (i + 2 < len) ? tbl[v & 0x3f] : '=';
        if (col >= 76) {
            line[col] = '\n';
            std::fwrite(line, 1, col + 1, stdout);
            col = 0;
        }
    }
    if (col) {
        line[col] = '\n';
        std::fwrite(line, 1, col + 1, stdout);
    }
    std::printf("JPGDUMP_END\n");
    std::fflush(stdout);
}

} // namespace

// ESP32-S3-EYE pinout driven by an OV5640 DVP module.
namespace {
constexpr int PIN_PWDN = -1;
constexpr int PIN_RESET = -1;
constexpr int PIN_XCLK = 15;
constexpr int PIN_SIOD = 4;
constexpr int PIN_SIOC = 5;
constexpr int PIN_D7 = 16;
constexpr int PIN_D6 = 17;
constexpr int PIN_D5 = 18;
constexpr int PIN_D4 = 12;
constexpr int PIN_D3 = 10;
constexpr int PIN_D2 = 8;
constexpr int PIN_D1 = 9;
constexpr int PIN_D0 = 11;
constexpr int PIN_VSYNC = 6;
constexpr int PIN_HREF = 7;
constexpr int PIN_PCLK = 13;
} // namespace

namespace cam {

namespace {

/// Time one camera frame, in microseconds, from the driver's own pacing.
///
/// The line time that turns a mains period into exposure units is only in the
/// PLL registers, and re-deriving it means duplicating the driver's PLL maths -
/// which hardcodes the 10-bit PCLK factor while this is an 8-bit path. Measuring
/// is both simpler and self-checking: N frames is N frame times whatever the
/// PLL is doing.
///
/// The median, not the mean: with three DMA buffers and GRAB_LATEST one grab can
/// hand back a buffer that was already full, which shows up as a near-zero
/// interval and drags a mean down (two boots measured 78.8 vs 90.1 ms for the
/// same VTS and HTS, which is exactly this artefact).
int measure_frame_period_us()
{
    // Drain anything that was buffered before the timing started.
    for (int i = 0; i < 4; ++i) {
        camera_fb_t *fb = esp_camera_fb_get();
        if (fb == nullptr) {
            return 0;
        }
        esp_camera_fb_return(fb);
    }
    constexpr int N = 5;
    int dt[N];
    int64_t prev = esp_timer_get_time();
    int n = 0;
    for (int i = 0; i < N; ++i) {
        camera_fb_t *fb = esp_camera_fb_get();
        if (fb == nullptr) {
            break;
        }
        esp_camera_fb_return(fb);
        const int64_t now = esp_timer_get_time();
        dt[n++] = (int)(now - prev);
        prev = now;
    }
    if (n < 3) {
        return 0;
    }
    // Insertion sort is plenty for five values.
    for (int i = 1; i < n; ++i) {
        const int v = dt[i];
        int j = i - 1;
        while (j >= 0 && dt[j] > v) {
            dt[j + 1] = dt[j];
            --j;
        }
        dt[j + 1] = v;
    }
    return dt[n / 2];
}

} // namespace

bool init(const Config &cfg)
{
    camera_config_t c = {};
    c.ledc_channel = LEDC_CHANNEL_0;
    c.ledc_timer = LEDC_TIMER_0;

    c.pin_pwdn = PIN_PWDN;
    c.pin_reset = PIN_RESET;
    c.pin_xclk = PIN_XCLK;
    c.pin_sccb_sda = PIN_SIOD;
    c.pin_sccb_scl = PIN_SIOC;
    c.pin_d7 = PIN_D7;
    c.pin_d6 = PIN_D6;
    c.pin_d5 = PIN_D5;
    c.pin_d4 = PIN_D4;
    c.pin_d3 = PIN_D3;
    c.pin_d2 = PIN_D2;
    c.pin_d1 = PIN_D1;
    c.pin_d0 = PIN_D0;
    c.pin_vsync = PIN_VSYNC;
    c.pin_href = PIN_HREF;
    c.pin_pclk = PIN_PCLK;

    c.xclk_freq_hz = cfg.xclk_hz;
    c.pixel_format = PIXFORMAT_JPEG;
    c.frame_size = FRAMESIZE_VGA;
    c.jpeg_quality = cfg.jpeg_quality;
    c.fb_count = cfg.fb_count;
    c.fb_location = CAMERA_FB_IN_PSRAM;
    c.grab_mode = CAMERA_GRAB_LATEST;

    esp_err_t err = esp_camera_init(&c);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_camera_init failed: 0x%x", err);
        return false;
    }

    sensor_t *s = esp_camera_sensor_get();
    if (s == nullptr) {
        ESP_LOGE(TAG, "no sensor");
        return false;
    }
    g_sensor = s;
    ESP_LOGI(TAG, "sensor PID=0x%04x", s->id.PID);
    if (cfg.vflip) {
        s->set_vflip(s, 1);
    }
    if (cfg.ae_level != 0 && s->set_ae_level != nullptr) {
        // Brightness target, not a fixed exposure: the loop still tracks the
        // room. See the comment on Config::ae_level for why it is needed.
        const int rc = s->set_ae_level(s, cfg.ae_level);
        ESP_LOGI(TAG, "AEC target offset %+d (rc=%d)", cfg.ae_level, rc);
    }

    if (cfg.vts_scale > 1 && s->set_reg != nullptr) {
        // VTS = total lines per frame (0x380e/0x380f). It is not the AEC's
        // exposure ceiling by itself - that is max bands x band step - but both
        // are bounded by the frame, so it is the first knob for headroom.
        const int hi = s->get_reg(s, 0x380e, 0xff);
        const int lo = s->get_reg(s, 0x380f, 0xff);
        const int cur = (hi >= 0 && lo >= 0) ? ((hi << 8) | lo) : 0;
        if (cur > 0) {
            const int vts = cur * cfg.vts_scale;
            const int rc = s->set_reg(s, 0x380e, 0xff, (vts >> 8) & 0xff) |
                           s->set_reg(s, 0x380f, 0xff, vts & 0xff);
            ESP_LOGI(TAG, "VTS %d -> %d (x%d) rc=%d", cur, vts, cfg.vts_scale, rc);
        } else {
            ESP_LOGW(TAG, "VTS read failed, frame time unchanged");
        }
    }

    // ---- banding filter and exposure ceiling ---------------------------
    // OmniVision's own OV5640_set_bandingfilter() derives everything from the
    // clock and the timings:
    //
    //     band_step = 10 ms / line time
    //     max_band  = (VTS - 4) / band_step
    //
    // and writes 0x3a08/0x3a09 (50 Hz step), 0x3a0a/0x3a0b (60 Hz step),
    // 0x3a0d (60 Hz max bands) and 0x3a0e (50 Hz max bands). The driver's
    // default table carries values for its own 24 MHz / 33.9 us line: step 295
    // lines, 3 bands at 50 Hz. esp32-camera then reprograms the PLL (20 MHz
    // XCLK, measured 80 us line) and never recomputes them, which turns "3
    // bands of 10 ms" into "3 x 23.6 ms" and pins the 50 Hz ceiling at exactly
    // 3 x 295 = 885 lines. That is why aec = 885 in 118 of 118 logged lines,
    // at gains 5-16 and in five rooms: a constant of the configuration, not a
    // measurement of light. It is also why stretching VTS to 2952 changed
    // nothing - the ceiling was the band count, not VTS.
    //
    // The line time comes from a measured frame period rather than from the
    // driver's PLL log, because the PLL log only describes the clock: the line
    // is HTS / (2 x PCLK) with HTS written by the driver's ratio table, and a
    // wrong HTS or an unexpected subsampling factor would not show up there.
    // Frame period / VTS is self-checking against both.
    //
    // The measurement must be a median: with three DMA buffers and
    // GRAB_LATEST one grab returns a buffer that is already full, which appeared
    // as 203 ms instead of 270 ms at VTS 2952 (exactly 3/4, i.e. one of four
    // intervals was zero) and made an exposure sweep believe a line was 68.67 us
    // when it is 91.56 us.
    const int vts_final = max_exposure();
    const int period_us = measure_frame_period_us();
    if (vts_final > 0 && period_us > 0 && s->set_reg != nullptr &&
        s->get_reg != nullptr) {
        // HTS and the auto "extra exposure" line count are logged next to the
        // measurement so the arithmetic can be checked: an inflated frame means
        // the AEC extended it, and then period/VTS is not the line time.
        const int h_hi = s->get_reg(s, 0x380c, 0xff);
        const int h_lo = s->get_reg(s, 0x380d, 0xff);
        const int hts = (h_hi >= 0 && h_lo >= 0) ? ((h_hi << 8) | h_lo) : -1;
        const int x_hi = s->get_reg(s, 0x350c, 0xff);
        const int x_lo = s->get_reg(s, 0x350d, 0xff);
        const int extra = (x_hi >= 0 && x_lo >= 0) ? ((x_hi << 8) | x_lo) : -1;
        const double line_us = (double)period_us / (double)vts_final;
        int step50 = (int)std::lround(10000.0 / line_us);
        int step60 = (int)std::lround(10000.0 / 1.2 / line_us);
        if (step50 < 8) step50 = 8;
        if (step60 < 8) step60 = 8;
        if (step50 > 1023) step50 = 1023;
        if (step60 > 1023) step60 = 1023;
        int max50 = (vts_final - 4) / step50;
        int max60 = (vts_final - 4) / step60;
        if (max50 < 1) max50 = 1;
        if (max60 < 1) max60 = 1;
        if (max50 > 63) max50 = 63; // 0x3a0e is 6 bits
        if (max60 > 63) max60 = 63;
        const int cap50 = max50 * step50;
        const int cap60 = max60 * step60;
        const int rc =
            s->set_reg(s, 0x3a08, 0xff, (step50 >> 8) & 0x03) |
            s->set_reg(s, 0x3a09, 0xff, step50 & 0xff) |
            s->set_reg(s, 0x3a0a, 0xff, (step60 >> 8) & 0x03) |
            s->set_reg(s, 0x3a0b, 0xff, step60 & 0xff) |
            s->set_reg(s, 0x3a0d, 0xff, max60) |
            s->set_reg(s, 0x3a0e, 0xff, max50) |
            s->set_reg(s, 0x3a02, 0xff, (cap60 >> 8) & 0xff) |
            s->set_reg(s, 0x3a03, 0xff, cap60 & 0xff) |
            s->set_reg(s, 0x3a14, 0xff, (cap50 >> 8) & 0xff) |
            s->set_reg(s, 0x3a15, 0xff, cap50 & 0xff);
        // 0x3a00 bit5 = banding function enable (the driver's table never
        // touches this register), bit2 = night mode, which inserts dummy lines
        // to lengthen a frame in the dark. For a blink sampler a frame that
        // changes length is worse than a noisy one, so night mode is off.
        const int ctrl0 = s->get_reg(s, 0x3a00, 0xff);
        const int want0 = ((ctrl0 < 0 ? 0 : ctrl0) | 0x20) & ~0x04;
        const int rc2 = (ctrl0 != want0) ? s->set_reg(s, 0x3a00, 0xff, want0) : 0;
        g_mains_lines = step50;
        g_line_period_us = (float)line_us;
        ESP_LOGI(TAG,
                 "banding: frame %d us = %dx%.2f us (HTS %d, extra %d, %.1f fps)"
                 " -> 50Hz step=%d max=%d cap=%d, 60Hz step=%d max=%d cap=%d"
                 " rc=%d/%d",
                 period_us, vts_final, line_us, hts, extra,
                 1000000.0 / (double)period_us, step50, max50, cap50, step60,
                 max60, cap60, rc, rc2);
        ESP_LOGI(TAG, "AEC ctrl 0x3a00 was 0x%02x -> 0x%02x, Hz select 0x3c00=0x%02x",
                 ctrl0, want0, s->get_reg(s, 0x3c00, 0xff));
        // Readout mode, so "is this really 2x2 binning" is answered by a log line
        // instead of by trusting the driver: 0x3820 bit0 / 0x3821 bit0 are the
        // vertical / horizontal binning enables, 0x3814/0x3815 the subsample
        // increments, 0x4514 the binning phase.
        ESP_LOGI(TAG, "readout 0x3820=0x%02x 0x3821=0x%02x 0x3814=0x%02x 0x3815=0x%02x 0x4514=0x%02x",
                 s->get_reg(s, 0x3820, 0xff), s->get_reg(s, 0x3821, 0xff),
                 s->get_reg(s, 0x3814, 0xff), s->get_reg(s, 0x3815, 0xff),
                 s->get_reg(s, 0x4514, 0xff));
        // Colour pipeline exactly as the driver left it. These decide whether
        // the AWB is automatic and whether any special effect is applied, so
        // "the preview is green" can be answered from the log instead of by
        // guessing at a photograph of the preview:
        //   0x5000/0x5001 ISP enables (bit 0 of 0x5001 is AWB)
        //   0x5580        SDE: bit 7 enable, low nibble effect (5 = greenish)
        //   0x3406        AWB manual (0 = automatic)
        //   0x3a0f/0x3a10 AE target band, high/low
        //   0x501f/0x4300 ISP and sensor output format
        ESP_LOGI(TAG, "isp 0x5000=0x%02x 0x5001=0x%02x sde=0x%02x awbman=0x%02x "
                      "aetgt=%d/%d fmt=0x%02x/0x%02x",
                 s->get_reg(s, 0x5000, 0xff), s->get_reg(s, 0x5001, 0xff),
                 s->get_reg(s, 0x5580, 0xff), s->get_reg(s, 0x3406, 0xff),
                 s->get_reg(s, 0x3a0f, 0xff), s->get_reg(s, 0x3a10, 0xff),
                 s->get_reg(s, 0x501f, 0xff), s->get_reg(s, 0x4300, 0xff));
    } else {
        ESP_LOGW(TAG, "frame period unmeasured, banding filter left as configured");
    }

    framesize_t fs = FRAMESIZE_VGA;
    ESP_LOGI(TAG, "camera ready: %dx%d JPEG q=%d fb=%d @ xclk %d Hz",
             resolution[fs].width, resolution[fs].height, c.jpeg_quality, c.fb_count, c.xclk_freq_hz);
    return true;
}

bool grab_rgb888(dl::image::img_t &out, uint32_t *jpeg_bytes,
                 uint32_t *wait_ms, uint32_t *decode_ms)
{
    out = {};

    const int64_t t0 = esp_timer_get_time();
    camera_fb_t *fb = esp_camera_fb_get();
    const int64_t t1 = esp_timer_get_time();
    if (fb == nullptr) {
        ESP_LOGW(TAG, "esp_camera_fb_get returned NULL");
        return false;
    }
    if (fb->format != PIXFORMAT_JPEG) {
        ESP_LOGE(TAG, "unexpected fb format %d", (int)fb->format);
        esp_camera_fb_return(fb);
        return false;
    }
    if (jpeg_bytes != nullptr) {
        *jpeg_bytes = (uint32_t)fb->len;
    }
    if (g_frame_sink != nullptr) {
        g_frame_sink(fb->buf, fb->len);
    }
    if (g_keep_on && fb->len > 0) {
        if (g_keep_cap < fb->len) {
            if (g_keep != nullptr) {
                heap_caps_free(g_keep);
                g_keep = nullptr;
                g_keep_cap = 0;
            }
            const size_t want = 96 * 1024; // VGA q=12 is ~15 KB; leave headroom
            g_keep = (uint8_t *)heap_caps_malloc(want, MALLOC_CAP_SPIRAM);
            if (g_keep != nullptr) {
                g_keep_cap = want;
            }
        }
        if (g_keep != nullptr && fb->len <= g_keep_cap) {
            memcpy(g_keep, fb->buf, fb->len);
            g_keep_len = fb->len;
        }
    }
    if (DUMP_FIRST_JPEG) {
        static bool dumped = false;
        if (!dumped) {
            dumped = true;
            // Keep other tasks' log lines out of the base64 stream.
            esp_log_level_set("*", ESP_LOG_NONE);
            dump_base64(fb->buf, fb->len);
            esp_log_level_set("*", ESP_LOG_INFO);
        }
    }

    dl::image::jpeg_img_t jpeg = {.data = fb->buf, .data_len = fb->len};
    out = dl::image::sw_decode_jpeg(jpeg, dl::image::DL_IMAGE_PIX_TYPE_RGB888);

    // Return the DMA buffer before doing anything expensive with the pixels.
    esp_camera_fb_return(fb);

    const int64_t t2 = esp_timer_get_time();
    if (wait_ms != nullptr) {
        *wait_ms = (uint32_t)((t1 - t0) / 1000);
    }
    if (decode_ms != nullptr) {
        *decode_ms = (uint32_t)((t2 - t1) / 1000);
    }

    if (out.data == nullptr) {
        ESP_LOGE(TAG, "jpeg decode failed");
        return false;
    }
    return true;
}

void free_img(dl::image::img_t &img)
{
    if (img.data != nullptr) {
        heap_caps_free(img.data);
        img.data = nullptr;
    }
}

namespace {

int rd(int reg, int mask)
{
    return g_sensor != nullptr ? g_sensor->get_reg(g_sensor, reg, mask) : -1;
}

} // namespace

bool sensor_state(SensorState &st)
{
    st = SensorState{};
    if (g_sensor == nullptr) {
        return false;
    }
    const int h = rd(0x3500, 0x0F);
    const int m = rd(0x3501, 0xFF);
    const int l = rd(0x3502, 0xF0);
    const int ga = rd(0x350a, 0x03);
    const int gb = rd(0x350b, 0xFF);
    const int man = rd(0x3503, 0x03);
    if (h < 0 || m < 0 || l < 0 || ga < 0 || gb < 0 || man < 0) {
        return false;
    }
    st.aec = (h << 12) | (m << 4) | (l >> 4);
    st.gain = ((gb & 0xF0) >> 4) | (ga << 4);
    if ((gb & 0x0F) != 0) {
        st.gain += 1; // the low nibble is 1/16 gain; round up
    }
    st.aec_auto = (man & 0x01) ? 0 : 1;
    st.agc_auto = (man & 0x02) ? 0 : 1;
    const int vts = rd(0x380e, 0xFFFF);
    st.vts = (vts > 0) ? vts : -1;
    st.wb_r = rd(0x3400, 0xFFFF);
    st.wb_g = rd(0x3402, 0xFFFF);
    st.wb_b = rd(0x3404, 0xFFFF);
    st.ae_hi = rd(0x3a0f, 0xFF);
    st.ae_lo = rd(0x3a10, 0xFF);
    st.mains_lines = g_mains_lines;
    st.line_us = (g_line_period_us > 0.0f) ? g_line_period_us : 0.0f;
    st.ok = true;
    return true;
}

bool take_exposure_control()
{
    if (g_sensor == nullptr || g_sensor->set_exposure_ctrl == nullptr) {
        return false;
    }
    g_sensor->set_exposure_ctrl(g_sensor, 0);
    if (g_sensor->set_gain_ctrl != nullptr) {
        g_sensor->set_gain_ctrl(g_sensor, 0);
    }
    return true;
}

int max_exposure()
{
    if (g_sensor == nullptr) {
        return 0;
    }
    const int hi = g_sensor->get_reg(g_sensor, 0x380e, 0xff);
    const int lo = g_sensor->get_reg(g_sensor, 0x380f, 0xff);
    if (hi < 0 || lo < 0) {
        return 0;
    }
    return (hi << 8) | lo;
}

bool set_exposure(int aec, int gain)
{
    if (g_sensor == nullptr || g_sensor->set_aec_value == nullptr) {
        return false;
    }
    const int mx = max_exposure();
    if (mx <= 32) {
        return false;
    }
    if (aec < 16) {
        aec = 16;
    }
    if (aec > mx - 8) {
        aec = mx - 8;
    }
    if (gain < 1) {
        gain = 1;
    }
    if (gain > 64) {
        gain = 64;
    }
    // Snap to a whole mains period so a manual write cannot reintroduce the
    // banding the sensor's own AEC avoids. g_mains_lines is derived from the
    // measured line time in init, so it is a real 10 ms and not the driver's
    // 33.9 us assumption. Only above the step: in a bright room the AEC
    // legitimately wants a few hundred microseconds, and rounding 60 lines up
    // to a 10 ms step would blow the image out.
    if (g_mains_lines > 0 && aec >= g_mains_lines) {
        aec = ((aec + g_mains_lines / 2) / g_mains_lines) * g_mains_lines;
        if (aec > mx - 8) {
            aec = (mx - 8) / g_mains_lines * g_mains_lines;
        }
    }
    g_sensor->set_aec_value(g_sensor, aec);
    if (g_sensor->set_agc_gain != nullptr) {
        g_sensor->set_agc_gain(g_sensor, gain);
    }
    return true;
}

bool release_exposure()
{
    if (g_sensor == nullptr || g_sensor->set_exposure_ctrl == nullptr) {
        return false;
    }
    if (g_sensor->set_gain_ctrl != nullptr) {
        g_sensor->set_gain_ctrl(g_sensor, 1);
    }
    g_sensor->set_exposure_ctrl(g_sensor, 1);
    return true;
}

void set_frame_sink(void (*fn)(const uint8_t *jpeg, size_t len))
{
    g_frame_sink = fn;
}

void keep_frame(bool on)
{
    g_keep_on = on;
}

void dump_kept_jpeg()
{
    if (g_keep_len == 0) {
        std::printf("JPGKEEP_EMPTY\n");
        return;
    }
    esp_log_level_set("*", ESP_LOG_NONE);
    dump_base64(g_keep, g_keep_len);
    esp_log_level_set("*", ESP_LOG_INFO);
}

void deinit()
{
    esp_camera_deinit();
}

} // namespace cam
