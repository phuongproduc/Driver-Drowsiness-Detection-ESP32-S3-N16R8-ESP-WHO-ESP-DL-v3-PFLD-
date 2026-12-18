#pragma once

// The observability chain as a pure function: no ESP-IDF, no camera, no
// globals. It lives here rather than in app_main because the ORDER of the
// gates is the safety property - "cannot see the eye" must never become
// "driver is asleep" - and an untestable ordering is how the false alarms of
// 2026-11-24 happened. Every branch below has a host test
// (firmware/test/observability_test.cpp).

#include <cmath>

#include "drowsiness.hpp"

/// One frame's evidence, exactly what the chain is allowed to look at.
struct ObsInput {
    bool warmup = false;      ///< sensor/classifier still settling: no verdict
    bool face = false;        ///< detector found a face this frame
    bool geo_ok = false;      ///< eye crops could be built from the keypoints
    float iod_px = 0.0f;
    float iod_min_px = 0.0f;
    /// Caller-held latch from update_iod_close(). IOD is absolute, so it is a
    /// distance proxy; true means the face is nearer than the calibrated range.
    bool too_close = false;

    // Head-down, relative to this session's own baseline. `nm_gate` is the
    // definite-dip line; `nm_ear_band` sits above it (a smaller delta) and
    // marks the range where a closed crop read is not trusted on its own.
    float nose_mouth = 0.0f;
    float nm_gate = 0.0f;
    float nm_ear_band = 0.0f;

    // Lid geometry from the 68-point landmarks (ear68). -1 means "never
    // measured"; `ear_fresh` means the value describes this frame's lids.
    // The decision uses the two-eye MEAN, not a per-eye AND: PFLD's closure
    // prediction is biased high and noisy per eye (measured on this rig: one
    // lid read 0.285/0.355 while shut), so requiring BOTH below the threshold
    // dropped 6 of 17 real closures and would starve the microsleep density
    // gate. The mean keeps the two-eye requirement (a single bad landmark
    // cannot move it far) while tolerating the bias.
    float ear[2] = {-1.0f, -1.0f};
    bool ear_fresh = false;
    float ear_closed_max = 0.0f;
    /// Mean at or above this is attested OPEN - a closed crop read in the
    /// head-down band is then a gaze artifact, not a closure.
    float ear_open_min = 0.0f;

    // Head pose and the eye crops.
    bool pose_ok = false;
    int pose_bad_run = 0;
    int pose_bad_run_gate = 2;
    /// Signed PnP pitch; only |pitch| >= veto_pitch_deg lets the shallow-band
    /// veto fire, because EAR is not comparable between an upright and a
    /// head-down face on this rig.
    float pitch_deg = 0.0f;
    float veto_pitch_deg = 0.0f;
    bool q_left = false;
    bool q_right = false;
    float p_left = 0.0f;
    float p_right = 0.0f;
    float disagree_limit = 0.5f;
    float edge = 0.0f;        ///< |p - 0.5| below this on both eyes is no call
    float closed_p = 0.5f;    ///< the monitor's PERCLOS "closed" threshold
    /// The WEAKER eye at or above this is a strong two-eye closure.
    ///
    /// On the deployed model the look-down artifact is ONE eye: an open-eyed
    /// glance down measured 0.10 / 0.82-0.99 (cal_veto_closure3, 2026-12-02),
    /// while a real closure reaches 0.72-0.98 on BOTH (2026-12-07). EAR cannot
    /// arbitrate this band: PFLD reads 0.18-0.25 while the lids are shut at the
    /// user's working posture, i.e. above ear_open_min, so the gate used to
    /// hide every frame of a genuine closure. The pair itself is the witness.
    float strong_closed_p = 0.65f;
};

/// Why this frame got its verdict, one value per branch. The verdict alone was
/// not enough to debug a run: EYES_HIDDEN with good crops and no alarm can mean
/// "head down, lids not attested shut", "crop rejected", "eyes disagree" or
/// "no call", and those need opposite fixes. Counted per second in the log.
enum class ObsReason : uint8_t {
    None,
    Warmup,
    FaceLost,
    TooSmall,
    /// Definite dip, lids NOT attested shut: not evidence, no alarm.
    DipHidden,
    /// Definite dip, lids attested shut: closure evidence (ear_closure).
    DipClosure,
    /// Definite dip, lids not attested shut but BOTH usable crops read a strong
    /// closure (>= strong_closed_p on the weaker eye): closure evidence. The
    /// EAR is not a usable arbiter in this band on this rig - PFLD reads
    /// 0.18-0.25 while the lids are shut at the user's working posture - and
    /// the measured down-gaze artifact is one-eyed (0.10 / 0.82-0.99), so the
    /// pair itself separates the two. See strong_closed_p in ObsInput.
    DipCropClosure,
    /// Definite dip, and either the lids are attested OPEN or a usable crop
    /// reads confidently OPEN. Either way the frame is an awake glance down,
    /// not evidence of closure. The crop alone suffices because its known
    /// failure at this pose is false CLOSED, never false open; requiring a
    /// fresh EAR here hid 621 open-eyed frames on 2026-12-06.
    DipOpen,
    /// Lids attested shut OUTSIDE the definite dip, and the crop does not say
    /// open on average: closure evidence (ear_closure). The crop is not allowed
    /// to contradict the lids here - see decide_observability.
    LidClosure,
    /// Lids attested shut while the crop says open on average: contradictory,
    /// so the frame is not evidence of either state.
    LidConflict,
    /// Head down + lids open + crop claims closed: down-gaze discarded.
    BandVeto,
    /// The eye aperture does not face the lens.
    PoseHidden,
    /// Crop quality gate (brightness/contrast/size) refused an eye.
    EyeQuality,
    /// The two eyes read opposite states.
    Disagree,
    /// Both eyes near p=0.5: no call either way.
    NoCall,
    /// The face is nearer than the calibrated working range; the eye crops are
    /// outside the geometry the model was validated on.
    TooClose,
    Observable,
};

struct ObsDecision {
    Obs obs = Obs::Observable;
    ObsReason reason = ObsReason::None;
    /// The head is down but the lids are attested shut: the frame carries
    /// closure evidence that does not depend on facing the lens. Set in the
    /// definite dip AND wherever the lids are attested shut outside it.
    bool ear_closure = false;
    /// The lids are attested shut by the landmarks on THIS frame (fresh EAR at
    /// or below ear_closed_max), regardless of head position. Used to decide
    /// whether a down-tilted head may still count as closure evidence: the
    /// crop alone cannot be trusted there, but the lids can.
    bool ear_shut = false;
    /// The pose gate spoke (for the "hidden by pose" counter in the log).
    bool pose_hidden = false;
    /// A closed crop read was discarded because the lids were attested open.
    bool band_veto = false;
};

/// May this frame's closure count as evidence for the microsleep alarm?
///
/// A TURNED head (yaw) foreshortens both eye crops into a false "closed"
/// (P0-2b: yaw 25-31 deg, both eyes 0.99), so yaw and roll stay strict. A head
/// tilted DOWN is the case the alarm exists for, and applying the same pitch
/// limit there lost real evidence on 2026-11-24: pitch 27.6 with both crops at
/// 0.997/0.999 and EAR 0.133 attesting shut lids reset a 250 ms strong run.
/// When the landmarks attest shut lids, pitch may therefore reach the visible
/// limit; when they do not, the original limit stands so a down-gaze cannot
/// pass on the crops alone.
inline bool closure_evidence_grade(bool pose_ok, float yaw_deg, float pitch_deg,
                                   float roll_deg, float max_yaw_deg,
                                   float max_roll_deg, float max_pitch_deg,
                                   float max_pitch_shut_deg, bool lids_shut)
{
    if (!pose_ok) {
        return false;
    }
    if (std::fabs(yaw_deg) > max_yaw_deg) {
        return false;
    }
    if (std::fabs(roll_deg) > max_roll_deg) {
        return false;
    }
    const float pitch_limit = lids_shut ? max_pitch_shut_deg : max_pitch_deg;
    return std::fabs(pitch_deg) <= pitch_limit;
}

/// Hysteretic close-range latch.
///
/// IOD grows as the face approaches the lens, so an upper bound is a distance
/// proxy when the working range is fixed. Bench measurement (2026-11-30): the
/// seated 50-60 cm range read 93-116 px (glasses 88-113 px), while ~20 cm read
/// 125-165 px. Enter at `enter_px`, release only below `release_px`, so a face
/// hovering at the boundary cannot alternate between TOO_CLOSE and OK every
/// frame. An `enter_px` of zero disables the gate.
inline bool update_iod_close(bool latched, float iod_px, float enter_px,
                             float release_px)
{
    if (enter_px <= 0.0f) {
        return false;
    }
    if (iod_px >= enter_px) {
        return true;
    }
    if (iod_px <= release_px) {
        return false;
    }
    return latched;
}

/// Decide what this frame is allowed to contribute.
///
/// Gates that only ever REMOVE observation come first, so a frame that is not
/// really observable can never add a drowsiness sample. The close-range gate
/// is deliberately before the eye-crop gates: at 20 cm the crops are large but
/// outside the geometry the classifier was calibrated on, and the measured
/// failure was a full false MICROSLEEP. The head-down band is
/// the one place where two devices disagree: the grayscale crop reads
/// "closed" for a glance down as well as for shut lids, so the landmarks
/// arbitrate there - shut lids stay alarm evidence, open lids silence the
/// frame.
inline ObsDecision decide_observability(const ObsInput &in)
{
    ObsDecision d;
    if (in.warmup) {
        d.obs = Obs::Warmup;
        d.reason = ObsReason::Warmup;
        return d;
    }
    if (!in.face) {
        d.obs = Obs::FaceLost;
        d.reason = ObsReason::FaceLost;
        return d;
    }
    if (in.too_close) {
        // Outside the calibrated distance. The eye state may look confidently
        // closed in this geometry (measured at 20 cm with eyes open), but it is
        // not evidence the alarm is allowed to use.
        d.obs = Obs::TooClose;
        d.reason = ObsReason::TooClose;
        return d;
    }
    if (!in.geo_ok || in.iod_px < in.iod_min_px) {
        d.obs = Obs::TooSmall;
        d.reason = ObsReason::TooSmall;
        return d;
    }

    const bool ear_measured =
        in.ear_fresh && in.ear[0] >= 0.0f && in.ear[1] >= 0.0f;
    const float ear_mean = 0.5f * (in.ear[0] + in.ear[1]);
    const bool ear_shut = ear_measured && ear_mean <= in.ear_closed_max;
    const bool ear_open = ear_measured && ear_mean >= in.ear_open_min;
    d.ear_shut = ear_shut;

    // A crop is usable when the pixel gate accepted it AND it returned a
    // probability. Needed before the dip branch now, so it lives here.
    const bool usable_l = in.q_left && in.p_left >= 0.0f && in.p_left <= 1.0f;
    const bool usable_r = in.q_right && in.p_right >= 0.0f && in.p_right <= 1.0f;
    float p_usable = -1.0f;
    if (usable_l && usable_r) {
        p_usable = 0.5f * (in.p_left + in.p_right);
    } else if (usable_l) {
        p_usable = in.p_left;
    } else if (usable_r) {
        p_usable = in.p_right;
    }
    // A usable crop that reads confidently OPEN is direct evidence that the
    // eye is open and visible. The only measured failure of the crop at an odd
    // head pose is FALSE CLOSED (an eyelid or brow read as the eye), never
    // false open, so this direction does not need the landmarks to confirm it.
    // It also cannot manufacture a closure: a shut eye reads closed. The
    // evidence the head-down band is allowed to use stays ear_shut above; this
    // flag only stops a GOOD open reading from being thrown away because the
    // pose or a stale EAR made the other channels unhappy.
    // 2026-12-06, this rig: 621 hidden frames had both crops at p < 0.3 with
    // the level stuck at UNRELIABLE, because the dip branch required a fresh
    // attested-open EAR (landmarks run at 2 Hz, so between solves it is stale).
    const bool crop_open =
        p_usable >= 0.0f && p_usable <= in.closed_p - in.edge;

    // Both usable crops independently confident of closure. On the deployed
    // model the look-down artifact is ONE eye (open-eyed glance down measured
    // 0.10 / 0.82-0.99, cal_veto_closure3, 2026-12-02), while a real closure
    // reached 0.72-0.98 on both (2026-12-07). The weaker eye is therefore the
    // discriminator, and EAR cannot provide it: PFLD reads 0.18-0.25 while the
    // lids are shut at the user's working posture, which the 0.155 open
    // threshold calls "open", so the gate used to hide every frame of a real
    // closure. This admits the frame; the monitor still requires a sustained
    // smoothed closure and a two-eye witness before it alarms.
    const bool strong_closed = usable_l && usable_r &&
        in.p_left >= in.strong_closed_p &&
        in.p_right >= in.strong_closed_p;

    if (in.nose_mouth < in.nm_gate) {
        // Definite dip. The crop may read FALSE CLOSED here (down gaze), so it
        // is not allowed to create a closure by itself; the landmarks arbitrate
        // that direction. But when the crop reads OPEN, all channels agree and
        // the frame is observation. A real closure in this band is still caught
        // by ear_shut first, and a false-closed look-down still falls to the
        // else.
        if (ear_shut) {
            d.obs = Obs::Observable;
            d.reason = ObsReason::DipClosure;
            d.ear_closure = true;
        } else if (strong_closed) {
            d.obs = Obs::Observable;
            d.reason = ObsReason::DipCropClosure;
        } else if ((ear_open && p_usable >= 0.0f && p_usable < in.closed_p) ||
                   crop_open) {
            // Looking down at a screen with the lids AND/OR the usable crop
            // open. The EAR confirmation is kept when it exists, but a stale or
            // deadband EAR must not turn a confident open crop into a hidden
            // frame: a desk user looking at the screen (chin down ~14 deg in
            // front of a low camera) would otherwise stay UNRELIABLE while
            // plainly awake.
            d.obs = Obs::Observable;
            d.reason = ObsReason::DipOpen;
        } else {
            d.obs = Obs::EyesHidden;
            d.reason = ObsReason::DipHidden;
        }
        return d;
    }

    if (ear_shut) {
        // Shut lids outside the definite dip. The crop is a known failure on
        // this head pose, so it may not veto the lids: measured 2026-11-24
        // (cal_veto_closure2.log) during ONE continuous closure the crops read
        // 0.996/0.245, 0.958/0.706 and 0.980/0.743 while EAR attested shut
        // (0.143, 0.128, 0.095). The per-eye microsleep gate reset the strong
        // run on every asymmetric frame, delaying MICROSLEEP to 14 s after the
        // lids shut. The crop average is still required to be closed, so a
        // lid misread on an open down-gaze cannot create a closure (measured
        // down-open EAR >= 0.151, i.e. above the shut threshold); when the
        // average says open the two devices contradict and the frame is
        // dropped rather than counted as wakefulness.
        // Only real probabilities take part: the other crop may have been
        // rejected by the pixel gate, and its -1 must not read as "open".
        if (mean_valid_p(in.p_left, in.p_right) > in.closed_p) {
            d.obs = Obs::Observable;
            d.reason = ObsReason::LidClosure;
            d.ear_closure = true;
        } else {
            d.obs = Obs::EyesHidden;
            d.reason = ObsReason::LidConflict;
        }
        return d;
    }

    if (crop_open) {
        // No definite dip and the lids are not attested shut. A usable crop
        // reading confidently OPEN is the direct measurement this chain is
        // asking for; the pose gate and the landmark staleness are only reasons
        // to distrust a CLOSED crop. The P0-2b/P0-2c failure modes are
        // false-closed, so an open reading is safe to count and cannot build a
        // closure. Leaving the pose branch to hide it is what blanked good
        // frames on 2026-12-06 (both eyes p < 0.3, pose_bad_run >= 2).
        d.obs = Obs::Observable;
        d.reason = ObsReason::Observable;
        return d;
    }

    if (in.nose_mouth < in.nm_ear_band && ear_open && !strong_closed &&
        in.pose_ok && std::fabs(in.pitch_deg) >= in.veto_pitch_deg &&
        mean_valid_p(in.p_left, in.p_right) > in.closed_p) {
        // Head clearly down, lids attested open, yet the crop claims closed on
        // average. That is the down-gaze artifact that fed PERCLOS on an awake
        // driver (P0-2c; measured here: 25 s of looking down on open eyes
        // walked perclos 0.015 -> 0.142, one step from the 0.15 latch), so it
        // contributes nothing. The AVERAGE is used because that is exactly
        // what the monitor's closed_p test averages.
        d.obs = Obs::EyesHidden;
        d.reason = ObsReason::BandVeto;
        d.band_veto = true;
        return d;
    }

    if (in.pose_ok && in.pose_bad_run >= in.pose_bad_run_gate) {
        // The eye aperture does not face the lens.
        d.obs = Obs::EyesHidden;
        d.reason = ObsReason::PoseHidden;
        d.pose_hidden = true;
        return d;
    }
    // One eye is enough. The monitor already handles a single valid
    // probability (n == 1) because one crop can be unusable while the other is
    // a perfectly good measurement; this gate used to throw the whole frame
    // away instead, so that support was dead code. Measured on the rig,
    // 2026-12-06: the left crop failed the pixel test on 304 of 786 face
    // frames (39 %) while the right failed on 14, coverage never crossed 0.42,
    // and the level sat at UNRELIABLE with both eyes plainly open. A crop that
    // failed the pixel gate carries no eye state at all, so it cannot
    // contradict the other eye; when BOTH crops are usable and disagree, the
    // frame is still rejected below (the P0-2a false-alarm shape).
    if (!usable_l && !usable_r) {
        d.obs = Obs::EyesHidden;
        d.reason = ObsReason::EyeQuality;
        return d;
    }
    if (eyes_disagree(in.p_left, in.p_right, in.disagree_limit)) {
        d.obs = Obs::EyesHidden;
        d.reason = ObsReason::Disagree;
        return d;
    }
    // A call needs one usable eye outside the deadband. A hedged reading on
    // the only usable eye is not evidence either way.
    const bool sure_l = usable_l && std::fabs(in.p_left - 0.5f) >= in.edge;
    const bool sure_r = usable_r && std::fabs(in.p_right - 0.5f) >= in.edge;
    if (!sure_l && !sure_r) {
        d.obs = Obs::EyesHidden;
        d.reason = ObsReason::NoCall;
        return d;
    }
    d.obs = Obs::Observable;
    d.reason = ObsReason::Observable;
    return d;
}
