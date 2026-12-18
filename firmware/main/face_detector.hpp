#pragma once

#include <list>
#include <vector>

#include "dl_detect_define.hpp"
#include "dl_detect_mnp_postprocessor.hpp"
#include "dl_detect_msr_postprocessor.hpp"
#include "dl_image_preprocessor.hpp"
#include "dl_model_base.hpp"
#include "geometry.hpp"

/// What each stage produced on the last detect(), for the frame log.
///
/// A frame with no face can fail in two very different places: MSR found no
/// candidate at all (subject out of frame, too small, image unusable) or MSR
/// found candidates and MNP threw them away (box clipped, keypoints missing).
/// Without that split the log cannot tell "not visible" from "detector bug".
struct DetectStats {
    int msr_candidates = -1;      ///< proposals out of MSR, -1 before the first run
    float msr_best_score = -1.0f; ///< top MSR score, unscaled 0..1
    /// Top MSR *logit* over both stages, dequantized, before the 0-logit cut.
    /// "No candidate" has two meanings and they need different fixes: a logit
    /// just under 0 is weak evidence, a logit near -8 is a model that saw
    /// nothing, in which case no threshold change can help.
    float msr_best_logit = 0.0f;
    /// Proposals from the zoomed pass; -1 when that pass did not run.
    int msr_near_candidates = -1;
    int mnp_faces = -1; ///< faces that survived MNP + NMS
};

class FaceDetector {
public:
    ~FaceDetector();

    bool init();

    /// MSR (region proposals) followed by MNP (boxes + 5 keypoints).
    /// The returned list is owned by the detector and valid until the next call.
    std::list<dl::detect::result_t> &detect(const dl::image::img_t &rgb);

    const DetectStats &last_stats() const { return m_stats; }

    /// Ask the next MSR pass to copy its 160x120 input into `dst` as 8-bit grey
    /// (one int8 step is 2 grey levels at exp=1), so the image the model actually
    /// received can be looked at. Must be armed *before* detect(): the inference
    /// reuses the input buffer in place (see the snapshot in msr_pass), so a copy
    /// taken afterwards holds activations, not the image.
    void arm_input_dump(uint8_t *dst, int w, int h);

    /// Bytes written by the last armed pass, 0 if the tensor did not match.
    int input_dump_bytes() const { return m_dump_bytes; }

    /// Crop the dumped pass used: {x0,y0,x1,y1}, all 0 for the whole frame.
    const int *input_dump_crop() const { return m_dump_crop; }

private:
    /// One MSR pass. `crop` empty = whole frame. Boxes are mapped back to
    /// full-frame coordinates here, because MSRPostprocessor only scales them
    /// by the resize factor and does not add the crop origin (MNPPostprocessor
    /// does, which is why the two differ).
    void msr_pass(const dl::image::img_t &rgb,
                  const std::vector<int> &crop,
                  std::list<dl::detect::result_t> &out,
                  int *pass_count);

    /// Square each proposal, run MNP, NMS, return the survivors.
    std::list<dl::detect::result_t> &mnp_pass(const dl::image::img_t &rgb);

    /// 4:3 window centred on the last face. It starts at 320x240 and grows with
    /// the tracked face so a wide face is not cut. The origin and height are
    /// snapped to a 16 px grid so the preprocessing map is not rebuilt on
    /// every frame.
    std::vector<int> near_window(const dl::image::img_t &rgb) const;

    DetectStats m_stats;
    std::list<dl::detect::result_t> m_candidates;

    dl::Model *m_msr_model = nullptr;
    dl::image::ImagePreprocessor *m_msr_pre = nullptr;
    dl::detect::MSRPostprocessor *m_msr_post = nullptr;

    dl::Model *m_mnp_model = nullptr;
    dl::image::ImagePreprocessor *m_mnp_pre = nullptr;
    dl::detect::MNPPostprocessor *m_mnp_post = nullptr;

    // Last accepted face, in full-frame pixels; -1 = none yet.
    int m_track_cx = -1;
    int m_track_cy = -1;
    int m_track_side = 0;
    /// ms timestamp of the last accepted face (0 = never). See the recency
    /// guard in detect(): a scene with nobody in it must not pay two MSR passes.
    int64_t m_last_ok_ms = 0;

    // One-shot input dump target (see arm_input_dump).
    uint8_t *m_dump_dst = nullptr;
    int m_dump_w = 0;
    int m_dump_h = 0;
    int m_dump_bytes = 0;
    int m_dump_crop[4] = {0, 0, 0, 0};
};

/// Highest-score face, or nullptr when the list is empty.
const dl::detect::result_t *best_face(const std::list<dl::detect::result_t> &faces);

/// Convert the detector's integer keypoints into the pure geometry struct.
/// Keeps the 20 px hard floor: below that the 32x32 crop is an upsampled blur.
EyeBoxes eyes_from_result(const dl::detect::result_t &face, int img_w, int img_h);
