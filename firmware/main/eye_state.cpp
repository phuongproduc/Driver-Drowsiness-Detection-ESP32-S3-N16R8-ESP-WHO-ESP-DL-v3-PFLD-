#include "eye_state.hpp"

#include <cmath>
#include <vector>

#include "esp_log.h"

static const char *TAG = "ocec";

extern const uint8_t ocec_model_data[] asm("_binary_ocec_espdl_start");

EyeStateClassifier::~EyeStateClassifier()
{
    delete m_pre;
    delete m_model;
}

bool EyeStateClassifier::init()
{
    m_model = new dl::Model((const char *)ocec_model_data, fbs::MODEL_LOCATION_IN_FLASH_RODATA);
    if (m_model == nullptr || m_model->get_input() == nullptr) {
        ESP_LOGE(TAG, "model load failed");
        return false;
    }
    m_model->minimize();

    dl::TensorBase *in = m_model->get_input();
    dl::TensorBase *out = m_model->get_output();
    if (in->shape[3] != 1) {
        ESP_LOGE(TAG, "expected 1-channel input, got %d", in->shape[3]);
        return false;
    }
    if (out == nullptr) {
        ESP_LOGE(TAG, "no output tensor");
        return false;
    }
    // mean 0 / std 1 == "feed the pixel values unchanged"; the graph head owns
    // the normalisation, so this must stay the identity for the exported
    // int8-ready model to match what PPQ calibrated.
    m_pre = new dl::image::ImagePreprocessor(m_model, 0.0f, 1.0f);

    ESP_LOGI(TAG, "input %dx%dx%d dtype=%d exp=%d",
             in->shape[1], in->shape[2], in->shape[3], (int)in->dtype, in->get_exponent());
    return true;
}

float EyeStateClassifier::predict_logit(const dl::image::img_t &rgb, const int box[4])
{
    if (m_model == nullptr) {
        return 0.0f;
    }
    const std::vector<int> crop = {box[0], box[1], box[2], box[3]};
    m_pre->preprocess(rgb, crop);
    // Snapshot the tensor *before* run(): esp-dl may reuse or relocate buffers
    // during inference, and reading get_model_input() afterwards returned
    // noise, not the eye (the dumped patches had mean 15 and no structure).
    dl::TensorBase *in = m_pre->get_model_input();
    if (in != nullptr && in->get_element_ptr<int8_t>() != nullptr) {
        const int8_t *src = in->get_element_ptr<int8_t>();
        const int n = in->shape[1] * in->shape[2] * in->shape[3];
        const int k = (n < (int)sizeof(m_last_input)) ? n : (int)sizeof(m_last_input);
        for (int i = 0; i < k; ++i) {
            m_last_input[i] = (src[i] < 0) ? 0 : (uint8_t)src[i];
        }
        m_last_input_len = k;
    }
    m_model->run();

    dl::TensorBase *out = m_model->get_output();
    if (out == nullptr) {
        return 0.0f;
    }
    const float scale = powf(2.0f, (float)out->get_exponent());
    return (float)out->get_element_ptr<int8_t>()[0] * scale;
}

float EyeStateClassifier::predict_closed(const dl::image::img_t &rgb, const int box[4])
{
    const float logit = predict_logit(rgb, box);
    return 1.0f / (1.0f + expf(-logit));
}

bool EyeStateClassifier::copy_last_input(uint8_t *dst, int n)
{
    if (dst == nullptr || n <= 0 || n > m_last_input_len) {
        return false;
    }
    for (int i = 0; i < n; ++i) {
        dst[i] = m_last_input[i];
    }
    return true;
}
