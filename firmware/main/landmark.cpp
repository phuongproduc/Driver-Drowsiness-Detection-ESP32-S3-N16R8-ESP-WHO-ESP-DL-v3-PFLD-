#include "landmark.hpp"

#include <cmath>
#include <vector>

#include "esp_log.h"

static const char *TAG = "pfld";

extern const uint8_t pfld_data[] asm("_binary_pfld68_espdl_start");

namespace {
// The shipped model was trained on RGB in 0..1, i.e. divide by 255 and no mean
// subtraction. Reading these off the preprocessing rather than the Kconfig of
// the project this model came from is deliberate: they are model properties.
constexpr float PIXEL_MEAN = 0.0f;
constexpr float PIXEL_STD = 255.0f;
constexpr int EXPECTED_POINTS = 68;
} // namespace

LandmarkPFLD::~LandmarkPFLD()
{
    delete m_pre;
    delete m_model;
}

bool LandmarkPFLD::init()
{
    m_model = new dl::Model((const char *)pfld_data, fbs::MODEL_LOCATION_IN_FLASH_RODATA);
    if (m_model == nullptr || m_model->get_input() == nullptr) {
        ESP_LOGE(TAG, "model load failed");
        return false;
    }
    m_model->minimize();

    dl::TensorBase *out = m_model->get_output();
    if (out == nullptr || out->get_size() != EXPECTED_POINTS * 2) {
        ESP_LOGE(TAG, "expected %d outputs, got %d", EXPECTED_POINTS * 2,
                 out == nullptr ? -1 : (int)out->get_size());
        return false;
    }
    m_points = EXPECTED_POINTS;

    m_pre = new dl::image::ImagePreprocessor(m_model, {PIXEL_MEAN, PIXEL_MEAN, PIXEL_MEAN},
                                             {PIXEL_STD, PIXEL_STD, PIXEL_STD});
    ESP_LOGI(TAG, "PFLD-%d ready", m_points);
    return true;
}

bool LandmarkPFLD::run(const dl::image::img_t &rgb, const int box[4], float *xy)
{
    if (m_model == nullptr || m_pre == nullptr || box == nullptr || xy == nullptr) {
        return false;
    }
    const int w = box[2] - box[0];
    const int h = box[3] - box[1];
    if (w < 8 || h < 8) {
        return false;
    }

    m_pre->preprocess(rgb, {box[0], box[1], box[2], box[3]});
    m_model->run();

    dl::TensorBase *out = m_model->get_output();
    if (out == nullptr) {
        return false;
    }
    // The graph emits normalised coordinates in [-1, 1] as int8; the exponent
    // turns them back into floats. Never hard-code it: int8 quantisation moves
    // it (this model is 2^-7).
    const float scale = powf(2.0f, (float)out->get_exponent());
    const int8_t *data = out->get_element_ptr<int8_t>();
    if (data == nullptr) {
        return false;
    }

    for (int i = 0; i < m_points; ++i) {
        const float nx = data[i * 2] * scale;
        const float ny = data[i * 2 + 1] * scale;
        xy[i * 2] = box[0] + nx * (float)w;
        xy[i * 2 + 1] = box[1] + ny * (float)h;
    }
    return true;
}
