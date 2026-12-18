// Host-side tests for the keypoint -> eye-crop geometry.
//
//   python -m ziglang c++ -std=c++17 -O1 -o build/geometry_test.exe \
//       test/geometry_test.cpp main/geometry.cpp
//   build/geometry_test.exe

#include <cmath>
#include <cstdio>

#include "../main/geometry.hpp"

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool ok, const char *expr, int line)
{
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("    FAIL line %d: %s\n", line, expr);
    }
}

void check_near(float got, float want, float tol, const char *expr, int line)
{
    ++g_checks;
    if (std::fabs(got - want) > tol) {
        ++g_failures;
        std::printf("    FAIL line %d: %s = %.4f, want %.4f +/- %.4f\n", line, expr, got, want, tol);
    }
}

#define CHECK(e) check((e), #e, __LINE__)
#define CHECK_NEAR(g, w, t) check_near((g), (w), (t), #g " ~= " #w, __LINE__)

constexpr int W = 640;
constexpr int H = 480;
constexpr float MIN_IOD = 20.0f;

// A neutral frontal face: eyes 40 px apart, nose 30 px below them, mouth 25 px
// below the nose.
struct Face5 {
    float xy[10] = {
        200, 200, // eye left
        240, 200, // eye right
        220, 230, // nose
        205, 255, // mouth left
        235, 255, // mouth right
    };
};

void test_face_box_median_drops_one_bad_frame()
{
    std::printf("test_face_box_median_drops_one_bad_frame\n");
    FaceBoxMedian f;
    int out[4] = {0, 0, 0, 0};

    // Real trace from the device log: the top edge of the detector box moved
    // 44..96 px between frames while MNP's keypoints stayed within 2 px, so the
    // PFLD crop moved and its eye centres drifted.
    const int a[4] = {205, 76, 423, 386};
    const int b[4] = {192, 96, 430, 378};
    const int c[4] = {196, 44, 434, 412};

    f.update(a, out);
    CHECK(out[1] == 76); // no history yet: the newest box passes through
    f.update(b, out);
    CHECK(out[1] == 96);
    f.update(c, out);
    CHECK(out[1] == 76); // median of 76, 96, 44
    CHECK(out[0] == 196);
    CHECK(out[2] == 430);
    CHECK(out[3] == 386);

    // One outlier is ignored; a sustained move is followed.
    const int far[4] = {100, 200, 300, 400};
    f.update(far, out);
    CHECK(out[1] == 96); // median of 96, 44, 200
    f.update(far, out);
    CHECK(out[1] == 200); // median of 44, 200, 200
}

void test_eye_box_median_drops_one_bad_frame()
{
    std::printf("test_eye_box_median_drops_one_bad_frame\n");
    EyeBoxMedian f;

    // Nothing measured yet: still invalid.
    CHECK(!f.update(EyeBoxes{}).ok);

    const EyeBoxes good = eyes_from_keypoints(Face5().xy, 5, W, H, MIN_IOD);
    // One frame from the real camera: the face box came back 74 px low, so both
    // eye crops landed 35 px down. Reproduce it by moving the keypoints.
    Face5 bad_face;
    for (int i = 1; i < 10; i += 2) {
        bad_face.xy[i] += 35.0f;
    }
    const EyeBoxes bad = eyes_from_keypoints(bad_face.xy, 5, W, H, MIN_IOD);
    CHECK(good.ok && bad.ok);

    // First two good frames pass through, no smoothing yet.
    CHECK(f.update(good).left[1] == good.left[1]);
    CHECK(f.update(good).left[1] == good.left[1]);

    // The bad frame is the median of (good, good, bad) = good.
    const EyeBoxes held = f.update(bad);
    CHECK(held.left[1] == good.left[1]);
    CHECK(held.right[1] == good.right[1]);

    // The next good frame also stays put.
    CHECK(f.update(good).left[1] == good.left[1]);

    // A real move is followed once it is the majority: two shifted frames.
    // (The first version of the ring never advanced its write index, so the
    // output was clamped between two samples from the first frames. That froze
    // the crop on hardware; see geometry.cpp.)
    f.update(bad);
    const EyeBoxes moved = f.update(bad);
    CHECK(moved.left[1] == bad.left[1]);
    CHECK(moved.right[1] == bad.right[1]);

    // A frame with no measurement holds the last box instead of dropping it.
    CHECK(f.update(EyeBoxes{}).left[1] == bad.left[1]);
}

void test_frontal()
{
    std::printf("test_frontal\n");
    Face5 f;
    const EyeBoxes e = eyes_from_keypoints(f.xy, 5, W, H, MIN_IOD);
    CHECK(e.ok);
    CHECK_NEAR(e.iod_px, 40.0f, 0.01f);
    // side = 1.5 * 0.403 * 40 = 24.2 -> 24, half = 12
    CHECK(e.left[0] == 188 && e.left[1] == 188 && e.left[2] == 212 && e.left[3] == 212);
    CHECK(e.right[0] == 228 && e.right[1] == 188 && e.right[2] == 252 && e.right[3] == 212);
    CHECK_NEAR(e.nose_mouth, 0.625f, 0.001f);
    CHECK_NEAR(e.eye_nose, 0.75f, 0.001f);
    CHECK_NEAR(e.yaw, 0.0f, 0.001f);
}

void test_order_independence()
{
    std::printf("test_order_independence\n");
    // Same face, points handed over in a hostile order (mouth first).
    const float xy[10] = {
        205, 255, // mouth left
        235, 255, // mouth right
        220, 230, // nose
        240, 200, // eye right
        200, 200, // eye left
    };
    const EyeBoxes e = eyes_from_keypoints(xy, 5, W, H, MIN_IOD);
    CHECK(e.ok);
    CHECK(e.left[2] == 212);  // still the left eye
    CHECK(e.right[0] == 228); // still the right eye
    CHECK_NEAR(e.nose_mouth, 0.625f, 0.001f);
}

void test_eye_swap_keeps_lr_order()
{
    std::printf("test_eye_swap_keeps_lr_order\n");
    Face5 f;
    // exchange the two eye points
    const float tx = f.xy[0], ty = f.xy[1];
    f.xy[0] = f.xy[2];
    f.xy[1] = f.xy[3];
    f.xy[2] = tx;
    f.xy[3] = ty;
    const EyeBoxes e = eyes_from_keypoints(f.xy, 5, W, H, MIN_IOD);
    CHECK(e.ok);
    CHECK(e.left[0] == 188);
    CHECK(e.right[0] == 228);
}

void test_too_small()
{
    std::printf("test_too_small\n");
    // 10 px IOD: geometric ratios still computed, but no crops.
    const float xy[10] = {200, 200, 210, 200, 205, 208, 202, 214, 208, 214};
    const EyeBoxes e = eyes_from_keypoints(xy, 5, W, H, MIN_IOD);
    CHECK(!e.ok);
    CHECK_NEAR(e.iod_px, 10.0f, 0.01f);
    CHECK(e.left[0] == 0 && e.left[2] == 0);
}

void test_needs_five_points()
{
    std::printf("test_needs_five_points\n");
    Face5 f;
    CHECK(!eyes_from_keypoints(f.xy, 4, W, H, MIN_IOD).ok);
    CHECK(!eyes_from_keypoints(nullptr, 5, W, H, MIN_IOD).ok);
}

void test_clamped_at_left_edge()
{
    std::printf("test_clamped_at_left_edge\n");
    Face5 f;
    // Left eye 2 px from the left border.
    f.xy[0] = 2;
    f.xy[2] = 42;
    f.xy[4] = 22;
    f.xy[6] = 7;
    f.xy[8] = 37;
    const EyeBoxes e = eyes_from_keypoints(f.xy, 5, W, H, MIN_IOD);
    CHECK(e.ok);
    CHECK(e.left[0] == 0);
    CHECK(e.left[2] == 14);
}

void test_clamped_at_right_edge()
{
    std::printf("test_clamped_at_right_edge\n");
    Face5 f;
    f.xy[2] = W - 1; // right eye on the last column
    f.xy[0] = W - 41;
    f.xy[4] = (f.xy[0] + f.xy[2]) / 2.0f;
    f.xy[6] = W - 36;
    f.xy[8] = W - 6;
    const EyeBoxes e = eyes_from_keypoints(f.xy, 5, W, H, MIN_IOD);
    CHECK(e.ok);
    CHECK(e.right[2] == W);
    CHECK(e.right[0] == W - 13); // 639 - half, half = 12 for a 24 px side
}

void test_large_face_scale()
{
    std::printf("test_large_face_scale\n");
    // 100 px IOD (close to the lens): side = 1.5*0.403*100 = 60, half = 30.
    const float xy[10] = {220, 200, 320, 200, 270, 275, 232, 340, 308, 340};
    const EyeBoxes e = eyes_from_keypoints(xy, 5, W, H, MIN_IOD);
    CHECK(e.ok);
    CHECK_NEAR(e.iod_px, 100.0f, 0.01f);
    CHECK(e.left[0] == 190 && e.left[2] == 250);
    CHECK_NEAR(e.nose_mouth, 0.65f, 0.001f);
}

void test_nod_down_foreshortens()
{
    std::printf("test_nod_down_foreshortens\n");
    Face5 up;
    const EyeBoxes a = eyes_from_keypoints(up.xy, 5, W, H, MIN_IOD);

    // Head pitched forward: the mouth rises towards the nose in image space.
    Face5 down = up;
    down.xy[7] = 242;
    down.xy[9] = 242;
    const EyeBoxes b = eyes_from_keypoints(down.xy, 5, W, H, MIN_IOD);

    CHECK(b.nose_mouth < a.nose_mouth);
    CHECK_NEAR(a.nose_mouth, 0.625f, 0.001f);
    CHECK_NEAR(b.nose_mouth, 0.300f, 0.001f);
    // The eye crop must not move just because the mouth did.
    CHECK(b.left[1] == a.left[1]);
}

void test_yaw_sign()
{
    std::printf("test_yaw_sign\n");
    Face5 f;
    f.xy[4] = 250; // nose shifted 30 px right of the eye midpoint (220)
    const EyeBoxes e = eyes_from_keypoints(f.xy, 5, W, H, MIN_IOD);
    CHECK_NEAR(e.yaw, 0.75f, 0.001f);
}

// ---- MAR from iBUG-68 -------------------------------------------------------
// A synthetic 68-point face. Only the mouth points matter for MAR; the rest
// exist so that a caller can pass a plausible landmark array.
/// Fill one six-point iBUG eye contour (36-41 or 42-47 order) into `xy`.
void put_contour(float *xy, int first, float cx, float cy, float half_w, float half_h)
{
    const float pts[6][2] = {
        {cx - half_w, cy},
        {cx - half_w / 2, cy - half_h},
        {cx + half_w / 2, cy - half_h},
        {cx + half_w, cy},
        {cx + half_w / 2, cy + half_h},
        {cx - half_w / 2, cy + half_h},
    };
    for (int i = 0; i < 6; ++i) {
        xy[2 * (first + i)] = pts[i][0];
        xy[2 * (first + i) + 1] = pts[i][1];
    }
}

struct Face68 {
    float xy[136] = {0};

    Face68()
    {
        // iBUG mouth: 48..59 outer contour, 60..67 inner contour.
        // Outer corners 48 (200,300) and 54 (260,300); inner lips 62 (230,305)
        // and 66 (230,325) -> width 60, opening 20 -> MAR 1/3.
        xy[2 * 48 + 0] = 200; xy[2 * 48 + 1] = 300;
        xy[2 * 54 + 0] = 260; xy[2 * 54 + 1] = 300;
        xy[2 * 62 + 0] = 230; xy[2 * 62 + 1] = 305;
        xy[2 * 66 + 0] = 230; xy[2 * 66 + 1] = 325;
    }

    /// Two open eyes, IOD 40 px, rotated by `angle` around (cx, cy).
    Face68(float fc_x, float fc_y, float half_w = 8.0f, float half_h = 3.5f, float angle = 0.0f)
    {
        const float c = std::cos(angle);
        const float s = std::sin(angle);
        const float pts[2][2] = {{0.0f, 0.0f}, {40.0f, 0.0f}};
        for (int e = 0; e < 2; ++e) {
            const float ex = fc_x + pts[e][0] * c - pts[e][1] * s;
            const float ey = fc_y + pts[e][0] * s + pts[e][1] * c;
            put_contour(xy, e == 0 ? 36 : 42, ex, ey, half_w, half_h);
        }
    }
};

void test_mar_open_and_closed()
{
    std::printf("test_mar_open_and_closed\n");
    Face68 f;
    CHECK_NEAR(mar_ibug(f.xy, 68), 20.0f / 60.0f, 0.001f);

    // Mouth closed: the inner lips touch.
    f.xy[2 * 66 + 1] = 305;
    CHECK_NEAR(mar_ibug(f.xy, 68), 0.0f, 0.001f);
}

void test_mar_is_scale_invariant()
{
    std::printf("test_mar_is_scale_invariant\n");
    Face68 small;
    Face68 big;
    for (int i = 0; i < 136; ++i) {
        big.xy[i] = small.xy[i] * 3.0f;
    }
    CHECK_NEAR(mar_ibug(small.xy, 68), mar_ibug(big.xy, 68), 1e-5f);
}

void test_mar_rejects_nonsense()
{
    std::printf("test_mar_rejects_nonsense\n");
    Face68 f;
    CHECK(mar_ibug(nullptr, 68) < 0.0f);
    CHECK(mar_ibug(f.xy, 67) < 0.0f); // needs point 66 at minimum

    // Degenerate mouth width.
    Face68 flat;
    flat.xy[2 * 54 + 0] = 200;
    CHECK(mar_ibug(flat.xy, 68) < 0.0f);

    // Taller than 1.5x the width: PFLD noise, not a mouth.
    Face68 absurd;
    absurd.xy[2 * 66 + 1] = 400;
    CHECK(mar_ibug(absurd.xy, 68) < 0.0f);
}

void test_square_face_box()
{
    std::printf("test_square_face_box\n");
    int out[4] = {0};

    const int box[4] = {100, 100, 200, 150}; // 100 x 50, centre (150,125)
    CHECK(square_face_box(box, W, H, 0.0f, out));
    CHECK(out[0] == 100 && out[1] == 75 && out[2] == 200 && out[3] == 175);
    CHECK(out[2] - out[0] == out[3] - out[1]);

    // 10 % margin on the larger side keeps it square and centred.
    CHECK(square_face_box(box, W, H, 0.10f, out));
    CHECK(out[0] == 95 && out[1] == 70 && out[2] == 205 && out[3] == 180);
    CHECK(out[2] - out[0] == out[3] - out[1]);
}

void test_square_face_box_clips()
{
    std::printf("test_square_face_box_clips\n");
    int out[4] = {0};
    const int near_top[4] = {100, 0, 200, 50}; // square would go to y=-25
    CHECK(square_face_box(near_top, W, H, 0.0f, out));
    CHECK(out[1] == 0);
    CHECK(out[3] == 75);
    CHECK(out[0] == 100 && out[2] == 200);

    const int beyond_right[4] = {620, 100, 660, 140};
    CHECK(square_face_box(beyond_right, W, H, 0.0f, out));
    CHECK(out[2] == W);

    // Rejects rather than returning a sliver the model cannot use.
    const int degenerate[4] = {100, 100, 100, 150};
    CHECK(!square_face_box(degenerate, W, H, 0.0f, out));
    const int tiny[4] = {0, 0, 5, 5};
    CHECK(!square_face_box(tiny, W, H, 0.0f, out));
    CHECK(!square_face_box(nullptr, W, H, 0.0f, out));
}

// ---- eye crop alignment -----------------------------------------------------
//
// Synthetic faces: the six contour points of an open eye, an IOD of 40 px and
// a real-world crop side of 0.6 IOD (the median measured on the self clips).
// Face68 above builds them.

void test_eye_contours68()
{
    std::printf("test_eye_contours68\n");
    Face68 f(200, 190);
    const EyeContours c = eye_contours68(f.xy, 68, MIN_IOD);
    CHECK(c.ok);
    // Side = 1.5 * max(width, height) = 1.5 * 16 = 24, exactly the training
    // convention (tools/label/geometry.py:eye_box).
    CHECK_NEAR(c.side[0], 24.0f, 0.01f);
    CHECK_NEAR(c.side[1], 24.0f, 0.01f);
    CHECK_NEAR(c.centre[0], 200.0f, 0.01f);
    CHECK_NEAR(c.centre[1], 190.0f, 0.01f);
    CHECK_NEAR(c.centre[2], 240.0f, 0.01f);
    CHECK_NEAR(c.iod_px, 40.0f, 0.01f);
    // A short landmark set cannot describe an eye.
    CHECK(!eye_contours68(f.xy, 60, MIN_IOD).ok);
    CHECK(!eye_contours68(nullptr, 68, MIN_IOD).ok);
    CHECK(!eye_contours68(f.xy, 68, 100.0f).ok);
}

/// EAR of the synthetic six-point contour = half_h / half_w: width is
/// 2*half_w, each lid opening 2*half_h, so (a+b)/(2w) = half_h/half_w.
void test_ear68()
{
    std::printf("test_ear68\n");
    // Open eye: 3.5 / 8 = 0.4375 on both eyes.
    Face68 f(200, 190);
    float ear[2] = {-1.0f, -1.0f};
    CHECK(ear68(f.xy, 68, ear));
    CHECK_NEAR(ear[0], 3.5f / 8.0f, 0.001f);
    CHECK_NEAR(ear[1], 3.5f / 8.0f, 0.001f);

    // Closed lids: the aperture collapses, EAR falls far below the open value.
    Face68 shut(200, 190, 8.0f, 0.5f);
    CHECK(ear68(shut.xy, 68, ear));
    CHECK_NEAR(ear[0], 0.5f / 8.0f, 0.001f);
    CHECK(ear[0] < 0.2f);

    // Scale invariance: x3 every landmark, same EAR.
    for (int i = 0; i < 136; ++i) {
        f.xy[i] *= 3.0f;
    }
    CHECK(ear68(f.xy, 68, ear));
    CHECK_NEAR(ear[0], 3.5f / 8.0f, 0.001f);

    // Roll invariance: rotate the CONTOUR POINTS themselves around the face
    // centre, not just the eye centres. The verticals are Euclidean distances,
    // so a rolled head must leave the ratio unchanged. (The previous version
    // of this check only moved the eye centres along a rotated IOD line and
    // never rotated a contour - it tested nothing.)
    Face68 rolled(200, 190);
    const float c = std::cos(0.6f);
    const float s = std::sin(0.6f);
    for (int i = 0; i < 136; i += 2) {
        const float x = rolled.xy[i] - 220.0f;
        const float y = rolled.xy[i + 1] - 190.0f;
        rolled.xy[i] = 220.0f + x * c - y * s;
        rolled.xy[i + 1] = 190.0f + x * s + y * c;
    }
    CHECK(ear68(rolled.xy, 68, ear));
    CHECK_NEAR(ear[0], 3.5f / 8.0f, 0.001f);
    CHECK_NEAR(ear[1], 3.5f / 8.0f, 0.001f);

    // Refusals: missing landmarks and a degenerate zero-width eye leave the
    // decision to the caller's other gates.
    Face68 flat(200, 190, 0.0f, 3.5f);
    CHECK(!ear68(flat.xy, 68, ear));
    CHECK(!ear68(f.xy, 60, ear));
    CHECK(!ear68(nullptr, 68, ear));
}

void test_eye_correction_moves_the_crop()
{
    std::printf("test_eye_correction_moves_the_crop\n");
    Face5 kp;
    // The detector puts its eye points 6 px below the real eye centres, which
    // is what the hardware showed: ~0.09-0.15 IOD onto the upper lid.
    const EyeBoxes coarse = eyes_from_keypoints(kp.xy, 5, W, H, MIN_IOD);
    Face68 f(200, 194);
    const EyeContours fine = eye_contours68(f.xy, 68, MIN_IOD);

    const EyeCorrection c = measure_eye_correction(fine, coarse);
    CHECK(c.valid);
    CHECK_NEAR(c.along[0], 0.0f, 0.001f);
    CHECK_NEAR(c.across[0], -6.0f / 40.0f, 0.001f); // true eye is above the keypoint
    CHECK_NEAR(c.side[0], 0.6f, 0.001f);

    const EyeBoxes moved = apply_eye_correction(coarse, c, W, H);
    CHECK(moved.ok);
    CHECK_NEAR(0.5f * (float)(moved.left[1] + moved.left[3]), 194.0f, 1.01f);
    CHECK_NEAR(0.5f * (float)(moved.right[1] + moved.right[3]), 194.0f, 1.01f);
    CHECK_NEAR(0.5f * (float)(moved.left[0] + moved.left[2]), 200.0f, 1.01f);
    CHECK_NEAR((float)(moved.left[2] - moved.left[0]), 24.0f, 1.01f);

    // Without a correction the crop is exactly where it always was.
    const EyeBoxes untouched = apply_eye_correction(coarse, EyeCorrection{}, W, H);
    CHECK(untouched.left[1] == coarse.left[1] && untouched.left[3] == coarse.left[3]);
}

void test_eye_correction_rotates_with_the_head()
{
    std::printf("test_eye_correction_rotates_with_the_head\n");
    // A rolled head: the offset must be carried in the eye-line frame, not in
    // image axes, or a 20 degree tilt would move the crop sideways.
    const float a = 20.0f * 3.14159265f / 180.0f;
    const float c0 = std::cos(a);
    const float s0 = std::sin(a);
    float kp[10];
    for (int p = 0; p < 5; ++p) {
        const float dx = (p == 0) ? 0.0f : (p == 1 ? 40.0f : (p == 2 ? 20.0f : (p == 3 ? 5.0f : 35.0f)));
        const float dy = (p == 0) ? 0.0f : (p == 1 ? 0.0f : (p == 2 ? 30.0f : (p == 3 ? 55.0f : 55.0f)));
        kp[2 * p] = 300.0f + dx * c0 - dy * s0;
        kp[2 * p + 1] = 200.0f + dx * s0 + dy * c0;
    }
    const EyeBoxes coarse = eyes_from_keypoints(kp, 5, W, H, MIN_IOD);
    CHECK(coarse.ok);

    // The true eye centre sits 6 px "up the face" from each keypoint.
    Face68 f(300, 200, 8.0f, 3.5f, a);
    f.xy[2 * 36 + 0] += 6.0f * s0;
    f.xy[2 * 36 + 1] -= 6.0f * c0;
    f.xy[2 * 42 + 0] += 6.0f * s0;
    f.xy[2 * 42 + 1] -= 6.0f * c0;
    const EyeContours fine = eye_contours68(f.xy, 68, MIN_IOD);
    CHECK(fine.ok);

    const EyeCorrection corr = measure_eye_correction(fine, coarse);
    CHECK(corr.valid);
    const EyeBoxes moved = apply_eye_correction(coarse, corr, W, H);
    CHECK(moved.ok);
    // Round trip: applying the measured correction lands on the measured eye.
    CHECK_NEAR(0.5f * (float)(moved.left[0] + moved.left[2]), fine.centre[0], 1.01f);
    CHECK_NEAR(0.5f * (float)(moved.left[1] + moved.left[3]), fine.centre[1], 1.01f);
    CHECK_NEAR(0.5f * (float)(moved.right[0] + moved.right[2]), fine.centre[2], 1.01f);
    CHECK_NEAR(0.5f * (float)(moved.right[1] + moved.right[3]), fine.centre[3], 1.01f);
}

void test_eye_correction_rejects_bad_frames()
{
    std::printf("test_eye_correction_rejects_bad_frames\n");
    Face5 kp;
    const EyeBoxes coarse = eyes_from_keypoints(kp.xy, 5, W, H, MIN_IOD);

    // A landmark frame that puts the eye a third of an IOD away from the
    // detector point is noise, and must not move the crop.
    Face68 far(200, 200 - 14.0f);
    CHECK(!measure_eye_correction(eye_contours68(far.xy, 68, MIN_IOD), coarse).valid);

    // A crop side the eye cannot have (1.5 x IOD) is the landmark model
    // sitting on the whole face instead of the eye.
    Face68 huge(200, 200, 20.0f, 3.5f);
    CHECK(!measure_eye_correction(eye_contours68(huge.xy, 68, MIN_IOD), coarse).valid);

    // Missing pieces never throw a valid correction.
    CHECK(!measure_eye_correction(EyeContours{}, coarse).valid);
    CHECK(!measure_eye_correction(eye_contours68(Face68(200, 200).xy, 68, MIN_IOD), EyeBoxes{}).valid);
}

void test_eye_corrector_median_does_not_drift()
{
    std::printf("test_eye_corrector_median_does_not_drift\n");
    Face5 kp;
    const EyeBoxes coarse = eyes_from_keypoints(kp.xy, 5, W, H, MIN_IOD);
    EyeCorrector fix;

    // Before the first landmark frame the crops are untouched.
    CHECK(!fix.c.valid);
    CHECK(fix.apply(coarse, W, H).left[1] == coarse.left[1]);

    // The keypoint sits 4 px above the contour centre (0.10 IOD here). The
    // first landmark frame is applied as measured, no warm-up ramp.
    fix.observe(eye_contours68(Face68(200, 204).xy, 68, MIN_IOD), coarse);
    CHECK(fix.c.valid);
    CHECK_NEAR(fix.c.across[0], 0.10f, 0.005f);

    // Four more frames at the same place: no change and no ramp.
    for (int i = 0; i < EyeCorrector::HISTORY - 1; ++i) {
        fix.observe(eye_contours68(Face68(200, 204).xy, 68, MIN_IOD), coarse);
    }
    CHECK_NEAR(fix.c.across[0], 0.10f, 0.005f);

    // One landmark frame that slips (0.25 IOD, the largest one accepted) is
    // rejected by the median: a single bad frame never moves the crop.
    fix.observe(eye_contours68(Face68(200, 210).xy, 68, MIN_IOD), coarse);
    CHECK_NEAR(fix.c.across[0], 0.10f, 0.005f);

    // A *sustained* bias is followed, but the clamp stops it at 0.12 IOD.
    // Without the clamp an exponential average walked this to 0.18 IOD on
    // hardware (16 px up on a 55 px crop) and the eye read "half closed".
    for (int i = 0; i < EyeCorrector::HISTORY; ++i) {
        fix.observe(eye_contours68(Face68(200, 210).xy, 68, MIN_IOD), coarse);
    }
    CHECK_NEAR(fix.c.across[0], 0.12f, 0.001f);

    // A failed landmark frame leaves the correction alone.
    const float before = fix.c.across[0];
    fix.observe(EyeContours{}, coarse);
    CHECK_NEAR(fix.c.across[0], before, 0.0001f);

    // The side is a ratio of the *landmark* IOD: 1.5 x 16 px eye / 40 px = 0.60,
    // the convention the labeller used. Mixing it with the keypoint IOD made
    // every corrected crop 9-17 % too large.
    CHECK_NEAR(fix.c.side[0], 0.60f, 0.005f);
    const EyeBoxes fixed = fix.apply(coarse, W, H);
    CHECK(fixed.ok);
    const int side = fixed.left[2] - fixed.left[0];
    CHECK(side == 23 || side == 24); // 0.60 x 40 px, +/- one rounding step
}

// The row band says where the eye actually is, at 10 Hz and with no landmark
// model; PFLD's centroid is biased low on this hardware and reports "aligned"
// on a crop that is 8 px under the eye. This closes that loop on synthetic
// geometry: the crop starts 8 bands (6 px) low and must settle centred.
void test_aligner_centres_a_low_crop()
{
    std::printf("test_aligner_centres_a_low_crop\n");
    Face5 kp;
    const EyeBoxes base = eyes_from_keypoints(kp.xy, 5, W, H, MIN_IOD);
    CHECK(base.ok);
    CHECK(base.left[1] == 188 && base.left[3] == 212); // centred on the keypoint, y=200

    // The eye's true row is 4 px above the detector keypoint, i.e. 5.3 of the
    // 32 crop bands - below the trim clamp, so the test measures convergence and
    // not the clamp. The profile would report band 11 for the uncorrected crop,
    // which is what the reject dump showed (bandL 11, bandR 8).
    const float true_y = 196.0f;
    const float band_px = 0.75f; // 24 px crop / 32 bands
    EyeBoxAligner al;
    EyeBoxes used = base;
    int band = 11;
    for (int i = 0; i < 16; ++i) {
        used = al.apply(base, W, H);
        const float cy = 0.5f * (float)(used.left[1] + used.left[3]);
        band = 16 - (int)std::lround((cy - true_y) / band_px);
        al.observe(0, band, used.left[3] - used.left[1], used.iod_px);
    }
    CHECK(band >= 15 && band <= 17);
    CHECK_NEAR(0.5f * (float)(used.left[1] + used.left[3]), true_y, 1.0f);

    // The trim never grows the crop.
    CHECK(used.left[2] - used.left[0] == 24);
}

// The band is a noisy feature: the brow can win the profile on one frame and the
// lash line on the next, which is worth several bands at this crop size. The
// first version integrated those residuals and walked to its clamp on a crop
// whose band was already centred (ae7.log: trim -16.5 px, band 4, both eyes
// Edge, 10 s of EyesHidden). The median has to keep the estimate where the
// evidence is, not accumulate.
void test_aligner_survives_a_noisy_band()
{
    std::printf("test_aligner_survives_a_noisy_band\n");
    Face5 kp;
    const EyeBoxes base = eyes_from_keypoints(kp.xy, 5, W, H, MIN_IOD);
    const float true_y = 196.0f;
    const float band_px = 0.75f;
    // A fixed, deterministic pattern of +/-2 bands on top of the true position.
    const int noise[9] = {0, 2, -2, 1, -1, 2, -2, 0, 1};
    EyeBoxAligner al;
    EyeBoxes used = base;
    int band = 11;
    for (int i = 0; i < 30; ++i) {
        used = al.apply(base, W, H);
        const float cy = 0.5f * (float)(used.left[1] + used.left[3]);
        band = 16 - (int)std::lround((cy - true_y) / band_px) + noise[i % 9];
        al.observe(0, band, used.left[3] - used.left[1], used.iod_px);
        // Never walks to the clamp, and never leaves the eye's neighbourhood.
        CHECK(std::fabs(al.offset[0] * used.iod_px) < 0.25f * 24.0f * 0.9f);
    }
    CHECK_NEAR(0.5f * (float)(used.left[1] + used.left[3]), true_y, 2.0f);
}

// A crop that fails the gate is never fed in, so without a way back the loop
// can step once into a failing state and stay there. It has to return to the
// trim that last worked.
void test_aligner_recovers_after_a_failed_crop()
{
    std::printf("test_aligner_recovers_after_a_failed_crop\n");
    Face5 kp;
    const EyeBoxes base = eyes_from_keypoints(kp.xy, 5, W, H, MIN_IOD);
    EyeBoxAligner al;
    const EyeBoxes used = al.apply(base, W, H);
    const int side = used.left[3] - used.left[1];
    // A good crop at trim 0 establishes the fallback...
    al.observe(0, 16, side, used.iod_px);
    CHECK_NEAR(al.ok_trim[0], 0.0f, 0.0001f);
    CHECK_NEAR(al.offset[0], 0.0f, 0.0001f);
    // ... one crop says the eye sits 5 bands lower in the box, so the trim steps
    // down (towards the chin) once ...
    al.apply(base, W, H);
    al.observe(0, 21, side, used.iod_px);
    CHECK(al.offset[0] > 0.03f);
    CHECK_NEAR(al.ok_trim[0], 0.0f, 0.0001f); // the crop that passed was at trim 0
    // ... and when every following crop fails the gate, the trim walks back to
    // the landmark placement instead of staying where a guess put it.
    float before = al.offset[0];
    for (int i = 0; i < 12; ++i) {
        al.apply(base, W, H);
        al.note_fail(0);
        CHECK(al.offset[0] <= before + 0.0001f);
        before = al.offset[0];
    }
    CHECK_NEAR(al.offset[0], 0.0f, 0.002f);
    // The eyes are independent.
    CHECK_NEAR(al.offset[1], 0.0f, 0.0001f);
}

// A band near the top of the crop is the brow, not the eye. It passes the crop
// gate - a dark line with brighter skin above and below it - and on hardware
// (op2) it drove the trim from +6 px to the -20 px clamp in about a second: the
// crop moved up, the brow stayed in view, the band still said "high", the crop
// moved up again. It then stayed at the clamp while the eye was cut off for the
// rest of the run (coverage 0.08). A measurement that far from centre is not a
// measurement, so it must not move the trim at all.
void test_aligner_refuses_a_brow_band()
{
    std::printf("test_aligner_refuses_a_brow_band\n");
    Face5 kp;
    const EyeBoxes base = eyes_from_keypoints(kp.xy, 5, W, H, MIN_IOD);
    EyeBoxAligner al;
    EyeBoxes used = base;
    for (int i = 0; i < 40; ++i) {
        used = al.apply(base, W, H);
        // The brow wins the profile and the reported band does not respond to
        // the trim any more.
        al.observe(0, 6, used.left[3] - used.left[1], used.iod_px);
    }
    CHECK_NEAR(al.offset[0], 0.0f, 0.0001f);
    CHECK(std::fabs(al.offset[0] * used.iod_px) < 1.0f);

    // Bands just outside the window are refused too, and the trim the refusals
    // decay is the one that was in force, not the brow's.
    EyeBoxAligner nb;
    nb.offset[0] = 0.10f;
    for (int i = 0; i < 20; ++i) {
        nb.apply(base, W, H);
        nb.observe(0, 10, 24, base.iod_px);
    }
    CHECK_NEAR(nb.offset[0], 0.0f, 0.001f);
}

// A crop cut by the frame edge is resampled from a non-square region. Its band
// is not 1/32 of an eye, so it cannot be used to steer the trim, and the frame
// loop refuses to classify it (CropReject::Cut).
void test_aligner_ignores_a_cut_crop()
{
    std::printf("test_aligner_ignores_a_cut_crop\n");
    Face5 kp;
    // The left eye now sits at x = 6, so its 24 px box starts at x = -6 and is
    // clamped to the left image edge.
    for (int i = 0; i < 10; i += 2) {
        kp.xy[i] -= 194.0f;
    }
    const EyeBoxes cut = eyes_from_keypoints(kp.xy, 5, W, H, MIN_IOD);
    CHECK(cut.ok);
    CHECK(cut.left[0] == 0);

    EyeBoxAligner al;
    al.offset[0] = 0.05f; // a trim that must survive untouched while cut
    EyeBoxes used = al.apply(cut, W, H);
    CHECK(al.clipped[0]);
    CHECK(!al.clipped[1]);
    for (int i = 0; i < 20; ++i) {
        used = al.apply(cut, W, H);
        al.observe(0, 4, used.left[3] - used.left[1], used.iod_px);
        al.note_fail(0);
    }
    CHECK_NEAR(al.offset[0], 0.05f, 0.0001f);

    // The same eye fully in frame is not clipped and is used.
    Face5 mid;
    const EyeBoxes whole = eyes_from_keypoints(mid.xy, 5, W, H, MIN_IOD);
    EyeBoxAligner ok;
    const EyeBoxes placed = ok.apply(whole, W, H);
    CHECK(!ok.clipped[0]);
    CHECK(!ok.clipped[1]);
    CHECK(placed.ok);
}

// The two eye contours are the same size on a real face; a big mismatch means
// one landmark contour collapsed. 14-27 % mismatches were measured on hardware
// (fix s=0.673,0.577 and 0.705,0.554), and applying them makes one crop the
// wrong scale for the classifier.
void test_eye_correction_equalises_the_side()
{
    std::printf("test_eye_correction_equalises_the_side\n");
    Face5 kp;
    const EyeBoxes coarse = eyes_from_keypoints(kp.xy, 5, W, H, MIN_IOD);
    EyeContours fine;
    fine.ok = true;
    fine.iod_px = coarse.iod_px;
    fine.centre[0] = 200;
    fine.centre[1] = 200;
    fine.centre[2] = 240;
    fine.centre[3] = 200;

    fine.side[0] = 0.70f * 40.0f;
    fine.side[1] = 0.55f * 40.0f;
    const EyeCorrection c = measure_eye_correction(fine, coarse);
    CHECK(c.valid);
    CHECK_NEAR(c.side[0], 0.625f, 0.001f);
    CHECK_NEAR(c.side[1], 0.625f, 0.001f);

    // A small difference is real (perspective, a few percent of yaw) and is
    // kept as measured.
    fine.side[0] = 0.62f * 40.0f;
    fine.side[1] = 0.58f * 40.0f;
    const EyeCorrection k = measure_eye_correction(fine, coarse);
    CHECK(k.valid);
    CHECK_NEAR(k.side[0], 0.62f, 0.001f);
    CHECK_NEAR(k.side[1], 0.58f, 0.001f);
}

} // namespace

int main()
{
    test_eye_box_median_drops_one_bad_frame();
    test_face_box_median_drops_one_bad_frame();
    test_frontal();
    test_order_independence();
    test_eye_swap_keeps_lr_order();
    test_too_small();
    test_needs_five_points();
    test_clamped_at_left_edge();
    test_clamped_at_right_edge();
    test_large_face_scale();
    test_nod_down_foreshortens();
    test_yaw_sign();
    test_mar_open_and_closed();
    test_mar_is_scale_invariant();
    test_mar_rejects_nonsense();
    test_square_face_box();
    test_square_face_box_clips();
    test_eye_contours68();
    test_ear68();
    test_eye_correction_moves_the_crop();
    test_eye_correction_rotates_with_the_head();
    test_eye_correction_rejects_bad_frames();
    test_eye_corrector_median_does_not_drift();
    test_aligner_centres_a_low_crop();
    test_aligner_survives_a_noisy_band();
    test_aligner_recovers_after_a_failed_crop();
    test_aligner_refuses_a_brow_band();
    test_aligner_ignores_a_cut_crop();
    test_eye_correction_equalises_the_side();

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
