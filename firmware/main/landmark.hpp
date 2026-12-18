#pragma once

#include "dl_image_preprocessor.hpp"
#include "dl_model_base.hpp"

/// PFLD-68 face landmarks, used only for the mouth-opening ratio.
///
/// This runs *off* the eye path: 146 MMAC against the eye classifier's
/// 2.2 MMAC, so at 2 Hz it is affordable while at frame rate it is not. The
/// eye state still comes from OCEC; the landmarks exist because a yawn is a
/// geometric event and MAR needs lip points, which MNP's 5 keypoints do not
/// carry (they are mouth *corners* only).
class LandmarkPFLD {
public:
    ~LandmarkPFLD();

    bool init();

    /// Run on one face crop.
    ///
    /// @param rgb   RGB888 frame
    /// @param box   square face box in image coordinates (see square_face_box)
    /// @param xy    output, 68 interleaved x,y image-space points
    ///
    /// The output layout is iBUG/300-W: eyes 36-41 / 42-47, nose 27-35,
    /// mouth 48-67. Verified against the model on real frames, not assumed.
    bool run(const dl::image::img_t &rgb, const int box[4], float *xy);

    int point_count() const { return m_points; }

private:
    dl::Model *m_model = nullptr;
    dl::image::ImagePreprocessor *m_pre = nullptr;
    int m_points = 0;
};
