#pragma once

#include <cstdint>

/// Head rotation from PFLD-68 landmarks, by a 6-point PnP.
///
/// Why this exists: the 2D distances the firmware already computes
/// (`nose_mouth`, `eye_nose`) do track a head-down posture well — measured,
/// AUC 1.000 against a sustained 15 degree head-down, with an open mouth
/// pushing the signal the other way — but they cannot say *how far* the head is
/// rotated, and a nod rule needs an angle to threshold. This solver produces
/// one from the same landmarks the yawn rule already uses, at the same 2 Hz,
/// with no extra model.
///
/// It is deliberately not wired into the alarm: the recorded clips contain
/// head-down posture held for 4-6 s, not the 0.5-2 s dip-and-recovery of a real
/// nod, so no duration rule has been validated. `nod=` is reported, not judged.
///
/// **Scope, enforced, not assumed:** the six-point model is nearly symmetric
/// left-to-right and the six points are close to coplanar, so a pose rotated a
/// long way from frontal can re-project almost as well as the true one. On real
/// frames that showed up as pitch values near +-180 degrees that still passed a
/// 4 px reprojection gate. A driver's head is not upside down, so the solve
/// refuses anything outside the ranges below instead of publishing a
/// branch-flipped angle.
///
/// The solver is a damped Gauss-Newton on six parameters (rotation vector and
/// translation) over six stable iBUG points: nose tip 30, chin 8, outer eye
/// corners 36/45 and mouth corners 48/54. Numeric Jacobian, 6x6 solve, no
/// OpenCV. It is measured on real landmarks by `firmware/test/pnp_real_check.cpp`,
/// which calls this exact function; the synthetic inverse-projection test is
/// `firmware/test/pnp_test.cpp`.
///
/// Camera model: pinhole, principal point at the frame centre, focal length
/// from the module's diagonal FOV. No distortion and no per-unit calibration -
/// an approximate focal length mostly changes the recovered *distance*, not the
/// rotation, which is the quantity the nod rule thresholds.
struct HeadPose {
    bool ok = false;
    /// + when the head tips forward (chin towards the chest), - when it lifts.
    float pitch_deg = 0.0f;
    float yaw_deg = 0.0f;
    float roll_deg = 0.0f;
    /// RMS reprojection error of the six points. A large value means the
    /// landmarks are not a face in the expected pose, and `ok` is false.
    float reproj_px = 0.0f;
    /// Nose-tip pixel position followed by the three axis tips (model +X
    /// right, +Y down, +Z away), for the preview overlay only. Left at -1 when
    /// the solve never produced a usable pose. The axis length is arbitrary
    /// (50 mm) and the focal length is approximate, so this is a direction to
    /// look at, not a measurement - the angles above are the quantity the nod
    /// rule uses.
    float axis_px[8] = {-1.0f, -1.0f, -1.0f, -1.0f,
                        -1.0f, -1.0f, -1.0f, -1.0f};
};

/// The pose range the solver will report. Outside it every angle is `ok =
/// false`, because beyond it the six-point fit can converge to a pose that
/// re-projects just as well but is rotated far from any real driver's head.
/// Wide enough for every nod, yaw and shoulder-check a detector cares about.
constexpr float PNP_MAX_PITCH_DEG = 50.0f;
constexpr float PNP_MAX_YAW_DEG = 60.0f;
constexpr float PNP_MAX_ROLL_DEG = 45.0f;

/// Solve the head pose from 68 iBUG landmarks.
///
/// @param xy            interleaved x,y in **frame pixels**, iBUG order
/// @param n             number of points, must be >= 68
/// @param img_w,img_h   frame the points are in
/// @param fov_diag_deg  diagonal field of view of the lens (68 for this module)
HeadPose head_pose_from_68(const float *xy, int n, int img_w, int img_h, float fov_diag_deg);

/// Camera focal length in pixels for a given frame and diagonal FOV.
/// Exposed because the host test has to build the same projection to check it.
float pnp_focal_px(int img_w, int img_h, float fov_diag_deg);
