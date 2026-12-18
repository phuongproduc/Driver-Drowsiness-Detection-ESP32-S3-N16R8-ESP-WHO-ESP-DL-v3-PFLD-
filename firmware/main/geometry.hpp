#pragma once

// Pure geometry: no ESP-IDF, no esp-dl, no globals. Everything here is
// unit-tested on the host (firmware/test/geometry_test.cpp) because a sign
// error in a crop box is invisible until the day hardware arrives.

/// Eye crops plus the pose proxies that can be had from the same 5 keypoints.
struct EyeBoxes {
    bool ok = false;
    float iod_px = 0.0f; ///< inter-ocular distance: the scale reference for everything else
    int left[4] = {0, 0, 0, 0};
    int right[4] = {0, 0, 0, 0};

    /// Head-nod proxies, both normalised by IOD so distance to the lens cancels.
    /// Nodding forward foreshortens the face: both shrink.
    float nose_mouth = 0.0f; ///< (mouth_mid_y - nose_y) / IOD
    float eye_nose = 0.0f;   ///< (nose_y - eye_mid_y) / IOD

    /// Head-turn proxy: (nose_x - eye_mid_x) / IOD. Near 0 when facing the camera.
    float yaw = 0.0f;
};

/// Build square eye crops from 5 facial keypoints.
///
/// @param xy       interleaved x,y pairs, 5 points, in any order
/// @param n_points number of points (must be >= 5; extra points are ignored)
/// @param min_iod  below this the crop no longer holds usable eye detail
///
/// The point order is not trusted: the eyes are the two points with the
/// smallest y, then ordered left-to-right by x. Of the remaining three, the
/// nose is the one with the smallest y and the mouth is the rest.
EyeBoxes eyes_from_keypoints(const float *xy, int n_points, int img_w, int img_h, float min_iod);

// ---- eye crop alignment -----------------------------------------------------
//
// The classifier was trained on crops built by the labelling teacher
// (tools/label/geometry.py:eye_box): the *centroid* of a six-point eye contour,
// with a square side of 1.5 x max(corner distance, lid distance). The 5-point
// detector has no contour, only one point per eye, and that point is not the
// centroid. Measured on a real frame from this camera it sits ~0.09 IOD low, on
// the upper lid, which shifts the eye to 39 % of the crop height instead of
// 50 % and puts a band of cheek under it. OCEC then answers "closed" on a pair
// of visibly open eyes.
//
// So the 68-point landmarks define where the crop must be, and the 5-point
// points carry it across the frames in between: the offset is expressed in IOD
// units, so it survives the driver moving towards or away from the lens.

// ---- temporal guard on the coarse boxes -------------------------------------

/// Component-wise median of the last three coarse eye boxes.
///
/// The 5-point detector occasionally returns a face box tens of pixels off. One
/// frame from this camera did: face box 219x264 at y=187 (the others 176x215 at
/// y=162), both eye crops landed 35 px low, and the dumped patches show the eye
/// in the top-left corner with skin underneath. The classifier was blamed for
/// that frame; the crop was wrong.
///
/// A 3-deep median removes an isolated outlier entirely and lags real motion by
/// one frame (~100 ms at 10 fps), which is cheaper than trusting a single frame
/// and then having to explain a "both eyes closed" verdict that never happened.
struct EyeBoxMedian {
    EyeBoxes hist[3];
    int n = 0;
    int next = 0; ///< write index; must advance, see geometry.cpp

    /// Push one measurement and return the box to use. A measurement with
    /// ok == false leaves the history untouched and returns the latest box.
    EyeBoxes update(const EyeBoxes &in);
};

// ---- temporal guard on the landmark face box --------------------------------

/// Component-wise median of the last three face boxes.
///
/// The eye crops do not use this box - they come from MNP's keypoints, which sit
/// still. The 68-point landmark model does: it is fed a square crop of the
/// detector box, and on hardware that box's top edge moved by 44..96 px between
/// frames while the keypoints stayed put. The landmark crop (and every landmark
/// with it) therefore moved with the jitter, and the eye centres fed to
/// EyeCorrector wandered tens of pixels on a still face.
///
/// Updated every camera frame, not every landmark frame: the landmark model runs
/// at 2 Hz, so a median over its own frames would lag by 1.5 s. Over camera
/// frames it costs ~0.3 s and still removes a single bad detector frame.
struct FaceBoxMedian {
    int hist[3][4];
    int n = 0;
    int next = 0;

    /// Push one box (x0,y0,x1,y1) and return the coordinate-wise median. Before
    /// three samples exist the newest box is returned untouched.
    void update(const int in[4], int out[4]);
};

/// Six-point eye contours in image space, in iBUG/300-W index order./// 36-41 is the person's right eye, i.e. the eye on the *left* of the image.
struct EyeContours {
    bool ok = false;
    float centre[4] = {0, 0, 0, 0}; ///< x0,y0 (image-left eye), x1,y1 (image-right eye)
    float side[2] = {0, 0};         ///< square crop side in pixels, per eye
    float iod_px = 0.0f;            ///< distance between the two contour centroids
};

/// Eye contours from iBUG/300-W 68 landmarks. `min_iod` rejects faces that are
/// too small for the crop to hold any eye detail.
EyeContours eye_contours68(const float *xy, int n_points, float min_iod);

/// Eye Aspect Ratio from the 68-point iBUG landmarks: lid-aperture height over
/// eye width, per eye - image-left eye (points 36-41) into ear[0], image-right
/// (42-47) into ear[1]. Verticals are Euclidean distances, so roll does not
/// change the value, and the ratio cancels the distance to the lens.
///
/// Why it exists: a down-tilted aperture reads "closed" on the grayscale eye
/// crop whether the lids are open or shut, so in the head-down band the crop
/// cannot separate a driver glancing down (must stay silent) from a driver
/// whose head has dropped with the lids closed (must alarm). The lid geometry
/// can: open lids keep their aperture height under any gaze, closed lids do
/// not. Returns false when the landmarks are missing or an eye width is
/// degenerate, leaving the caller's other gates to decide.
bool ear68(const float *xy, int n_points, float ear[2]);

/// What the 5-point crop gets wrong, measured against the same frame's 68-point
/// contours.
///
/// The offset is stored in a face-local frame - along the line between the two
/// 5-point eye keypoints and perpendicular to it - not in image axes, because
/// the vector between "the point the detector marks" and "the centroid of the
/// eye" turns with the head. Everything is in IOD units, so distance to the
/// lens cancels too.
struct EyeCorrection {
    bool valid = false;
    float along[2] = {0.0f, 0.0f};  ///< offset along the eye line / IOD
    float across[2] = {0.0f, 0.0f}; ///< offset perpendicular to it, towards the chin / IOD
    float side[2] = {0.604f, 0.604f}; ///< crop side / IOD
};

/// Measure the correction from one pair of crops of the same frame.
///
/// Returns invalid when the two disagree so badly that one of them is noise
/// (|offset| > 0.25 IOD, or a side outside 0.35..0.95 IOD). A bad measurement
/// must not be allowed to move the crop for the next second.
EyeCorrection measure_eye_correction(const EyeContours &fine, const EyeBoxes &coarse);

/// Re-target the 5-point crops onto the measured eye position and size.
EyeBoxes apply_eye_correction(const EyeBoxes &coarse, const EyeCorrection &c,
                              int img_w, int img_h);

/// Keeps one correction alive between landmark updates.
///
/// The 68-point model runs at 2 Hz and is far too expensive to put on the eye
/// path, so the crop is carried by the 5-point detector in between.
///
/// The correction is the *median of the last five raw measurements*, not an
/// exponential average. An average can drift without bound: on hardware the
/// across offset of one eye walked from -0.05 to -0.18 IOD in 30 s, which is
/// 16 px up on a 55 px crop, and that eye then read "half closed" for the rest
/// of the run while the other read 0.01. A median cannot wander - every value
/// it returns was measured on one frame - and it still rejects a single bad
/// landmark frame outright.
struct EyeCorrector {
    static constexpr int HISTORY = 5;

    EyeCorrection c;
    EyeCorrection hist[HISTORY];
    int n = 0;

    /// Feed one landmark frame. Invalid measurements are ignored, so a failed
    /// landmark frame leaves the previous correction in place.
    void observe(const EyeContours &fine, const EyeBoxes &coarse);

    /// Move the 5-point crops, or return them untouched before the first good
    /// landmark frame.
    EyeBoxes apply(const EyeBoxes &coarse, int img_w, int img_h) const
    {
        return apply_eye_correction(coarse, c, img_w, img_h);
    }
};

// ---- pixel-level vertical trim ----------------------------------------------

/// Per-eye vertical offset measured on the crop itself, not on landmarks.
///
/// EyeCorrector places the crop from the 5-point keypoints and takes its
/// vertical component from PFLD's 68-point contour centroid. On this hardware
/// that centroid is biased low, so the crops landed 8-12 px under the eye while
/// the corrector reported across = -0.002 / +0.011 IOD, i.e. "aligned". The
/// 32x32 patch then held the eye at row 8-11 of 32 instead of 16, with a band of
/// cheek under it, and OCEC read a pair of visibly open eyes as closed
/// (eyedump of the reject frame: bandL 11, bandR 8, dip 0.42 / 0.26).
///
/// The row profile that crop_stats already computes says where the eye really
/// is, at 10 Hz and with no landmark model. The darkest band is the lash line
/// and iris, which sits at the eye's centre for an open eye and at the lid slit
/// for a closed one, so the same target works for both. This is a second,
/// pixel-level actuator for the one axis the landmarks get wrong, and the two
/// loops do not fight: this one integrates the residual *left by* the landmark
/// correction, so in the steady state it is the pixels that decide.
///
/// Only crops that passed the full gate are fed in (see crop_stats: a valley
/// inside the eye region). A crop with no valley, or with its valley on the
/// border, is the one whose band cannot be trusted.
struct EyeBoxAligner {
    static constexpr int HISTORY = 3;
    /// Largest trim, in IOD units. 0.12 IOD is ~14 px on the 120 px IOD face
    /// measured on this camera: a little more than the 8-12 px landmark bias the
    /// loop exists to remove, and far short of the distance to the brow. The
    /// first version clamped at 0.25 x crop side (20 px here) and on real frames
    /// parked the left crop 20 px above the eye, with the brow profile reporting
    /// band 4-8 for the rest of the run (op2: coverage 0.08, eye unobservable
    /// for 14 s).
    static constexpr float MAX_TRIM_IOD = 0.12f;
    /// A band further than this from the centre is not a measurement of the eye.
    /// The profile has locked onto the brow (band ~7) or the crop is cut at the
    /// image edge (band 4/25): integrating that residual is positive feedback -
    /// the crop moves up, the brow comes into view, the band still says "high",
    /// the crop moves up again. That is how op2 walked from +6 px to -20 px in
    /// one second while the face was moving. Accepted range is 11..21 bands.
    static constexpr int MAX_BAND_ERR = 5;
    /// Step per observation, as a fraction of the measured residual, outside a
    /// +/-2 band deadband. The band is quantised to 1/32 of the crop (~2.5 px),
    /// so a one-band error is inside the measurement's own resolution; and the
    /// training crop itself puts the darkest row at 13-14 for an open eye and
    /// 15-17 for a closed one, so a target of 16 with a 2-band deadband covers
    /// both conventions without chasing the difference. With the original 0.7
    /// gain and a 1-band window every quantisation step moved the crop, and the
    /// trim drifted on a still face.
    static constexpr float GAIN = 0.4f;
    /// Bands either side of 16 that count as centred.
    static constexpr int DEADBAND = 2;

    /// Offset per eye in IOD units, positive = towards the chin (image down).
    float offset[2] = {0.0f, 0.0f};
    /// The last crop for this eye was cut by the image edge (apply()). Such a
    /// crop is resampled from a non-square region, so its band index and the
    /// classifier input are both meaningless: observe() ignores it and the
    /// caller must not treat it as an observable eye.
    bool clipped[2] = {false, false};
    /// IOD in force at the last apply(), so the trim can be clamped in IOD units
    /// from note_fail(), which is not given a face size.
    float iod[2] = {0.0f, 0.0f};
    /// The offset that was in force when the last crop was placed, per eye. Each
    /// observation is turned into an *absolute* estimate of the trim
    /// (`applied + step`) before it is medianed, so a stale sample cannot
    /// integrate the same error twice - the first version did exactly that and
    /// walked its trim to the clamp on a crop whose band was already centred.
    float applied[2] = {0.0f, 0.0f};
    /// Trim that was in force when this eye last produced a crop that passed the
    /// gate. Kept for diagnostics and tests; note_fail() deliberately decays to
    /// zero rather than holding this value, because during brow-lock every frame
    /// "passes", so this field followed the runaway instead of resisting it.
    float ok_trim[2] = {0.0f, 0.0f};
    float est[HISTORY][2] = {};
    int n[2] = {0, 0};
    int next[2] = {0, 0};

    /// Feed one crop that passed the gate. `side_px` is that crop's height, so
    /// the band index converts to pixels without assuming a face size.
    void observe(int eye, int row_band, int side_px, float iod_px);

    /// The gate refused this eye's crop (no trustworthy band). Pull the trim
    /// back towards zero - the landmark placement, which is the best evidence
    /// available - instead of holding a value the profile cannot justify.
    void note_fail(int eye);

    /// Shift the boxes by the current trim and remember it for observe(). Never
    /// changes the side.
    EyeBoxes apply(const EyeBoxes &in, int img_w, int img_h);
};

/// Mouth Aspect Ratio from iBUG/300-W 68 landmarks (what PFLD emits).
///
///     MAR = |p62 - p66| / |p48 - p54|
///
/// i.e. inner-lip opening over outer-mouth width. Both distances scale with
/// the face, so MAR is invariant to distance from the lens, and it is a ratio,
/// so it also survives a crop box that is slightly wrong.
///
/// Returns -1.0 when the landmarks cannot give a meaningful ratio (fewer than
/// 68 points, degenerate width, or a value outside 0..1.5 - which means the
/// landmark model produced noise, not a mouth).
float mar_ibug(const float *xy, int n_points);

/// Expand a face box to a square with a margin, clipped to the image.
///
/// PFLD was trained on near-square crops that contain the whole face plus a
/// little background. The detector box is tight (hairline to chin), so feeding
/// it straight in pushes the mouth against the bottom edge. `margin` is a
/// fraction of the larger side: 0.10 reproduces the framing used to calibrate
/// MAR (see docs/results.md).
///
/// Returns false when the box is degenerate or nothing survives clipping.
bool square_face_box(const int box[4], int img_w, int img_h, float margin, int out[4]);

