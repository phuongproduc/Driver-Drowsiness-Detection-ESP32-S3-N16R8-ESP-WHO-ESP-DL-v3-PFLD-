#pragma once

#include "dl_image_preprocessor.hpp"
#include "dl_model_base.hpp"

/// OCEC: open/closed eye classifier.
///
/// Input is a 32x32 grayscale crop taken from the *already decoded VGA frame*,
/// never from the 1080p source. The quantised graph carries the input
/// normalisation as a 1x1 convolution at its head, so the device feeds raw
/// 0..255 pixels and the INT8 input scale does the rest.
class EyeStateClassifier {
public:
    ~EyeStateClassifier();

    bool init();

    /// P(closed) in [0,1], or a negative value if the crop is unusable.
    ///
    /// |p - 0.5| is deliberately kept: a heavily saturated logit means the
    /// classifier saw something it recognises, a logit near 0 means the crop
    /// was garbage (glasses glare, occlusion, motion blur). That is the signal
    /// the observability FSM needs, which is why the training used label
    /// smoothing instead of pushing logits to saturation.
    float predict_closed(const dl::image::img_t &rgb, const int box[4]);

    /// Raw logit, for threshold tuning on self-recorded calibration data.
    float predict_logit(const dl::image::img_t &rgb, const int box[4]);

    /// Copy the preprocessed 32x32 tensor of the last prediction into `dst`
    /// (32*32 bytes) and return true.
    ///
    /// This is the *only* honest way to dump "what the classifier saw": the
    /// preprocessor resamples the crop with its own filter, so re-cropping the
    /// frame on the host, or even with crop_luma() here, produces a different
    /// image and a different probability. A dump made that way scored 0.17 on
    /// an eye the device had called 0.99, which sent a whole debugging session
    /// after a bug that did not exist.
    bool copy_last_input(uint8_t *dst, int n);

private:
    dl::Model *m_model = nullptr;
    dl::image::ImagePreprocessor *m_pre = nullptr;
    /// The 32x32 tensor fed to the last inference, copied before run().
    uint8_t m_last_input[32 * 32] = {};
    int m_last_input_len = 0;
};
