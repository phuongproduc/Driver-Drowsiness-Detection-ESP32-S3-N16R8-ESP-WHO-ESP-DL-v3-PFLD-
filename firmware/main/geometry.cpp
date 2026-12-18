#include "geometry.hpp"

#include <algorithm>
#include <cmath>

namespace {
// Crop side / IOD, as measured rather than assumed:
//   eye_width / IOD ~= 0.403, crop side = 1.5 x eye_width ~= 0.604 x IOD
// The 0.403 is the median of box_side/IOD = 0.604 over the self-recorded clips
// (p10 0.591, p90 0.646), where the box comes from MediaPipe eye corners and
// IOD from eye centres. The old 0.44 assumed the eye corner distance was 44 %
// of IOD and produced a crop 10 % wider than the model was trained on.
constexpr float EYE_W_OVER_IOD = 0.403f;
constexpr float CROP_SCALE = 1.5f;
constexpr int MIN_SIDE_PX = 4;

// iBUG/300-W eye contours. 36-41 is the person's right eye, which appears on
// the left of the image for a frontal face; 42-47 is the left eye. Point order
// is the canonical cycle, so 36->39 is the corner-to-corner width and 37->41
// the lid-to-lid height, exactly what tools/label/geometry.py:eye_box uses.
constexpr int IBUG_EYE_IMG_LEFT[6] = {36, 37, 38, 39, 40, 41};
constexpr int IBUG_EYE_IMG_RIGHT[6] = {42, 43, 44, 45, 46, 47};

/// Centroid plus the training crop side of one six-point contour.
bool contour_crop(const float *xy, const int idx[6], float &cx, float &cy, float &side)
{
    float sx = 0.0f;
    float sy = 0.0f;
    for (int i = 0; i < 6; ++i) {
        sx += xy[2 * idx[i]];
        sy += xy[2 * idx[i] + 1];
    }
    cx = sx / 6.0f;
    cy = sy / 6.0f;
    const float wdx = xy[2 * idx[3]] - xy[2 * idx[0]];
    const float wdy = xy[2 * idx[3] + 1] - xy[2 * idx[0] + 1];
    const float hdx = xy[2 * idx[1]] - xy[2 * idx[5]];
    const float hdy = xy[2 * idx[1] + 1] - xy[2 * idx[5] + 1];
    const float w = std::sqrt(wdx * wdx + wdy * wdy);
    const float h = std::sqrt(hdx * hdx + hdy * hdy);
    side = CROP_SCALE * (w > h ? w : h);
    return side >= 1.0f;
}

/// Clip a centre + side into an integer box, keeping the crop square-ish at the
/// frame edge. Returns false when nothing usable survives.
bool place_box(float cx, float cy, float side, int img_w, int img_h, int box[4])
{
    const int half = (int)std::lround(0.5f * side);
    box[0] = std::max(0, (int)std::lround(cx) - half);
    box[1] = std::max(0, (int)std::lround(cy) - half);
    box[2] = std::min(img_w, (int)std::lround(cx) + half);
    box[3] = std::min(img_h, (int)std::lround(cy) + half);
    return (box[2] - box[0]) >= MIN_SIDE_PX && (box[3] - box[1]) >= MIN_SIDE_PX;
}

/// Did the frame edge cut this box? place_box() clamps to the image, so a box
/// with an edge on the border was either placed there or cut by it. Either way
/// the eye can continue outside the picture, and the crop is not the square
/// patch the classifier was trained on.
bool box_touches_edge(const int box[4], int img_w, int img_h)
{
    return box[0] <= 0 || box[1] <= 0 || box[2] >= img_w || box[3] >= img_h;
}
} // namespace

EyeBoxes eyes_from_keypoints(const float *xy, int n_points, int img_w, int img_h, float min_iod)
{
    EyeBoxes out;
    if (xy == nullptr || n_points < 5) {
        return out;
    }

    // The mouth corners are the two lowest points: they sit ~1.4 IOD below the
    // eye line, far more than any usable head roll can reorder.
    //
    // Taking the two lowest points of all five as the eyes (the original rule)
    // works up to a large tilt, but it lets a mouth corner win once the roll
    // approaches ~55 degrees. Taking the mouth pair out first keeps the rule
    // yaw-safe: the nose stays between the eyes horizontally for any yaw the
    // rest of the pipeline accepts, so it must not be identified by x.
    int order[5] = {0, 1, 2, 3, 4};
    std::sort(order, order + 5, [xy](int a, int b) { return xy[2 * a + 1] > xy[2 * b + 1]; });

    // Three non-mouth points, still sorted by y descending: the eyes are the
    // two upper ones (order[3], order[4]) and the nose is the one left over.
    int a = order[3];
    int b = order[4];
    int nose = order[2];
    if (xy[2 * a] > xy[2 * b]) {
        const int t = a;
        a = b;
        b = t;
    }

    const float iod = std::fabs(xy[2 * b] - xy[2 * a]);
    out.iod_px = iod;

    // ---- pose proxies (order independent) ----
    int rest[2] = {order[0], order[1]}; // mouth corners: the two lowest points
    const float eye_mid_x = 0.5f * (xy[2 * a] + xy[2 * b]);
    const float eye_mid_y = 0.5f * (xy[2 * a + 1] + xy[2 * b + 1]);
    const float mouth_mid_y = 0.5f * (xy[2 * rest[0] + 1] + xy[2 * rest[1] + 1]);
    if (iod > 0.0f) {
        out.nose_mouth = (mouth_mid_y - xy[2 * nose + 1]) / iod;
        out.eye_nose = (xy[2 * nose + 1] - eye_mid_y) / iod;
        out.yaw = (xy[2 * nose] - eye_mid_x) / iod;
    }

    if (iod < min_iod) {
        return out;
    }

    const int side = (int)std::lround(EYE_W_OVER_IOD * CROP_SCALE * iod);

    auto place = [&](int i, int box[4]) {
        return place_box(xy[2 * i], xy[2 * i + 1], (float)side, img_w, img_h, box);
    };

    // A crop clipped by the frame edge is still usable; one that collapsed is not.
    if (!place(a, out.left) || !place(b, out.right)) {
        return out;
    }

    out.ok = true;
    return out;
}

// ---- EyeBoxMedian -----------------------------------------------------------

namespace {

int median3(int a, int b, int c)
{
    if (a > b) std::swap(a, b);
    if (b > c) std::swap(b, c);
    if (a > b) std::swap(a, b);
    return b;
}

} // namespace

EyeBoxes EyeBoxMedian::update(const EyeBoxes &in)
{
    if (!in.ok) {
        // No measurement: hold what we had rather than lose the crop entirely.
        return n > 0 ? hist[(next + 2) % 3] : EyeBoxes{};
    }
    // The write index has to keep moving once the buffer is full. The first
    // version indexed with `n % 3` and capped n at 3, so every sample after the
    // third overwrote the same slot while the other two stayed frozen from the
    // first frames; the "median" then clamped the box between two stale
    // measurements forever. On hardware that is exactly what the crop did: the
    // coarse centres sat at 245,209 / 363,207 for 42 s while the face moved.
    hist[next] = in;
    next = (next + 1) % 3;
    if (n < 3) {
        ++n;
    }
    if (n < 3) {
        return in;
    }

    EyeBoxes out = in; // keep this frame's iod / pose proxies
    for (int e = 0; e < 2; ++e) {
        for (int k = 0; k < 4; ++k) {
            const int v0 = (e == 0 ? hist[0].left : hist[0].right)[k];
            const int v1 = (e == 0 ? hist[1].left : hist[1].right)[k];
            const int v2 = (e == 0 ? hist[2].left : hist[2].right)[k];
            (e == 0 ? out.left : out.right)[k] = median3(v0, v1, v2);
        }
    }
    // A median of edges can collapse a box when the samples straddle a clip
    // boundary; fall back to the current measurement rather than crop nothing.
    if (out.left[2] <= out.left[0] || out.left[3] <= out.left[1] ||
        out.right[2] <= out.right[0] || out.right[3] <= out.right[1]) {
        return in;
    }
    return out;
}

// ---- FaceBoxMedian ----------------------------------------------------------

void FaceBoxMedian::update(const int in[4], int out[4])
{
    if (in == nullptr || out == nullptr) {
        return;
    }
    for (int k = 0; k < 4; ++k) {
        hist[next][k] = in[k];
    }
    next = (next + 1) % 3;
    if (n < 3) {
        ++n;
    }
    if (n < 3) {
        for (int k = 0; k < 4; ++k) {
            out[k] = in[k];
        }
        return;
    }
    for (int k = 0; k < 4; ++k) {
        out[k] = median3(hist[0][k], hist[1][k], hist[2][k]);
    }
    // A median of edges can collapse a box while the samples straddle a clip
    // boundary; keep the current box instead of handing the landmark model an
    // empty crop.
    if (out[2] <= out[0] || out[3] <= out[1]) {
        for (int k = 0; k < 4; ++k) {
            out[k] = in[k];
        }
    }
}

EyeContours eye_contours68(const float *xy, int n_points, float min_iod)
{
    EyeContours out;
    if (xy == nullptr || n_points < 68) {
        return out;
    }
    float cx[2] = {0, 0};
    float cy[2] = {0, 0};
    if (!contour_crop(xy, IBUG_EYE_IMG_LEFT, cx[0], cy[0], out.side[0]) ||
        !contour_crop(xy, IBUG_EYE_IMG_RIGHT, cx[1], cy[1], out.side[1])) {
        return out;
    }
    out.iod_px = std::sqrt((cx[1] - cx[0]) * (cx[1] - cx[0]) +
                           (cy[1] - cy[0]) * (cy[1] - cy[0]));
    if (out.iod_px < min_iod) {
        return out;
    }
    out.centre[0] = cx[0];
    out.centre[1] = cy[0];
    out.centre[2] = cx[1];
    out.centre[3] = cy[1];
    out.ok = true;
    return out;
}

bool ear68(const float *xy, int n_points, float ear[2])
{
    if (xy == nullptr || ear == nullptr || n_points < 68) {
        return false;
    }
    const int *eyes[2] = {IBUG_EYE_IMG_LEFT, IBUG_EYE_IMG_RIGHT};
    for (int e = 0; e < 2; ++e) {
        const int *idx = eyes[e];
        // Corner-to-corner width; the two lid openings as Euclidean distances
        // so a rolled head does not change the value.
        const float dx = xy[2 * idx[3]] - xy[2 * idx[0]];
        const float dy = xy[2 * idx[3] + 1] - xy[2 * idx[0] + 1];
        const float w = std::sqrt(dx * dx + dy * dy);
        if (w <= 1e-3f) {
            return false;
        }
        const float a = std::hypot(xy[2 * idx[1]] - xy[2 * idx[5]],
                                   xy[2 * idx[1] + 1] - xy[2 * idx[5] + 1]);
        const float b = std::hypot(xy[2 * idx[2]] - xy[2 * idx[4]],
                                   xy[2 * idx[2] + 1] - xy[2 * idx[4] + 1]);
        ear[e] = (a + b) / (2.0f * w);
    }
    return true;
}

EyeCorrection measure_eye_correction(const EyeContours &fine, const EyeBoxes &coarse)
{
    EyeCorrection c;
    if (!fine.ok || !coarse.ok || coarse.iod_px <= 0.0f) {
        return c;
    }
    const float iod = coarse.iod_px;
    // Face-local frame: u runs from the image-left eye to the image-right eye,
    // v is u turned 90 degrees, i.e. towards the chin for a frontal face.
    const float elx = 0.5f * (float)(coarse.left[0] + coarse.left[2]);
    const float ely = 0.5f * (float)(coarse.left[1] + coarse.left[3]);
    const float erx = 0.5f * (float)(coarse.right[0] + coarse.right[2]);
    const float ery = 0.5f * (float)(coarse.right[1] + coarse.right[3]);
    const float edx = erx - elx;
    const float edy = ery - ely;
    const float elen = std::sqrt(edx * edx + edy * edy);
    if (elen < 1e-3f) {
        return c;
    }
    const float ux = edx / elen;
    const float uy = edy / elen;
    const float vx = -uy;
    const float vy = ux;

    for (int e = 0; e < 2; ++e) {
        const int *box = (e == 0) ? coarse.left : coarse.right;
        const float bx = 0.5f * (float)(box[0] + box[2]);
        const float by = 0.5f * (float)(box[1] + box[3]);
        const float dx = (fine.centre[2 * e] - bx) / iod;
        const float dy = (fine.centre[2 * e + 1] - by) / iod;
        const float along = dx * ux + dy * uy;
        const float across = dx * vx + dy * vy;
        // The side is a property of the eye, so it travels as a ratio of the
        // landmark IOD - the same 0.604 x IOD convention the labeller used.
        // Dividing by the *keypoint* IOD here mixed the two scales and made
        // every corrected crop 9-17 % larger than the model was trained on.
        const float side = fine.side[e] / fine.iod_px;
        // A crop that is off by a quarter of the eye distance, or a size the
        // eye cannot be, means the landmark model failed on this frame.
        if (std::fabs(along) > 0.25f || std::fabs(across) > 0.25f || side < 0.35f || side > 0.95f) {
            return c;
        }
        c.along[e] = along;
        c.across[e] = across;
        c.side[e] = side;
    }
    // Both eyes are the same size on a real face, so a large mismatch means one
    // of the two landmark contours collapsed. Applying it made one crop the
    // wrong scale on a still face (measured: 0.673 vs 0.577 IOD, 14 %, and the
    // 0.705 vs 0.554 pair on another run). Equalise at the mean instead of
    // trusting either, because a crop 14 % too small loses the eye corners the
    // classifier uses.
    const float smax = std::max(c.side[0], c.side[1]);
    if (std::fabs(c.side[0] - c.side[1]) > 0.12f * smax) {
        const float s = 0.5f * (c.side[0] + c.side[1]);
        c.side[0] = s;
        c.side[1] = s;
    }
    c.valid = true;
    return c;
}

EyeBoxes apply_eye_correction(const EyeBoxes &coarse, const EyeCorrection &c,
                              int img_w, int img_h)
{
    EyeBoxes out = coarse;
    if (!coarse.ok || !c.valid || coarse.iod_px <= 0.0f) {
        return out;
    }
    const float iod = coarse.iod_px;
    const float lx = 0.5f * (float)(coarse.left[0] + coarse.left[2]);
    const float ly = 0.5f * (float)(coarse.left[1] + coarse.left[3]);
    const float rx = 0.5f * (float)(coarse.right[0] + coarse.right[2]);
    const float ry = 0.5f * (float)(coarse.right[1] + coarse.right[3]);
    // The two box centres are the two keypoints, so this recovers the same
    // face-local frame the correction was measured in.
    const float edx = rx - lx;
    const float edy = ry - ly;
    const float elen = std::sqrt(edx * edx + edy * edy);
    if (elen < 1e-3f) {
        return out;
    }
    const float ux = edx / elen;
    const float uy = edy / elen;
    const float vx = -uy;
    const float vy = ux;

    for (int e = 0; e < 2; ++e) {
        const int *in = (e == 0) ? coarse.left : coarse.right;
        int *dst = (e == 0) ? out.left : out.right;
        const float cx0 = 0.5f * (float)(in[0] + in[2]);
        const float cy0 = 0.5f * (float)(in[1] + in[3]);
        const float cx = cx0 + (c.along[e] * ux + c.across[e] * vx) * iod;
        const float cy = cy0 + (c.along[e] * uy + c.across[e] * vy) * iod;
        if (!place_box(cx, cy, c.side[e] * iod, img_w, img_h, dst)) {
            out.ok = false;
            return out;
        }
    }
    return out;
}

void EyeCorrector::observe(const EyeContours &fine, const EyeBoxes &coarse)
{
    const EyeCorrection m = measure_eye_correction(fine, coarse);
    if (!m.valid) {
        return;
    }
    // Drop the oldest measurement once the window is full; the median below is
    // over the raw values, so nothing accumulates.
    if (n == HISTORY) {
        for (int i = 1; i < HISTORY; ++i) {
            hist[i - 1] = hist[i];
        }
        --n;
    }
    hist[n++] = m;

    // Bounds, not smoothing: the measured 5-point bias is ~0.09 IOD across
    // (the keypoint sits on the upper lid), so allow a little more than that
    // and no more. A crop 0.12 IOD off the eye is already at the edge of what
    // the classifier tolerates, and a side inside 0.45..0.80 x IOD is the
    // range the training crop was built in.
    constexpr float MAX_ALONG = 0.15f;
    constexpr float MAX_ACROSS = 0.12f;
    constexpr float MIN_SIDE = 0.45f;
    constexpr float MAX_SIDE = 0.80f;
    auto clampf = [](float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); };
    const int count = n;

    for (int e = 0; e < 2; ++e) {
        float va[HISTORY], vc[HISTORY], vs[HISTORY];
        for (int i = 0; i < count; ++i) {
            va[i] = hist[i].along[e];
            vc[i] = hist[i].across[e];
            vs[i] = hist[i].side[e];
        }
        // Median of up to 5 values; for an even count, the mean of the middle
        // two so the estimate does not jump when the window is half full.
        auto median = [count](float *v) {
            for (int i = 1; i < count; ++i) {
                const float x = v[i];
                int j = i - 1;
                while (j >= 0 && v[j] > x) {
                    v[j + 1] = v[j];
                    --j;
                }
                v[j + 1] = x;
            }
            return (count & 1) ? v[count / 2]
                               : 0.5f * (v[count / 2 - 1] + v[count / 2]);
        };
        this->c.along[e] = clampf(median(va), -MAX_ALONG, MAX_ALONG);
        this->c.across[e] = clampf(median(vc), -MAX_ACROSS, MAX_ACROSS);
        this->c.side[e] = clampf(median(vs), MIN_SIDE, MAX_SIDE);
    }
    this->c.valid = true;
}

void EyeBoxAligner::observe(int eye, int row_band, int side_px, float iod_px)
{
    if (eye < 0 || eye > 1 || row_band < 0 || side_px < 8 || iod_px <= 1.0f) {
        note_fail(eye);
        return;
    }
    if (clipped[eye]) {
        // The crop was cut by the frame edge, so it is not a square crop of the
        // eye: the row index is not 1/32 of the eye and the band cannot be
        // trusted. Freeze rather than integrate; the caller drops the crop.
        return;
    }
    const int err = row_band - 16;
    if (err < -MAX_BAND_ERR || err > MAX_BAND_ERR) {
        // Too far from centre to be the eye (brow or image edge won the
        // profile). Refuse the measurement and let the trim fall back towards
        // the landmark placement.
        note_fail(eye);
        return;
    }
    const float band_iod = (float)side_px / 32.0f / iod_px;
    const float limit = MAX_TRIM_IOD;
    float estimate = applied[eye];
    if (err <= -DEADBAND || err >= DEADBAND) {
        // Absolute estimate: what the trim *should* have been for this crop. The
        // band is quantised to 1/32 of the crop, so anything under one band is
        // the measurement's own resolution - a sub-band step would only make
        // the crop breathe.
        estimate += GAIN * (float)err * band_iod;
    }
    if (estimate > limit) {
        estimate = limit;
    } else if (estimate < -limit) {
        estimate = -limit;
    }
    est[next[eye]][eye] = estimate;
    next[eye] = (next[eye] + 1) % HISTORY;
    if (n[eye] < HISTORY) {
        ++n[eye];
    }
    float v[HISTORY];
    for (int i = 0; i < n[eye]; ++i) {
        v[i] = est[i][eye];
    }
    for (int i = 1; i < n[eye]; ++i) {
        const float x = v[i];
        int j = i - 1;
        while (j >= 0 && v[j] > x) {
            v[j + 1] = v[j];
            --j;
        }
        v[j + 1] = x;
    }
    const float median = v[n[eye] / 2];
    offset[eye] = median > limit ? limit : (median < -limit ? -limit : median);
    // This trim just produced a crop worth trusting.
    ok_trim[eye] = applied[eye];
}

void EyeBoxAligner::note_fail(int eye)
{
    if (eye < 0 || eye > 1) {
        return;
    }
    if (clipped[eye]) {
        // The eye is at the frame edge, not mis-placed by the trim.
        return;
    }
    // A crop that fails the gate is evidence that the pixel profile cannot
    // justify the trim in force. Decay to zero, i.e. back to the landmark
    // placement: a fixed correction has already been applied there by
    // EyeCorrector, and a value this loop cannot verify is worse than none.
    // Keeping "the last trim that worked" was the bug: while the brow won the
    // profile every frame passed, so that value simply followed the runaway.
    offset[eye] *= 0.7f;
    if (offset[eye] > MAX_TRIM_IOD) {
        offset[eye] = MAX_TRIM_IOD;
    } else if (offset[eye] < -MAX_TRIM_IOD) {
        offset[eye] = -MAX_TRIM_IOD;
    }
}

EyeBoxes EyeBoxAligner::apply(const EyeBoxes &in, int img_w, int img_h)
{
    EyeBoxes out = in;
    clipped[0] = false;
    clipped[1] = false;
    if (!in.ok || in.iod_px <= 1.0f) {
        return out;
    }
    for (int e = 0; e < 2; ++e) {
        iod[e] = in.iod_px;
        applied[e] = offset[e];
        const int *b = (e == 0) ? in.left : in.right;
        const float dy = offset[e] * in.iod_px;
        if (dy > -0.5f && dy < 0.5f) {
            clipped[e] = box_touches_edge(b, img_w, img_h);
            continue;
        }
        const float cx = 0.5f * (float)(b[0] + b[2]);
        const float cy = 0.5f * (float)(b[1] + b[3]) + dy;
        const float side = (float)std::max(b[2] - b[0], b[3] - b[1]);
        int *dst = (e == 0) ? out.left : out.right;
        if (!place_box(cx, cy, side, img_w, img_h, dst)) {
            out.ok = false;
            return out;
        }
        // A crop cut by the frame edge was resampled from a non-square region
        // (esp-dl stretches the box to 32x32), so its rows no longer mean
        // "1/32 of an eye" and the classifier input is out of distribution.
        clipped[e] = box_touches_edge(dst, img_w, img_h) ||
                     (dst[2] - dst[0] < (int)side - 1) ||
                     (dst[3] - dst[1] < (int)side - 1);
    }
    return out;
}

float mar_ibug(const float *xy, int n_points)
{
    // iBUG/300-W mouth points.
    constexpr int IBUG_POINTS = 68;
    constexpr int MOUTH_LEFT = 48;
    constexpr int MOUTH_RIGHT = 54;
    constexpr int LIP_TOP = 62;
    constexpr int LIP_BOTTOM = 66;

    if (xy == nullptr || n_points < IBUG_POINTS) {
        return -1.0f;
    }
    const float dx = xy[2 * MOUTH_RIGHT] - xy[2 * MOUTH_LEFT];
    const float dy = xy[2 * MOUTH_RIGHT + 1] - xy[2 * MOUTH_LEFT + 1];
    const float width = std::sqrt(dx * dx + dy * dy);
    if (width < 1e-3f) {
        return -1.0f;
    }
    const float ex = xy[2 * LIP_BOTTOM] - xy[2 * LIP_TOP];
    const float ey = xy[2 * LIP_BOTTOM + 1] - xy[2 * LIP_TOP + 1];
    const float mar = std::sqrt(ex * ex + ey * ey) / width;
    // A mouth cannot be taller than 1.5x its width; past that the landmarks
    // are noise (PFLD failures put points all over the crop).
    if (mar < 0.0f || mar > 1.5f) {
        return -1.0f;
    }
    return mar;
}

bool square_face_box(const int box[4], int img_w, int img_h, float margin, int out[4])
{
    if (box == nullptr || out == nullptr || img_w <= 0 || img_h <= 0) {
        return false;
    }
    const int w = box[2] - box[0];
    const int h = box[3] - box[1];
    if (w <= 0 || h <= 0) {
        return false;
    }
    const float cx = 0.5f * (box[0] + box[2]);
    const float cy = 0.5f * (box[1] + box[3]);
    const float side = (float)(w > h ? w : h) * (1.0f + margin);
    const float half = 0.5f * side;
    out[0] = (int)std::lround(cx - half);
    out[1] = (int)std::lround(cy - half);
    out[2] = (int)std::lround(cx + half);
    out[3] = (int)std::lround(cy + half);
    // Clip; the landmark model tolerates background but not a zero-size crop.
    if (out[0] < 0) out[0] = 0;
    if (out[1] < 0) out[1] = 0;
    if (out[2] > img_w) out[2] = img_w;
    if (out[3] > img_h) out[3] = img_h;
    return (out[2] - out[0]) >= 8 && (out[3] - out[1]) >= 8;
}
