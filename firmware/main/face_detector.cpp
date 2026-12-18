#include "face_detector.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include "dl_tensor_base.hpp"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "face";

// Embedded by main/CMakeLists.txt (see target_add_aligned_binary_data).
extern const uint8_t msr_model_data[] asm("_binary_human_face_detect_msr_s8_v1_espdl_start");
extern const uint8_t mnp_model_data[] asm("_binary_human_face_detect_mnp_s8_v1_espdl_start");

namespace {
// Stage-1 (MSR, proposal) and stage-2 (MNP, verification) thresholds.
//
// MSR only has to propose: every candidate is re-cropped and re-scored by MNP at
// 48x48 with its own 0.5 threshold, so a loose stage-1 threshold costs a few
// extra MNP passes and cannot invent a face. It is deliberately below the
// upstream 0.5 because on this device MSR sits *on* the boundary for a face it
// can clearly see: the 160x120 input dumped for a lost frame
// (msrall.py m4_0_lost1.png) is a centred, evenly lit, eyes-open face, and the
// best score in the run was 0.67. A frame that scores 0.45 is a face, and
// discarding it is what made the detector drop the subject for whole seconds.
constexpr float MSR_THR = 0.35f;
constexpr float MNP_THR = 0.5f;
constexpr float NMS_THR = 0.5f;
constexpr int TOP_K = 10;

// Below this the eye crop holds no usable detail; the frame is reported as
// TOO_SMALL instead of being classified.
constexpr float MIN_IOD_PX = 20.0f;

// Zoomed acquisition pass.
//
// MSR runs at 160x120, so the 640x480 frame is downscaled 4x and a 160 px face
// arrives at the model 40 px wide - between the 16/32 and 64/128 anchor levels.
// open3.log measured what that costs: the subject was centred, evenly lit, both
// eyes open (img mean 120-150, eyeR crop mean 90-118, row dip 0.37-0.51) and
// MSR still returned *zero* candidates on ~70 % of frames, finding the face only
// in 1-3 s bursts - while the same pipeline in flick1.log, with the face 1.6x
// larger, detected it every frame. A 320x240 window around the last face puts
// that same face at 80 px in the model input, on the 64 anchor, for one MSR run
// instead of a full-frame one. Cost is unchanged; only the window is.
constexpr int NEAR_W = 320;
constexpr int NEAR_H = 240;
// Only prefer the zoomed pass once a face has been seen this wide, otherwise a
// far subject (small face) would be cropped even smaller in the model input.
constexpr int NEAR_SIDE_MIN = 90;
// Extra room around the tracked face before the near window grows. The fixed
// 320x240 window is still the floor, so normal faces keep the same sampling map.
constexpr int NEAR_MARGIN = 64;
// Grid the window origin is snapped to, so ImageTransformer does not rebuild
// its 160x120 sampling map on sub-pixel head motion.
constexpr int NEAR_SNAP = 16;

/// Top logit of one MSR score tensor, dequantized.
float top_logit(dl::TensorBase *t)
{
    if (t == nullptr || t->data == nullptr) {
        return -1e9f;
    }
    const float scale = DL_SCALE(t->exponent);
    int best = std::numeric_limits<int>::min();
    if (t->dtype == dl::DATA_TYPE_INT8) {
        const int8_t *p = static_cast<const int8_t *>(t->data);
        const int n = t->get_size();
        for (int i = 0; i < n; ++i) {
            if (p[i] > best) {
                best = p[i];
            }
        }
        return dl::dequantize<int8_t>(static_cast<int8_t>(best), scale);
    }
    if (t->dtype == dl::DATA_TYPE_INT16) {
        const int16_t *p = static_cast<const int16_t *>(t->data);
        const int n = t->get_size();
        for (int i = 0; i < n; ++i) {
            if (p[i] > best) {
                best = p[i];
            }
        }
        return dl::dequantize<int16_t>(static_cast<int16_t>(best), scale);
    }
    return -1e9f;
}

int snap_down(int v)
{
    return (v < 0) ? 0 : (v / NEAR_SNAP) * NEAR_SNAP;
}

int snap_up(int v)
{
    return (v <= 0) ? 0 : ((v + NEAR_SNAP - 1) / NEAR_SNAP) * NEAR_SNAP;
}
} // namespace

FaceDetector::~FaceDetector()
{
    delete m_msr_post;
    delete m_msr_pre;
    delete m_msr_model;
    delete m_mnp_post;
    delete m_mnp_pre;
    delete m_mnp_model;
}

bool FaceDetector::init()
{
    // ---- stage 1: MSR, 160x120 RGB888 -> face candidates ----
    m_msr_model = new dl::Model((const char *)msr_model_data, fbs::MODEL_LOCATION_IN_FLASH_RODATA);
    if (m_msr_model == nullptr || m_msr_model->get_input() == nullptr) {
        ESP_LOGE(TAG, "MSR model load failed");
        return false;
    }
    m_msr_model->minimize();
    m_msr_pre = new dl::image::ImagePreprocessor(m_msr_model, {0, 0, 0}, {1, 1, 1}, true);
    m_msr_post = new dl::detect::MSRPostprocessor(
        m_msr_model,
        m_msr_pre,
        MSR_THR,
        NMS_THR,
        TOP_K,
        {{8, 8, 9, 9, {{16, 16}, {32, 32}}}, {16, 16, 9, 9, {{64, 64}, {128, 128}}}});

    // ---- stage 2: MNP, 48x48 RGB888 crop -> refined box + 5 keypoints ----
    m_mnp_model = new dl::Model((const char *)mnp_model_data, fbs::MODEL_LOCATION_IN_FLASH_RODATA);
    if (m_mnp_model == nullptr || m_mnp_model->get_input() == nullptr) {
        ESP_LOGE(TAG, "MNP model load failed");
        return false;
    }
    m_mnp_model->minimize();
    m_mnp_pre = new dl::image::ImagePreprocessor(m_mnp_model, {0, 0, 0}, {1, 1, 1}, true);
    m_mnp_post = new dl::detect::MNPPostprocessor(
        m_mnp_model, m_mnp_pre, MNP_THR, NMS_THR, TOP_K, {{1, 1, 0, 0, {{48, 48}}}});

    dl::TensorBase *in = m_msr_model->get_input();
    ESP_LOGI(TAG, "MSR input %dx%dx%d dtype=%d exp=%d",
             in->shape[1], in->shape[2], in->shape[3], (int)in->dtype, in->get_exponent());
    in = m_mnp_model->get_input();
    ESP_LOGI(TAG, "MNP input %dx%dx%d dtype=%d exp=%d",
             in->shape[1], in->shape[2], in->shape[3], (int)in->dtype, in->get_exponent());
    auto report = [](const char *who, dl::Model *m) {
        size_t internal = 0, psram = 0;
        for (auto &kv : m->get_memory_info()) {
            internal += kv.second.internal;
            psram += kv.second.psram;
        }
        ESP_LOGI(TAG, "%s memory: internal=%u B psram=%u B", who, (unsigned)internal, (unsigned)psram);
    };
    report("MSR", m_msr_model);
    report("MNP", m_mnp_model);
    return true;
}

std::vector<int> FaceDetector::near_window(const dl::image::img_t &rgb) const
{
    // Keep the 4:3 shape of the 160x120 MSR input, but let the window grow with
    // the tracked face. The old fixed 320x240 crop cut a face wider than 240 px
    // and forced the full-frame pass, which is the slow fallback.
    int h = std::min<int>(NEAR_H, rgb.height);
    int w = std::min<int>(NEAR_W, rgb.width);
    if (m_track_side > 0) {
        const int want_h = std::max(NEAR_H, m_track_side + NEAR_MARGIN);
        h = std::min(snap_up(want_h), (int)rgb.height);
        w = std::min((h * 4) / 3, (int)rgb.width);
        if (w < (h * 4) / 3) {
            h = (w * 3) / 4;
        }
    }
    const int cx = (m_track_cx >= 0) ? m_track_cx : rgb.width / 2;
    const int cy = (m_track_cy >= 0) ? m_track_cy : rgb.height / 2;
    int x0 = snap_down(cx - w / 2);
    int y0 = snap_down(cy - h / 2);
    x0 = std::min(x0, rgb.width - w);
    y0 = std::min(y0, rgb.height - h);
    return {x0, y0, x0 + w, y0 + h};
}

std::list<dl::detect::result_t> &FaceDetector::mnp_pass(const dl::image::img_t &rgb)
{
    // Same squaring as esp-dl's own MNP::run so the mapping back to image
    // coordinates (crop area + resize scale) stays consistent.
    m_mnp_post->clear_result();
    for (auto &c : m_candidates) {
        int cx = (c.box[0] + c.box[2]) >> 1;
        int cy = (c.box[1] + c.box[3]) >> 1;
        int side = std::max(c.box[2] - c.box[0], c.box[3] - c.box[1]);
        c.box[0] = cx - (side >> 1);
        c.box[1] = cy - (side >> 1);
        c.box[2] = c.box[0] + side;
        c.box[3] = c.box[1] + side;
        c.limit_box(rgb.width, rgb.height);

        m_mnp_pre->preprocess(rgb, c.box);
        m_mnp_model->run();
        m_mnp_post->postprocess();
    }
    m_mnp_post->nms();
    std::list<dl::detect::result_t> &out = m_mnp_post->get_result(rgb.width, rgb.height);
    m_stats.mnp_faces = (int)out.size();
    return out;
}

std::list<dl::detect::result_t> &FaceDetector::detect(const dl::image::img_t &rgb)
{
    m_stats.msr_candidates = 0;
    m_stats.msr_best_score = -1.0f;
    m_stats.msr_best_logit = -1e9f;
    m_stats.msr_near_candidates = -1;
    m_candidates.clear();

    const std::vector<int> near = near_window(rgb);
    // Only spend the extra MSR pass while a face is actually around: the guard
    // is time-based, not loop-based, because the frame rate is not constant.
    const bool recent = m_last_ok_ms != 0 && (esp_timer_get_time() / 1000 - m_last_ok_ms) < 3000;
    // A dump frame always runs the whole-frame pass first, so the image printed
    // is the one the weak pass sees: that is the pass a lost face falls back to
    // and the one whose 4x downscale is under suspicion.
    const bool near_first = m_dump_dst == nullptr && recent && (m_track_side >= NEAR_SIDE_MIN);

    if (near_first) {
        msr_pass(rgb, near, m_candidates, &m_stats.msr_near_candidates);
        if (m_candidates.empty()) {
            msr_pass(rgb, {}, m_candidates, nullptr);
        }
    } else {
        msr_pass(rgb, {}, m_candidates, nullptr);
        if (m_candidates.empty()) {
            // Not gated on `recent`: the full-frame pass is exactly the weak one
            // (a 180 px face arrives as 45 px and scores 0.5-0.6), so gating the
            // retry on the face having been seen recently made a loss permanent -
            // once 3 s passed, only the weak pass ran and the face could never
            // come back. near_window() already falls back to the image centre.
            msr_pass(rgb, near, m_candidates, &m_stats.msr_near_candidates);
        }
    }

    std::list<dl::detect::result_t> &out = mnp_pass(rgb);

    const dl::detect::result_t *best = best_face(out);
    if (best != nullptr) {
        m_track_cx = (best->box[0] + best->box[2]) / 2;
        m_track_cy = (best->box[1] + best->box[3]) / 2;
        m_track_side = std::max(best->box[2] - best->box[0], best->box[3] - best->box[1]);
        m_last_ok_ms = esp_timer_get_time() / 1000;
    }
    return out;
}

void FaceDetector::arm_input_dump(uint8_t *dst, int w, int h)
{
    m_dump_dst = dst;
    m_dump_w = w;
    m_dump_h = h;
    m_dump_bytes = 0;
}

void FaceDetector::msr_pass(const dl::image::img_t &rgb,
                            const std::vector<int> &crop,
                            std::list<dl::detect::result_t> &out,
                            int *pass_count)
{
    m_msr_pre->preprocess(rgb, crop);
    // Snapshot before run(): minimize() lets the later layers reuse this buffer
    // in place, so a copy taken after the inference is activations, not the
    // image - measured on hardware as 90 % zeros with sparse 0x14-0x2a values.
    if (m_dump_dst != nullptr) {
        dl::TensorBase *in = m_msr_pre->get_model_input();
        if (in != nullptr && in->dtype == dl::DATA_TYPE_INT8 && in->shape[1] == m_dump_h &&
            in->shape[2] == m_dump_w && in->shape[3] == 3) {
            const int8_t *px = static_cast<const int8_t *>(in->data);
            for (int i = 0; i < m_dump_w * m_dump_h; ++i) {
                // Channel 0 only: the channels differ by ~1 step and a grey view
                // is enough to show whether a face arrived. exp=1 means one int8
                // step is two grey levels (see dl_image_norm_quant.hpp).
                const int v = (int)px[i * 3] * 2;
                m_dump_dst[i] = (uint8_t)((v < 0) ? 0 : ((v > 255) ? 255 : v));
            }
            m_dump_bytes = m_dump_w * m_dump_h;
            m_dump_crop[0] = crop.empty() ? 0 : crop[0];
            m_dump_crop[1] = crop.empty() ? 0 : crop[1];
            m_dump_crop[2] = crop.empty() ? 0 : crop[2];
            m_dump_crop[3] = crop.empty() ? 0 : crop[3];
        }
        m_dump_dst = nullptr;
    }
    m_msr_model->run();
    m_msr_post->clear_result();
    m_msr_post->postprocess();
    std::list<dl::detect::result_t> &c = m_msr_post->get_result(rgb.width, rgb.height);

    const float logit = std::max(top_logit(m_msr_model->get_output("score0")),
                                 top_logit(m_msr_model->get_output("score1")));
    if (logit > m_stats.msr_best_logit) {
        m_stats.msr_best_logit = logit;
    }

    const int ox = crop.empty() ? 0 : crop[0];
    const int oy = crop.empty() ? 0 : crop[1];
    for (auto &b : c) {
        b.box[0] += ox;
        b.box[1] += oy;
        b.box[2] += ox;
        b.box[3] += oy;
        out.push_back(b);
    }
    if (pass_count != nullptr) {
        *pass_count = (int)c.size();
    }
    m_stats.msr_candidates += (int)c.size();
    for (const auto &b : c) {
        if (b.score > m_stats.msr_best_score) {
            m_stats.msr_best_score = b.score;
        }
    }
}

const dl::detect::result_t *best_face(const std::list<dl::detect::result_t> &faces)
{
    const dl::detect::result_t *best = nullptr;
    for (const auto &f : faces) {
        if (best == nullptr || f.score > best->score) {
            best = &f;
        }
    }
    return best;
}

EyeBoxes eyes_from_result(const dl::detect::result_t &face, int img_w, int img_h)
{
    if (face.keypoint.size() < 10) {
        return EyeBoxes{};
    }
    float xy[10];
    for (int i = 0; i < 10; i++) {
        xy[i] = (float)face.keypoint[i];
    }
    return eyes_from_keypoints(xy, 5, img_w, img_h, MIN_IOD_PX);
}
