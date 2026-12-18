#include "eye_quality.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace {

// Measured on the failure that motivated the gate: a dim room left the eye
// band at 16/255 and OCEC still reported "closed" with p = 0.96. Below ~30 the
// JPEG has no lid or iris left, whatever the classifier says.
constexpr float MIN_MEAN = 32.0f;

// And an upper end, for the same reason in the other direction. An over-exposed
// eye white loses the lid margin and the iris first, which is exactly the
// contrast the classifier keys on - so it answers "closed" on an open eye, with
// confidence, which is the shape of a false alarm. Measured: ae5 read an open
// eye as p = 0.77 at mean 155 / contrast 14, and an exposure sweep on the bench
// read p = 0.83 at mean 177 / contrast 20-23; every correct open-eye reading in
// those logs sat at mean 70-142 with contrast 25-45. op5 then put the boundary
// lower: a room that brightened while the sensor stayed at its 872-line maximum
// left an open eye at crop mean 136-139 / contrast 15-17 reading p = 0.81-0.98,
// while the same eye at mean 127 / contrast 21 read p = 0.02 (dumped patches,
// device and host agreeing). So 135 is the last mean that keeps an open eye
// reading open, and 150 was letting the washed patches through.
// (Image level only: a face can be correctly exposed while one *crop* is
// washed out by a specular patch, which is precisely what this catches.)
constexpr float MAX_MEAN = 135.0f;

// A real eye patch always contains an iris, lids and lashes, so its luma is
// never flat. Uniform skin, a shadow or motion-blurred mush is.
constexpr float MIN_CONTRAST = 9.0f;

// More than half of the samples at 0 or 255 means the sensor (or the JPEG
// quantiser) already threw away the detail the classifier needs. This also
// catches the "eye band is pure black" case from the dark-room shot.
constexpr float MAX_CLIPPED = 0.55f;

constexpr int MIN_SIDE_PX = 8;
constexpr int TARGET_SAMPLES = 32;

// A patch can pass every brightness test above and still not contain an eye:
// a crop that ran off onto the forehead or the cheek is smooth, mid-bright and
// contrasty enough. OCEC then answers "closed" with p ~ 0.85 on flat skin, and
// that is what produced a false CONTINUOUS alarm on a subject who was awake.
//
// The eye leaves a horizontal dark band - lash line, lid margin, iris - with
// skin on *both* sides of it. A crop off the eye either has no band at all (a
// soft shadow) or has the darkest band pushed onto the border of the eye
// region, because the luma then varies monotonically across the box. So: find
// the darkest band in the middle of the box and require it to be a real valley,
// with brighter bands above and below and at least MIN_ROW_DIP darker than the
// dimmer of those two sides.
//
// Thresholds measured on the labelled 32x32 crops (self_bright + self_dim,
// n = 3.4k, i.e. the device framing): at 0.10 the gate rejects 0.0 % / 0.8 % of
// open eyes and 6.6 % of closed ones - those are the ones whose darkest band is
// at the very top because the eyebrow is black in dim light. The two patches
// that caused the false alarm (dip 0.04 / -0.03, minimum on the top border) and
// both synthetic ramps are rejected by a wide margin. Public low-resolution
// sets (MRL, the glasses clips) lose more, but they are training data: a rejected
// device crop only means "cannot see the eye", never drowsiness.
constexpr int ROW_BANDS = 32;
constexpr int EYE_TOP_BAND = 5;   ///< eye region starts at 5/32 of the box
constexpr int EYE_BOTTOM_BAND = 27; ///< ... and ends at 27/32
constexpr float MIN_ROW_DIP = 0.10f; ///< valley depth vs the dimmer side
constexpr int MAX_ROWS = 64;


inline int luma(const uint8_t *p)
{
    return (77 * p[0] + 150 * p[1] + 29 * p[2]) >> 8;
}

/// Clip a box to the image and return false when nothing usable survives.
bool clip_box(const int box[4], int img_w, int img_h, int &x0, int &y0, int &x1, int &y1)
{
    if (box == nullptr || img_w <= 0 || img_h <= 0) {
        return false;
    }
    x0 = std::max(0, box[0]);
    y0 = std::max(0, box[1]);
    x1 = std::min(img_w, box[2]);
    y1 = std::min(img_h, box[3]);
    return (x1 - x0) >= MIN_SIDE_PX && (y1 - y0) >= MIN_SIDE_PX;
}

} // namespace

CropStats crop_stats(const uint8_t *rgb, int img_w, int img_h, const int box[4])
{
    CropStats s;
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    if (rgb == nullptr || !clip_box(box, img_w, img_h, x0, y0, x1, y1)) {
        return s;
    }

    const int step = std::max(1, std::min(x1 - x0, y1 - y0) / TARGET_SAMPLES);
    double sum = 0.0;
    double sum2 = 0.0;
    int n = 0;
    int clipped = 0;
    // One luma mean per sampled scanline, in sampling order. The row profile is
    // what decides whether the eye is in the box at all.
    float row_mean[MAX_ROWS];
    int nr = 0;
    for (int y = y0; y < y1; y += step) {
        const uint8_t *row = rgb + (size_t)y * (size_t)img_w * 3u;
        double row_sum = 0.0;
        int row_n = 0;
        for (int x = x0; x < x1; x += step) {
            const int v = luma(row + (size_t)x * 3u);
            if (v <= 1 || v >= 254) {
                ++clipped;
            }
            sum += v;
            sum2 += (double)v * (double)v;
            ++n;
            row_sum += v;
            ++row_n;
        }
        if (row_n > 0 && nr < MAX_ROWS) {
            row_mean[nr++] = (float)(row_sum / (double)row_n);
        }
    }
    if (n == 0 || nr < 4) {
        return s;
    }

    // Smooth so one noisy scanline does not become "the darkest band".
    float prof[MAX_ROWS];
    for (int i = 0; i < nr; ++i) {
        prof[i] = row_mean[i];
    }
    for (int i = 1; i + 1 < nr; ++i) {
        prof[i] = 0.25f * row_mean[i - 1] + 0.5f * row_mean[i] + 0.25f * row_mean[i + 1];
    }

    // The darkest band inside the eye region: rows 5..27 of a 32-row box.
    const int i0 = (nr * EYE_TOP_BAND) / ROW_BANDS;
    const int i1 = (nr * EYE_BOTTOM_BAND) / ROW_BANDS;
    int imin = i0;
    for (int i = i0 + 1; i < i1; ++i) {
        if (prof[i] < prof[imin]) {
            imin = i;
        }
    }

    // A valley has brighter bands on both sides of it. If either side is empty
    // the minimum is sitting on the edge of the eye region - that is a ramp
    // across the box, i.e. the crop is off the eye.
    float top_ref = -1.0f;
    float bot_ref = -1.0f;
    for (int i = i0; i < imin; ++i) {
        top_ref = std::max(top_ref, prof[i]);
    }
    for (int i = imin + 1; i < i1; ++i) {
        bot_ref = std::max(bot_ref, prof[i]);
    }
    const bool on_the_edge = (top_ref < 0.0f || bot_ref < 0.0f);
    // The dimmer side is the honest reference: a bright cheek must not make a
    // weak lash line look deep.
    const float ref = on_the_edge ? 1.0f : std::min(top_ref, bot_ref);
    const float dip = (ref - prof[imin]) / std::max(ref, 1.0f);

    const double mean = sum / (double)n;
    const double var = std::max(0.0, sum2 / (double)n - mean * mean);
    s.mean = (float)mean;
    s.contrast = (float)std::sqrt(var);
    s.clipped = (float)clipped / (float)n;
    s.row_band = (imin * ROW_BANDS) / nr;
    s.row_dip = dip;

    if (s.mean < MIN_MEAN) {
        s.reject = CropReject::Dark;
    } else if (s.mean > MAX_MEAN) {
        s.reject = CropReject::Washed;
    } else if (s.contrast < MIN_CONTRAST) {
        s.reject = CropReject::Flat;
    } else if (s.clipped > MAX_CLIPPED) {
        s.reject = CropReject::Clipped;
    } else if (on_the_edge) {
        s.reject = CropReject::Edge;
    } else if (dip < MIN_ROW_DIP) {
        s.reject = CropReject::NoValley;
    } else {
        s.reject = CropReject::Ok;
        s.ok = true;
    }
    return s;
}

EyeCrop EyeVerticalSearch::apply(int eye, const uint8_t *rgb, int img_w, int img_h,
                                 const int box[4])
{
    EyeCrop out;
    if (box == nullptr) {
        out.cut = true;
        return out;
    }
    for (int i = 0; i < 4; ++i) {
        out.box[i] = box[i];
    }
    if (eye < 0 || eye >= 2) {
        eye = 0;
    }
    if (rgb == nullptr || img_w <= 0 || img_h <= 0) {
        out.cut = true;
        return out;
    }

    out.stats = crop_stats(rgb, img_w, img_h, box);

    const int side = std::min(box[2] - box[0], box[3] - box[1]);
    if (side < MIN_SIDE_PX) {
        return out; // stats already say Small
    }
    // A box already on the left/right border cannot be repaired by moving it
    // up or down, and every candidate would be cut too.
    if (box[0] <= 0 || box[2] >= img_w) {
        out.cut = true;
        out.stats.ok = false;
        out.stats.reject = CropReject::Cut;
        return out;
    }

    const float range = RANGE_FRAC * (float)side;
    const float step = STEP_FRAC * (float)side;
    float prev = offset[eye];
    if (prev > range) {
        prev = range;
    } else if (prev < -range) {
        prev = -range;
    }

    // Evaluate one candidate. `dy` is rounded to whole pixels, which is all the
    // crop arithmetic has. A candidate that would touch the frame border is
    // refused outright: it is not a full eye patch (see EyeCrop::cut) and
    // letting it win would make the search chase the border.
    auto evaluate = [&](float dy, CropStats &s, int b[4]) -> float {
        for (int i = 0; i < 4; ++i) {
            b[i] = box[i];
        }
        const int off = (int)std::lround(dy);
        b[1] += off;
        b[3] += off;
        if (b[1] <= 0 || b[3] >= img_h) {
            return -1.0f;
        }
        s = crop_stats(rgb, img_w, img_h, b);
        return s.ok ? s.row_dip : -1.0f;
    };

    // The retained shift is the anchor. It starts at the landmark box, so a
    // face that has never been searched behaves exactly like the old placement.
    int prev_box[4] = {box[0], box[1], box[2], box[3]};
    CropStats prev_stats;
    const float prev_score = evaluate(prev, prev_stats, prev_box);

    bool have_best = false;
    float best_score = -1.0f;
    float best_dy = prev;
    int best_box[4] = {box[0], box[1], box[2], box[3]};
    CropStats best_stats;

    for (int k = 0;; ++k) {
        const float dy = -range + (float)k * step;
        if (dy > range + 0.5f * step) {
            break;
        }
        if (std::fabs(dy - prev) < 0.5f * step) {
            continue; // already measured as the anchor
        }
        int b[4];
        CropStats s;
        const float score = evaluate(dy, s, b);
        if (score < 0.0f) {
            continue;
        }
        if (!have_best || score > best_score) {
            have_best = true;
            best_score = score;
            best_dy = dy;
            best_stats = s;
            for (int i = 0; i < 4; ++i) {
                best_box[i] = b[i];
            }
        }
    }

    // Sticky choice: a deeper valley wins, but only by STICKY. On a tie the
    // retained shift keeps the crop still instead of alternating between two
    // equally good placements every frame.
    const bool use_prev =
        prev_score >= 0.0f && (!have_best || prev_score >= best_score - STICKY);

    float dy = 0.0f;
    int chosen[4] = {box[0], box[1], box[2], box[3]};
    CropStats stats = out.stats;
    if (use_prev) {
        dy = prev;
        stats = prev_stats;
        for (int i = 0; i < 4; ++i) {
            chosen[i] = prev_box[i];
        }
    } else if (have_best) {
        dy = best_dy;
        stats = best_stats;
        for (int i = 0; i < 4; ++i) {
            chosen[i] = best_box[i];
        }
    } else if (prev_box[1] > 0 && prev_box[3] < img_h) {
        // Nothing is observable: keep the retained shift so the reported reject
        // code describes the placement the device is actually trying to use.
        dy = prev;
        stats = prev_stats;
        for (int i = 0; i < 4; ++i) {
            chosen[i] = prev_box[i];
        }
    }
    // else: nothing passed and even the anchor is cut - fall back to the
    // landmark box with its own statistics (computed above).

    offset[eye] = dy;
    out.offset_px = dy;
    for (int i = 0; i < 4; ++i) {
        out.box[i] = chosen[i];
    }
    out.stats = stats;
    out.cut = (chosen[0] <= 0 || chosen[1] <= 0 || chosen[2] >= img_w ||
               chosen[3] >= img_h);
    if (out.cut) {
        out.stats.ok = false;
        out.stats.reject = CropReject::Cut;
    }
    cut[eye] = out.cut;
    return out;
}

char crop_reject_code(CropReject r)
{
    switch (r) {
    case CropReject::Ok: return '-';
    case CropReject::Small: return 's';
    case CropReject::Dark: return 'd';
    case CropReject::Washed: return 'w';
    case CropReject::Flat: return 'f';
    case CropReject::Clipped: return 'k';
    case CropReject::Edge: return 'e';
    case CropReject::NoValley: return 'v';
    case CropReject::Cut: return 'c';
    case CropReject::Count: break;
    }
    return '?';
}

bool crop_luma(const uint8_t *rgb, int img_w, int img_h, const int box[4],
               uint8_t *dst, int dst_w, int dst_h)
{
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    if (rgb == nullptr || dst == nullptr || dst_w <= 0 || dst_h <= 0 ||
        !clip_box(box, img_w, img_h, x0, y0, x1, y1)) {
        return false;
    }
    for (int dy = 0; dy < dst_h; ++dy) {
        const int sy = y0 + (dy * (y1 - y0)) / dst_h;
        const uint8_t *row = rgb + (size_t)sy * (size_t)img_w * 3u;
        for (int dx = 0; dx < dst_w; ++dx) {
            const int sx = x0 + (dx * (x1 - x0)) / dst_w;
            dst[dy * dst_w + dx] = (uint8_t)luma(row + (size_t)sx * 3u);
        }
    }
    return true;
}
