// ============================================================================
// Driver drowsiness detection - bring-up firmware (milestone 2)
//
// Proves the whole on-device path end to end:
//   OV5640 VGA JPEG -> decode -> MSR face detect -> MNP 5 keypoints
//   -> eye crops -> OCEC P(closed) -> observability state -> PERCLOS
//   -> buzzer + RGB LED (hold / release / acknowledge)
//   -> PFLD-68 landmarks at 2 Hz -> MAR -> yawn count
//
// The modules that decide whether a signal is real have no ESP-IDF
// dependency, so they are unit-tested on the host:
//   drowsiness.cpp  observability + PERCLOS + level    (monitor_test.cpp)
//   alarm.cpp       hold / release / ack / buzz pattern (alarm_test.cpp)
//   yawn.cpp        MAR duration / hysteresis / refrac. (yawn_test.cpp)
// The network protocols are milestone 3.
// ============================================================================

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <algorithm>

#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include "alarm.hpp"
#include "board_pins.hpp"
#include "camera.hpp"
#include "drowsiness.hpp"
#include "eye_quality.hpp"
#include "eye_state.hpp"
#include "face_detector.hpp"
#include "http_api.hpp"
#include "landmark.hpp"
#include "mqtt_sink.hpp"
#include "net.hpp"
#include "nod.hpp"
#include "observability.hpp"
#include "peer.hpp"
#include "pnp.hpp"
#include "reporter.hpp"
#include "tcp_link.hpp"
#include "udp_sink.hpp"
#include "unverified.hpp"
#include "yawn.hpp"

static const char *TAG = "app";

namespace {

// Below this the 32x32 patch is an upsampled blur even if geometry is sane.
// (landmarks_to_eyes already rejects anything under 20 px.)
constexpr float IOD_MIN_PX = 40.0f;
// The FOV analysis says >= 55 px IOD keeps the eye box at native resolution.
constexpr float IOD_TARGET_PX = 55.0f;
// Upper bound for the calibrated working range. On this rig the seated
// Bench measurement (2026-11-30): the 50-60 cm point read 93-116 px bare and
// 88-113 px with glasses; ~20 cm read 125-165 px. The 2026-11-27 false
// MICROSLEEP was recorded at ~20 cm / 140 px with the eyes open. Enter at 125
// and release at 115: the working 50-60 cm point stays observable, while the
// 20 cm geometry cannot feed PERCLOS or the microsleep run. An earlier 100/90
// pair blocked the real 50 cm point and was rejected by this measurement.
// This is a range guard, not a fix to the eye classifier: a real closure
// outside the working range is deliberately not alarmed.
constexpr float IOD_MAX_PX = 125.0f;
constexpr float IOD_MAX_EXIT_PX = 115.0f;
constexpr int WARMUP_FRAMES = 5;

// Eye-aperture visibility limits. Past these angles the lids cover the iris as
// seen from the lens, so a wide-open eye is a dark slit: "cannot see the eye",
// which by requirement must never be turned into "asleep".
//
// Measured on the real setup: with the board lying on the desk, the camera sits
// ~20 cm below eye level and looks up, the head is pitched back ~27 degrees and
// the eyes are downcast towards the screen. OCEC then reported closed on ~70 %
// of frames for a minute while the subject was awake, and PERCLOS reached 0.70.
// The classifier was right about the pixels; the eyes simply were not facing
// the lens. The fix is to stop counting those frames as observation, and to
// report the pose so the operator can raise the camera.
//
// Known limit, measured, not assumed: the six-point PnP is accurate inside
// +-15 deg (sweep: mean error <= 0.3 deg) and degrades beyond it - at +20 deg
// applied it reads 15.0 with sd 8.2, at -20 deg it reads +45. So this gate is a
// *partial* mitigation, not a guarantee: at extreme pose roughly a third to all
// of the frames are flagged, which is what keeps a fully-slept head from
// counting as observation, but it cannot be sold as "any bad pose is caught".
// A better estimator (more points, a model fitted to this subject) is the real
// fix; see docs/architecture.md.
//
// Why the limit is 35/-40 deg and not 20/35: absolute pitch from a generic face
// model carries the *mounting* angle, so a board on a desk with a laptop below
// it sits at 21-26 deg before the subject moves at all. At 20 deg that everyday
// pose was declared unobservable and coverage never rose above 0.22 (flick1.log),
// even on frames whose eye crops were good (mean 69-150, band dip 0.13-0.38).
// The crop gate below is the evidence that the eye can actually be read - it is
// measured on this frame's pixels - so the pose gate must only refuse poses so
// extreme that the eyelids are physically out of view. It is a coarse net at
// that size (the solver under-reads at +20 deg), which is why it is never the
// thing that decides "observable": it can only take observation away.
//
// 2026-11-24: briefly lowered to 10 and reverted the same day. With the lens
// below eye level, "looking straight at the camera" IS a mild chin-down and
// PnP read p50 8.8 / max 15.6 deg on a probe where the driver faced the lens
// - the 10 deg gate hid a large share of legitimate frames and coverage never
// reached 0.60, so the level stayed UNRELIABLE and the detector could not
// alarm at all. The head-down decision now belongs to the adaptive nm gate
// (EYE_NM_DIP_DELTA) plus the EAR lid check (EAR_CLOSED_MAX), which do not
// depend on the solver's absolute pitch.
constexpr float EYE_VISIBLE_PITCH_DEG = 35.0f;
// Was 40: measured on hardware (P0-2b), at yaw 25-31 deg BOTH foreshortened
// eye crops read "closed" at p >= 0.85 on open eyes - well inside the old
// limit, and enough to build a false microsleep. 25 sits just above the
// failure and ~12 deg above the subject's natural straight-head range
// (|yaw| <= 12.7 over a 10 min open-eyed session).
constexpr float EYE_VISIBLE_YAW_DEG = 25.0f;

// The microsleep fast path needs evidence, not just an observation: the eye
// aperture must actually face the lens. Measured separation on this rig -
// genuine 9 s closure: |yaw| <= 12.3, roll <= 2.9, |pitch| <= 4.1; open-eyed
// straight-head session: |yaw| <= 12.7, roll <= 6.8; the turned-head false
// alarm: yaw 25.2-31.2.
//
// PITCH IS NOT A DISCRIMINATOR HERE. The look-down that produced the false
// alarm read 9.9-18.2 deg while the same driver facing the lens away from a
// low-mounted camera read p50 8.8 / p90 13.2 / max 15.6 deg - the ranges
// OVERLAP, so any threshold that blocks the dip also blocks the benign pose.
// A 10 deg gate was tried and did exactly that: the strong run resets on
// every non-frontal frame, so a genuine 9 s closure in the user's real
// seating could never reach microsleep_ms while PERCLOS (0.15 over 60 s)
// sat right at its threshold - a silent miss in the posture that matters.
//
// The head-down decision belongs to the adaptive nm gate plus the EAR lid
// check, which do not use absolute pitch. Pitch stays wide enough that a
// real drop is never excluded by the pose channel; at 25 deg the whole
// benign distribution (max 15.6) is inside with margin, and a head-down
// frame is either hidden by nm or carries ear_closure. Roll stays wide so a
// slumped shoulder is never excluded.
constexpr float EYE_FRONTAL_YAW_DEG = 20.0f;
constexpr float EYE_FRONTAL_PITCH_DEG = 25.0f;
constexpr float EYE_FRONTAL_ROLL_DEG = 15.0f;

// Head-down gate, in the MNP 5-keypoint geometry: nose_mouth = vertical
// nose-to-mouth distance / IOD, computed EVERY frame (unlike the 2 Hz PnP
// pose). Tipping the head down tucks the mouth toward the nose in projection
// and nm shrinks.
//
// An ABSOLUTE threshold was tried first and was wrong: the same driver with
// the same board measured nm p50 0.47 in one seating and 0.39 in another
// after only the chair changed, and with the lens below eye level "looking
// straight at the camera" is itself a mild chin-down (measured nod p50 8.8
// deg, nm 0.31-0.46) that overlaps the dip range. The gate is therefore
// RELATIVE to this session: the ring below keeps nm from recent open-eyed,
// frontal-pose frames - the classifier reads the aperture open there, so the
// pose is readable and nm is this seating's baseline - and the gate fires
// EYE_NM_DIP_DELTA below the running median. Measured dip delta: 0.44 ->
// 0.30-0.39 in one session. Until the ring has enough samples the gate sits
// at a conservative absolute floor. A yawn only RAISES nm (jaw drops), so it
// cannot trip the gate; at 30 deg yaw the keypoints degrade and nm reads
// garbage-high, which the yaw gates cover.
constexpr float EYE_NM_DIP_DELTA = 0.06f;
// Shallow band for the crop-veto. The veto needs THREE things to agree:
// nm below this session's baseline, lid geometry attesting OPEN eyes, and a
// head clearly tilted down. Each alone is ambiguous - an upright genuine
// closure reads EAR 0.14-0.32 and an ordinary glance reads 0.15-0.23, so EAR
// may only arbitrate where the pose says the head is down, and only where the
// head-down reading has been measured (0.088-0.137 shut vs 0.151-0.225 open).
// Measured on 2026-11-24: upright/benign |pitch| <= 9.1, the look-down phases
// 12-24 deg, so 12 separates them; the band reaches the baseline because the
// pitch test carries the safety that the nm delta alone could not.
constexpr float EYE_NM_EAR_DELTA = 0.0f;
constexpr float EYE_VETO_PITCH_DEG = 12.0f;
constexpr float EYE_NM_FLOOR = 0.28f;
constexpr int EYE_NM_RING = 64;
constexpr int EYE_NM_MIN_SAMPLES = 16;
// A held pose older than this no longer describes the current frame; the
// baseline sampler must not use it (a dead PFLD would otherwise keep sampling
// with the last upright angles through an unsampled head-down).
constexpr int POSE_STALE_MS = 1500;
// A permanent forward slouch drops nm for the whole session. If the gate keeps
// hiding frames whose lids are attested OPEN for this long, the posture - not a
// glance - has changed, and the ring is re-seeded. Shut lids never reach this
// path: they are Observable via ear_closure, so a real closure can never
// re-seed the baseline and disarm the gate.
constexpr uint32_t EYE_NM_REBASE_MS = 20000;
// The unverified timer starts when the head is down and the eyes cannot be
// measured. It needs a margin below the median because upright nm noise is
// about +/-0.04 (measured 0.33-0.41 around a 0.37 median), and a timer that
// starts on every noisy upright frame would turn an unrelated crop failure
// into an UNVERIFIED alarm. Half the dip delta keeps ordinary glances in and
// still requires the head to be below this session's own seating.
constexpr float EYE_NM_UNV_DELTA = 0.03f;
// Pitch limits for the unverified timer. Chin-to-chest is POSITIVE in this PnP
// frame (reporter.hpp). 15 deg starts counting; 20 deg arms the face-lost
// grace, so a moderate look-down cannot make a later look-away look like a
// slump. Measured 2026-11-24: upright/benign <= 9.1 deg, the slump 30.7 deg.
constexpr float EYE_HEAD_DOWN_PITCH_DEG = 15.0f;
constexpr float EYE_DIP_PITCH_DEG = 20.0f;

// In the head-down band (nm below the calibrated baseline) the grayscale crop
// cannot tell "glancing down, lids open" from "head dropped, lids shut" - both
// read closed. EAR from the 68-point landmarks can: the lid aperture keeps its
// height under any gaze and collapses on a closure. Below EAR_CLOSED_MAX the
// lids count as shut and the frame stays alarm evidence; above it (or with no
// fresh landmarks) the frame is unobservable and stays silent.
//
// FITTED on cal_ear_lookdown.log (2026-11-24, one subject): EAR is NOT
// comparable across head poses on this rig. With the head upright a genuine
// closure reads mean 0.14-0.32 (PFLD biases shut lids high), but with the head
// DOWN it reads 0.088-0.137, while a head-down GLANCE with open lids reads
// 0.151-0.225. Those two windows do not overlap, so inside the head-down band
// a threshold separates them:
//   down, lids shut  : 0.088 0.095 0.109 0.113 0.117 0.121 0.124 0.126 0.127
//                      0.127 0.131 0.135 0.137            (max 0.137)
//   down, lids open  : 0.151 0.157 0.161 0.163 0.170 ... 0.221 0.225 (min 0.151)
// 0.145 sits in that gap. It is deliberately NOT usable outside the band: an
// upright closure (0.18) would be misread as open, which is why the EAR branch
// only runs below the nm gate and the shallow band is bounded.
// (The earlier 0.13-from-literature value caught 0/17 upright closures; this
// value is measured, not borrowed.)
constexpr float EAR_CLOSED_MAX = 0.145f;
// Attested OPEN inside the head-down band: at the measured glance minimum
// (0.151) with a small margin below it. Used only to reject a closed crop read
// whose lids the landmarks call open, never to claim a closure.
constexpr float EAR_OPEN_MIN = 0.155f;

// Both usable crops at or above this is a strong two-eye closure, admitted by
// the gate even when the EAR reads "open" in the head-down band. Measured on
// this rig (2026-12-07): during real closures the weaker eye stayed at
// 0.72-0.87, while the open-eyed look-down artifact measured 0.10 on the
// weaker eye (cal_veto_closure3). PFLD's EAR reads 0.18-0.25 with the lids
// closed at this posture, i.e. above EAR_OPEN_MIN, so it cannot arbitrate.
// 0.65 keeps the "merely closed" 0.60/0.62 read out of the closure path.
constexpr float STRONG_PAIR_MIN_P = 0.65f;
// Landmarks land every ~500 ms; older than this the held EAR no longer
// describes this frame's lids.
constexpr int EAR_STALE_MS = 1200;

// PFLD runs at 2 Hz, so one bad solve would blank half a second of observation
// (and a random bad solve was doing exactly that). Gate only after two
// consecutive out-of-range solves, i.e. after ~1 s of a genuinely held pose.
constexpr int POSE_BAD_RUN_GATE = 2;

// How far apart the two eye probabilities may be before the frame is treated as
// unreadable. See eyes_disagree() in drowsiness.hpp: one bad crop must not be
// averaged with a good one into "half closed".
constexpr float EYE_DISAGREE_LIMIT = 0.50f;

// AEC target offset (see cam::Config::ae_level). Leave it at the sensor default.
//
// It was +3 (target 85/255 instead of 55/255) while the only way to brighten a
// backlit eye was to move the whole-frame meter. That worked in a dim room but
// overexposed a bright one: ae5.log read eye means 131-155 with crop contrast
// down to 14 and the eye valley at 0.10, i.e. one step from a NoValley reject,
// and the wall behind was pinned at 255 with the AEC stuck at its 885 ceiling.
// The eye is now metered directly (FACE_AE below), so the whole-frame meter is
// free to be honest again: a bright room gets a short exposure, a dim one pins
// at 885 and the eye loop lifts from there.
constexpr int CAM_AE_LEVEL = 0;

// Sensor frame length. The AEC cannot integrate longer than one frame, so VTS
// was stretched x3 to hand it 3x the integration time for a backlit face.
//
// Measured, twice on the bench: it does not. With the AEC ceiling also lifted
// to VTS-8 (camera.cpp), the sensor still chose 885 lines - 8.1 mains periods,
// the same *time* as at VTS 984 - while the frame time went 90 -> 203..270 ms,
// i.e. 11 fps -> 3.7..4.9 fps. Two exposure sweeps (80/120/160/200/240 ms) then
// showed why more time is worthless here: at 60 ms the frame is already clipped
// at p99 254, and raising exposure only drives the lit eye to 227 (contrast 7)
// and the shadowed one from black to flat grey (contrast 11 -> 5). The room is
// backlit, not underexposed, and the missing light is behind the subject.
//
// So the only thing x3 bought was a 3x slower blink sampler - 100-300 ms
// blinks against a 270 ms frame is a coin toss - on top of the ~1.5 s close.
// 1 it is; the face-AE controller still owns brightness after warmup, and the
// AEC ceiling at VTS 984 (976) still leaves ~80 ms, near what it already picks.
constexpr int CAM_VTS_SCALE = 1;

// Face-targeted exposure. The sensor's own AEC meters the whole frame, so the
// lit wall behind the subject sets the exposure and the eyes can sit 2-3 stops
// down (vts1.log: wall p99 254, darker eye patch mean 16/255, rejected as 'd').
// Once a face is found the loop takes AEC/AGC over and meters the eyes instead.
// The headroom it works in is whatever the frame length allows (see CAM_VTS_SCALE)
// - and the sweeps showed that is a limit of the *subject's* lighting, not of
// the sensor.
//
// The loop acts on *which test failed*, not on distance to a target. That
// distinction cost a session to learn: chasing a fixed eye mean, it climbed
// 891 -> 1204 -> 1625 while the frame mean was already 132, i.e. exposure was
// never the problem - one crop had slipped onto the brow. The rules that come
// out of it:
//   * only a crop that is *dark by the gate's own threshold* is worth more
//     light, and only when both eyes agree that it is dark;
//   * a crop with no eye band left *while it is bright* is over-exposed, and
//     that is a different failure from the same gate code on a dim face. The
//     crop mean is what separates them (see FACE_AE_WASH_MEAN);
//   * a face lit unevenly cannot be fixed by exposure at all - a shadow scales
//     with the lens - so if the two eyes differ in brightness by more than
//     1.6x the loop holds and lets the crop trimming do its work.
//
// This cannot create a false alarm: if the eyes stay unreadable the crop gate
// reports EyesHidden, and no exposure value can turn "cannot see the eyes" into
// "eyes are closed".
// Baseline reset (2026-11-21): OFF. The loop was switched off to put the camera
// back on the OV5640's documented behaviour - the sensor's own AEC/AGC and AWB
// running continuously, as after a power-on - instead of metering the eye crop
// and handing exposure back when a face is lost.
//
// Why: op6 (the build before this one) alternated aec 872 <-> 654 twice in ten
// seconds, whole-frame mean 178 <-> 103, and the AWB was compensating on frames
// whose exposure changed underneath it. That is the pulsing, and the green/blue
// blotches in the dark half of it. Incremental patches had been stacked on the
// loop for a dozen captures, so the baseline is the sensor's default and every
// future change is measured against it, not against the stack.
//
// Restoring it is this one line; the loop below, its thresholds and its
// no-face recovery are untouched.
constexpr bool FACE_AE = false;
/// The eye-crop mean the loop aims at when it has to move, 0..255. It is not a
/// target with a deadband around it: inside [MIN, MAX] the loop does nothing at
/// all, so a readable face never sees the exposure move.
constexpr float FACE_AE_GOAL = 90.0f;
constexpr float FACE_AE_MIN = 45.0f; ///< dimmer eye below this: too dark to classify
/// Brighter eye above this: its detail is already compressing. 170 was too high:
/// ae5/ae9 showed an eye at mean 155 whose contrast had fallen 21 -> 14 and whose
/// valley was down to 0.10, i.e. the crop had lost the eye long before the crop
/// mean reached anything called "clipping" (the frame was at p99 254 the whole
/// time and the sensor was still at aec 885). 140 was still too high: op5 (a room
/// that brightened while the sensor sat at its 872-line maximum) had an open eye
/// at crop mean 136-139 / contrast 15-17 read as p = 0.81-0.98, while the same
/// eye at 127 / 21 read p = 0.02. 128 makes the loop cut exposure before the crop
/// gate has to refuse the eye as unobservable.
constexpr float FACE_AE_MAX = 128.0f;
constexpr uint32_t FACE_AE_PERIOD_MS = 600;
/// Wait this long after writing an exposure before trusting a crop mean again:
/// the measured mean belongs to the previous exposure, and stepping on a stale
/// value is what made the first version hunt (see the block in app_main).
constexpr uint32_t FACE_AE_SETTLE_MS = 350;

// One-shot bring-up dump: at this frame (1-based) the 32x32 luma patch OCEC is
// fed for each eye is printed as base64, together with both boxes and their
// statistics, so the host can check alignment and exposure instead of guessing
// why a classifier said "closed". 0 disables it.
//
// Exposure sweep (bring-up, off by default). Drives exposure by hand in whole
// mains periods, deliberately past the AEC's own ceiling, to answer "would more
// light reach the eye?". Both sweeps answered no: 160 ms turned the lit eye into
// p(closed)=0.83 on an *open* eye and 214 ms clipped both crops, because the
// frame was already at p99 254 at 81 ms. Kept because it is the only way to
// re-ask that question on different hardware or with IR fitted.
constexpr int AE_SWEEP = 0;
constexpr uint32_t AE_SWEEP_AT = 12000;      ///< after warmup and settling
constexpr uint32_t AE_SWEEP_STEP_MS = 3000;  ///< per step, ~3 log lines each
constexpr int AE_SWEEP_STEPS = 6;
/// Multiples of one mains period: ~80, 120, 160, 200, 240, then back to ~80 ms
/// to show that the eye recovers - the last step is the control.
constexpr int AE_SWEEP_MULT[AE_SWEEP_STEPS] = {8, 12, 16, 20, 24, 8};

constexpr int EYE_DUMP_FRAME = 0;
constexpr int EYE_PATCH = 32;

// Diagnostic for the "open eye read as closed" question: print the exact two
// 32x32 int8 tensors OCEC consumed, periodically, with no JPEG. A 2 KB patch is
// ~0.25 s on the 115200 console, while a 15 KB JPEG is ~20 s and would stall the
// loop it is meant to explain. Off by default; turned on only for one capture.
// Off for the baseline run: it blocks the frame loop for ~0.25 s per dump and
// that is exactly the kind of stall this baseline is trying to exclude.
constexpr int PATCH_DUMP = 0;
constexpr uint32_t PATCH_DUMP_FROM_MS = 8000;
constexpr uint32_t PATCH_DUMP_TO_MS = 38000;
constexpr uint32_t PATCH_DUMP_MS = 5000;

// Per-frame eye-path trace. The 1 Hz line samples one frame in five, which is
// exactly how a 1 s false "closed" run between two open samples stayed
// invisible. Off by default; on for one capture. Off for the baseline run, so
// the console cannot cost frame time while the camera is being judged.
constexpr int FRAME_TRACE = 0;

// One-shot dump of the 160x120 image MSR actually received, as base64 grey.
// On real hardware the detector reported 0 candidates on a centred, evenly lit,
// in-focus face whose JPEG looked perfect; the model input is the only part of
// that chain nobody had looked at, so print it once. 0 disables it.
constexpr int MSRIN_DUMP_FRAME = 0;
constexpr int MSR_IN_W = 160;
constexpr int MSR_IN_H = 120;

// Bring-up JPEG/luma shots: LOSTSHOT (a JPEG on face loss), FRAMESHOT (periodic)
// and FLICK (per-frame luma for 6 s). A base64 JPEG is ~27 kB on a 115200 UART,
// i.e. a 2.4 s stall inside the frame loop - long enough to lose the face the
// dump was supposed to explain. The detector's input has been inspected now, so
// these stay off; the 1 Hz line carries everything needed to diagnose a run.
constexpr int BRINGUP_SHOTS = 0;
/// One geometry shot at this uptime: the frame and the boxes that were cut from
/// it. The log can say "rejected, band 4, dip -3.3" but not whether the box sits
/// on the eye or on the brow, and that is the only question left when the gate
/// refuses a crop in good light. One JPEG, once, ~2 s of UART.
constexpr uint32_t GEOMSHOT_MS = 20000;

// Telemetry payloads are the server's business, not the console's: at 5 Hz the
// JSON alone is a quarter of the UART budget. Flip this on when debugging a
// protocol change; the counters in the 5 s line are enough day to day.
constexpr bool LOG_PAYLOADS = false;

// PFLD is 146 MMAC against OCEC's 2.2 MMAC, so it must not sit on the eye
// path. Yawns last 1.5-2.3 s, so two samples per second is plenty: the rule
// needs 800 ms of open mouth, which is 2 samples at this rate.
constexpr uint32_t PFLD_PERIOD_MS = 500;
constexpr float PFLD_FACE_MARGIN = 0.10f;
constexpr int PFLD_POINTS = 68;
// Diagonal FOV of the OV5640 module, needed to turn pixels into a rotation.
// Nominal, not calibrated per unit: a focal-length error mostly moves the
// recovered distance, not the angle (see firmware/main/pnp.hpp).
constexpr float HEAD_POSE_FOV_DEG = 68.0f;

void log_heaps()
{
    ESP_LOGI(TAG, "heap internal=%u B (min %u) psram=%u B",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

/// Milliseconds since boot, the clock the alarm and the monitor share.
uint32_t millis()
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

// ---- bring-up dump ---------------------------------------------------------
// Two 32x32 luma patches (left, right) as base64: 2048 bytes, ~2.8 KB of text,
// one frame only. Same idea as the JPEG dump in camera.cpp, just for the patch
// the eye classifier actually sees.
void dump_b64(const uint8_t *data, size_t len)
{
    static const char tbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char line[81];
    size_t col = 0;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)data[i] << 16;
        if (i + 1 < len) v |= (uint32_t)data[i + 1] << 8;
        if (i + 2 < len) v |= data[i + 2];
        line[col++] = tbl[(v >> 18) & 0x3f];
        line[col++] = tbl[(v >> 12) & 0x3f];
        line[col++] = (i + 1 < len) ? tbl[(v >> 6) & 0x3f] : '=';
        line[col++] = (i + 2 < len) ? tbl[v & 0x3f] : '=';
        if (col >= 76) {
            line[col] = '\n';
            std::fwrite(line, 1, col + 1, stdout);
            col = 0;
        }
    }
    if (col) {
        line[col] = '\n';
        std::fwrite(line, 1, col + 1, stdout);
    }
}

void dump_eye_patches(const dl::detect::result_t &face, const EyeBoxes &geo,
                      const CropStats &ql, const CropStats &qr,
                      const EyeCorrection &fix, const uint8_t *patches,
                      float p_left, float p_right, const char *tag)
{
    std::printf("EYEDUMP_STATE %s\n", tag);
    std::printf("EYEDUMP_BEGIN %d\n", 2 * EYE_PATCH * EYE_PATCH);
    std::printf("EYEDUMP_P L=%.4f R=%.4f\n", p_left, p_right);
    std::printf("boxes L=%d,%d,%d,%d R=%d,%d,%d,%d iod=%.1f "
                "meanL=%.1f cL=%.1f okL=%d bandL=%d dipL=%+.3f "
                "meanR=%.1f cR=%.1f okR=%d bandR=%d dipR=%+.3f\n",
                geo.left[0], geo.left[1], geo.left[2], geo.left[3],
                geo.right[0], geo.right[1], geo.right[2], geo.right[3], geo.iod_px,
                ql.mean, ql.contrast, ql.ok ? 1 : 0, ql.row_band, ql.row_dip,
                qr.mean, qr.contrast, qr.ok ? 1 : 0, qr.row_band, qr.row_dip);
    std::printf("face box=%d,%d,%d,%d kp=", (int)face.box[0], (int)face.box[1],
                (int)face.box[2], (int)face.box[3]);
    for (size_t i = 0; i + 1 < face.keypoint.size(); i += 2) {
        std::printf("%d,%d ", face.keypoint[i], face.keypoint[i + 1]);
    }
    std::printf("\n");
    std::printf("fix valid=%d along=%+.3f,%+.3f across=%+.3f,%+.3f side=%.3f,%.3f\n",
                fix.valid ? 1 : 0, fix.along[0], fix.along[1],
                fix.across[0], fix.across[1], fix.side[0], fix.side[1]);
    dump_b64(patches, 2 * EYE_PATCH * EYE_PATCH);
    std::printf("EYEDUMP_END\n");
    std::fflush(stdout);
}

/// Full-frame luma statistics for the frame log.
///
/// The detector can only work on an image that has detail. When it reports no
/// face for seconds on end, the log has to say whether the *image* was the
/// problem (dark, flat, motion-smeared) or the face was simply not in it.
/// Samples every 8th pixel: ~4800 luma values out of 307k, cheap enough to run
/// on the frame that is being logged anyway.
struct ImgStats {
    float mean = 0.0f;  ///< average luma, 0..255
    float p99 = 0.0f;   ///< 99th percentile luma: is anything lit at all?
    float sharp = 0.0f; ///< mean |dY/dx| over 8 px: focus / motion-blur proxy

    // Colour, for the "preview looks blue-black, then green" question. A luma
    // mean cannot tell a neutral image from a cast one, and the sensor's AWB
    // gains (logged separately) only say what the sensor *thinks* it is doing.
    // These are the pixels the model actually received: channel means over the
    // whole frame, over the centre square (a held-up sheet or a face), and the
    // fraction of samples with every channel at/above 250 (blown to white).
    float r = 0.0f, g = 0.0f, b = 0.0f;
    float cr = 0.0f, cg = 0.0f, cb = 0.0f;
    float clip = 0.0f;
};

ImgStats image_stats(const dl::image::img_t &rgb)
{
    ImgStats s;
    if (rgb.data == nullptr || rgb.width < 16 || rgb.height < 16) {
        return s;
    }
    const uint8_t *px = static_cast<const uint8_t *>(rgb.data);
    constexpr int BPP = 3; // RGB888
    constexpr int STEP = 8;
    uint32_t hist[256] = {};
    double sum = 0.0;
    double grad = 0.0;
    int n = 0;
    double sr = 0.0, sg = 0.0, sb = 0.0;
    double scr = 0.0, scg = 0.0, scb = 0.0;
    int cn = 0;
    int clipped = 0;
    const int cx0 = rgb.width / 4;
    const int cx1 = rgb.width - cx0;
    const int cy0 = rgb.height / 4;
    const int cy1 = rgb.height - cy0;
    for (int y = 0; y + STEP < rgb.height; y += STEP) {
        const uint8_t *row = px + (size_t)y * rgb.width * BPP;
        for (int x = 0; x + STEP < rgb.width; x += STEP) {
            const uint8_t *p = row + (size_t)x * BPP;
            const uint8_t *q = p + STEP * BPP;
            const int a = (77 * p[0] + 150 * p[1] + 29 * p[2]) >> 8;
            const int b = (77 * q[0] + 150 * q[1] + 29 * q[2]) >> 8;
            hist[a]++;
            sum += a;
            grad += (a > b) ? (a - b) : (b - a);
            sr += p[0];
            sg += p[1];
            sb += p[2];
            if (p[0] >= 250 && p[1] >= 250 && p[2] >= 250) {
                ++clipped;
            }
            if (x >= cx0 && x < cx1 && y >= cy0 && y < cy1) {
                scr += p[0];
                scg += p[1];
                scb += p[2];
                ++cn;
            }
            ++n;
        }
    }
    if (n == 0) {
        return s;
    }
    s.mean = (float)(sum / n);
    s.sharp = (float)(grad / n);
    s.r = (float)(sr / n);
    s.g = (float)(sg / n);
    s.b = (float)(sb / n);
    s.clip = (float)clipped / (float)n;
    if (cn > 0) {
        s.cr = (float)(scr / cn);
        s.cg = (float)(scg / cn);
        s.cb = (float)(scb / cn);
    }
    uint32_t acc = 0;
    const uint32_t cut = (uint32_t)(n * 0.99);
    for (int i = 0; i < 256; ++i) {
        acc += hist[i];
        if (acc >= cut) {
            s.p99 = (float)i;
            break;
        }
    }
    return s;
}

bool configure_output(gpio_num_t pin, int idle_level)
{
    gpio_config_t cfg = {};
    cfg.pin_bit_mask = 1ULL << (int)pin;
    cfg.mode = GPIO_MODE_OUTPUT;
    cfg.pull_up_en = GPIO_PULLUP_DISABLE;
    cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    cfg.intr_type = GPIO_INTR_DISABLE;
    if (gpio_config(&cfg) != ESP_OK) {
        return false;
    }
    gpio_set_level(pin, idle_level);
    return true;
}

bool configure_button(gpio_num_t pin)
{
    gpio_config_t cfg = {};
    cfg.pin_bit_mask = 1ULL << (int)pin;
    cfg.mode = GPIO_MODE_INPUT;
    cfg.pull_up_en = GPIO_PULLUP_ENABLE;
    cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    cfg.intr_type = GPIO_INTR_DISABLE;
    return gpio_config(&cfg) == ESP_OK;
}

/// Mirror the alarm state onto the three output pins.
void drive_alarm(const AlarmState &a){
    const int on = board::BUZZER_ACTIVE_HIGH ? 1 : 0;
    gpio_set_level(board::PIN_BUZZER, a.buzzer ? on : !on);
    gpio_set_level(board::PIN_LED_RED, a.led_red ? 1 : 0);
    gpio_set_level(board::PIN_LED_GREEN, a.led_green ? 1 : 0);
}

/// Rising edge of an acknowledge input only. A held button must not keep
/// re-arming the silence window, or leaning on it would disable the alarm.
/// Two inputs share the role: the carrier board's button and the devkit's own
/// BOOT button (see board_pins.hpp for why).
bool ack_down(bool button_ok, bool boot_ok)
{
    return (button_ok &&
            gpio_get_level(board::PIN_BTN_ACK) == board::BTN_ACK_PRESSED_LEVEL) ||
           (boot_ok &&
            gpio_get_level(board::PIN_BTN_BOOT) == board::BTN_ACK_PRESSED_LEVEL);
}

bool ack_pressed_edge(bool button_ok, bool boot_ok, bool &was_down)
{
    const bool down = ack_down(button_ok, boot_ok);
    const bool edge = down && !was_down;
    was_down = down;
    return edge;
}

/// Called from the MQTT task when the broker acknowledges a publish.
///
/// It deliberately does *not* touch the `Reporter`: that object is mutated by
/// the main loop only, and a second writer on another core would race with the
/// ring indices. The task records the watermark, the main loop applies it one
/// frame later — and `ack_through()` is forward-only, so a late or duplicated
/// application cannot undo anything.
std::atomic<uint32_t> g_mqtt_ack_seq{0};
std::atomic<bool> g_mqtt_ack_pending{false};

void on_event_acked(void *, uint32_t seq)
{
    g_mqtt_ack_seq.store(seq);
    g_mqtt_ack_pending.store(true);
}

/// Median of up to `n` values (n >= 1), without allocating. `scratch` must hold
/// at least `n` floats; it is used as the sort buffer.
float median_copy(const float *src, uint32_t n, float *scratch)
{
    for (uint32_t i = 0; i < n; ++i) {
        scratch[i] = src[i];
    }
    for (uint32_t i = 1; i < n; ++i) {
        const float x = scratch[i];
        uint32_t j = i;
        while (j > 0 && scratch[j - 1] > x) {
            scratch[j] = scratch[j - 1];
            --j;
        }
        scratch[j] = x;
    }
    return (n & 1) ? scratch[n / 2] : 0.5f * (scratch[n / 2 - 1] + scratch[n / 2]);
}

} // namespace

extern "C" void app_main(void)
{
    esp_err_t nvs = nvs_flash_init();
    if (nvs == ESP_ERR_NVS_NO_FREE_PAGES || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs);

    // The server's address is learned, not compiled in: see peer.hpp. Doing it
    // here means the remembered value is available before any transport starts.
    peer::load();

    // 1=poweron 3=software 4=panic 6=task wdt 9=brownout. Printed before any
    // subsystem starts so a reboot loop is attributable to the boot that caused
    // it, not to whatever happened to be running last.
    ESP_LOGW(TAG, "reset reason=%d", (int)esp_reset_reason());

    log_heaps();

    // Networking is best-effort and non-blocking: starting the station here
    // means it is associated by the time the first telemetry packet is due,
    // while a missing AP costs the alarm path nothing.
    net::start();

    cam::Config ccfg;
    ccfg.ae_level = CAM_AE_LEVEL;
    ccfg.vts_scale = CAM_VTS_SCALE;
    if (!cam::init(ccfg)) {
        ESP_LOGE(TAG, "camera init failed - stopping");
        return;
    }
    // Preview frames start flowing before the HTTP server exists; publish_frame
    // simply drops them until /snapshot or /stream is requested.
    cam::set_frame_sink(&http_api::publish_frame);
    // Keep the frame that each eye dump came from: a 32x32 crop cannot say
    // whether its dark band is the eye or the eyebrow, the frame can.
    cam::keep_frame(EYE_DUMP_FRAME > 0 || BRINGUP_SHOTS > 0);
    log_heaps();

    FaceDetector faces;
    if (!faces.init()) {
        ESP_LOGE(TAG, "face detector init failed - stopping");
        return;
    }
    log_heaps();

    EyeStateClassifier ocec;
    if (!ocec.init()) {
        ESP_LOGE(TAG, "OCEC init failed - stopping");
        return;
    }
    log_heaps();

    DrowsinessMonitor monitor;
    const float edge = monitor.params().confident_edge;

    // Yawn detection is an *extra* signal: if the landmark model fails to load
    // the eye path must still work, so this is not fatal.
    LandmarkPFLD pfld;
    const bool pfld_ok = pfld.init();
    if (!pfld_ok) {
        ESP_LOGW(TAG, "PFLD unavailable - yawn detection disabled");
    }
    YawnMonitor yawn;
    // Head-nod from the PnP pitch: a transient dip-and-recovery, reported and
    // counted, never fed into PERCLOS/DROWSY. The pose is only solved when
    // PFLD runs, so a frame between solves reports the held pose with
    // valid=true; a stale pose (face gone) is passed as invalid.
    NodMonitor nod;
    int64_t t_lm_us = 0; // last time PFLD actually ran

    // ---- protocol payloads -------------------------------------------------
    // The wire format, the 5 Hz pacing and the event numbering are host-tested
    // (firmware/test/reporter_test.cpp); the transports below only move bytes.
    Reporter reporter;
    char device_id[16] = "esp32-unknown";
    {
        uint8_t mac[6] = {0};
        if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) {
            std::snprintf(device_id, sizeof(device_id), "esp32-%02x%02x%02x",
                          mac[3], mac[4], mac[5]);
        }
    }
    // Random, not sequential: the server must be able to tell two boots apart
    // without trusting the device to have kept a counter in NVS.
    const uint32_t boot_id = esp_random();
    char payload[384];
    ESP_LOGI(TAG, "device_id=%s boot=%08x", device_id, (unsigned)boot_id);

    UdpSink udp;
    UdpSink udp_bc; // broadcast beacon, kept separate so it cannot retarget the
                    // unicast socket and lose a datagram every second

    // MQTT carries events only; UDP carries the 5 Hz stream. The last-will is
    // the only way the server can tell a dead device from a quiet one, so it is
    // registered at connect time, not at shutdown.
    static char lwt[128];
    static char mqtt_uri[80];
    if (net::configured()) {
        std::snprintf(mqtt_uri, sizeof(mqtt_uri), "mqtt://%s:%d",
                      peer::host(), CONFIG_DROWSY_MQTT_PORT);
        lwt_json(lwt, sizeof(lwt), device_id, boot_id, "link_lost");
        if (!mqtt_sink::start(mqtt_uri, device_id, lwt, &on_event_acked, nullptr)) {
            ESP_LOGW(TAG, "MQTT unavailable - events stay in the ring");
        }
    } else {
        ESP_LOGW(TAG, "no server configured - payloads are logged only");
    }

    // The status page is local-only (no TLS, no auth): it is for the demo
    // network, and it exposes nothing that is not already on the serial log.
    // It also runs in SoftAP mode, where there is no server to talk to.
    if (net::configured() || net::ap_mode()) {
        http_api::start(CONFIG_DROWSY_HTTP_PORT);
    }
    if (net::configured()) {
        tcp_link::start(peer::host(), CONFIG_DROWSY_TCP_PORT, device_id, boot_id);
    }

    // ---- alert hardware ---------------------------------------------------
    AlarmController alarm;
    // The "head down and the eyes cannot be measured" clock. Independent of
    // the drowsiness monitor on purpose: it labels its output UNVERIFIED.
    UnverifiedTimer unverified;
    const bool buzzer_ok = configure_output(board::PIN_BUZZER, board::BUZZER_ACTIVE_HIGH ? 0 : 1);
    const bool led_r_ok = configure_output(board::PIN_LED_RED, 0);
    const bool led_g_ok = configure_output(board::PIN_LED_GREEN, 0);
    const bool button_ok = configure_button(board::PIN_BTN_ACK);
    const bool boot_ok = configure_button(board::PIN_BTN_BOOT);
    if (!buzzer_ok || !led_r_ok || !led_g_ok) {
        ESP_LOGW(TAG, "alert output init: buzzer=%d led_red=%d led_green=%d",
                 (int)buzzer_ok, (int)led_r_ok, (int)led_g_ok);
    }
    if (!button_ok && !boot_ok) {
        ESP_LOGW(TAG, "no ack input on GPIO %d or %d - the alarm cannot be silenced",
                 (int)board::PIN_BTN_ACK, (int)board::PIN_BTN_BOOT);
    }
    ESP_LOGI(TAG, "alert pins: buzzer=%d led_red=%d led_green=%d ack_btn=%d boot_ack=%d",
             (int)board::PIN_BUZZER, (int)board::PIN_LED_RED,
             (int)board::PIN_LED_GREEN, (int)board::PIN_BTN_ACK,
             (int)board::PIN_BTN_BOOT);

    Level last_level = Level::Init;
    bool ack_was_down = false;

    int frame_no = 0;
    // Hysteretic distance latch. Kept across frames so a face at the boundary
    // does not alternate between TOO_CLOSE and OK. Only a face with valid eye
    // geometry updates it; a lost face keeps the last state until the face
    // returns.
    bool iod_too_close = false;
    // Consecutive frames with a face. The bring-up dump used to fire in the
    // first second after a face appeared, i.e. while the subject was still
    // leaning into frame: the median crop lagged the moving head by ~25 px and
    // the "open" patch was half eyebrow. Let the box settle first.
    uint32_t face_run = 0;
    constexpr uint32_t DUMP_SETTLE_FRAMES = 20;
    uint32_t t_frameshot = 0;
    int frame_shots = 0;
    bool flicker_done = false;
    bool geom_shot_done = false;
    int flicker_left = 0;
    int64_t t_report = esp_timer_get_time();
    int frames_since_report = 0;
    bool warned_iod = false;
    uint32_t t_snap_ms = 0; // last MQTT snapshot mirror
    uint32_t t_tcp_ms = 0;  // last TCP snapshot
    uint32_t t_beacon_ms = 0; // last broadcast beacon
    uint32_t peer_gen = peer::generation(); // last applied announcement
    uint32_t t_frame_log = 0; // last 1 Hz frame line
    uint32_t t_eyefix_log = 0; // last EYEFIX line
    uint32_t t_patch_dump = 0; // last periodic OCEC tensor dump (PATCH_DUMP)
    int eye_dumped = 0; // bit 1: open pair, bit 2: closed pair, bit 4: split
    static uint8_t dump_patch[2 * EYE_PATCH * EYE_PATCH];
    (void)dump_patch;
    // Adaptive head-down baseline (see EYE_NM_DIP_DELTA): nm from recent
    // open-eyed frontal frames; the median is this seating's nm.
    static float nm_ring[EYE_NM_RING];
    static float nm_scratch[EYE_NM_RING];
    int nm_len = 0;
    int nm_head = 0;
    uint32_t t_nm_hidden_ms = 0; ///< since when the gate hid open-lidded frames
    static uint8_t msr_in[MSR_IN_W * MSR_IN_H];
    int lost_shots = 0;
    int msr_dumps = 0;
    int msr_lost_dumps = 0;
    bool msr_want_lost = false;
    // Face-targeted exposure state (see FACE_AE).
    bool ae_manual = false;
    float ae_aec = 0.0f;
    float ae_gain = 1.0f;
    float ae_floor = 0.0f; ///< lowest exposure the loop may command, see take-control
    float last_aec = 0.0f; ///< value actually written, for the change log
    float last_gain = 1.0f;
    float ae_dark = 0.0f; ///< last median darker-eye mean, for the log
    float ae_hi = 0.0f;   ///< last median brighter-eye mean, for the log
    /// Last decision, for the 1 Hz line: 0 hold, 1 down, 2 up, 3 wash seen but
    /// the room guard refused the step. Without it a run can only say that the
    /// exposure did not move, not why.
    int ae_act = 0;
    /// Exposure sweep state (see AE_SWEEP): -1 not started, >= steps when done.
    int ae_sweep_i = -1;
    uint32_t ae_sweep_next = 0;
    bool ae_sweep_done = false;
    int ae_step_lines = 0; ///< one mains period in exposure lines
    float ae_line_us = 0.0f;
    float ae_hist[5] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    float ae_hist_hi[5] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    uint32_t ae_hist_n = 0;
    uint32_t t_ae = 0;
    uint32_t t_ae_set = 0; ///< when the sensor was last given a new exposure
    uint32_t ae_noface_at = 0; ///< earliest next no-face exposure step
    uint32_t t_face_ok = 0;
    EyeCorrector eye_fix;
    // Finals crop placement, decided from the pixels: on this hardware the two
    // landmark models agree to within 3 px and still sit 10-15 px above the
    // eye, so the crop has to be found in the image (see EyeVerticalSearch).
    EyeVerticalSearch eye_search;
    // Median-of-three on the coarse boxes: one detector frame put the face box
    // 74 px low and the crops landed on the cheek (see geometry.hpp).
    EyeBoxMedian eye_median;
    // The landmark model gets a crop of the *face* box, which jitters on its
    // own. Smoothed over camera frames, not landmark frames (see geometry.hpp).
    FaceBoxMedian face_median;
    int face_box[4] = {0, 0, 0, 0};
    bool face_box_ok = false;
    // Last *good* head pose, held across the landmark frames. See the gate
    // comment: 2 Hz measurement, 10 Hz use.
    HeadPose pose_held;
    // Last solved 68-point landmarks, kept only for the preview overlay so it
    // can draw the face mesh between PFLD runs (2 Hz). Same lifetime rule as
    // pose_held: the overlay reports the age, the app decides whether to draw.
    float lm68_held[PFLD_POINTS * 2] = {0};
    int lm68_held_n = 0;
    int64_t t_lm68_us = 0;
    // Last EAR from the same landmark frames (see ear68 in geometry.hpp):
    // ear_held[0] image-left eye, [1] image-right, -1 until the first solve.
    // Held for the same reason as the pose - and stale after EAR_STALE_MS,
    // because in the head-down band this value decides between "unobservable"
    // and "genuine closure", and a stale verdict is not evidence.
    float ear_held[2] = {-1.0f, -1.0f};
    int64_t t_ear_us = 0;
    // When pose_held was last refreshed. The baseline sampler needs a bound:
    // a dead PFLD would otherwise keep passing the yaw/roll test forever.
    int64_t t_pose_us = 0;
    // Consecutive out-of-view solves; the gate needs POSE_BAD_RUN_GATE of them.
    int pose_bad_run = 0;
    // Per-second frame counts: observed, of which closed, and crops rejected.
    uint32_t f1_obs = 0, f1_closed = 0, f1_rejL = 0, f1_rejR = 0;
    // Frames hidden by the *pose* gate rather than by a bad crop. They used to be
    // invisible in the log: EYES_HIDDEN with good eyeL/eyeR statistics looked
    // like a classifier problem when it was the gate speaking.
    uint32_t f1_posehide = 0;
    // Frames where a closed crop read was discarded because the lid geometry
    // attested open eyes in the shallow-dip band (the down-gaze artifact that
    // fed the P0-2c false PERCLOS). Separate from ph= so the two causes stay
    // distinguishable in the log.
    uint32_t f1_bandveto = 0;
    /// Frames accepted as closure evidence because the LIDS attested shut
    /// outside the definite dip (ObsReason::LidClosure). This is the path the
    /// 2026-11-24 capture showed was needed: it is what keeps a continuous
    /// closure continuous when one eye crop loses the eye.
    uint32_t f1_lidclose = 0;
    // Why the remaining EYES_HIDDEN frames were hidden. Without this, a run
    // with 26 hidden rows and ph=0 bv=0 was unreadable: it could not be told
    // whether the dip gate, a rejected crop, a disagreement or a "no call"
    // spoke. Order in the log: dip / quality / disagree / no-call.
    uint32_t f1_hiddip = 0, f1_hidq = 0, f1_hiddis = 0, f1_hidedge = 0;
    uint32_t f1_hidconf = 0;
    // Why a strong-closure run that had started got reset while the crop still
    // read closed. The 1 Hz rows hid this: srun went 250 -> 0 -> 966 -> 482 ms
    // across four samples and nothing said which gate did it. pose = the
    // evidence-grade pose test, weak = the smoothed crop mean fell back below
    // closed_p (or one crop dropped out of the smoothed reading),
    // hidden = the frame was not observable at all.
    uint32_t f1_srst_pose = 0, f1_srst_weak = 0, f1_srst_hidden = 0;
    // Frames with p = -1 that no crop rejected: no face at all, or a face whose
    // geometry/pose refused a crop. Kept apart so "rejL=7(...)" always explains
    // itself instead of printing an unexplained count.
    uint32_t f1_noface = 0, f1_nogeo = 0;
    // ... and why they were rejected: a dark face and a misplaced crop need
    // opposite fixes, and the counters are the only way to tell them apart
    // without a dump.
    uint16_t rej_L[(int)CropReject::Count] = {};
    uint16_t rej_R[(int)CropReject::Count] = {};
    float fps_avg = 0.0f;

    // Start the session before the first frame: a boot event should exist even
    // if the camera never produces an image, because "alive but blind" is a
    // different failure from "never powered on".
    reporter.begin(millis());

    // Drain a bounded number per frame: the eye loop must not stall behind a
    // backlog. An event leaves the ring only when the broker acknowledges the
    // publish that carried it (MQTT PUBACK -> AckTracker), never merely because
    // it was handed to a socket.
    int64_t last_logged_seq = -1;
    // Set while replaying to a server that asked for it (`B <seq>`).
    bool backfill_active = false;
    uint32_t backfill_next = 0;
    uint32_t backfill_first = 0;
    uint32_t backfill_sent = 0;

    auto publish_events = [&]() {
        if (g_mqtt_ack_pending.exchange(false)) {
            reporter.ack_through(g_mqtt_ack_seq.load());
        }
        uint32_t ack = 0;
        if (tcp_link::take_ack(&ack)) {
            // The server only sends this after storing the records, so it is a
            // real delivery acknowledgement, not a "written to a socket".
            reporter.ack_through(ack);
        }
        uint32_t from = 0;
        if (tcp_link::take_backfill_from(&from)) {
            backfill_next = from + 1;
            backfill_first = from + 1;
            backfill_sent = 0;
            backfill_active = true;
            ESP_LOGI(TAG, "backfill requested from seq %u", (unsigned)backfill_next);
        }

        if (backfill_active) {
            // Two per frame: the queue is four deep and snapshots must not be
            // starved by a replay after a long outage.
            for (int n = 0; n < 2; ++n) {
                const Event *next = nullptr;
                for (std::size_t i = 0; i < reporter.pending(); ++i) {
                    const Event *e = reporter.event(i);
                    if (e != nullptr && e->seq >= backfill_next) {
                        next = e;
                        break;
                    }
                }
                if (next == nullptr) {
                    tcp_link::send_backfill_end(backfill_sent);
                    backfill_active = false;
                    ESP_LOGI(TAG, "backfill finished: %u events from seq %u",
                             (unsigned)backfill_sent, (unsigned)backfill_first);
                    break;
                }
                if (!event_json(payload, sizeof(payload), device_id, boot_id, *next) ||
                    !tcp_link::send_event(payload)) {
                    break; // payload or queue full: resume next frame
                }
                backfill_next = next->seq + 1;
                ++backfill_sent;
            }
            return; // a replay and a live drain must not interleave
        }

        for (int n = 0; n < 4 && reporter.pending() > 0; ++n) {
            const Event *e = reporter.event(0);
            if (e == nullptr) {
                break;
            }
            if (!event_json(payload, sizeof(payload), device_id, boot_id, *e)) {
                break; // a payload that does not fit will not fit next time either
            }
            if (mqtt_sink::connected()) {
                if (!mqtt_sink::publish_event(payload, e->seq)) {
                    break; // tracker full or publish failed: retry next frame
                }
            } else {
                // No transport: show each event once, but keep it pending so a
                // later connection (or the TCP backfill) can still deliver it.
                if ((int64_t)e->seq > last_logged_seq) {
                    last_logged_seq = (int64_t)e->seq;
                    ESP_LOGI(TAG, "mqtt> %s", payload);
                }
                break;
            }
        }
    };

    while (true) {
        dl::image::img_t rgb = {};
        uint32_t jpeg_bytes = 0;
        uint32_t grab_wait_ms = 0;
        uint32_t decode_ms = 0;
        ImgStats frame_img;

        const int64_t t0 = esp_timer_get_time();
        if (!cam::grab_rgb888(rgb, &jpeg_bytes, &grab_wait_ms, &decode_ms)) {
            // Frames stopped. Keep the alarm's clock running - a SlowBeep would
            // otherwise freeze in whichever phase it was in - and keep reading
            // the ack button, which is the only way to silence it right now.
            // Holding the last level is deliberate: losing the camera is not
            // evidence that the driver woke up.
            const bool ack_btn = ack_pressed_edge(button_ok, boot_ok, ack_was_down);
            // Evaluated unconditionally: short-circuiting on the button would
            // leave a pending HTTP ack unread and fire it one frame later.
            const bool ack_net = http_api::take_ack();
            if (ack_btn || ack_net) {
                ESP_LOGI(TAG, "alarm acknowledged (%s) at %s",
                         ack_btn ? "button" : "http", level_name(last_level));
            }
            alarm.update(millis(), last_level, ack_btn || ack_net,
                         unverified.stage());
            drive_alarm(alarm.state());
            // The alarm can start sounding while the camera is dead; those
            // transitions still have to leave the device. Only events are
            // published here - telemetry without a frame would be invented.
            {
                Snapshot s;
                s.uptime_ms = millis();
                s.level = (uint8_t)last_level;
                s.obs = (uint8_t)Obs::FaceLost;
                s.alarm_active = alarm.active();
                s.sounding_ms = alarm.state().sounding_ms;
                s.unv = alarm.state().unverified;
                reporter.on_frame(s);
                publish_events();
            }
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        // The image is freed at the end of the frame, so this has to happen
        // here, not in the 1 Hz log block (where it returned all zeros).
        frame_img = image_stats(rgb);
        // Bring-up: per-frame luma for ~6 s, once, starting 8 s after boot.
        // The 1 Hz line samples one frame per second, which cannot separate
        // "the room got darker" from "the lamp flickers and each short exposure
        // lands on a different phase". Consecutive frames can.
        if (BRINGUP_SHOTS > 0 && !flicker_done && millis() >= 8000) {
            flicker_done = true;
            flicker_left = 60;
        }
        if (flicker_left > 0) {
            --flicker_left;
            std::printf("FLICK %u %.1f %.1f %.0f\n", (unsigned)millis(), frame_img.mean,
                        frame_img.sharp, frame_img.p99);
        }
        const int64_t t1 = esp_timer_get_time();

        // One-shot: the detector copies its own 160x120 input during this run.
        // It has to be armed here, before detect(), because the inference reuses
        // that buffer in place (see FaceDetector::arm_input_dump).
        //
        // Arming is also repeated right after a lost face: a frame with no
        // detection still has a picture in it (LOSTSHOT showed a centred, evenly
        // lit, eyes-open face), so the dump is the only way to find out whether
        // MSR received that picture or something worse. Armed repeatedly until
        // the dump actually happens, because a frame can still find a face.
        if (MSRIN_DUMP_FRAME > 0 && (frame_no == MSRIN_DUMP_FRAME || msr_want_lost)) {
            faces.arm_input_dump(msr_in, MSR_IN_W, MSR_IN_H);
        }
        std::list<dl::detect::result_t> &found = faces.detect(rgb);
        const int64_t t2 = esp_timer_get_time();

        const dl::detect::result_t *face = best_face(found);
        if (face != nullptr) {
            ++face_run;
        } else {
            face_run = 0;
        }

        float p_left = -1.0f;
        float p_right = -1.0f;
        CropStats q_left;
        CropStats q_right;
        EyeBoxes coarse;
        EyeBoxes geo;
        if (face != nullptr) {
            coarse = eyes_from_result(*face, rgb.width, rgb.height);
            // One bad detector frame must not move the crop onto the cheek;
            // see EyeBoxMedian in geometry.hpp.
            coarse = eye_median.update(coarse);
            // Same jitter, different victim: PFLD's crop. The median is over
            // camera frames and keeps the last box while the face is lost.
            face_median.update(face->box.data(), face_box);
            face_box_ok = true;
            geo = coarse;
            if (coarse.ok) {
                // Move the crops from the 5-point keypoints onto the eye, using
                // the offset measured on the last 68-point frame (see
                // geometry.hpp). Before the first landmark frame this is a
                // no-op, which only happens during the 3 s warmup.
                geo = eye_fix.apply(coarse, rgb.width, rgb.height);
                // That is only the starting point. On this hardware the two
                // landmark models agree to within 3 px and still sit 10-15 px
                // above the eye (op4), which put skin in the crop and caused
                // false alarms. The final placement is decided from the pixels
                // (see EyeVerticalSearch), with the landmark box as the centre
                // of a bounded search.
                const uint8_t *px = static_cast<const uint8_t *>(rgb.data);
                const EyeCrop cl =
                    eye_search.apply(0, px, rgb.width, rgb.height, geo.left);
                const EyeCrop cr =
                    eye_search.apply(1, px, rgb.width, rgb.height, geo.right);
                std::copy(cl.box, cl.box + 4, geo.left);
                std::copy(cr.box, cr.box + 4, geo.right);
                // The statistics are of the crop that will actually be
                // classified: the gate decides visibility before the model is
                // asked, because OCEC answers "closed" with p ~ 0.99 on a
                // black, flat or off-eye patch and that answer used to become a
                // false alarm.
                q_left = cl.stats;
                q_right = cr.stats;
                // A crop cut by the frame edge was resampled from a non-square
                // region, so it is not the 32x32 eye patch the classifier was
                // trained on and its row band is not 1/32 of an eye. Treat it
                // like a box too small to hold an eye: not observable.
                if (cl.cut) {
                    q_left.ok = false;
                    q_left.reject = CropReject::Cut;
                }
                if (cr.cut) {
                    q_right.ok = false;
                    q_right.reject = CropReject::Cut;
                }
                if (q_left.ok) {
                    p_left = ocec.predict_closed(rgb, geo.left);
                    if (EYE_DUMP_FRAME > 0 || PATCH_DUMP) {
                        ocec.copy_last_input(dump_patch, EYE_PATCH * EYE_PATCH);
                    }
                }
                if (q_right.ok) {
                    p_right = ocec.predict_closed(rgb, geo.right);
                    if (EYE_DUMP_FRAME > 0 || PATCH_DUMP) {
                        ocec.copy_last_input(dump_patch + EYE_PATCH * EYE_PATCH,
                                             EYE_PATCH * EYE_PATCH);
                    }
                }
                // Periodic tensor probe (PATCH_DUMP): the two exact patches the
                // classifier saw, so "open eye read as closed" can be answered
                // from the image and the row of the darkest scanline instead of
                // inferred from statistics. No JPEG, so the loop keeps running.
                const uint32_t t_probe = millis();
                if (PATCH_DUMP && q_left.ok && q_right.ok &&
                    t_probe >= PATCH_DUMP_FROM_MS && t_probe <= PATCH_DUMP_TO_MS &&
                    t_probe - t_patch_dump >= PATCH_DUMP_MS) {
                    t_patch_dump = t_probe;
                    esp_log_level_set("*", ESP_LOG_NONE);
                    dump_eye_patches(*face, geo, q_left, q_right, eye_fix.c,
                                     dump_patch, p_left, p_right, "probe");
                    esp_log_level_set("*", ESP_LOG_INFO);
                }
                // Dump three kinds of frame, once each: both crops reading
                // open, both reading closed, and the two disagreeing. The last
                // one is the most informative: on hardware the left eye sat at
                // 0.01 while the right tracked a real 3 s closure to 0.87, and
                // only the images can say which crop is framed wrong.
                const bool both_open = p_left >= 0.0f && p_right >= 0.0f &&
                                       p_left < 0.2f && p_right < 0.2f;
                const bool both_shut = p_left > 0.8f && p_right > 0.8f;
                const bool split = p_left >= 0.0f && p_right >= 0.0f &&
                                   !both_open && !both_shut &&
                                   eyes_disagree(p_left, p_right, EYE_DISAGREE_LIMIT);
                const int want = (!(eye_dumped & 1) && both_open) ? 1
                               : (!(eye_dumped & 2) && both_shut) ? 2
                               : (!(eye_dumped & 4) && split) ? 4
                                                              : 0;
                if (BRINGUP_SHOTS > 0 && EYE_DUMP_FRAME > 0 && want != 0 &&
                    frame_no > WARMUP_FRAMES && face_run >= DUMP_SETTLE_FRAMES &&
                    q_left.ok && q_right.ok) {
                    eye_dumped |= want;
                    // dump_patch holds the tensors the model actually consumed,
                    // not a fresh crop of the frame: the preprocessor resamples
                    // with its own filter, and a re-crop is a different image
                    // (measured: p=0.17 on an eye the device scored 0.99).
                    esp_log_level_set("*", ESP_LOG_NONE);
                    dump_eye_patches(*face, geo, q_left, q_right, eye_fix.c,
                                     dump_patch, p_left, p_right,
                                     want == 1 ? "open" : (want == 2 ? "shut" : "split"));
                    cam::dump_kept_jpeg();
                    esp_log_level_set("*", ESP_LOG_INFO);
                }
                // A crop that fails the quality gate is the one failure that must
                // never reach the alarm, and it has never had a picture: every
                // dump above requires both crops to read. Nothing was classified
                // here, so take the tensors from a diagnostic run whose output is
                // thrown away - the 32x32 kept below is still exactly what OCEC
                // would have seen, not a re-crop of the frame.
                if (BRINGUP_SHOTS > 0 && EYE_DUMP_FRAME > 0 &&
                    (!q_left.ok || !q_right.ok) &&
                    !(eye_dumped & 8) && frame_no > WARMUP_FRAMES &&
                    face_run >= DUMP_SETTLE_FRAMES) {
                    eye_dumped |= 8;
                    (void)ocec.predict_closed(rgb, geo.left);
                    ocec.copy_last_input(dump_patch, EYE_PATCH * EYE_PATCH);
                    (void)ocec.predict_closed(rgb, geo.right);
                    ocec.copy_last_input(dump_patch + EYE_PATCH * EYE_PATCH,
                                         EYE_PATCH * EYE_PATCH);
                    esp_log_level_set("*", ESP_LOG_NONE);
                    dump_eye_patches(*face, geo, q_left, q_right, eye_fix.c,
                                     dump_patch, p_left, p_right, "reject");
                    cam::dump_kept_jpeg();
                    esp_log_level_set("*", ESP_LOG_INFO);
                }
            }
        }
        // ---- one geometry shot ------------------------------------------
        // The 1 Hz line says a crop was refused with band 4 and dip -3.3, but not
        // where that crop is on the face. Twice now the only open question has
        // been "is the box on the eye or on the brow", and it cannot be answered
        // from statistics. One frame, once, at a fixed uptime: the boxes as they
        // were cut from the image that is dumped with them.
        if (BRINGUP_SHOTS > 0 && !geom_shot_done && millis() >= GEOMSHOT_MS &&
            face != nullptr && frame_no > WARMUP_FRAMES) {
            geom_shot_done = true;
            esp_log_level_set("*", ESP_LOG_NONE);
            std::printf("GEOMSHOT t=%ums\n", (unsigned)millis());
            dump_eye_patches(*face, geo, q_left, q_right, eye_fix.c, dump_patch,
                             p_left, p_right, "geom");
            cam::dump_kept_jpeg();
            esp_log_level_set("*", ESP_LOG_INFO);
        }
        // ---- exposure sweep (bring-up) ----------------------------------
        bool sweeping = false;
        if (AE_SWEEP > 0 && !ae_sweep_done && millis() >= AE_SWEEP_AT &&
            frame_no > WARMUP_FRAMES) {
            if (ae_sweep_i < 0) {
                cam::SensorState st;
                if (cam::sensor_state(st) && st.ok && st.aec > 0 &&
                    cam::take_exposure_control()) {
                    ae_gain = (float)(st.gain > 0 ? st.gain : 1);
                    ae_step_lines = (st.mains_lines > 0) ? st.mains_lines : 109;
                    ae_line_us = st.line_us;
                    ae_aec = (float)st.aec;
                    ae_floor = ae_aec;
                    ae_manual = true;
                    ae_sweep_i = 0;
                    ae_sweep_next = millis();
                    ESP_LOGI(TAG,
                             "AE sweep: aec=%d gain=%.0f step=%d lines (%.2f us/line) "
                             "frame=%.0f ms",
                             st.aec, ae_gain, ae_step_lines, ae_line_us,
                             ae_line_us * (float)st.vts / 1000.0f);
                }
            }
            if (ae_sweep_i >= 0 && !ae_sweep_done) {
                sweeping = !ae_sweep_done;
                if ((int32_t)(millis() - ae_sweep_next) >= 0) {
                    if (ae_sweep_i >= AE_SWEEP_STEPS) {
                        ae_sweep_done = true;
                        sweeping = false;
                        ESP_LOGI(TAG, "AE sweep done, handing back to face AE");
                    } else {
                        const int k = ae_sweep_i;
                        const int aec = ae_step_lines * AE_SWEEP_MULT[k];
                        cam::set_exposure(aec, (int)ae_gain);
                        ae_aec = (float)aec;
                        last_aec = ae_aec;
                        last_gain = ae_gain;
                        t_ae_set = millis();
                        // The median still holds samples from the previous
                        // step, and a stale median is exactly what made the old
                        // controller act twice on one measurement.
                        ae_hist_n = 0;
                        ESP_LOGI(TAG, "AE sweep %d/%d aec=%d (%.0f ms)",
                                 k + 1, AE_SWEEP_STEPS, aec,
                                 (float)aec * ae_line_us / 1000.0f);
                        ++ae_sweep_i;
                        ae_sweep_next = millis() + AE_SWEEP_STEP_MS;
                    }
                }
            }
        }
        // ---- face-targeted exposure -------------------------------------
        // Meter the eye crops instead of letting the sensor's AEC aim the whole
        // frame at a lit wall. The *pair* is what decides whether to move: a face
        // lit unevenly, or one crop that slipped off the eye, is not an exposure
        // problem (see FACE_AE above).
        if (FACE_AE && !sweeping) {
            if (face != nullptr) {
                t_face_ok = millis();
                // The crop mean in this frame was produced by the exposure the
                // sensor was given at t_ae_set, not by the one being computed
                // now. Feeding a delayed measurement into a full-strength step
                // oscillates - measured on hardware: aec 885 -> 538 -> 861 ->
                // 2252 -> 1408 with the eye mean swinging 22..184 in one session.
                // Nothing is measured until the sensor has had time to show the
                // last change.
                const bool settled = !ae_manual || (millis() - t_ae_set) >= FACE_AE_SETTLE_MS;
                if (settled && geo.ok && q_left.mean > 0.0f && q_right.mean > 0.0f) {
                    // Keep the pair, not just the dimmer eye: whether the pair
                    // agrees is what decides if this is an exposure problem at
                    // all (see FACE_AE above).
                    const uint32_t slot = ae_hist_n % 5;
                    ae_hist[slot] = std::min(q_left.mean, q_right.mean);
                    ae_hist_hi[slot] = std::max(q_left.mean, q_right.mean);
                    ++ae_hist_n;
                    if (ae_hist_n >= 3) {
                        float scratch[5];
                        const uint32_t n = std::min<uint32_t>(ae_hist_n, 5);
                        ae_dark = median_copy(ae_hist, n, scratch);
                        ae_hi = median_copy(ae_hist_hi, n, scratch);
                    }
                    if (millis() - t_ae >= FACE_AE_PERIOD_MS && ae_hist_n >= 3) {
                        t_ae = millis();
                        if (!ae_manual) {
                            cam::SensorState st;
                            if (cam::sensor_state(st) && st.ok && st.aec > 0 &&
                                cam::take_exposure_control()) {
                                ae_aec = (float)st.aec;
                                ae_gain = (float)(st.gain > 0 ? st.gain : 1);
                                // The sensor's own choice is the anchor for the
                                // range this loop may move in: one stop either
                                // way. Beyond that it is metering something the
                                // camera cannot see anyway, and the runaway this
                                // bound replaces took the frame to mean 251 and
                                // lost the face for good.
                                ae_floor = ae_aec;
                                ae_manual = true;
                                last_aec = ae_aec;
                                last_gain = ae_gain;
                                t_ae_set = millis();
                                ESP_LOGI(TAG, "face AE on: aec=%d gain=%d dark=%.0f",
                                         (int)ae_aec, (int)ae_gain, ae_dark);
                            }
                        }
                        if (ae_manual) {
                            const bool even = ae_dark * 1.6f >= ae_hi;
                            // One rule, one lever: the *pair* is bright. Cutting
                            // exposure to rescue a single flat crop looked right
                            // and measured wrong (ae11: left eye flat at mean 106
                            // while the right eye read fine at 135 with contrast
                            // 32 - the flat eye was the dimmer one, so the light
                            // was not the cause). That version stepped 885 -> 716
                            // -> 575 in 1.2 s and the frame fell from mean 178 to
                            // 67, where the detector found no face at all for the
                            // rest of the run. A crop that is off the eye or in a
                            // shadow is not an exposure problem.
                            const bool bright_pair = ae_hi > FACE_AE_MAX;
                            // And only if the frame itself has something bright in
                            // it. An eye that is the brightest thing in a dark
                            // room is lit by a screen an arm's length away, not by
                            // the sensor's exposure.
                            const bool frame_hot = frame_img.p99 >= 190.0f;
                            // Both eyes must agree that the face is dark before
                            // the loop spends light on it: one dark eye is a
                            // shadow, and adding light only blows the other one
                            // out.
                            const bool raise = even && ae_dark < FACE_AE_MIN;
                            const bool down = bright_pair && frame_hot;
                            ae_act = down ? 1 : (raise ? 2 : 0);
                            if (down || raise) {
                                float ratio = (down ? FACE_AE_GOAL / std::max(8.0f, ae_hi)
                                                    : FACE_AE_GOAL / std::max(8.0f, ae_dark));
                                // 0.75 power of the ratio, capped: the eye
                                // response is close to linear in exposure, but a
                                // full step overshoots (measured 885 -> 1194 ->
                                // 1612 -> 2177 on a face that needed ~1000, with
                                // the frame clipped to mean 201 on the way).
                                ratio = std::min(1.25f, std::max(0.80f, std::pow(ratio, 0.75f)));
                                const float lo_limit = ae_floor * 0.5f;
                                const float mx = (float)(cam::max_exposure() - 8);
                                const float hi_limit = std::min(mx, ae_floor * 2.0f);
                                float aec = ae_aec * ratio;
                                aec = std::min(hi_limit, std::max(lo_limit, aec));
                                if (std::fabs(aec - ae_aec) < 8.0f) {
                                    // Below the sensor's own resolution in this
                                    // range: writing it would only add a frame of
                                    // settling time.
                                    aec = ae_aec;
                                } else {
                                    last_aec = ae_aec;
                                    ae_aec = aec;
                                    t_ae_set = millis();
                                    // The median of 5 still holds mostly pre-step
                                    // samples, so without this the next decision
                                    // (600 ms later) re-acts on the number the
                                    // previous one already answered: measured
                                    // 885 -> 716 -> 575 in 1.2 s on one
                                    // observation of a bright eye.
                                    ae_hist_n = 0;
                                    ESP_LOGI(TAG, "AE aec %d->%d gain %d->%d dark=%.0f hi=%.0f",
                                             (int)last_aec, (int)ae_aec, (int)last_gain,
                                             (int)ae_gain, ae_dark, ae_hi);
                                    last_gain = ae_gain;
                                    cam::set_exposure((int)(ae_aec + 0.5f),
                                                      (int)(ae_gain + 0.5f));
                                }
                            }
                        }
                    }
                }
            } else if (ae_manual) {
                // No face. Holding the last exposure is right for a short dropout
                // (releasing makes the preview flash - see below), and the frame
                // statistics are the only honest signal left: the eye crops are
                // gone, so there is nothing to meter the face with.
                //
                // There is deliberately no blind upward search here any more. The
                // last version had one, and it cost the session: with the face
                // lost at aec 1204 (frame mean 132) it climbed to 1625, 2194,
                // 2944 while the frame went from mean 132 to 251 and the face
                // never came back. Climbing cannot be right when the frame is
                // already at 236; only the frame's own brightness can say whether
                // there is anything left to gain.
                //
                // What the frame's brightness *can* say is measurable: the
                // detector found a face at p99 202-226 and found none at p99
                // 130-140 (ae11, where the eye loop had already cut exposure to
                // 575). Below 160 there is nothing in the image to find a face
                // in, and the runaway above never had that problem - it was
                // climbing at p99 236, which this rule leaves alone.
                const uint32_t gone = millis() - t_face_ok;
                if (gone >= 1000 && millis() >= ae_noface_at) {
                    ae_noface_at = millis() + 1000;
                    // The medians belong to a face that is no longer there.
                    ae_hist_n = 0;
                    const float lo_limit = ae_floor * 0.5f;
                    const float hi_limit =
                        std::min((float)(cam::max_exposure() - 8), ae_floor * 2.0f);
                    float aec = ae_aec;
                    if (frame_img.mean > 185.0f || frame_img.p99 >= 250.0f) {
                        // Clipped frame: the exposure is the suspect, and it is
                        // the only thing that can be fixed from here.
                        aec = std::max(lo_limit, ae_aec * 0.85f);
                    } else if (frame_img.p99 < 160.0f) {
                        // Nothing bright anywhere: the detector input is below
                        // what it needs. Bounded to one stop over what the sensor
                        // itself chose, so this cannot walk away again.
                        aec = std::min(hi_limit, ae_aec * 1.25f);
                    }
                    if (std::fabs(aec - ae_aec) >= 8.0f) {
                        last_aec = ae_aec;
                        ae_aec = aec;
                        t_ae_set = millis();
                        ESP_LOGI(TAG, "AE noface %d->%d (img=%.0f p99=%.0f gone=%ums)",
                                 (int)last_aec, (int)ae_aec, frame_img.mean, frame_img.p99,
                                 (unsigned)gone);
                        cam::set_exposure((int)(ae_aec + 0.5f), (int)(ae_gain + 0.5f));
                    }
                }
                if (gone > 15000) {
                    // Nobody in front of the camera for a long time: hand exposure
                    // back so an empty room is metered normally again. Fifteen
                    // seconds, not one and a half: releasing on a short dropout
                    // makes the *preview* flash. The hand-back jumps the exposure
                    // in one frame, a visible step, and a face that flickers in and
                    // out of the detector then produces exactly the bright/dark
                    // cycle the subject sees on 192.168.4.1.
                    cam::release_exposure();
                    ae_manual = false;
                    ae_hist_n = 0;
                    ae_noface_at = 0;
                    ESP_LOGI(TAG, "face AE off");
                }
            }
        }

        const int64_t t3 = esp_timer_get_time();

        // ---- yawn + head pose: PFLD landmarks, off the eye hot path --------
        // MAR needs the inner lips, which MNP's 5 keypoints do not carry (they
        // are mouth *corners*). The crop is the detector box squared up with
        // the same 10 % margin used to calibrate the threshold.
        bool lm_valid = false;
        float mar = -1.0f;
        HeadPose pose;
        if (pfld_ok && face != nullptr && face_box_ok &&
            (uint32_t)((t3 - t_lm_us) / 1000) >= PFLD_PERIOD_MS) {
            int fbox[4] = {0, 0, 0, 0};
            if (square_face_box(face_box, rgb.width, rgb.height,
                                PFLD_FACE_MARGIN, fbox)) {
                float xy[PFLD_POINTS * 2];
                if (pfld.run(rgb, fbox, xy)) {
                    mar = mar_ibug(xy, pfld.point_count());
                    lm_valid = mar >= 0.0f;
                    // Held for the preview overlay (and only for it): the eye
                    // path and the pose below use the fresh solve.
                    lm68_held_n = std::min(pfld.point_count(), PFLD_POINTS);
                    std::memcpy(lm68_held, xy, sizeof(float) * 2 * (size_t)lm68_held_n);
                    t_lm68_us = t3;
                    // Lid geometry from the same landmarks (see ear68): the
                    // down-gaze discriminator the eye crop cannot provide.
                    float ear_now[2] = {-1.0f, -1.0f};
                    if (ear68(xy, pfld.point_count(), ear_now)) {
                        ear_held[0] = ear_now[0];
                        ear_held[1] = ear_now[1];
                        t_ear_us = t3;
                    }
                    // Same landmarks, same 2 Hz, a real rotation instead of the
                    // 2D ratios: those could not separate a nodding head from an
                    // open mouth (tools/label/nod_probe.py measured it).
                    pose = head_pose_from_68(xy, pfld.point_count(), rgb.width,
                                             rgb.height, HEAD_POSE_FOV_DEG);
                    // Hold the last *good* solve between landmark frames. The
                    // eye-visibility gate must not switch itself off on the 8
                    // of 10 frames where PFLD did not run: posture changes
                    // slowly, a 500 ms old angle is still the truth, and a
                    // gate that is only armed 20 % of the time is not a gate.
                    if (pose.ok) {
                        pose_held = pose;
                        t_pose_us = t3;
                        const bool bad =
                            std::fabs(pose.pitch_deg) > EYE_VISIBLE_PITCH_DEG ||
                            std::fabs(pose.yaw_deg) > EYE_VISIBLE_YAW_DEG;
                        if (bad) {
                            if (pose_bad_run < 8) {
                                ++pose_bad_run;
                            }
                        } else {
                            pose_bad_run = 0;
                        }
                    }
                    // The eye contours in these landmarks are the crop the
                    // classifier was trained on; the 5-point detector does not
                    // mark the same point (see geometry.hpp). Measure the gap
                    // here, once per 500 ms, and carry it across the frames in
                    // between.
                    if (coarse.ok) {
                        const EyeContours fine =
                            eye_contours68(xy, pfld.point_count(), IOD_MIN_PX);
                        eye_fix.observe(fine, coarse);
                        // Bring-up diagnostic, 1 Hz: the 68-point eye centroids
                        // next to the 5-point keypoints they are supposed to
                        // correct. If lmiod and kpiod disagree by tens of
                        // pixels the "correction" is chasing the landmark
                        // model, not the eye, and the crops move outward by
                        // ~0.1 IOD - which is how one side started reading
                        // half-closed.
                        const uint32_t t_ms = (uint32_t)(t3 / 1000);
                        if (fine.ok && t_ms - t_eyefix_log >= 1000) {
                            t_eyefix_log = t_ms;
                            ESP_LOGI(TAG,
                                     "EYEFIX lmiod=%.0f kpiod=%.0f "
                                     "fine=%.0f,%.0f  %.0f,%.0f side=%.0f,%.0f "
                                     "cbox=%.0f,%.0f  %.0f,%.0f "
                                     "fix=%+.3f,%+.3f c=%+.3f,%+.3f s=%.3f,%.3f",
                                     fine.iod_px, coarse.iod_px,
                                     fine.centre[0], fine.centre[1],
                                     fine.centre[2], fine.centre[3],
                                     fine.side[0], fine.side[1],
                                     coarse.left[0] * 0.5f + coarse.left[2] * 0.5f,
                                     coarse.left[1] * 0.5f + coarse.left[3] * 0.5f,
                                     coarse.right[0] * 0.5f + coarse.right[2] * 0.5f,
                                     coarse.right[1] * 0.5f + coarse.right[3] * 0.5f,
                                     eye_fix.c.along[0], eye_fix.c.along[1],
                                     eye_fix.c.across[0], eye_fix.c.across[1],
                                     eye_fix.c.side[0], eye_fix.c.side[1]);
                        }
                    }
                    t_lm_us = t3;
                }
            }
        }
        const int64_t t4 = esp_timer_get_time();
        const float lm_ms = (t4 - t3) / 1000.0f;

        // ---- preview overlay -------------------------------------------------
        // Built and committed here, after this frame's detection/eyes/pose and
        // before every path that can skip the rest of the loop: /frame has to
        // pair the geometry with the JPEG that the sink staged at grab time.
        // A fixed 360-byte block is cheap; building it does not depend on a
        // client being connected (one request per frame is the client's job).
        {
            PreviewOverlay ov{};
            ov.magic = PREVIEW_OVERLAY_MAGIC;
            ov.version = PREVIEW_OVERLAY_VERSION;
            ov.frame = (uint32_t)frame_no;
            ov.up_ms = (uint32_t)millis();
            ov.img_w = (uint16_t)rgb.width;
            ov.img_h = (uint16_t)rgb.height;
            ov.p_eye[0] = ov.p_eye[1] = -1;
            ov.lm_age = 255;
            if (face != nullptr) {
                ov.flags |= OV_FACE;
                for (int i = 0; i < 4; ++i) {
                    ov.face[i] = (int16_t)face->box[i];
                }
                if (face->keypoint.size() >= 10) {
                    for (int i = 0; i < 10; ++i) {
                        ov.kp[i] = (int16_t)face->keypoint[i];
                    }
                }
            }
            if (geo.ok) {
                ov.flags |= OV_EYES;
                for (int i = 0; i < 4; ++i) {
                    ov.eye_l[i] = (int16_t)geo.left[i];
                    ov.eye_r[i] = (int16_t)geo.right[i];
                }
                if (p_left >= 0.0f) {
                    ov.p_eye[0] = (int16_t)std::lround(std::min(1.0f, p_left) * 1000.0f);
                }
                if (p_right >= 0.0f) {
                    ov.p_eye[1] = (int16_t)std::lround(std::min(1.0f, p_right) * 1000.0f);
                }
            }
            if (face != nullptr && lm68_held_n > 0 && t_lm68_us != 0) {
                const int64_t age_ms = (t3 - t_lm68_us) / 1000;
                bool finite = true;
                for (int i = 0; i < lm68_held_n * 2; ++i) {
                    if (!std::isfinite(lm68_held[i])) {
                        finite = false;
                        break;
                    }
                }
                if (finite && age_ms <= POSE_STALE_MS) {
                    ov.flags |= OV_LM68;
                    ov.lm_n = (uint8_t)lm68_held_n;
                    const int64_t age20 = age_ms / 20;
                    ov.lm_age = (uint8_t)(age20 > 254 ? 254 : age20);
                    for (int i = 0; i < lm68_held_n * 2; ++i) {
                        ov.lm[i] = (int16_t)std::lround(lm68_held[i]);
                    }
                }
            }
            // The pose is held across landmark frames by design, but a solve
            // older than the gate (or a frame with no face at all) must not put
            // a tripod on an empty chair: that is a stale measurement drawn as
            // if it described these pixels.
            const bool pose_fresh =
                pose_held.ok && t_pose_us != 0 &&
                (t3 - t_pose_us) / 1000 <= POSE_STALE_MS;
            if (face != nullptr && pose_fresh && pose_held.axis_px[0] >= 0.0f) {
                ov.flags |= OV_POSE;
                for (int i = 0; i < 8; ++i) {
                    ov.axis[i] = (int16_t)std::lround(pose_held.axis_px[i]);
                }
                ov.ang[0] = (int16_t)std::lround(pose_held.pitch_deg * 10.0f);
                ov.ang[1] = (int16_t)std::lround(pose_held.yaw_deg * 10.0f);
                ov.ang[2] = (int16_t)std::lround(pose_held.roll_deg * 10.0f);
            }
            http_api::commit_frame(ov);
        }

        // ---- adaptive head-down baseline (see EYE_NM_DIP_DELTA) ----
        // The median of the ring is this seating's nm, so the gate follows the
        // driver's posture instead of where the board happens to sit.
        const float nm_base_prev =
            nm_len >= EYE_NM_MIN_SAMPLES
                ? median_copy(nm_ring, (uint32_t)nm_len, nm_scratch)
                : EYE_NM_FLOOR;
        const float nm_gate_prev = nm_base_prev - EYE_NM_DIP_DELTA;

        // Sample nm only from frames the CURRENT gate does not already call a
        // dip, with eyes reading open and a fresh frontal pose. Sampling dip
        // frames was a real defect: a down-gaze reads "open" on the crop often
        // enough (11 rows in the P0-2c log) that repeated dips walked the
        // median down and disarmed the very gate meant to catch them. A
        // lean-back still recovers, because nm then sits ABOVE the gate and
        // every such frame is sampled, turning the ring over in ~20 s. Warmup
        // frames are excluded: the driver may still be settling.
        if (frame_no >= WARMUP_FRAMES && face != nullptr && geo.ok &&
            geo.nose_mouth > 0.1f && geo.nose_mouth >= nm_gate_prev &&
            p_left >= 0.0f && p_left < 0.5f &&
            p_right >= 0.0f && p_right < 0.5f &&
            pose_held.ok && (t3 - t_pose_us) / 1000 <= POSE_STALE_MS &&
            std::fabs(pose_held.yaw_deg) <= EYE_FRONTAL_YAW_DEG &&
            std::fabs(pose_held.roll_deg) <= EYE_FRONTAL_ROLL_DEG) {
            nm_ring[nm_head] = geo.nose_mouth;
            nm_head = (nm_head + 1) % EYE_NM_RING;
            if (nm_len < EYE_NM_RING) {
                ++nm_len;
            }
        }
        const float nm_base =
            nm_len >= EYE_NM_MIN_SAMPLES
                ? median_copy(nm_ring, (uint32_t)nm_len, nm_scratch)
                : EYE_NM_FLOOR;
        const float nm_gate = nm_base - EYE_NM_DIP_DELTA;
        const float nm_ear_band = nm_base - EYE_NM_EAR_DELTA;

        const bool ear_fresh =
            ear_held[0] >= 0.0f && ear_held[1] >= 0.0f &&
            (t3 - t_ear_us) / 1000 <= EAR_STALE_MS;
        // Permanent-posture recovery (see EYE_NM_REBASE_MS). Deliberately
        // requires attested OPEN lids and a frame the gate actually hides, so
        // a genuine closed-eye droop (Observable via ear_closure) cannot
        // re-seed the baseline.
        const bool lids_open_now = ear_fresh &&
                                   ear_held[0] >= EAR_OPEN_MIN &&
                                   ear_held[1] >= EAR_OPEN_MIN;
        const uint32_t now_s = (uint32_t)(t3 / 1000);
        if (geo.ok && geo.nose_mouth > 0.1f && geo.nose_mouth < nm_gate &&
            lids_open_now && !unverified.active()) {
            if (t_nm_hidden_ms == 0) {
                t_nm_hidden_ms = now_s;
            } else if (now_s - t_nm_hidden_ms >= EYE_NM_REBASE_MS) {
                nm_len = 0;
                nm_head = 0;
                t_nm_hidden_ms = 0;
            }
        } else {
            t_nm_hidden_ms = 0;
        }

        cam::free_img(rgb);

        // ---- observability, deliberately separate from drowsiness ----
        // The decision itself lives in observability.hpp (pure, host-tested):
        // the ORDER of these gates is the safety property, so it must not be
        // reachable only through the firmware.
        ++frame_no;
        if (face != nullptr && geo.ok) {
            iod_too_close = update_iod_close(iod_too_close, geo.iod_px,
                                             IOD_MAX_PX, IOD_MAX_EXIT_PX);
        }
        ObsInput oi;
        oi.warmup = frame_no <= WARMUP_FRAMES;
        oi.face = face != nullptr;
        oi.geo_ok = geo.ok;
        oi.iod_px = geo.iod_px;
        oi.iod_min_px = IOD_MIN_PX;
        oi.too_close = iod_too_close;
        oi.nose_mouth = geo.nose_mouth;
        oi.nm_gate = nm_gate;
        oi.nm_ear_band = nm_ear_band;
        oi.ear[0] = ear_held[0];
        oi.ear[1] = ear_held[1];
        oi.ear_fresh = ear_fresh;
        oi.ear_closed_max = EAR_CLOSED_MAX;
        oi.ear_open_min = EAR_OPEN_MIN;
        oi.pose_ok = pose_held.ok;
        oi.pose_bad_run = pose_bad_run;
        oi.pose_bad_run_gate = POSE_BAD_RUN_GATE;
        oi.pitch_deg = pose_held.pitch_deg;
        oi.veto_pitch_deg = EYE_VETO_PITCH_DEG;
        oi.q_left = q_left.ok;
        oi.q_right = q_right.ok;
        oi.p_left = p_left;
        oi.p_right = p_right;
        oi.disagree_limit = EYE_DISAGREE_LIMIT;
        oi.edge = edge;
        oi.closed_p = monitor.params().closed_p;
        oi.strong_closed_p = STRONG_PAIR_MIN_P;
        const ObsDecision dec = decide_observability(oi);
        const Obs obs = dec.obs;
        const bool ear_closure = dec.ear_closure;
        if (dec.pose_hidden) {
            ++f1_posehide;
        }
        if (dec.band_veto) {
            ++f1_bandveto;
        }
        switch (dec.reason) {
        case ObsReason::DipHidden: ++f1_hiddip; break;
        case ObsReason::EyeQuality: ++f1_hidq; break;
        case ObsReason::Disagree: ++f1_hiddis; break;
        case ObsReason::NoCall: ++f1_hidedge; break;
        case ObsReason::LidConflict: ++f1_hidconf; break;
        case ObsReason::LidClosure: ++f1_lidclose; break;
        default: break;
        }

        const uint32_t now_ms = (uint32_t)(t3 / 1000);

        // ---- unverified timer: head down, eyes not measurable ------------
        // Not drowsiness evidence: it answers a different question ("I have
        // not been able to check the driver's eyes for N seconds"), gets its
        // own stage, and never touches PERCLOS. `head_down` fuses this
        // session's own median with the PnP pitch: the median is unusable
        // until the ring has enough samples (t_unv_pos.log held the 0.28 floor
        // against an upright nm of 0.45-0.52, so the measured 30.7 deg slump
        // was invisible to it), and pitch is usable only while it is fresh.
        const bool pose_fresh =
            pose_held.ok && (t3 - t_pose_us) / 1000 <= POSE_STALE_MS;
        {
            UnverifiedInput ui;
            ui.now_ms = now_ms;
            ui.warmup = frame_no <= WARMUP_FRAMES;
            ui.face = face != nullptr;
            ui.geo_ok = geo.ok;
            ui.head_down = is_head_down(geo.ok, geo.nose_mouth, nm_base,
                                        pose_fresh, pose_held.pitch_deg,
                                        EYE_NM_UNV_DELTA,
                                        EYE_HEAD_DOWN_PITCH_DEG);
            ui.dip_confirmed = is_head_down(geo.ok, geo.nose_mouth, nm_base,
                                            pose_fresh, pose_held.pitch_deg,
                                            EYE_NM_DIP_DELTA,
                                            EYE_DIP_PITCH_DEG);
            // "Verified" means the eye state is known, not that it is open.
            // A lid-attested OPEN eye counts even when the crop is unusable:
            // the landmarks measured the aperture, so this is not a blind
            // spot. That also keeps a permanent head-down posture with glasses
            // glare from escalating while the driver is demonstrably awake.
            //
            // It must be a FACE frame, though. PFLD runs on the last known box,
            // so after the face leaves the frame it still emits an "open" EAR
            // from whatever is in that crop. Measured 2026-11-24
            // (t_unv_pos.log): one such stale 0.205/0.342 read at 16.4 s, after
            // 5.5 s with no face, was enough for the lid branch to clear the
            // timer and restart it from zero.
            ui.eyes_verified = (obs == Obs::Observable) ||
                               (face != nullptr && lids_open_now);
            unverified.update(ui);
        }

        // Evidence-grade frontal pose for the microsleep fast path. PERCLOS
        // keeps every observable frame, but a continuous closure may only be
        // claimed as alarm evidence while the aperture faces the lens (see
        // EYE_FRONTAL_* above; the nm gate already hid head-down frames, so
        // only the pose angles are re-checked here). Yaw and roll stay strict
        // for EVERY closure frame, including lid-attested ones: a turned head
        // foreshortens the lids as well as the crops, which is the P0-2b false
        // alarm (yaw 25-31 deg, both eyes 0.99). The lid attestation only
        // relaxes PITCH, where the alarm must keep working while the driver
        // nods (see closure_evidence_grade). With no pose at all the frame is
        // not evidence-grade for a continuous alarm; PERCLOS/DROWSY still
        // counts it through ear_closure.
        const bool frontal =
            closure_evidence_grade(pose_held.ok, pose_held.yaw_deg,
                                   pose_held.pitch_deg, pose_held.roll_deg,
                                   EYE_FRONTAL_YAW_DEG, EYE_FRONTAL_ROLL_DEG,
                                   EYE_FRONTAL_PITCH_DEG, EYE_VISIBLE_PITCH_DEG,
                                   dec.ear_shut);
        // POLICY, stated honestly: inside the head-down band the grayscale crop
        // is not evidence on its own - it reads "closed" for a glance down as
        // well. The module now admits a BOTH-EYES strong pair (the look-down
        // artifact is one-eyed) and still requires a two-eye witness plus a
        // sustained smoothed closure before it alarms. Where the LIDS attest
        // shut, feed the crop a floor so a single bad crop cannot break a real
        // closure. EAR_CLOSED_MAX is provisional and logged for calibration.
        const float p_use_l = ear_closure ? std::max(p_left, 0.90f) : p_left;
        const float p_use_r = ear_closure ? std::max(p_right, 0.90f) : p_right;
        const uint32_t srun_before = monitor.verdict().closed_run_strong_ms;
        monitor.update(now_ms, obs, p_use_l, p_use_r, frontal);
        const Verdict &v = monitor.verdict();
        if (srun_before > 0 && v.closed_run_strong_ms == 0) {
            if (obs != Obs::Observable) {
                ++f1_srst_hidden;
            } else if (!frontal) {
                ++f1_srst_pose;
            } else {
                ++f1_srst_weak;
            }
        }
        last_level = v.level;

        if (FRAME_TRACE) {
            ESP_LOGI("trace",
                     "t=%ums %s p=%.3f/%.3f run=%ums/%ums obsL=%d bandL=%d m%.0f/c%.0f "
                     "obsR=%d bandR=%d m%.0f/c%.0f shift=%+.1f,%+.1f cut=%d%d %s",
                     (unsigned)now_ms, obs_name(obs), p_left, p_right,
                     (unsigned)v.closed_run_ms, (unsigned)v.closed_run_obs_ms,
                     q_left.ok ? 1 : 0, q_left.row_band,
                     q_left.mean, q_left.contrast, q_right.ok ? 1 : 0,
                     q_right.row_band, q_right.mean, q_right.contrast,
                     eye_search.offset[0], eye_search.offset[1],
                     eye_search.cut[0] ? 1 : 0, eye_search.cut[1] ? 1 : 0,
                     level_name(v.level));
        }

        // Per-second frame accounting, so "PERCLOS went up" can be traced to a
        // fraction of frames instead of a 1-in-10 sample of them.
        if (v.last_observed) {
            ++f1_obs;
            if (v.last_closed) {
                ++f1_closed;
            }
        }
        if (p_left < 0.0f) ++f1_rejL;
        if (p_right < 0.0f) ++f1_rejR;
        if (face == nullptr) {
            ++f1_noface;
        } else if (!geo.ok) {
            ++f1_nogeo;
        }
        if (geo.ok) {
            if (!q_left.ok) ++rej_L[(int)q_left.reject];
            if (!q_right.ok) ++rej_R[(int)q_right.reject];
        }

        // The one picture of the detector's own input. Everything downstream is
        // testable from the JPEG; this is the step nobody could check. Keyed off
        // the snapshot itself, not the frame counter: frame_no is incremented
        // after this point, so a counter test here would miss by one frame.
        if (MSRIN_DUMP_FRAME > 0 && faces.input_dump_bytes() > 0 &&
            (msr_dumps < 1 || (msr_want_lost && msr_lost_dumps < 1))) {
            const bool lost = msr_want_lost;
            if (lost) {
                ++msr_lost_dumps;
                msr_want_lost = false;
            } else {
                ++msr_dumps;
            }
            const int n = faces.input_dump_bytes();
            esp_log_level_set("*", ESP_LOG_NONE);
            const int *c = faces.input_dump_crop();
            std::printf("MSRIN_BEGIN %d %d %d lost=%d crop=%d,%d,%d,%d\n", MSR_IN_W, MSR_IN_H, n,
                        lost ? 1 : 0, c[0], c[1], c[2], c[3]);
            dump_b64(msr_in, n);
            std::printf("MSRIN_END\n");
            cam::dump_kept_jpeg();
            esp_log_level_set("*", ESP_LOG_INFO);
        }

        // A lost face is the one state that stops every measurement, and the
        // JPEG is the only way to tell "moved out of frame" from "MSR failed on
        // a face that is right there". Three of them, the first ones after
        // warmup.
        if (BRINGUP_SHOTS > 0 && EYE_DUMP_FRAME > 0 && lost_shots < 3 &&
            frame_no > WARMUP_FRAMES && obs == Obs::FaceLost) {
            ++lost_shots;
            msr_want_lost = true;
            esp_log_level_set("*", ESP_LOG_NONE);
            std::printf("LOSTSHOT %d t=%ums aec=%d\n", lost_shots, (unsigned)millis(),
                        (int)ae_aec);
            cam::dump_kept_jpeg();
            esp_log_level_set("*", ESP_LOG_INFO);
        }

        // Bring-up: three frames ten seconds apart, whatever the face is doing.
        // The eye dumps only fire on a readable pair, so a run where the
        // detector never finds the face produced no pictures at all and there
        // was no way to tell a dark room from a camera pointed at the wall.
        if (BRINGUP_SHOTS > 0 && EYE_DUMP_FRAME > 0 && frame_shots < 3 &&
            millis() - t_frameshot >= 10000) {
            t_frameshot = millis();
            ++frame_shots;
            esp_log_level_set("*", ESP_LOG_NONE);
            std::printf("FRAMESHOT %d t=%ums face=%d obs=%s\n", frame_shots,
                        (unsigned)t_frameshot, face != nullptr ? 1 : 0, obs_name(obs));
            cam::dump_kept_jpeg();
            esp_log_level_set("*", ESP_LOG_INFO);
        }

        // A frame between PFLD runs reports no landmarks: `valid=false` makes
        // the monitor end an episode if the gap grows past stale_ms instead of
        // counting unobserved time.
        yawn.update(now_ms, mar, lm_valid);
        const YawnState &y = yawn.state();

        // Head-nod: judged on the same pose the log reports. `pose_fresh` is
        // false once the pose has not been re-solved for POSE_STALE_MS, so a
        // blind spell cannot be credited as a dip. Not wired to the alarm.
        nod.update(now_ms, pose_held.pitch_deg, pose_fresh);
        const NodState &nd = nod.state();
        // One line per completed dip: a 1 Hz status log cannot prove a 1-2 s
        // counter, so the device records the exact duration and the decision.
        static uint32_t nod_ev_seq = 0;
        const NodEvent &ne = nod.last_event();
        if (ne.seq != nod_ev_seq) {
            nod_ev_seq = ne.seq;
            ESP_LOGI(TAG, "NODEV dur=%ums peak=%.1f base=%.1f %s",
                     (unsigned)ne.duration_ms, ne.peak_deg, ne.base_deg,
                     nod_end_name(ne.kind));
        }

        // The app announces its own address (peer.hpp). Apply a new one once:
        // TCP can migrate in place, MQTT has to be torn down and rebuilt, and
        // UDP picks up the new destination on its next `open()`.
        if (peer::generation() != peer_gen) {
            peer_gen = peer::generation();
            tcp_link::retarget(peer::host());
            if (net::configured()) {
                mqtt_sink::stop();
                std::snprintf(mqtt_uri, sizeof(mqtt_uri), "mqtt://%s:%d",
                              peer::host(), CONFIG_DROWSY_MQTT_PORT);
                if (!mqtt_sink::start(mqtt_uri, device_id, lwt, &on_event_acked, nullptr)) {
                    ESP_LOGW(TAG, "MQTT unavailable - events stay in the ring");
                }
            }
            ESP_LOGI(TAG, "server announced: %s", peer::host());
        }

        const bool ack_btn = ack_pressed_edge(button_ok, boot_ok, ack_was_down);
        const bool ack_net = http_api::take_ack();
        if (ack_btn || ack_net) {
            ESP_LOGI(TAG, "alarm acknowledged (%s) at %s perclos=%.3f unv=%s",
                     ack_btn ? "button" : "http", level_name(v.level), v.perclos,
                     unverified_stage_name(unverified.stage()));
        }
        alarm.update(now_ms, v.level, ack_btn || ack_net, unverified.stage());
        const AlarmState &a = alarm.state();
        drive_alarm(a);

        // ---- protocol payloads ---------------------------------------------
        // One snapshot per processed frame; the reporter decides what is due.
        {
            Snapshot snap;
            snap.uptime_ms = now_ms;
            snap.level = (uint8_t)v.level;
            snap.obs = (uint8_t)obs;
            snap.perclos = v.perclos;
            snap.coverage = v.coverage;
            snap.iod = geo.ok ? geo.iod_px : 0.0f;
            snap.p_left = p_left;
            snap.p_right = p_right;
            snap.mar = mar;
            snap.yawns = y.yawns;
            snap.yawns_recent = y.recent;
            snap.nod = pose_held.pitch_deg;
            snap.yaw = pose_held.yaw_deg;
            snap.pose_valid = pose_held.ok;
            snap.alarm_active = alarm.active();
            snap.sounding_ms = a.sounding_ms;
            snap.unv = unverified.stage();

            reporter.on_frame(snap);

            if (reporter.take_telemetry() &&
                telemetry_json(payload, sizeof(payload), device_id, boot_id,
                               reporter.telemetry_seq(), snap)) {
                // Sent only when the link is up; `open()` is a no-op once
                // connected and rate-limits itself otherwise, so the main loop
                // never blocks on a dead network.
                if (net::online()) {
                    // Nowhere to send to until a client announces itself, so
                    // the datagram goes to the subnet broadcast: the app is
                    // already listening on that port and learns the device's
                    // address from it.
                    const char *dest = peer::learned() ? peer::host() : net::broadcast_str();
                    if (udp.open(dest, CONFIG_DROWSY_UDP_PORT)) {
                        udp.send(payload, std::strlen(payload));
                    }
                    // One beacon per second on the broadcast address, even when
                    // unicast works. That is how a restarted app, or an app
                    // whose DHCP lease changed, finds the board again without
                    // anyone touching a config.
                    if ((uint32_t)(now_ms - t_beacon_ms) >= 1000 &&
                        udp_bc.open(net::broadcast_str(), CONFIG_DROWSY_UDP_PORT) &&
                        udp_bc.send(payload, std::strlen(payload))) {
                        t_beacon_ms = now_ms;
                    }
                }
                if (LOG_PAYLOADS) {
                    ESP_LOGI(TAG, "udp> %s", payload);
                }

                // While the alarm sounds, mirror the snapshot over MQTT at
                // 1 Hz: the events are QoS1, but the PERCLOS context behind
                // them travelled on lossy datagrams.
                if (alarm.active() && (uint32_t)(now_ms - t_snap_ms) >= 1000 &&
                    mqtt_sink::publish_snapshot(payload)) {
                    t_snap_ms = now_ms;
                }

                // TCP gets the same snapshot at 1 Hz plus the drop count, which
                // is what lets the server prove a backfill is complete.
                tcp_link::set_dropped(reporter.dropped());
                if ((uint32_t)(now_ms - t_tcp_ms) >= 1000 &&
                    tcp_link::send_snapshot(payload)) {
                    t_tcp_ms = now_ms;
                }
            }

            // The eye loop is the frame budget; four events is plenty unless
            // something is very wrong.
            publish_events();

            http_api::View view;
            view.uptime_ms = now_ms;
            view.frames = (uint32_t)frame_no;
            view.fps = fps_avg;
            view.level = (uint8_t)v.level;
            view.obs = (uint8_t)obs;
            view.perclos = v.perclos;
            view.coverage = v.coverage;
            view.iod = snap.iod;
            view.mar = mar;
            view.nod = pose_held.pitch_deg;
            view.pose_valid = pose_held.ok;
            view.yawns = y.yawns;
            view.alarm = alarm.active();
            view.sounding_ms = a.sounding_ms;
            view.events_pending = (uint32_t)reporter.pending();
            view.events_dropped = reporter.dropped();
            view.telemetry_sent = reporter.telemetry_sent();
            http_api::update(view);
        }

        if (geo.ok && geo.iod_px < IOD_TARGET_PX && !warned_iod) {
            warned_iod = true;
            ESP_LOGW(TAG, "IOD %.1f px < %.0f px target: face too far from the lens", geo.iod_px, IOD_TARGET_PX);
        }

        // One line per second, not per frame: the camera runs at ~10 fps and
        // the console is a debugging aid, not a data sink. The eye statistics
        // are the gate's own evidence, so they stay in the line.
        if (now_ms - t_frame_log >= 1000) {
            t_frame_log = now_ms;

            // ---- sensor exposure: read-only --------------------------------
            // The AEC/AGC registers are logged, not touched. They were
            // instrumented because eye brightness changed by 2x on a still
            // subject and the suspicion was that the camera was hunting; the
            // trace showed aec and gain rock steady while the *scene* got
            // brighter (aec1.log: aec=885 for 45 s, frame mean 84 -> 224). A
            // fixed exposure would therefore have been a fix for nothing, and
            // it breaks the moment the room light changes, so the loops stay
            // automatic. These three numbers are what says the sensor is fine
            // when a future capture shows the eye patch going dark.
            cam::SensorState ss;
            cam::sensor_state(ss);

            const ImgStats is = frame_img;
            const DetectStats &ds = faces.last_stats();
            char rc_L[32] = "-";
            char rc_R[32] = "-";
            {
                // Every frame with p = -1 has a cause, and "7(-)" was the worst
                // possible way to say it: a count with no reason. The two that
                // do not come from a crop are counted here (no face at all, and
                // a face whose eye geometry/pose refused a crop); the crop
                // histogram follows.
                size_t used = 0;
                if (f1_noface != 0 || f1_nogeo != 0) {
                    used = (size_t)snprintf(rc_L, sizeof(rc_L), "n%u/g%u",
                                            (unsigned)f1_noface, (unsigned)f1_nogeo);
                }
                for (int i = 1; i < (int)CropReject::Count; ++i) {
                    if (rej_L[i] == 0) {
                        continue;
                    }
                    if (used >= sizeof(rc_L)) {
                        break;
                    }
                    const int w = snprintf(rc_L + used, sizeof(rc_L) - used, "%c%u",
                                           crop_reject_code((CropReject)i), (unsigned)rej_L[i]);
                    used += (w > 0) ? (size_t)w : 0;
                }
                strncpy(rc_R, rc_L, sizeof(rc_R) - 1);
                rc_R[sizeof(rc_R) - 1] = '\0';
                used = strlen(rc_R);
                for (int i = 1; i < (int)CropReject::Count; ++i) {
                    if (rej_R[i] == 0) {
                        continue;
                    }
                    if (used >= sizeof(rc_R)) {
                        break;
                    }
                    const int w = snprintf(rc_R + used, sizeof(rc_R) - used, "%c%u",
                                           crop_reject_code((CropReject)i), (unsigned)rej_R[i]);
                    used += (w > 0) ? (size_t)w : 0;
                }
            }
            ESP_LOGI(TAG,
                     "#%d %s -> %s perclos=%.3f cov=%.2f run=%ums srun=%ums nmb=%.2f "
                     "earL=%.3f earR=%.3f iod=%.1f L=%.3f R=%.3f "
                     "f1s=%u/%u rejL=%u(%s) rejR=%u(%s) ph=%u bv=%u lc=%u hid=%u/%u/%u/%u/%u srst=%u/%u/%u "
                     "fix=%+.2f,%+.2f/%.2f al=%+.1f,%+.1f eyeL=%.0f,%.0f,%d,%+.2f eyeR=%.0f,%.0f,%d,%+.2f "
                     "nod=%.1f yaw=%.1f roll=%.1f rms=%.1f pok=%d (nm=%.2f en=%.2f) "
                     "mar=%.3f yawn=%u/%u nodc=%u/%u lm=%.0fms alarm=%s snd=%ums ack=%d "
                     "unv=%s uvs=%ums "
                     "jpg=%uB wait=%.0f dec=%.1f det=%.1f eye=%.1f ms faces=%u "
                     "msr=%d@%.2f near=%d mlog=%.2f mnp=%d img=%.0f/%.0f/%.1f aec=%d g=%d auto=%d%d vts=%d aems=%.1f flk=%d awb=%03x,%03x,%03x ae=%d/%d aem=%d,%.0f/%.0f/%d aeh=%.0f aex=%d fbox=%d,%d,%d,%d sbox=%d,%d,%d,%d rgb=%.0f/%.0f/%.0f crgb=%.0f/%.0f/%.0f clip=%.2f",
                     frame_no, obs_name(obs), level_name(v.level), v.perclos, v.coverage,
                     (unsigned)v.closed_run_ms, (unsigned)v.closed_run_strong_ms,
                     nm_base, ear_held[0], ear_held[1],
                     geo.iod_px, p_left, p_right,
                     (unsigned)f1_closed, (unsigned)f1_obs,
                     (unsigned)f1_rejL, rc_L, (unsigned)f1_rejR, rc_R,
                     (unsigned)f1_posehide,
                     (unsigned)f1_bandveto,
                     (unsigned)f1_lidclose,
                     (unsigned)f1_hiddip, (unsigned)f1_hidq,
                     (unsigned)f1_hiddis, (unsigned)f1_hidedge,
                     (unsigned)f1_hidconf,
                     (unsigned)f1_srst_pose, (unsigned)f1_srst_weak,
                     (unsigned)f1_srst_hidden,
                     eye_fix.c.valid ? eye_fix.c.along[0] : (float)NAN,
                     eye_fix.c.valid ? eye_fix.c.across[0] : (float)NAN,
                     eye_fix.c.valid ? eye_fix.c.side[0] : (float)NAN,
                     eye_search.offset[0], eye_search.offset[1],
                     q_left.mean, q_left.contrast, q_left.row_band, q_left.row_dip,
                     q_right.mean, q_right.contrast, q_right.row_band, q_right.row_dip,
                     pose_held.pitch_deg, pose_held.yaw_deg, pose_held.roll_deg,
                     pose_held.reproj_px, pose_held.ok ? 1 : 0,
                     geo.nose_mouth, geo.eye_nose,
                     mar, (unsigned)y.yawns, (unsigned)y.recent,
                     (unsigned)nd.nods, (unsigned)nd.recent, lm_ms,
                     alarm_pattern_name(a.pattern), (unsigned)a.sounding_ms,
                     a.acknowledged ? 1 : 0,
                     unverified_stage_name(unverified.stage()),
                     (unsigned)unverified.unverified_ms(),
                     (unsigned)jpeg_bytes, grab_wait_ms / 1.0f,
                     (t1 - t0) / 1000.0f, (t2 - t1) / 1000.0f, (t3 - t2) / 1000.0f,
                     (unsigned)found.size(),
                     ds.msr_candidates, ds.msr_best_score, ds.msr_near_candidates,
                     ds.msr_best_logit, ds.mnp_faces,
                     is.mean, is.p99, is.sharp,
                     ss.aec, ss.gain, ss.aec_auto, ss.agc_auto, ss.vts,
                     ss.aec * ss.line_us / 1000.0f,
                     (ss.mains_lines > 0 && ss.aec > 0)
                         ? ((ss.aec % ss.mains_lines == 0) ? 1 : 0)
                         : -1,
                     ss.wb_r, ss.wb_g, ss.wb_b, ss.ae_hi, ss.ae_lo,
                     ae_manual ? 1 : 0, ae_dark, ae_aec, (int)ae_gain, ae_hi, ae_act,
                     face ? (int)face->box[0] : -1, face ? (int)face->box[1] : -1,
                     face ? (int)face->box[2] : -1, face ? (int)face->box[3] : -1,
                     face_box_ok ? face_box[0] : -1, face_box_ok ? face_box[1] : -1,
                     face_box_ok ? face_box[2] : -1, face_box_ok ? face_box[3] : -1,
                     is.r, is.g, is.b, is.cr, is.cg, is.cb, is.clip);
            f1_obs = f1_closed = f1_rejL = f1_rejR = f1_posehide = f1_bandveto = 0;
            f1_hiddip = f1_hidq = f1_hiddis = f1_hidedge = f1_hidconf = 0;
            f1_lidclose = 0;
            f1_srst_pose = f1_srst_weak = f1_srst_hidden = 0;
            f1_noface = f1_nogeo = 0;
            memset(rej_L, 0, sizeof(rej_L));
            memset(rej_R, 0, sizeof(rej_R));
        }

        ++frames_since_report;
        const int64_t now = esp_timer_get_time();
        if (now - t_report >= 5000000) {
            fps_avg = frames_since_report * 1e6f / (float)(now - t_report);
            ESP_LOGI(TAG,
                     "fps=%.2f level=%s alarm=%s perclos=%.3f coverage=%.2f observed=%.1fs/%.1fs "
                     "unv=%s uvs=%ums "
                     "yawns=%u recent=%u telem=%u pending=%u dropped=%u "
                     "net=%s tx=%u/%u mqtt=%u/%u",
                     fps_avg, level_name(v.level),
                     alarm_pattern_name(a.pattern), v.perclos, v.coverage,
                     v.observed_ms / 1000.0f, v.span_ms / 1000.0f,
                     unverified_stage_name(unverified.stage()),
                     (unsigned)unverified.unverified_ms(),
                     (unsigned)y.yawns, (unsigned)y.recent,
                     (unsigned)reporter.telemetry_sent(),
                     (unsigned)reporter.pending(), (unsigned)reporter.dropped(),
                     (net::online() || net::ap_mode()) ? net::ip_str() : "offline",
                     (unsigned)udp.sent(), (unsigned)udp.failed(),
                     (unsigned)mqtt_sink::events_published(),
                     (unsigned)mqtt_sink::events_acked());
            log_heaps();
            frames_since_report = 0;
            t_report = now;
        }

        // Yield one tick per frame. The loop is otherwise CPU-bound: the camera
        // grab and the models never block this task, so IDLE0 on CPU 0 never
        // ran and the task watchdog fired every 5 s, printing a backtrace that
        // starved the camera task until the driver reported NO-SOI. A 1 ms
        // delay per ~110 ms frame costs nothing and keeps the idle task alive.
        vTaskDelay(1);
    }
}
