#pragma once

#include <cstdint>

/// Is the patch OCEC is about to see worth classifying at all?
///
/// The classifier is *over*confident on garbage: a black, blown-out or flat
/// patch comes back as p(closed) ~ 0.99. The observability FSM would read that
/// as a real closed eye and turn it into a microsleep alarm - the one thing
/// the requirement forbids. The model's own doubt (|p - 0.5|) cannot catch it,
/// because the failure mode here is confidence, not doubt. So visibility is
/// decided from the pixels, before the model runs.
///
/// Brightness is only half of it. A crop that slipped off the eye onto the
/// forehead is mid-bright and contrasty, and the model still says "closed" with
/// p ~ 0.85 - measured on hardware, and the cause of a false alarm. The row
/// profile catches that case: an eye puts a dark band near the middle of the
/// box, skin does not. `row_band` and `row_dip` are kept for the log so the
/// reason a crop was rejected is visible without a dump.
///
/// Pure functions, no esp-dl and no globals, so they are unit-tested on the
/// host (firmware/test/eye_quality_test.cpp).
/// Why a crop was refused. Kept so the 1 Hz log can say *which* test is making
/// the device blind: a dark face and a mis-placed crop need opposite fixes.
enum class CropReject : uint8_t {
    Ok = 0,
    Small,    ///< box smaller than 8 px or outside the image
    Dark,     ///< mean luma below MIN_MEAN
    Washed,   ///< mean luma above MAX_MEAN: over-exposed, detail compressed away
    Flat,     ///< std below MIN_CONTRAST
    Clipped,  ///< too many samples at 0/255
    Edge,     ///< darkest band sits on the border: a ramp, not an eye
    NoValley, ///< valley too shallow: no eye band in the box
    Cut,      ///< box cut by the frame edge, so the crop is not square
    Count,
};

/// One letter for the log: s/d/w/f/k/e/v, or '-' when the crop passed.
char crop_reject_code(CropReject r);

struct CropStats {
    bool ok = false;       ///< bright, contrasty, unclipped and eye-shaped
    CropReject reject = CropReject::Small; ///< first test that failed
    float mean = 0.0f;     ///< mean luma inside the box, 0..255
    float contrast = 0.0f; ///< luma standard deviation inside the box
    float clipped = 0.0f;  ///< fraction of samples at 0 or 255
    int row_band = -1;     ///< darkest band of the row profile, 0..31 top-down
    float row_dip = 0.0f;  ///< how much darker that band is than the box ends, 0..1
};

/// Luma statistics of an RGB888 box, clipped to the image.
///
/// Returns ok=false for a box smaller than 8 px, a box outside the image, or
/// a patch that fails any threshold. Sampling is subsampled to roughly 32
/// samples per side, so the cost does not grow with the size of the face.
CropStats crop_stats(const uint8_t *rgb, int img_w, int img_h, const int box[4]);

// ---- content-driven vertical placement ---------------------------------------

/// One eye crop chosen by the vertical search.
struct EyeCrop {
    int box[4] = {0, 0, 0, 0};
    CropStats stats;
    /// Signed shift from the landmark box, in pixels; positive = down.
    float offset_px = 0.0f;
    /// The chosen box is cut by the frame edge, so it was resampled from a
    /// non-square region: the statistics and the classifier input are not the
    /// square patch the model was trained on, and the eye is not observable.
    bool cut = false;
};

/// Places the crop on the eye by looking at the pixels, not at the landmarks.
///
/// Measured failure (op4, 40 s eyes-open capture): the 5-point and 68-point
/// landmarks agreed with each other to within 3 px on a still face, and both
/// were 10-15 px above the eye. The crop then held skin and a soft brow line,
/// and OCEC - correctly, on that patch - answered "closed" with p = 0.96,
/// which became a CONTINUOUS alarm on a subject who was awake. The dumped
/// 32x32 patches prove it: the false-alarm crops contain no eye at all, and the
/// host reproduces the device probability on them. So the classifier was never
/// the problem; the crop placement was.
///
/// A landmark offset cannot be trusted when both landmark models agree on a
/// wrong position, so the final placement is decided by the crop gate itself:
/// try a vertical shift every STEP_FRAC of the crop height within RANGE_FRAC,
/// keep the candidates that pass crop_stats, and take the deepest row valley
/// (row_dip). Moving the crop takes a valley deeper by STICKY, so a one-frame
/// wobble cannot walk it - the previous integrator could, and did: op2 ended
/// 20 px above the eye with the brow reporting a "centred" band.
///
/// Everything is a pure function of the image plus this small per-eye state, so
/// it is unit-tested on the host (firmware/test/eye_quality_test.cpp).
struct EyeVerticalSearch {
    /// Search range either side of the landmark box, as a fraction of the crop
    /// side: +/-0.48 x 50 px = +/-24 px, a little more than the measured
    /// 10-15 px landmark bias and well short of the mouth.
    static constexpr float RANGE_FRAC = 0.48f;
    /// Step, fraction of the crop side: 0.12 x 50 px = 6 px.
    static constexpr float STEP_FRAC = 0.12f;
    /// How much deeper a candidate's valley must be before the crop moves.
    static constexpr float STICKY = 0.04f;

    /// Shift that won the last search, per eye, in pixels (positive = down).
    float offset[2] = {0.0f, 0.0f};
    /// The last crop for this eye was cut by the frame edge (see EyeCrop::cut).
    bool cut[2] = {false, false};

    /// Search one eye.
    ///
    /// Returns the chosen box even when no candidate passes: `stats` then holds
    /// the reject reason, and the caller must treat the eye as not observable -
    /// never as closed. A box that cannot be searched (tiny, or already cut on
    /// the left/right) is returned untouched with `cut` set, because it is not
    /// the square patch the classifier was trained on.
    EyeCrop apply(int eye, const uint8_t *rgb, int img_w, int img_h,
                  const int box[4]);
};

/// Nearest-neighbour resample of a box to dst_w x dst_h 8-bit luma.
///
/// Only used by the one-shot bring-up dump that lets the host see the exact
/// patch the classifier is fed. Returns false if the box is unusable.
bool crop_luma(const uint8_t *rgb, int img_w, int img_h, const int box[4],
               uint8_t *dst, int dst_w, int dst_h);
