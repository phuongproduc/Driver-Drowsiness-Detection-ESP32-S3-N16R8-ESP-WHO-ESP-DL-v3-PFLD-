// Host-side tests for the observability chain (main/observability.hpp).
//
//   python -m ziglang c++ -std=c++17 -O1 -o build/observability_test.exe \
//       test/observability_test.cpp
//   build/observability_test.exe
//
// The chain's ORDER is the safety property: "cannot see the eye" must never
// become "driver is asleep". These cases pin every branch, including the two
// that produced real false alarms on hardware (turned head, look-down).

#include <cstdio>

#include "../main/observability.hpp"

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

/// A fully observable upright frame: face, good crop, open eyes, open lids.
ObsInput upright()
{
    ObsInput in;
    in.face = true;
    in.geo_ok = true;
    in.iod_px = 80.0f;
    in.iod_min_px = 40.0f;
    in.nose_mouth = 0.46f;
    in.nm_gate = 0.38f;
    in.nm_ear_band = 0.42f;
    in.ear[0] = 0.30f;
    in.ear[1] = 0.30f;
    in.ear_fresh = true;
    in.ear_closed_max = 0.145f;
    in.ear_open_min = 0.155f;
    in.pose_ok = true;
    in.pose_bad_run = 0;
    in.pose_bad_run_gate = 2;
    in.pitch_deg = 0.0f;
    in.veto_pitch_deg = 12.0f;
    in.q_left = true;
    in.q_right = true;
    in.p_left = 0.05f;
    in.p_right = 0.05f;
    in.disagree_limit = 0.50f;
    in.edge = 0.02f;
    in.closed_p = 0.50f;
    return in;
}

void test_upright_is_observable()
{
    std::printf("test_upright_is_observable\n");
    const ObsDecision d = decide_observability(upright());
    CHECK(d.obs == Obs::Observable);
    CHECK(!d.ear_closure);
    CHECK(!d.pose_hidden);
    CHECK(!d.band_veto);
}

void test_early_gates_take_observation_away()
{
    std::printf("test_early_gates_take_observation_away\n");
    ObsInput in = upright();
    in.warmup = true;
    in.face = false;
    CHECK(decide_observability(in).obs == Obs::Warmup);

    in = upright();
    in.face = false;
    CHECK(decide_observability(in).obs == Obs::FaceLost);

    in = upright();
    in.geo_ok = false;
    CHECK(decide_observability(in).obs == Obs::TooSmall);

    in = upright();
    in.iod_px = 39.0f;
    CHECK(decide_observability(in).obs == Obs::TooSmall);

    // The pure decision only consumes the caller's close latch. Without it a
    // large IOD is still geometrically usable; the latch is what turns the
    // calibrated upper bound into TOO_CLOSE.
    in = upright();
    in.iod_px = 200.0f;
    CHECK(decide_observability(in).obs == Obs::Observable);
    in.too_close = true;
    CHECK(decide_observability(in).obs == Obs::TooClose);
}

void test_too_close_gate()
{
    std::printf("test_too_close_gate\n");

    // The measured 20 cm false-alarm geometry: a large face with shut-looking
    // lids must not become alarm evidence. TOO_CLOSE wins before the eye crop.
    ObsInput in = upright();
    in.iod_px = 140.0f;
    in.too_close = true;
    in.ear[0] = 0.05f;
    in.ear[1] = 0.05f;
    in.p_left = 0.99f;
    in.p_right = 0.99f;
    const ObsDecision d = decide_observability(in);
    CHECK(d.obs == Obs::TooClose);
    CHECK(d.reason == ObsReason::TooClose);
    CHECK(!d.ear_closure);

    // A bad geometry at close range is still close range, not the far-range
    // TOO_SMALL state.
    in = upright();
    in.geo_ok = false;
    in.iod_px = 0.0f;
    in.too_close = true;
    CHECK(decide_observability(in).obs == Obs::TooClose);

    // Hysteresis: enter at 125, stay latched down to 115, release at or below it.
    bool latched = false;
    latched = update_iod_close(latched, 160.0f, 125.0f, 115.0f);
    CHECK(latched);
    latched = update_iod_close(latched, 120.0f, 125.0f, 115.0f);
    CHECK(latched);
    latched = update_iod_close(latched, 115.0f, 125.0f, 115.0f);
    CHECK(!latched);
    latched = update_iod_close(false, 124.0f, 125.0f, 115.0f);
    CHECK(!latched);
    latched = update_iod_close(false, 125.0f, 125.0f, 115.0f);
    CHECK(latched);
    // Zero disables the gate (used by older callers/tests).
    latched = update_iod_close(true, 999.0f, 0.0f, 0.0f);
    CHECK(!latched);
}

void test_deep_dip_needs_shut_lids()
{
    std::printf("test_deep_dip_needs_shut_lids\n");
    // Head down, lids attested shut: the dangerous case stays alarm evidence
    // even though the crop is unusable there. It must also survive a bad crop
    // report and a bad pose - those channels are exactly what a head-down
    // frame breaks, and the landmarks are the substitute.
    ObsInput in = upright();
    in.nose_mouth = 0.30f;
    in.ear[0] = 0.05f;
    in.ear[1] = 0.06f;
    in.q_left = false;
    in.q_right = false;
    in.pose_bad_run = 5;
    const ObsDecision d = decide_observability(in);
    CHECK(d.obs == Obs::Observable);
    CHECK(d.ear_closure);

    // Same dip, lids open: a glance down, never a closure.
    in.ear[0] = 0.28f;
    in.ear[1] = 0.29f;
    const ObsDecision o = decide_observability(in);
    CHECK(o.obs == Obs::EyesHidden);
    CHECK(!o.ear_closure);

    // Same dip, lids open AND the crop open: an awake glance down counts now.
    // Without this, a desk user looking at the screen (chin down ~14 deg in
    // front of a low camera) is hidden for most of the window and the level
    // never leaves UNRELIABLE while they are plainly awake.
    in = upright();
    in.nose_mouth = 0.30f;
    in.ear[0] = 0.28f;
    in.ear[1] = 0.29f;
    in.p_left = 0.02f;
    in.p_right = 0.06f;
    const ObsDecision dip_open = decide_observability(in);
    CHECK(dip_open.obs == Obs::Observable);
    CHECK(dip_open.reason == ObsReason::DipOpen);
    CHECK(!dip_open.ear_closure);

    // The crop reading closed in the same dip with only ONE eye confident is
    // the false-closed look-down artifact: still discarded, and never a
    // closure without the lids.
    in.p_left = 0.10f;
    in.p_right = 0.90f;
    const ObsDecision false_closed = decide_observability(in);
    CHECK(false_closed.obs == Obs::EyesHidden);
    CHECK(false_closed.reason == ObsReason::DipHidden);
    CHECK(!false_closed.ear_closure);

    // A BOTH-eyes strong pair is closure evidence even though the EAR reads
    // "open": PFLD reads 0.18-0.25 on shut lids at the user's working posture,
    // and real closures reached 0.72-0.98 on the weaker eye (2026-12-07). The
    // one-eyed artifact above never does, so the pair separates them. This is
    // the branch that was missing - hiding these frames is why a closure went
    // silent at the normal posture.
    in.p_left = 0.72f;
    in.p_right = 0.94f;
    const ObsDecision crop_closure = decide_observability(in);
    CHECK(crop_closure.obs == Obs::Observable);
    CHECK(crop_closure.reason == ObsReason::DipCropClosure);
    CHECK(!crop_closure.ear_closure);

    // Lids in the deadband attest nothing, but the crop itself reads
    // confidently OPEN. That direction is trustworthy at this pose (the crop
    // fails false-closed, never false-open), so the frame is observation
    // rather than hidden. Before 2026-12-06 the missing EAR confirmation here
    // was enough to hide 621 frames whose crops read p < 0.3.
    in.ear[0] = 0.150f;
    in.ear[1] = 0.150f;
    in.p_left = 0.02f;
    in.p_right = 0.06f;
    const ObsDecision deadband = decide_observability(in);
    CHECK(deadband.obs == Obs::Observable);
    CHECK(deadband.reason == ObsReason::DipOpen);
    CHECK(!deadband.ear_closure);

    // Stale landmarks cannot veto an open crop either: PFLD runs at 2 Hz, so
    // between solves the EAR is stale by design and a desk user would lose
    // most of the head-down frames.
    in = upright();
    in.nose_mouth = 0.30f;
    in.ear[0] = 0.05f;
    in.ear[1] = 0.05f;
    in.ear_fresh = false;
    const ObsDecision stale = decide_observability(in);
    CHECK(stale.obs == Obs::Observable);
    CHECK(!stale.ear_closure);

    // Never measured: freshness must not resurrect the -1 sentinel as a
    // closure, but the open crop still stands on its own.
    in.ear[0] = -1.0f;
    in.ear[1] = -1.0f;
    in.ear_fresh = true; // caller bug: freshness must not resurrect -1
    const ObsDecision never = decide_observability(in);
    CHECK(never.obs == Obs::Observable);
    CHECK(!never.ear_closure);

    // Measured numbers from cal_ear_lookdown.log. EAR is pose-dependent, and
    // only inside the head-down band does the threshold mean anything:
    //   head down, lids SHUT : 0.088-0.137  -> must be closure evidence
    //   head down, lids OPEN : 0.151-0.225  -> must not be
    in = upright();
    in.nose_mouth = 0.30f;
    in.ear[0] = 0.100f;
    in.ear[1] = 0.130f;
    const ObsDecision m = decide_observability(in);
    CHECK(m.obs == Obs::Observable);
    CHECK(m.ear_closure);

    in.ear[0] = 0.135f;
    in.ear[1] = 0.145f; // mean 0.14, just inside the shut window
    CHECK(decide_observability(in).ear_closure);

    in.ear[0] = 0.171f;
    in.ear[1] = 0.231f; // mean 0.201, a head-down glance with the crop open
    const ObsDecision g = decide_observability(in);
    CHECK(g.obs == Obs::Observable);
    CHECK(g.reason == ObsReason::DipOpen);
    CHECK(!g.ear_closure);

    // An upright closure reads 0.14-0.32 (PFLD bias), which is why EAR is not
    // consulted outside the band: nm is normal there and the crop decides.
    in = upright();
    in.ear[0] = 0.180f;
    in.ear[1] = 0.200f;
    CHECK(!decide_observability(in).ear_closure);

    // A strongly asymmetric read (one landmark failed on one eye) is not a
    // two-eye closure: mean 0.25 sits above the threshold.
    in = upright();
    in.nose_mouth = 0.30f;
    in.ear[0] = 0.10f;
    in.ear[1] = 0.40f;
    CHECK(!decide_observability(in).ear_closure);
}

void test_shallow_dip_vetoes_a_false_closed_read()
{
    std::printf("test_shallow_dip_vetoes_a_false_closed_read\n");
    // P0-2c: nm 0.38-0.39 against a 0.44 baseline, an open-eyed glance down
    // that the crop calls closed. On the deployed model that artifact is ONE
    // eye (0.10 / 0.82-0.99, cal_veto_closure3): the weak eye is the witness
    // that this is not a closure, so the frame must contribute nothing.
    ObsInput in = upright();
    in.nose_mouth = 0.39f;
    in.pitch_deg = 15.0f;
    in.p_left = 0.10f;
    in.p_right = 0.95f;
    const ObsDecision d = decide_observability(in);
    CHECK(d.obs == Obs::EyesHidden);
    CHECK(d.band_veto);
    CHECK(!d.ear_closure);

    // A BOTH-eyes strong pair in the same band is now closure evidence. This is
    // a deliberate trade: with PFLD reading 0.18-0.25 on shut lids at the
    // user's posture, a real closure and a sustained down-gaze are not
    // separable frame by frame, and the pair is the only signal that has ever
    // separated them on this rig. The monitor still requires a sustained
    // smoothed closure plus a two-eye witness before it alarms. Chosen over
    // missing a real closure (2026-12-07).
    in.p_left = 0.95f;
    in.p_right = 0.97f;
    const ObsDecision both = decide_observability(in);
    CHECK(both.obs == Obs::Observable);
    CHECK(!both.band_veto);
    CHECK(!both.ear_closure);

    // An upright head with the same crops is a genuine closure, not a gaze
    // artifact: below the veto pitch nothing may be discarded. This is the
    // case that a bare EAR threshold would have suppressed (upright closures
    // read EAR 0.14-0.32, i.e. often "open" by the band's numbers).
    in.pitch_deg = 5.0f;
    const ObsDecision u = decide_observability(in);
    CHECK(u.obs == Obs::Observable);
    CHECK(!u.band_veto);

    // A merely closed read (p 0.60 on both) is still a PERCLOS sample, so the
    // same contradiction must reject it.
    in.pitch_deg = 15.0f;
    in.p_left = 0.60f;
    in.p_right = 0.62f;
    CHECK(decide_observability(in).band_veto);

    // The monitor counts an average over closed_p, so the veto must too: one
    // eye at 0.20 with the other at 0.90 averages 0.55 and would be a closed
    // sample.
    in.p_left = 0.20f;
    in.p_right = 0.90f;
    CHECK(decide_observability(in).band_veto);

    // Below the monitor's closed_p the frame would not be a closed sample at
    // all: leave it observable rather than pretending it was hidden.
    in.p_left = 0.30f;
    in.p_right = 0.20f;
    const ObsDecision w = decide_observability(in);
    CHECK(w.obs == Obs::Observable);
    CHECK(!w.band_veto);

    // Lids shut in the same shallow dip: this is a real closure and must be
    // counted as such - the lids, not the crop, are the evidence when the head
    // is tilted down (LidClosure).
    in = upright();
    in.nose_mouth = 0.39f;
    in.pitch_deg = 15.0f;
    in.p_left = 0.95f;
    in.p_right = 0.95f;
    in.ear[0] = 0.05f;
    in.ear[1] = 0.05f;
    const ObsDecision c = decide_observability(in);
    CHECK(c.obs == Obs::Observable);
    CHECK(!c.band_veto);
    CHECK(c.ear_closure);
    CHECK(c.reason == ObsReason::LidClosure);

    // Stale landmarks cannot veto a closed read.
    in = upright();
    in.nose_mouth = 0.39f;
    in.pitch_deg = 15.0f;
    in.p_left = 0.95f;
    in.p_right = 0.95f;
    in.ear_fresh = false;
    CHECK(!decide_observability(in).band_veto);

    // Above the band the crop is trusted again: eyes shut means Observable.
    in = upright();
    in.nose_mouth = 0.43f;
    in.pitch_deg = 15.0f;
    in.p_left = 0.95f;
    in.p_right = 0.95f;
    const ObsDecision h = decide_observability(in);
    CHECK(h.obs == Obs::Observable);
    CHECK(!h.band_veto);
}

void test_gate_boundaries()
{
    std::printf("test_gate_boundaries\n");
    // The deep gate is strict: exactly at the line the lid branch still takes
    // over, but as LidClosure rather than DipClosure.
    ObsInput in = upright();
    in.nose_mouth = 0.38f;
    in.ear[0] = 0.05f;
    in.ear[1] = 0.05f;
    in.p_left = 0.95f;
    in.p_right = 0.95f;
    const ObsDecision d = decide_observability(in);
    CHECK(d.obs == Obs::Observable);
    CHECK(d.ear_closure);
    CHECK(d.reason == ObsReason::LidClosure);

    // Just below it the definite-dip branch owns the closer semantics.
    in.nose_mouth = 0.379f;
    const ObsDecision e = decide_observability(in);
    CHECK(e.ear_closure);
    CHECK(e.reason == ObsReason::DipClosure);
}

void test_pose_crop_and_disagreement_gates()
{
    std::printf("test_pose_crop_and_disagreement_gates\n");
    // A bad pose hides a crop that is not confidently open ...
    ObsInput in = upright();
    in.p_left = 0.55f;
    in.p_right = 0.55f;
    in.pose_bad_run = 2;
    const ObsDecision p = decide_observability(in);
    CHECK(p.obs == Obs::EyesHidden);
    CHECK(p.pose_hidden);

    // ... but a confident OPEN crop is a direct measurement and outranks the
    // pose proxy. Hiding it was the 2026-12-06 failure: both eyes p < 0.3 yet
    // pose_bad_run >= 2 turned the frame into EYES_HIDDEN.
    in = upright();
    in.pose_bad_run = 2;
    const ObsDecision po = decide_observability(in);
    CHECK(po.obs == Obs::Observable);
    CHECK(!po.pose_hidden);

    in = upright();
    in.pose_bad_run = 1; // debounce: one bad solve is not a turned head
    CHECK(decide_observability(in).obs == Obs::Observable);

    // One unusable crop is not a blind frame: the other eye is a measurement.
    // (This gate used to discard the frame, which is what kept coverage below
    // the 0.50 gate on 2026-12-06 while both eyes were open.)
    in = upright();
    in.q_left = false;
    in.p_left = -1.0f;
    CHECK(decide_observability(in).obs == Obs::Observable);

    in = upright();
    in.q_right = false;
    in.p_right = -1.0f;
    CHECK(decide_observability(in).obs == Obs::Observable);

    // Both crops unusable is still blind.
    in = upright();
    in.q_left = false;
    in.q_right = false;
    in.p_left = -1.0f;
    in.p_right = -1.0f;
    CHECK(decide_observability(in).obs == Obs::EyesHidden);

    // A winking driver is a bad crop, not evidence (P0-2a history).
    in = upright();
    in.p_left = 0.97f;
    in.p_right = 0.03f;
    CHECK(decide_observability(in).obs == Obs::EyesHidden);

    // Both crops hedging around 0.5 is no call.
    in = upright();
    in.p_left = 0.49f;
    in.p_right = 0.49f;
    CHECK(decide_observability(in).obs == Obs::EyesHidden);
}

void test_every_branch_reports_why()
{
    std::printf("test_every_branch_reports_why\n");
    // The verdict alone was not debuggable on hardware: 26 EYES_HIDDEN rows
    // with ph=0 bv=0 could not be attributed. Each branch must name itself.
    ObsInput in = upright();
    in.warmup = true;
    CHECK(decide_observability(in).reason == ObsReason::Warmup);

    in = upright();
    in.face = false;
    CHECK(decide_observability(in).reason == ObsReason::FaceLost);

    in = upright();
    in.geo_ok = false;
    CHECK(decide_observability(in).reason == ObsReason::TooSmall);

    in = upright();
    in.too_close = true;
    CHECK(decide_observability(in).reason == ObsReason::TooClose);

    in = upright();
    in.nose_mouth = 0.30f;
    in.ear[0] = 0.05f;
    in.ear[1] = 0.06f;
    CHECK(decide_observability(in).reason == ObsReason::DipClosure);

    in = upright();
    in.nose_mouth = 0.30f;
    in.ear[0] = 0.28f;
    in.ear[1] = 0.29f;
    CHECK(decide_observability(in).reason == ObsReason::DipOpen);

    // Same pose and lids: one confident eye and one open is the measured
    // look-down artifact, still discarded.
    in.p_left = 0.10f;
    in.p_right = 0.90f;
    CHECK(decide_observability(in).reason == ObsReason::DipHidden);

    // Both eyes strong: closure evidence at the same pose and lids.
    in.p_left = 0.90f;
    in.p_right = 0.92f;
    CHECK(decide_observability(in).reason == ObsReason::DipCropClosure);

    in = upright();
    in.nose_mouth = 0.39f;
    in.pitch_deg = 15.0f;
    in.p_left = 0.10f;
    in.p_right = 0.95f;
    CHECK(decide_observability(in).reason == ObsReason::BandVeto);

    // Lids shut outside the definite dip: closure evidence even when the crops
    // are asymmetric (measured 0.996 / 0.245 during one real closure).
    in = upright();
    in.nose_mouth = 0.43f;
    in.ear[0] = 0.100f;
    in.ear[1] = 0.130f;
    in.p_left = 0.95f;
    in.p_right = 0.30f;
    const ObsDecision lc = decide_observability(in);
    CHECK(lc.reason == ObsReason::LidClosure);
    CHECK(lc.obs == Obs::Observable);
    CHECK(lc.ear_closure);

    // Shut lids but the crop clearly says OPEN: contradictory, not wakefulness.
    in.p_left = 0.05f;
    in.p_right = 0.10f;
    const ObsDecision lx = decide_observability(in);
    CHECK(lx.reason == ObsReason::LidConflict);
    CHECK(lx.obs == Obs::EyesHidden);
    CHECK(!lx.ear_closure);

    in = upright();
    in.p_left = 0.55f;
    in.p_right = 0.55f;
    in.pose_bad_run = 2;
    CHECK(decide_observability(in).reason == ObsReason::PoseHidden);

    in = upright();
    in.q_left = false;
    in.q_right = false;
    in.p_left = -1.0f;
    in.p_right = -1.0f;
    CHECK(decide_observability(in).reason == ObsReason::EyeQuality);

    in = upright();
    in.p_left = 0.05f;
    in.p_right = 0.95f;
    CHECK(decide_observability(in).reason == ObsReason::Disagree);

    in = upright();
    in.p_left = 0.49f;
    in.p_right = 0.51f;
    CHECK(decide_observability(in).reason == ObsReason::NoCall);

    CHECK(decide_observability(upright()).reason == ObsReason::Observable);
}

void test_one_eye_is_enough()
{
    std::printf("test_one_eye_is_enough\n");
    // The 2026-12-06 session on this rig: the left crop failed the pixel gate
    // on 39 % of face frames while the right read 0.03 (wide open). Those
    // frames are evidence; discarding them is what made coverage stall at
    // 0.42 and the level sit at UNRELIABLE.
    ObsInput in = upright();
    in.q_left = false;
    in.p_left = -1.0f;
    in.p_right = 0.03f;
    const ObsDecision open = decide_observability(in);
    CHECK(open.obs == Obs::Observable);
    CHECK(open.reason == ObsReason::Observable);

    // A closure on the one usable eye is still a sample. The monitor must see
    // it to reach PERCLOS; two-eye agreement is impossible without a second
    // crop.
    in.p_right = 0.93f;
    CHECK(decide_observability(in).obs == Obs::Observable);

    // A hedged reading on the only usable eye is no call.
    in.p_right = 0.50f;
    const ObsDecision hedge = decide_observability(in);
    CHECK(hedge.obs == Obs::EyesHidden);
    CHECK(hedge.reason == ObsReason::NoCall);

    // A crop that claims usable but carries no probability is not a reading.
    in = upright();
    in.p_left = -1.0f;
    in.p_right = -1.0f;
    CHECK(decide_observability(in).obs == Obs::EyesHidden);

    // Both usable and opposite is the P0-2a false-alarm shape: still no.
    in = upright();
    in.p_left = 0.97f;
    in.p_right = 0.03f;
    CHECK(decide_observability(in).reason == ObsReason::Disagree);

    // Shut lids with one unusable crop: the usable crop agrees with the lids,
    // so this is closure evidence - not the old sentinel-diluted "conflict".
    in = upright();
    in.nose_mouth = 0.43f;
    in.ear[0] = 0.10f;
    in.ear[1] = 0.13f;
    in.q_left = false;
    in.p_left = -1.0f;
    in.p_right = 0.93f;
    const ObsDecision lid = decide_observability(in);
    CHECK(lid.reason == ObsReason::LidClosure);
    CHECK(lid.ear_closure);

    // The same shut lids with the usable crop reading OPEN stay a conflict,
    // not wakefulness.
    in.p_right = 0.05f;
    const ObsDecision conflict = decide_observability(in);
    CHECK(conflict.reason == ObsReason::LidConflict);
    CHECK(conflict.obs == Obs::EyesHidden);

    // The -1 sentinel must not vote in the mean.
    CHECK(std::fabs(mean_valid_p(-1.0f, 0.90f) - 0.90f) < 1e-6f);
    CHECK(std::fabs(mean_valid_p(0.20f, 0.80f) - 0.50f) < 1e-6f);
    CHECK(mean_valid_p(-1.0f, -1.0f) < 0.0f);
}

void test_closure_evidence_grade()
{
    std::printf("test_closure_evidence_grade\n");
    // The flag itself, from the same measured windows as the EAR test.
    ObsInput in = upright();
    in.nose_mouth = 0.30f;
    in.ear[0] = 0.100f;
    in.ear[1] = 0.130f;
    CHECK(decide_observability(in).ear_shut);
    in.ear[0] = 0.171f;
    in.ear[1] = 0.231f;
    CHECK(!decide_observability(in).ear_shut);
    // Measured case that lost a real closure on 2026-11-24: head down 27.6 deg,
    // both crops 0.997/0.999, lids attested shut (EAR 0.133). The old 25 deg
    // frontal limit reset the strong run; with shut lids it must pass.
    CHECK(closure_evidence_grade(true, -7.0f, 27.6f, 3.0f, 20.0f, 15.0f,
                                 25.0f, 35.0f, true));
    // Same pose with the lids NOT attested shut: the down-gaze artifact path,
    // so the original 25 deg limit still applies.
    CHECK(!closure_evidence_grade(true, -7.0f, 27.6f, 3.0f, 20.0f, 15.0f,
                                  25.0f, 35.0f, false));
    // A turned head is the P0-2b false-alarm geometry: shut lids do not excuse
    // a yaw beyond the limit.
    CHECK(!closure_evidence_grade(true, 27.0f, 5.0f, 3.0f, 20.0f, 15.0f,
                                  25.0f, 35.0f, true));
    // Nor a roll, nor a pitch beyond even the visible limit.
    CHECK(!closure_evidence_grade(true, 0.0f, 5.0f, 20.0f, 20.0f, 15.0f,
                                  25.0f, 35.0f, true));
    CHECK(!closure_evidence_grade(true, 0.0f, 40.0f, 0.0f, 20.0f, 15.0f,
                                  25.0f, 35.0f, true));
    // No pose solution is not evidence-grade, shut lids or not.
    CHECK(!closure_evidence_grade(false, 0.0f, 0.0f, 0.0f, 20.0f, 15.0f,
                                  25.0f, 35.0f, true));
    // An ordinary frontal frame passes either way.
    CHECK(closure_evidence_grade(true, 5.0f, 8.0f, 2.0f, 20.0f, 15.0f,
                                 25.0f, 35.0f, false));
}

} // namespace

int main()
{
    test_upright_is_observable();
    test_early_gates_take_observation_away();
    test_too_close_gate();
    test_deep_dip_needs_shut_lids();
    test_shallow_dip_vetoes_a_false_closed_read();
    test_gate_boundaries();
    test_pose_crop_and_disagreement_gates();
    test_every_branch_reports_why();
    test_one_eye_is_enough();
    test_closure_evidence_grade();

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
