// Host-side tests for the eye-crop quality gate.
//
//   python -m ziglang c++ -std=c++17 -O1 -o build/eye_quality_test.exe \
//       test/eye_quality_test.cpp main/eye_quality.cpp
//   build/eye_quality_test.exe
//
// The gate is what keeps a dark, blown-out or flat eye patch from becoming a
// "closed eye" and therefore a microsleep alarm, so its edge cases are worth
// pinning down: too small, off-image, uniform black, uniform white, and a
// realistic structured patch that must still pass.

#include <cmath>
#include <cstdio>
#include <vector>

#include "../main/eye_quality.hpp"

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

#define CHECK(e) check((e), #e, __LINE__)

/// RGB888 buffer filled from a luma function.
struct FakeImage {
    int w = 0;
    int h = 0;
    std::vector<uint8_t> px;

    FakeImage(int width, int height, int (*fn)(int, int)) : w(width), h(height), px((size_t)width * height * 3)
    {
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const int v = fn(x, y);
                uint8_t *p = &px[((size_t)y * w + x) * 3];
                p[0] = (uint8_t)v;
                p[1] = (uint8_t)v;
                p[2] = (uint8_t)v;
            }
        }
    }
};

int flat_black(int, int) { return 0; }
int flat_white(int, int) { return 255; }
int flat_grey(int, int) { return 128; }
int flat_skin(int, int) { return 150; }

/// An eye at the training convention: a dark lash band on patch rows 12..18,
/// bright skin above and below, and the eyebrow darkening the very top. This is
/// the shape the labelled crops have (see eye_quality.cpp); a real eye must
/// never be rejected. Patch row r is y - 16 for the 64x64 images below.
int eye_like(int x, int y)
{
    const int r = y - 16;
    if (r >= 12 && r <= 18) {
        return 55 + (x % 5); // lash line, lid margin, iris
    }
    if (r <= 1) {
        return 120; // eyebrow: darker than skin, but not the eye
    }
    return 150 + ((x / 8) % 2) * 6;
}

/// Bright, textured (so not "flat"), with a band in the right place - but the
/// band is only 6 % darker, far too weak to be a lash line. Pins NoValley as
/// distinct from the flat and border cases. Base luma stays under MAX_MEAN so
/// the `Washed` ceiling cannot claim the crop first.
int weak_valley(int x, int y)
{
    const int r = y - 16;
    int v = 120 + ((x / 3) % 2) * 20;
    if (r >= 12 && r <= 18) {
        v -= 8;
    }
    return v;
}

/// The failure that motivated the structure test: the crop ran off the eye onto
/// the forehead / cheek, so the profile is a smooth ramp and the darkest band
/// sits on the border. OCEC still answered "closed" with p = 0.85.
int skin_ramp_top(int, int y) { return 100 + (y - 16) * 2; }
/// Same crop slipped the other way.
int skin_ramp_bottom(int, int y) { return 163 - (y - 16) * 2; }
/// A soft shadow under the eye: a dip in the middle, but far too shallow to be
/// a lash line. No border involved, so this pins the absolute dip floor. Kept
/// mid-tone (not bright) so the Washed ceiling cannot claim it first.
int soft_shadow(int, int y)
{
    const int r = y - 16;
    const int d = (r > 15 ? r - 15 : 15 - r); // 0 at the centre, 15 at the ends
    return 118 - (6 * (15 - d)) / 15;
}

/// Bright patch with a strong vertical edge: iris/lid-like structure.
int structured_bright(int x, int y) { return eye_like(x, y); }
/// Too dark, but with contrast: the dark-room shot, where the classifier lied.
int structured_dark(int x, int) { return (x / 4) % 2 ? 2 : 24; }
int rails(int x, int) { return (x / 2) % 2 ? 0 : 255; }

/// The same eye, two stops over: still contrasty, still eye-shaped, and still
/// the shape the classifier was trained on - but the lid margin has been
/// compressed into the skin, so OCEC reads it as *closed*. Measured on the
/// bench at mean 177 / contrast 20: p(closed) = 0.83 on an open eye. Brightness
/// alone is not enough to catch this, which is why the gate needs the ceiling.
int eye_like_washed(int x, int y) { return eye_like(x, y) + 60; }

// ---- synthetic face for the vertical-search tests ----------------------------
//
// The eye is a strong, 8 px dark band at image rows 46..53. The brow is thin
// and weak - rows 24..26, dip ~0.17, enough to pass the gate but far shallower
// than the eye - which is what the op4 false-alarm crops contained (dip 0.18).
// The skin is textured so no patch is ever "flat".

int face_eye_and_brow(int x, int y)
{
    int v = 140 + ((x / 4) % 2) * 12;
    if (y >= 24 && y <= 26) {
        v -= 25;
    }
    if (y >= 46 && y <= 53) {
        v = 48 + (x % 5);
    }
    return v;
}

void test_black_is_rejected()
{
    FakeImage img(64, 64, flat_black);
    const int box[4] = {16, 16, 48, 48};
    const CropStats s = crop_stats(img.px.data(), img.w, img.h, box);
    CHECK(!s.ok);
    CHECK(s.mean < 1.0f);
    CHECK(s.clipped > 0.99f);
}

void test_white_is_rejected()
{
    FakeImage img(64, 64, flat_white);
    const int box[4] = {16, 16, 48, 48};
    const CropStats s = crop_stats(img.px.data(), img.w, img.h, box);
    CHECK(!s.ok);
    CHECK(s.clipped > 0.99f);
}

void test_flat_patch_is_rejected()
{
    for (int v : {128, 150}) {
        FakeImage img(64, 64, v == 128 ? flat_grey : flat_skin);
        const int box[4] = {16, 16, 48, 48};
        const CropStats s = crop_stats(img.px.data(), img.w, img.h, box);
        CHECK(!s.ok);
        CHECK(s.contrast < 1.0f);
        CHECK(std::fabs(s.mean - (float)v) < 2.0f);
    }
}

void test_dark_structured_is_rejected()
{
    // Contrast is there, brightness is not: this is the failure mode that
    // produced a false microsleep alarm, so it must not pass.
    FakeImage img(64, 64, structured_dark);
    const int box[4] = {16, 16, 48, 48};
    const CropStats s = crop_stats(img.px.data(), img.w, img.h, box);
    CHECK(!s.ok);
    CHECK(s.mean < 32.0f);
    CHECK(s.contrast > 5.0f);
}

void test_railed_patch_is_rejected()
{
    FakeImage img(64, 64, rails);
    const int box[4] = {16, 16, 48, 48};
    const CropStats s = crop_stats(img.px.data(), img.w, img.h, box);
    CHECK(!s.ok);
    CHECK(s.clipped > 0.5f);
}

/// Over-exposed but otherwise healthy: high mean, real contrast, a valley in the
/// right place. Every brightness, contrast and shape test passes, and OCEC
/// calls it closed. Only an upper brightness bound catches it.
void test_washed_patch_is_rejected()
{
    FakeImage img(64, 64, eye_like_washed);
    const int box[4] = {16, 16, 48, 48};
    const CropStats s = crop_stats(img.px.data(), img.w, img.h, box);
    CHECK(!s.ok);
    CHECK(s.mean > 150.0f);
    CHECK(s.contrast > 9.0f);  // the structure is still there ...
    CHECK(s.clipped < 0.55f);  // ... and nothing is pinned at 255
    CHECK(s.reject == CropReject::Washed);
    CHECK(crop_reject_code(s.reject) == 'w');
}

void test_good_patch_passes()
{
    FakeImage img(64, 64, structured_bright);
    const int box[4] = {16, 16, 48, 48};
    const CropStats s = crop_stats(img.px.data(), img.w, img.h, box);
    CHECK(s.ok);
    CHECK(s.mean > 100.0f && s.mean < 160.0f);
    CHECK(s.contrast > 35.0f);
    CHECK(s.clipped < 0.01f);
    // The eye band is where it belongs and is clearly darker than the ends.
    CHECK(s.row_band >= 12 && s.row_band <= 18);
    CHECK(s.row_dip > 0.3f);
}

void test_crop_off_the_eye_is_rejected()
{
    // Both of these are mid-bright, contrasty and unclipped, so the brightness
    // tests alone let them through. They are the dumped patches that produced a
    // false CONTINUOUS alarm: flat skin with the darkest band on the border.
    for (int (*fn)(int, int) : {skin_ramp_top, skin_ramp_bottom}) {
        FakeImage img(64, 64, fn);
        const int box[4] = {16, 16, 48, 48};
        const CropStats s = crop_stats(img.px.data(), img.w, img.h, box);
        CHECK(!s.ok);
        CHECK(s.mean > 32.0f);
        CHECK(s.contrast > 9.0f);
        CHECK(s.clipped < 0.55f);
        CHECK(s.row_band <= 6 || s.row_band >= 25);
    }
}

void test_soft_shadow_is_rejected()
{
    // A gentle shadow has a dip in the middle, but not a lash line. Without the
    // absolute dip floor the position test would accept this.
    FakeImage img(64, 64, soft_shadow);
    const int box[4] = {16, 16, 48, 48};
    const CropStats s = crop_stats(img.px.data(), img.w, img.h, box);
    CHECK(!s.ok);
    CHECK(s.row_band > 6 && s.row_band < 25);
    CHECK(s.row_dip < 0.06f);
}

void test_tiny_and_offimage_boxes()
{
    FakeImage img(64, 64, structured_bright);
    const int tiny[4] = {10, 10, 13, 13};        // 3 px side
    const int outside[4] = {100, 100, 140, 140}; // entirely off-image
    const int negative[4] = {-40, -40, -8, -8};
    CHECK(!crop_stats(img.px.data(), img.w, img.h, tiny).ok);
    CHECK(!crop_stats(img.px.data(), img.w, img.h, outside).ok);
    CHECK(!crop_stats(img.px.data(), img.w, img.h, negative).ok);
    CHECK(!crop_stats(nullptr, img.w, img.h, tiny).ok);
    CHECK(!crop_stats(img.px.data(), 0, 0, tiny).ok);
}

void test_box_partially_outside_still_measured()
{
    // A crop clipped by the frame edge is still usable: the geometry module
    // clips it the same way, so the gate must not reject it just for touching
    // the border.
    FakeImage img(64, 64, structured_bright);
    const int box[4] = {-10, 8, 30, 48};
    const CropStats s = crop_stats(img.px.data(), img.w, img.h, box);
    CHECK(s.ok);
    CHECK(s.mean > 60.0f);
}

void test_crop_luma_shape_and_range()
{
    FakeImage img(64, 64, structured_bright);
    const int box[4] = {16, 16, 48, 48};
    uint8_t patch[32 * 32];
    CHECK(crop_luma(img.px.data(), img.w, img.h, box, patch, 32, 32));

    int lo = 255;
    int hi = 0;
    for (uint8_t v : patch) {
        lo = v < lo ? v : lo;
        hi = v > hi ? v : hi;
    }
    CHECK(lo < 100);
    CHECK(hi > 150);

    // Same box through crop_stats: the resample must not invent structure.
    const CropStats s = crop_stats(img.px.data(), img.w, img.h, box);
    CHECK(s.ok);

    uint8_t one[1];
    CHECK(!crop_luma(img.px.data(), img.w, img.h, box, one, 0, 0));
    CHECK(!crop_luma(nullptr, img.w, img.h, box, patch, 32, 32));
}

/// The 1 Hz line reports *why* a crop was refused, so a blind session can be
/// diagnosed without a dump: dark face and mis-placed crop print differently.
/// This pins the mapping, not the numbers.
void test_reject_reason_is_reported()
{
    FakeImage eye(64, 64, structured_bright);
    FakeImage flat(64, 64, flat_grey);
    FakeImage rail(64, 64, rails);
    FakeImage ramp(64, 64, skin_ramp_top);
    FakeImage shadow(64, 64, soft_shadow);
    FakeImage dark(64, 64, structured_dark);
    const int box[4] = {16, 16, 48, 48};
    const int tiny[4] = {10, 10, 13, 13};

    const CropStats good = crop_stats(eye.px.data(), eye.w, eye.h, box);
    CHECK(good.ok && good.reject == CropReject::Ok && crop_reject_code(good.reject) == '-');
    const CropStats f = crop_stats(flat.px.data(), flat.w, flat.h, box);
    CHECK(!f.ok && f.reject == CropReject::Flat && crop_reject_code(f.reject) == 'f');
    const CropStats k = crop_stats(rail.px.data(), rail.w, rail.h, box);
    CHECK(!k.ok && k.reject == CropReject::Clipped && crop_reject_code(k.reject) == 'k');
    const CropStats e = crop_stats(ramp.px.data(), ramp.w, ramp.h, box);
    CHECK(!e.ok && e.reject == CropReject::Edge && crop_reject_code(e.reject) == 'e');
    const CropStats v = crop_stats(shadow.px.data(), shadow.w, shadow.h, box);
    CHECK(!v.ok && v.reject == CropReject::Flat);
    FakeImage weak(64, 64, weak_valley);
    const CropStats wv = crop_stats(weak.px.data(), weak.w, weak.h, box);
    CHECK(!wv.ok && wv.reject == CropReject::NoValley && crop_reject_code(wv.reject) == 'v');
    const CropStats d = crop_stats(dark.px.data(), dark.w, dark.h, box);
    CHECK(!d.ok && d.reject == CropReject::Dark && crop_reject_code(d.reject) == 'd');
    const CropStats s = crop_stats(eye.px.data(), eye.w, eye.h, tiny);
    CHECK(!s.ok && s.reject == CropReject::Small && crop_reject_code(s.reject) == 's');
}

/// The op4 failure, in synthetic form: the landmark box sits 12 px above the
/// eye and the brow is inside it. The crop gate alone passes the brow crop
/// (dip ~0.17); only moving the crop down onto the eye saves the frame.
void test_search_finds_the_eye_under_a_misplaced_box()
{
    FakeImage img(96, 96, face_eye_and_brow);
    const int box[4] = {28, 17, 68, 57}; // 40 px side, centre y = 37; eye at 50

    EyeVerticalSearch search;
    const EyeCrop c = search.apply(0, img.px.data(), img.w, img.h, box);

    CHECK(c.stats.ok);
    CHECK(!c.cut);
    CHECK(c.stats.row_dip > 0.4f); // the eye, not the brow's ~0.17
    CHECK(c.stats.row_band >= 12 && c.stats.row_band <= 20);
    CHECK(c.box[1] <= 46 && c.box[3] >= 54); // the eye is really inside
    CHECK(c.box[1] - box[1] >= 6);           // and the crop moved down onto it
    CHECK(search.offset[0] > 0.0f);
    CHECK(!search.cut[0]);
    // The reported shift and the box agree, so the log cannot lie about it.
    CHECK(c.box[1] - box[1] == (int)std::lround(c.offset_px));
    // The statistics describe the returned box, not the landmark box.
    const CropStats again = crop_stats(img.px.data(), img.w, img.h, c.box);
    CHECK(std::fabs(again.mean - c.stats.mean) < 0.01f);
    CHECK(again.row_band == c.stats.row_band);
}

/// A box already centred on the brow must still end up on the eye: the deeper
/// valley wins, even though the brow's own band is perfectly centred at 16.
void test_brow_cannot_win_over_the_eye()
{
    FakeImage img(96, 96, face_eye_and_brow);
    const int box[4] = {28, 12, 68, 52}; // brow at bands ~10, eye at the bottom

    EyeVerticalSearch search;
    const EyeCrop c = search.apply(1, img.px.data(), img.w, img.h, box);

    CHECK(c.stats.ok);
    CHECK(c.stats.row_dip > 0.4f);
    CHECK(c.box[1] <= 46 && c.box[3] >= 54);
    CHECK(c.stats.row_band >= 12 && c.stats.row_band <= 20);
}

/// On a still face the search must not oscillate between two equally good
/// placements: the second frame keeps the first frame's box.
void test_search_is_sticky_on_a_still_face()
{
    FakeImage img(96, 96, face_eye_and_brow);
    const int box[4] = {28, 17, 68, 57};

    EyeVerticalSearch search;
    const EyeCrop a = search.apply(0, img.px.data(), img.w, img.h, box);
    const EyeCrop b = search.apply(0, img.px.data(), img.w, img.h, box);

    CHECK(a.stats.ok && b.stats.ok);
    CHECK(std::fabs(a.offset_px - b.offset_px) < 0.01f);
    for (int i = 0; i < 4; ++i) {
        CHECK(a.box[i] == b.box[i]);
    }
}

/// No candidate is observable: the search must return that, not a "best" crop
/// that happens to exist. This is the requirement that an eye it cannot find
/// is never reported as closed.
void test_search_without_an_eye_is_not_observable()
{
    FakeImage img(96, 96, flat_skin);
    const int box[4] = {28, 17, 68, 57};

    EyeVerticalSearch search;
    const EyeCrop c = search.apply(0, img.px.data(), img.w, img.h, box);

    CHECK(!c.stats.ok);
    CHECK(!c.cut);
    CHECK(c.stats.reject != CropReject::Ok);
    CHECK(c.box[1] == box[1]); // nothing to move to, keep the landmark box
}

/// A crop cut by the frame border is not the square patch the classifier was
/// trained on. A vertical search may repair a top/bottom cut when an eye is
/// reachable, but it must refuse one it cannot repair, and never report the
/// cut crop as observable.
void test_search_refuses_crops_cut_by_the_frame()
{
    FakeImage img(96, 96, face_eye_and_brow);
    EyeVerticalSearch search;

    // Left border: moving vertically cannot help.
    const int left_cut[4] = {-4, 17, 36, 57};
    const EyeCrop l = search.apply(0, img.px.data(), img.w, img.h, left_cut);
    CHECK(l.cut);
    CHECK(!l.stats.ok);
    CHECK(l.stats.reject == CropReject::Cut);

    // Bottom border with no eye above: every candidate is either cut or blind.
    const int bottom_cut[4] = {28, 80, 68, 120};
    const EyeCrop b = search.apply(1, img.px.data(), img.w, img.h, bottom_cut);
    CHECK(b.cut);
    CHECK(!b.stats.ok);
    CHECK(b.stats.reject == CropReject::Cut);
}

} // namespace

int main()
{
    test_black_is_rejected();
    test_white_is_rejected();
    test_flat_patch_is_rejected();
    test_dark_structured_is_rejected();
    test_railed_patch_is_rejected();
    test_washed_patch_is_rejected();
    test_good_patch_passes();
    test_crop_off_the_eye_is_rejected();
    test_soft_shadow_is_rejected();
    test_tiny_and_offimage_boxes();
    test_box_partially_outside_still_measured();
    test_crop_luma_shape_and_range();
    test_reject_reason_is_reported();
    test_search_finds_the_eye_under_a_misplaced_box();
    test_brow_cannot_win_over_the_eye();
    test_search_is_sticky_on_a_still_face();
    test_search_without_an_eye_is_not_observable();
    test_search_refuses_crops_cut_by_the_frame();

    std::printf("eye_quality: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
