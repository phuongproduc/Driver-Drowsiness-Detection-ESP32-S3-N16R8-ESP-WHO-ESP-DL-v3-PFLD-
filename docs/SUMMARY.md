# Drowsiness Detector — Summary of Results and Status

## Snapshot

| What was verified | Result |
|---|---|
| **Classifier** | Reads both eyes, including the darker one; no retraining needed. |
| **External target proxy** | Public RPi5 cabin set (47 sessions, 33,430 patches, 0–615 lux): zero-shot 0.853 balanced / 0.928 AUC, 0.839 per-session mean, 0.574 worst; no subject IDs, so session-disjoint only. Calibration passes 1/47; 0.50 stays. |
| **FL3D target-domain check (2026-12-06)** | 53,331 night-time in-car frames, 5 official test video IDs (2 with microsleep, 3 open-only), 4,288 alert/microsleep patches: v4 92.98% balanced / 3.70% FPR / 0.9838 AUC; v5 82.75% / 29.69% / 0.9549. Train support (87,114 patches): v4 89.26% / 10.99% / 0.9518; v5 85.67% / 23.15% / 0.9379. v4 wins; v5 held; 0.50 stays. |
| **CEW stress test** | 2,423 subjects, 4,846 web eye patches: 0.872 balanced / 0.955 AUC; best sweep point 0.20 and luma corr +0.332. Test-only; no threshold copied. |
| **Eyeblink8 stress test** | 8 videos / 4 individuals, 28,378 patches: 0.878 balanced / 0.979 AUC; closed recall 0.777 at 0.50; per-folder 0.871 ± 0.056; calibration 1/8. Test-only. |
| **Observability gates** | Reject crops that are dark/flat/over-bright; "cannot see" is never "asleep". |
| **PERCLOS** | 0.15 threshold + 60 s window, as in the literature, gives separation between normal gaze and sustained drowsiness on this data. |
| **Yawn (MAR)** | 0.20 enter / 0.12 exit, 800 ms duration, perfectly matches the reference events. |
| **Head pose (PnP)** | 6-point solver, 1.74° MAE, +0.922 Pearson — one subject, but physically grounded. |
| **Alarm path** | Fires 1.2 s after a genuine both-eyes-closed closure, holds through a 17.7 s closure, releases after 3 s quiet when the eyes reopen, and does not re-arm while awake. |
| **Hardware tests (2026-11-23)** | Eyes open: PERCLOS 0.000, no alarm. Both closed: MICROSLEEP at 1.2 s, then release and no re-arm for 55 s. Yawn: counted once, no alarm. |
| **P0 safety tests (2026-11-24)** | Eyes open 10 min: PERCLOS max 0.023, no alarm. Hand over the lens and head turned both ways: no alarm. Open-eye look-down 5 s: no alarm; a real closure still gives MICROSLEEP at 1.2 s. Repeated close/reopen cycles: MICROSLEEP + continuous tone once the lids closed fully (EAR ≤ 0.145, strong run 1.95 s); a shallow closure (EAR ~0.16) and a darker right-eye crop built no strong run. Three deliberate yawns: counted 3/3, no alarm. |
| **P0-5 conditions (2026-11-24)** | Glasses: safe in both runs; readability depends on the light — with a dark right-eye crop the crops disagree and the level stays `UNRELIABLE` (coverage ~0.2, no alarm), with the lamp aimed at the face both crops read the closure and `MICROSLEEP` fires correctly (strong run 2.29 s, released ~33 s). Distance: a closure still gave MICROSLEEP at IOD ≈ 75; at ~1.25 m (IOD median 40) the frame is `TOO_SMALL` half the time and `UNRELIABLE`, never alarming. |
| **Head-down timer (UNVERIFIED)** | 10 s → one 400 ms prompt, 30 s → continuous alarm, clear ~1 s after the eyes return; the level stays `UNRELIABLE` the whole time and is never stored as DROWSY (§7.5.6). Only a confirmed dip starts an episode, so an empty chair, a covered lens or a moved camera stays silent; a driver who slumps out of frame and then leaves does keep it running, which is the intended hazard, not a defect (§7.5.12). |
| **Head-nod counter (2026-11-24)** | Dip-and-recovery dips are instrumented per event and verified on the board: five deliberate fast nods, `nodc` rose 0 → 4, one 3 073 ms dip (over the 3 000 ms cap) correctly excluded, `alarm=SILENT` on every row. Counted and reported only — never fed into PERCLOS or `DROWSY` (§7.6). |
| **Firmware** | 1 438 host checks, 0 failures, 11 suites. 3.857 MB image (`0x3ada60`, 26% of OTA slot) with **v4 (32x32)** embedded; flashed to COM9 and smoke-tested. A 5 s closure gave MICROSLEEP at 2,181 ms; stack free 5,132 B. |
| **Desktop app (2026-11-25)** | WinForms .NET 4.6.2 ingest + colour-coded operator UI: UDP 5000, TCP 5001, MQTT subscribe, `/api/status` + `/api/ack`, SQLite. 145 host checks, 22 loopback checks, 13 real-broker checks, 0 failures. On the board: 5 056 UDP rows, 1 547 TCP snapshots, 1 133 MQTT events, HTTP 200 status/ack (§11.3). Replaces the Python server at the bench; SQLite only. |
| **Scripted test mode (2026-12-01)** | Bản 1–3: offline `vi-VN-HoaiMyNeural` cues, live precheck, scripted scenarios, telemetry/events/result files, Bản 2 MJPEG `video.avi` + frames + `report.html`, and Bản 3 batch comparison. A four-scenario batch passed 4/4 (including the 20 cm close guard); 92/77/93/93 video frames decoded at 640×480, ~3.04 fps. 284 host checks and 22 self-test checks, 0 failures. |

## The two camera defects found and fixed

1. **AEC never saw the room.** The driver's 50 Hz step (295 bands) made the sensor's own 50 Hz ceiling (885 lines) independent of VTS. Fixed: `OV5640_set_bandingfilter()` against the measured 91.56 µs line time; `flk=1` in the log.
2. **Over-exposure read as "closed".** The lid margin compressed into skin at 160 ms exposure. Fixed: `MAX_MEAN = 135` (reject code `w`), plus `Washed` gate.

## What is still unverified

| What | Why |
|---|---|
| **The ACK button** | Skipped at the owner's request on 2026-11-23; a BOOT press while the alarm sounds is still not captured. The HTTP `POST /api/ack` path did clear a live `MICROSLEEP` alarm (`alarm=false`, `sounding_ms=0`). |
| **The buzzer** | Firmware drives GPIO21, but the bench has no buzzer; `snd=` is a logical duration, not an acoustic measurement. |
| **A permanent absence** | The head-down timer needs a dip to start, but once started it has no self-cancel: a driver who slumps out of frame and then leaves keeps it alarming. That is the intended hazard (§7.5.12); whether a long absence should expire on its own is an open product decision. |
| **Three earlier closure tests** | Void, not passes: one closed before the cue, one never closed, one had `\|L − R\| > 0.50` during the closure. |
| **Nod detection** | The dip-and-recovery counter is verified on the board (§7.6), but it is validated against deliberate nods, not drowsy driving, and it is counted/reported only — never an alarm input. |
| **Person-independent visible-light** | One subject, one camera; RT-BENE adds 4 visible-light test subjects and RPi5 adds a 47-session cabin proxy, but neither is the OV5640 in a Vietnamese car. |
| **True target calibration** | No local multi-driver session yet; the 5 pp gate is validated only on MRL patch splits and a session-disjoint RPi5 proxy. |
| **Network soak** | UDP/TCP/MQTT/HTTP met the board over one 2.4 GHz phone-hotspot session; no reconnect storm, motion loss or 24 h run. |
| **MySQL** | Never executed; SQL Server and SQLite have. |
| **OTA / SD ring / snapshot** | Not built; `max_open_sockets = 3` and one worker means a preview tab blocking `/snapshot`. |
| **MQTT security / app scope** | Real Mosquitto, QoS1 + last will, but `allow_anonymous true` on loopback: no TLS, no credentials, no second broker. The desktop app is SQLite-only (no SQL Server/MySQL/ETL/HTTP API). |
| **Face AE** | Disabled (`FACE_AE=false`); only one line to re-enable. |

## Data acquisition decision (2026-12-04)

Public data acquisition is **sufficient for the frozen v4 scope**: MRL training,
subject-grouped CV, RT-BENE cross-domain, and the RPi5/CEW/Eyeblink8 external
stress tests. Do not download NTHU-DDD, the Kaggle NTHU mirror or the 96–111 GB
UTA-RLDD archive for this scope; their labels and access do not add the missing
target evidence. This is **not** a target-domain or production claim. An exact
deployment claim still needs local multi-driver data, target-camera calibration,
and the unresolved consent/security work.

Public **glasses/reflection** candidates have now been identified but **none is
imported**: FatigueView (driver/DMS, >50 % glasses, IR spots), mEBAL2 (58
glasses subjects), Researcher's Night (~20 % glasses), SPECFACE (all glasses,
glare) and ZJU. Access, label granularity and licence differ; mEBAL2 is the
practical first request, with SPECFACE/Researcher's Night next, while
FatigueView needs a small Test-Real subset and its eye-status annotations. See
[`public_glasses_datasets.md`](public_glasses_datasets.md). Nothing here changes
the v4 decision or licenses a new training run.

If licence **requests** are excluded, the only direct set combining glasses with
eye-state labels is the Kaggle Open/Closed Eyes set (174,756 images, Apache
2.0). It has **no subject IDs**, its “closed behind glasses” cases are often
unreadable rather than truly closed, and its splits can leak identities. It is
therefore auxiliary/ablation material only, not a subject-disjoint result and
not a reason to change the 0.50 threshold. Full no-request track:
[`public_glasses_datasets.md`](public_glasses_datasets.md#direct-download--no-request-track).

On **2026-12-06** FL3D was added as the first direct target-domain driver-state
evaluation set (night-time real-car video, frame-level alert/microsleep labels,
CC BY-SA 4.0). It is evaluation-only and does not change the v4 decision. It
adds a public target-domain driver-state check: at 0.50 v4 beats v5 on both the
5-video official test and the 39-video train support set. See
[`SUMMARY.md`](#fl3d-target-domain-check-2026-12-06) above and
`data/audit/fl3d/README.md`.

## Model-improvement attempts (2026-12-04)

No candidate had replaced the firmware model as of 2026-12-04. The worst MRL subjects are a
**glasses/high-reflection** failure, not random label noise: OOF no-glasses
balanced accuracy is 96.56% / FPR 2.48%, glasses is 89.09% / FPR 12.08%.
`s0018` and `s0021` have 74.6% and 76.6% glasses FPR but ~0% without glasses.
At an oracle 5% FPR, glasses closed recall is only 60.6%, so no threshold can
fix it. See `docs/model_experiments.md` and
`python -m tools.adapt.attribute_report`. Note the naming trap that applied
before 2026-12-05: `firmware/models/ocec.espdl` was **v4** (same hash as
`data/models/v4/`), while `data/models/ocec.*` and much of `docs/results.md`
are **v2** (older model versions are local-only; the repo commits only the final
v4 in `data/models/v4/`). The firmware embeds **v4**; the v5 candidate is held, not embedded. RT-BENE
fine-tuning raised RT-BENE/RPi5 but collapsed CEW/Eyeblink8; a width-1.5 model
raised v2-relative pooled/test and external numbers but lowered the MRL
grouped-CV per-subject mean and worst (92.55% / 71.29% versus v2's 92.73% /
72.82%), and against v4 it is slightly worse on MRL test and RPi5. Both were
rejected. See `docs/model_experiments.md` for the full tables and artifact
paths. Further model gains would need a small, consented target-domain labelled
set, not another sweep over the same public data. FL3D (2026-12-06) now supplies
a public target-domain check, but it is video-disjoint, not local/consented, and
is evaluation-only.

### 48x48 resolution pilot (2026-12-05)

The 32x32 input is a real glasses bottleneck: the original 85x85 MRL images for
`s0018`'s high-reflection, label-open frames show open eyes and a visible iris,
while the 32x32 crop loses it behind the glint. A 48x48 model (`r48`, 74.1k
params) trained from the original MRL archive with the same split improves MRL
test to **97.31%** balanced / **96.16%** glasses at p >= 0.50 (v4: 95.38% /
93.59%) and `s0018` high-reflection FPR from 62.6% to 35.4%. Its AUC is higher
on every external set available at the time (RT-BENE 0.9564, RPi5 0.9575, CEW
0.9681, Eyeblink8 0.9853; v4 0.9335 / 0.9506 / 0.9628 / 0.9798). The later FL3D
target-domain set breaks that pattern (v5 0.9549 versus v4 0.9838 on the official
test).

At p >= 0.50 it is too conservative outside MRL; at p >= 0.20 it beat v4 on
every set reported at that time, but that threshold was found by sweeping test
sets and is close to the forbidden CEW 0.20 point. FL3D was not used to choose a
threshold and favours v4 at 0.50. The 48x48 path is now in the firmware source
(see below) and has a single-subject device smoke test; v4 remains the safer
default and the rollback. It is not production firmware until a human-labelled
multi-driver target session, an external-set decision, and consent/API-security
review pass.
Device int8 separation, latency, RAM, and stack headroom are measured.
Details and the rejected 32px fine-tune controls are in
`docs/model_experiments.md`; evidence is in `data/audit/glasses_resolution/`.

### v5 candidate packaging and target calibration (2026-12-05)

`r48` is packaged as `data/models/v5_candidate/` (local-only, not committed) with the checkpoint, folded and
dynamic ONNX, int8 `.espdl`, quant config, model card, metrics, and hashes. The
firmware source now embeds this model; `firmware/models/ocec.espdl` is the v5
candidate (`B3435D5C...`), and v4 is preserved in
`backup/firmware-v4-20261205-200723/`. The image was flashed to the ESP32-S3 on
COM9; the final bundle is `backup/firmware-v5-20261205-2132/`.

The target calibration used `face_glass_1`, split chronologically at 42.89 s.
On the held-out half at 0.50, r48 scores **97.16%** balanced / 96.07% closed
recall / 1.74% FPR; v4 scores 94.77% / 89.73% / 0.19%. The calibration gate
refuses both models (`gain_below_gate`; the gate requires +5 pp on the
calibration half), so the applied threshold stays 0.50. r48 at 0.20 scores
95.78% with 5.43% FPR on the same half, so the target clip does not support the
test-swept 0.20 point.

A second clip, `face_glass_2`, is the same `self` subject, not an independent
subject. On its held-out half r48 scores 99.21% balanced / 100.00% closed recall
/ 1.57% FPR; v4 scores 97.41% / 94.83% / 0.00%. The calibration gate still
refuses both models.

A re-quantized int8 sanity check scores 97.07% at 0.50, 0.09 pp below fp32.
The packaged `.espdl` has now run on the ESP32-S3. With the **v5 candidate** the
boot showed 48x48x1, open-eye `p` 0.000-0.080, closed-eye 0.953-0.999, and a 5 s
closure produced MICROSLEEP at 2,181 ms. That image was held back and the v4
32x32 model is what ships (see the ODD note above). Runtime was 3.03-3.62 fps, with 94,971 B minimum
internal heap and 5,132 B stack free. This is one subject on one board, so it
is not production validation. The target labels are still MediaPipe EAR
pseudo-labels from one subject, and external sets still regress at 0.50. See
`data/models/v5_candidate/DECISION.md` (local-only, not committed).

### FL3D target-domain check (2026-12-06)

The new data is FL3D: 53,331 night-time, real-car frames from NITYMED, with
frame-level alert / microsleep / yawning labels, CC BY-SA 4.0. It is not the
project camera. The official test is 5 video IDs; only 2 contain microsleep, and
the card says 3 new + 2 repeat drivers but does not map IDs to drivers, so it is
video-disjoint, not a clean subject-disjoint test. Yawning was dropped and the
threshold stayed at **0.50**.
No training, fine-tuning, calibration, or threshold fitting was done.

| Set | Model | Pooled balanced | Closed recall | Open FPR | AUC |
|---|---|---:|---:|---:|---:|
| Official test (4,288 patches) | v4 | **92.98%** | 89.66% | **3.70%** | **0.9838** |
| Official test | v5 r48 | 82.75% | **95.19%** | 29.69% | 0.9549 |
| Train support (87,114 patches) | v4 | **89.26%** | 89.51% | **10.99%** | **0.9518** |
| Train support | v5 r48 | 85.67% | **94.49%** | 23.15% | 0.9379 |

v4 wins balanced accuracy on 15 of the 17 train-split video IDs with both
classes. v5 buys recall with about twice the open-eye false alarms, and its AUC
is lower on both splits. This is a target-domain ranking regression, not just a
threshold shift. **v5 is held; v4 remains the safer default; the applied
threshold stays 0.50.** Evidence: `data/audit/fl3d/README.md`.

## The model and the crop

- **ODD (OCEC)**: v4 54,976 B int8 at 32x32 is what `firmware/models/ocec.espdl`
  contains and what `firmware/prebuilt/drowsiness.bin` embeds. The v5 candidate
  (86,976 B at 48x48) was flashed and smoke-tested on COM9 on 2026-12-05, then
  held back because the FL3D target-domain test favours v4 at 0.50.
- **Crop**: side = 1.5 × 0.403 × IOD = 0.604 × IOD. Median IOD 61.5 px at 68° FOV.
- **PFLD-68**: 831 808 B, Pearson +0.930 with MediaPipe, MAE 1.74°.
- **Int8**: +0.0025 balanced acc on MRL test, −0.0062 on self; AUC unchanged.

## The alarm timeline

The 2026-11-23 separate closure test (`t2d_closed.log`, §7.4.2):

```
31 133 ms  closure starts → run=250 ms → perclos=0.043 → alarm=SILENT
32 323 ms  closure ≥ 1000 ms → MICROSLEEP → run=1200 ms → perclos=0.093 → alarm=CONTINUOUS
47 653 ms  closure ≥ 13 s → perclos=0.457 → alarm=CONTINUOUS (held)
48 843 ms  eyes open → perclos=0.465 → DROWSY → alarm=CONTINUOUS (held)
55 013 ms  awake 6 s → perclos=0.404 → AWAKE (latch forced off)
58 683 ms  3 s quiet → alarm=SILENT
113 633 ms still AWAKE → perclos=0.026 → no re-arm
```

## The head-down timer timeline

The 2026-11-24 positive control (`t_unv_pos3.log`, §7.5.6): the head drops out
of frame, then the driver sits up.

```
24.5 s   head fully down, eyes unreadable → uvs starts climbing
34.55 s  uvs >= 10 s → unv=PROMPT (one 400 ms tone, alarm=PROMPT captured)
54.98 s  uvs >= 30 s → unv=ALARM  (alarm=CONTINUOUS)
92.0 s   eyes observable again, ~1 s of it → unv=IDLE, alarm=SILENT
```

Level is `UNRELIABLE` on every row; `MICROSLEEP`/`DROWSY` never appear (PERCLOS
peaked at 0.79 but coverage was 0.02, so the reliability gate held). An
independent 1 Hz replay of the shipped policy reproduces prompt and alarm.

## The decision logic bug (run_dense)

- **Before**: `m_run_obs` (capped at 250 ms/frame) vs `now - m_run_start` (real ~300 ms/frame) → density 0.82 < 0.85, never passed.
- **After**: `m_run_obs` vs `m_run_span` (both capped) → density 1.0, passed at 1.2 s.
- **Test**: `test_microsleep_at_low_frame_rate` now passes; suite 1 438 checks.

## The re-arm defect (fixed)

- **Observed**: after a real closure, reopening the eyes left PERCLOS ≈ 0.44 in the 60 s window. When coverage recovered, the old logic re-latched `DROWSY` and sounded `SLOW_BEEP` for ~29 s while the subject sat awake.
- **Fix**: `wake_reset_ms = 5000` counts continuous *observed open* time. Five seconds of it marks `recovered` and forces the drowsy latch off until PERCLOS drains to ≤ 0.15. Microsleep is checked first and still fires immediately on a new closure.
- **Verified**: hardware §7.4.2 — `AWAKE` at PERCLOS 0.404, `SILENT`, no re-arm for 55 s; host `test_no_rearm_while_awake_after_recovery` fails on the old logic. Suite 1 438 checks.

## Still needed to see the alarm work

1. Press BOOT while `alarm=CONTINUOUS` (skipped at the owner's request on 2026-11-23).
2. Fit and verify an audible buzzer on GPIO21.
3. Get a second subject or a different camera height.
4. Run the 5 s export against MySQL.
5. Build the SD ring buffer and `/api/snapshot` + MJPEG.

## Conclusion

The classifier, the observability gates, the PERCLOS/microsleep alarm, and the
re-arm fix work on real hardware for one subject in visible light. The three
behaviours were also tested separately: eyes open (no alarm), both closed
(alarm at 1.2 s, release, no re-arm), and a real yawn (counted once, no alarm).
What remains is not conceptual, but it is not cosmetic either: the BOOT-button
ACK, an audible buzzer and a second subject are unverified, and the transports
have only been through one hotspot session, not a soak. It is ready for a
single-subject bench demonstration, not for a production claim.

## Safety standard baseline

`docs/safety_conformance.md` names the two published documents that define
"detects drowsiness well enough" in numbers — EU 2021/1341 (DDAW) and Euro NCAP
2026 Driver Monitoring — quotes the clauses, and records the measured distance
for each. Read that file before changing any threshold; the numbers there are
the fixed reference, not an opinion.

The two findings worth carrying in your head:

- The device is not conformant, and the binding constraint is **evidence
  volume**, not model quality. There are 0.107 h of self-recorded video against a
  30–100 h requirement, and **zero KSS ratings anywhere in the repo**, while both
  standards define the drowsiness threshold in KSS.
- `ocec.init()` failing still kills the board silently. A monitor that dies
  quietly is worse than no monitor, and a constant failure indication is a named
  requirement (DDAW 3.5.1/3.5.3). That is the cheapest real safety gain left.