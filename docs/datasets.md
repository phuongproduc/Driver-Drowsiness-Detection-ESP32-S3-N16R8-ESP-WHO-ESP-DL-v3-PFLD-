# Datasets

## What we use

### MRL Eye Dataset  *(primary training source)*
- 84,898 grayscale near-infrared eye crops, 37 subjects, ~85×85 px.
- 42,952 open / 41,946 closed — verified by counting, not assumed.
- Download: `http://mrl.cs.vsb.cz/data/eyedataset/mrlEyes_2018_01.zip` (326 MB).
- Licence: **research use**. Do not redistribute, do not commit.
- Field legend is the `annotation.txt` shipped inside the archive:
  `subject_image_gender_glasses_eyestate_reflections_lighting_sensor`,
  with **eye state 0 = closed, 1 = open**.

Two traps that cost time and are worth remembering:

1. **Ordering.** Members are stored subject by subject and, within a subject,
   every closed frame precedes every open frame. Subject `s0001` is 1,841
   closed followed by 1,401 open. A 2,000-file prefix therefore looks 91%
   closed and suggests a label bug that does not exist. `--limit` is a prefix
   cut, not a sample.
2. **Framing.** MRL crops are tight (eye fills the frame). The device patch is
   a 1.5× box around the eye, so the eye fills ~2/3. Importing MRL as-is would
   teach a different composition than inference sees, so `match_framing()`
   pads to the deployment fill fraction *before* resizing.

### RT-BENE  *(second domain: visible light, cross-domain test)*

- 17 subjects, 243,714 visible-light eye images: 218,548 open, 10,444 closed,
  14,722 uncertain. Subject `s006` is marked `discarded`; the importer skips it,
  leaving 16 usable subjects and 228,274 patches (left + right eye; 205,586
  open / 9,114 closed / 13,574 uncertain).
- Eye crops are tight and non-square (typically 60×36 RGB); the importer pads
  them to the same 1.5× deployment framing before the 32×32 resize.
- Official metadata: `rt_bene_subjects.csv` (subject, label CSV, left/right
  paths, training/validation/discarded, fold). The fixed, subject-disjoint split
  is: validation subjects → `test`, training subjects fold 0 → `val`, fold 1/2
  → `train`. The `fold` column is kept for a later grouped-CV run.
- Labels are per frame: `0.0` open, `1.0` blink/closed, `0.5` annotator
  disagreement (imported as `-1` and never trained or scored).
- Download: <https://zenodo.org/records/3685316> (about 836 MB for the 16
  usable subjects; 934 MB including the discarded subject).
  `tools/data/download_rtbene.ps1` downloads only the metadata and the 16
  usable subjects.
- Licence: **CC BY-NC-SA 4.0 — research use only, commercial use not
  permitted. Do not redistribute.** See `data/raw/rtbene/README.md`.
- Import: `python -m tools.data.rtbene` → `data/crops/rtbene/`,
  `data/manifests/rtbene.csv`.
- Caveat: this is the `noglasses` subset. It is a *second visible-light domain*
  and a cross-domain check, not the target camera, not an in-vehicle framing,
  and not a replacement for the 4-subject MRL test split or a target-domain
  test set.
- **Current role: zero-shot test only.** No v2 model was trained or fine-tuned
  on it. The train/val folds are reserved for a future class-weighted
  fine-tune; that model must be re-evaluated on MRL and RT-BENE before any
  deployment claim, and a fine-tune is not implied by adding the dataset.

### Bina Nusantara / Raspberry Pi 5  *(external target proxy, test only)*

- Public: <https://data.mendeley.com/datasets/chvz7vh2dc/1>, DOI
  `10.17632/chvz7vh2dc.1`, **CC BY 4.0**.
- Paper: 32 participants, five illumination levels (0, 28, 45, 86, 615 lux),
  Raspberry Pi 5 + Camera Module 3, 640x480 @ 30 fps, vehicle dashboard at
  60 cm, visible + 850 nm IR, glasses/hat/hijab variants.
- We use `other_testing.zip` (1.16 GB): 47 timestamped sessions, 16,844
  labelled frames, **33,430 eye patches** (29,042 open / 4,388 closed).
  The small `training.zip` / `testing.zip` files are three-person Edge Impulse
  samples and are not the target-proxy test set.
- Import: `python -m tools.data.rpi_drowsy --zip ...` -> `data/crops/rpi_drowsy/`,
  `data/manifests/rpi_drowsy.csv`; session metadata:
  `data/manifests/rpi_drowsy_sessions.csv`.
- **Critical caveat:** the archive has **no participant IDs**. Splits are
  session-disjoint, not subject-disjoint. The 47 sessions include repeated
  captures of the 32 participants. The vehicle is stationary and the camera is
  not the OV5640. This is target-domain *proxy* evidence, never a 32-subject
  generalisation claim.
- **Current role: zero-shot test only.** No training, fine-tuning or threshold
  copying. The result is in `docs/results.md` section 3.3; source/access
  details are in [`target_domain_sources.md`](target_domain_sources.md).

### FL3D  *(new target-domain driver-state evaluation, evaluation only)*

- Public: <https://www.kaggle.com/datasets/matjazmuc/frame-level-driver-drowsiness-detection-fl3d>,
  **CC BY-SA 4.0**, downloaded 2026-12-06. It is derived from NITYMED
  (CC BY 4.0): 21 drivers, real cars, night-time, 25 fps, 130 videos.
- 53,331 labelled face frames from NITYMED. Labels are `alert`, `microsleep`
  (closed eyes by construction), and `yawning`; blinks were removed. The five
  FL3D landmarks and a hand-checked face box are included.
- Imported as 0.604 x IOD eye crops at 48x48, matching the target framing:
  `python -m tools.data.fl3d --split test` and `--split train`.
- `data/manifests/fl3d_test.csv`: 2,502 official held-out frames, 5 video IDs,
  4,288 alert/microsleep patches (832 closed). Only 2/5 IDs have microsleep;
  the other 3 are open-eye FPR only. The card says 3 new + 2 repeat drivers but
  does not map which IDs are which.
- `data/manifests/fl3d_train.csv`: 48,327 train-split frames, 39 video IDs,
  87,114 alert/microsleep patches (16,148 closed); 17/39 IDs have microsleep.
  This is a larger external support set, not a subject-disjoint test.
- **Critical caveats:** driver-state labels, not per-eye human labels; video IDs
  are not verified participant IDs; night-time compressed cabin video, not the
  project camera; the 3 open-only test IDs have no closed-eye frames, and the
  card does not map them to new/repeat drivers; the train split can contain
  repeated drivers. See `data/raw/fl3d/README.md` and
  `data/audit/fl3d/README.md`.
- **Current role: evaluation only.** No training, fine-tuning, calibration fit,
  or threshold copying. The fixed 0.50 comparison is in
  `data/audit/fl3d/README.md`; v4 wins, and v5 is not promoted.

### CEW  *(image-level visible-light stress test, test only)*

- 2,423 subjects, 4,846 eye patches (2,384 closed / 2,462 open), 24×24 web
  images; left and right eyes are separate patches.
- Source:
  <http://parnec.nuaa.edu.cn/_upload/tpl/02/db/731/template731/pages/xtan/ClosedEyeDatabases.html>
  (eye-patch RAR, 2.6 MB; direct Google Drive id
  `1Z5hZZnkN4VycK-mOOzUX1Zuwty8BEePy`). **Research only; do not redistribute.**
- Import: `.venv-ppq\Scripts\python.exe -m tools.data.cew --raw <extracted>/dataset_B_Eye_Images`
  -> `data/crops/cew/`, `data/manifests/cew.csv`.
- Result: 87.17 % balanced, AUC 0.9552, but best sweep threshold 0.20 and
  corr(luma, p_closed) +0.332. Test-only; no training or threshold copying.
  Details: `docs/results.md` section 3.4.

### Eyeblink8  *(video-domain stress test, test only)*

- 8 videos, 4 individuals, 408 blinks, 70,992 annotated 640×480 frames, GPL-3.0.
- Source: <https://www.blinkingmatters.com/research>; archive:
  <https://www.blinkingmatters.com/files/upload/research/eyeblink8.zip> (312 MB).
- Import: extract, then
  `.venv-ppq\Scripts\python.exe -m tools.data.eyeblink8 --raw <extract>/eyeblink8`
  -> `data/crops/eyeblink8/`, `data/manifests/eyeblink8.csv`. Default stride 5.
- Result: 87.79 % balanced, AUC 0.9789, closed recall 77.67 % at 0.50;
  best sweep point 0.15; per-folder 87.11 % ± 5.55 % (worst 75.19 %).
  Calibration (`run_lab --section eyeblink8`) valid 1/8; 0.50 stays. Test-only.
- Caveat: label 1 is the `FC == C` fully-closed flag; label 0 means "not
  fully closed" and includes partial closures, so this is a frame-level blink
  stress set, not a clean open/closed label source. Archive folder IDs are
  **not** participant IDs; only four individuals, so no subject-generalisation
  claim. Details: `docs/results.md` section 3.5.

### Self-recorded video  *(calibration only)*
One subject (the author). Used to measure and narrow the visible-light domain
gap and to tune thresholds. It is **never** quoted as a generalisation result
and never mixed into a subject-independent metric.

Recording protocol (needed before `make_dataset` can produce anything useful):
- 1080p30, rear camera, **no digital zoom**, 50–60 cm from the face.
- Three lighting conditions: daylight, indoor lamp, screen-lit dim room.
- Five behaviours, ~20 s each: straight gaze, slow blinks, 3 s closures,
  repeated yawns, slow head nods.

### What was actually recorded

Two portrait clips, one subject, phone held close, no glasses:

| file | geometry | length | condition |
|---|---|---|---|
| `data/raw/self/face_1.mp4` | 728×1092 @ 29.89 fps, 2747 frames | 91.9 s | dim indoor |
| `data/raw/self/face_2.mp4` | 638×948 @ 29.96 fps, 3694 frames | 123.3 s | bright, white background |

Both contain straight gaze, blinks, deliberate multi-second closures, yawns and
head-down movements. Because the phone is held close, the native inter-ocular
distance is 190–240 px; the device operating point is 62 px. `probe.py` and
`make_dataset --fit auto` therefore rescale each clip **once**, by its own
median IOD, before cropping — never per frame, which would erase the
distance variation the model must tolerate. See `docs/results.md` §1 for the
measured numbers.

Two further clips were recorded later wearing **spectacle frames**. They are
evaluation only — no training, no fine-tuning — because the question was "does
the existing operating point survive glasses", not "teach it glasses":

| file | geometry | length | condition |
|---|---|---|---|
| `data/raw/self/face_glass_1.mp4` | 702×1002 @ 29.87 fps, 2600 frames | 87.1 s | indoor, spectacle frames |
| `data/raw/self/face_glass_2.mp4` | 588×868 @ 29.86 fps, 2513 frames | 84.2 s | indoor, spectacle frames |

Their manifests (`face_glass_1.csv`, `face_glass_2.csv`, 3 410 patches) carry
`glasses=1` and an empty split so they cannot be picked up by a training run.
The result — 97.9 % / 99.2 % closed recall with 1.8 % / 0.0 % confidently-open
closed eyes — is in `docs/results.md` §6.1, and it is why these clips remain
evaluation-only. A public glasses/reflection shortlist now exists but has not
been imported; see [`public_glasses_datasets.md`](public_glasses_datasets.md).
MRL's own glasses subset is already in training, but the reflection-domain
failure is not solved by adding more of it.

Derived splits (subject `self`, so these are calibration/test-of-domain data):

| session | clip | split | patches |
|---|---|---|---|
| `self_bright` | face_2 | train (oversampled 4× when fine-tuning) | 2464 |
| `self_dim` | face_1 | test (never trained on) | 969 |
| `face_glass_1` | face_glass_1 | eval only (empty split) | 1734 |
| `face_glass_2` | face_glass_2 | eval only (empty split) | 1676 |

### Still missing, and what it blocks

| missing | blocks |
|---|---|
| *human* labels for the glasses clips | the teacher there is MediaPipe's EAR, so the agreement measured is model-vs-teacher; `glass_verify.csv` (60 rows) is the start |
| backlit / night clip | the low-light arm of the observability gate beyond 47 % usable |
| other people **in the target domain** | any person-independent target-camera claim. RT-BENE gives 16 visible-light subjects; RPi5 gives a 47-session cabin proxy but no participant IDs. Neither is the OV5640 in a Vietnamese car |
| a true target calibration session (>= 20 frames/class per driver) | validating the 5 pp calibration gate on the deployment camera and cabin |
| in-vehicle framing at the target FOV (face small, off-axis, steering wheel) | realistic IOD and head-pose distributions; the RPi5 set is a 60 cm dashboard proxy, not the final mount |

## What we do **not** use

| Dataset | Why not |
|---|---|
| NTHU-DDD | non-commercial licence, cannot redistribute |
| Kaggle NTHU-DDD multi-class mirror (`samymesbah`) | **audited, not used for claims**: 4 real-NTHU subject IDs only, train-only, no official test split, behaviour labels not eye-state, license Unknown |
| YawDD | in-car but yawning/talking/normal labels only; no eye-closure labels, so it cannot train or test OCEC |
| 300W / WFLW / AFLW2000-3D | research-only, and not needed for eye state |

CEW is used as a test-only visible-light stress set (see above), not as a
target-domain set. YawDD is open access on IEEE DataPort, but it is only a
yawn/head-robustness set; never relabel its normal videos as open eyes. Record
how any restricted set was obtained in this file. Consent, retention and
redistribution are covered in [`ethics.md`](ethics.md).

## Derived artefacts

| Path | Content |
|---|---|
| `data/crops/mrl/*.png` | 84,898 patches, 32×32 grayscale, deployment framing |
| `data/manifests/mrl.csv` | one row per patch + subject/split/glasses/lighting/quality |
| `data/crops/rtbene/*.png` | 228,274 visible-light patches, 32×32 grayscale, deployment framing |
| `data/manifests/rtbene.csv` | one row per eye patch + subject/split/fold/eye/raw label/quality |
| `data/crops/rpi_drowsy/*.png` | 33,430 target-proxy patches, 32×32 grayscale, deployment framing |
| `data/manifests/rpi_drowsy.csv` | one row per eye patch + session/eye/label/quality; `session` is not a participant ID |
| `data/manifests/rpi_drowsy_sessions.csv` | 47 sessions + lux/angle/accessory/gender from the paper's summary |
| `data/models/cv/rpi_drowsy_report.csv` | per-session target-proxy accuracy/AUC/FPR |
| `data/crops/cew/*.png` | 4,846 CEW eye patches, 32×32 grayscale, deployment framing |
| `data/manifests/cew.csv` | one row per CEW eye patch + subject/eye/label/quality |
| `data/crops/eyeblink8/*.png` | 28,378 Eyeblink8 eye patches, every 5th frame, 32×32 grayscale |
| `data/manifests/eyeblink8.csv` | one row per Eyeblink8 patch + folder/eye/label/quality |
| `data/crops/self_bright`, `data/crops/self_dim` | 3433 patches from the two clips, device domain |
| `data/manifests/self_*.csv` | one row per patch + split, `fit_scale`, EAR, IOD, quality |
| `data/raw/self/probe.json` | native vs device-domain measurements per clip |
| `data/raw/self/nod.csv`, `nod.json` | per-frame head pitch and the two 2D nod proxies, 4 clips (`docs/results.md` §8.7) |
| `data/raw/self/pnp_landmarks.csv` | per-frame device-domain landmarks + teacher pitch, 561 frames, input to `firmware/test/pnp_real_check.cpp` |
| `data/raw/self/pnp_sweep_landmarks.csv` | the same landmarks for rotations applied by construction, the nod measurement's ground truth |
| `data/audit_mrl.html`, `data/audit_self.html` | contact sheets for eyeballing labels |
| `data/verify.csv` | 300 rows to hand-label, for measuring teacher error rate |

Splits are subject-disjoint and shuffled with a fixed seed (`make_splits`,
seed 0): 29 train / 4 val / 4 test subjects. Hashing subjects was tried first
and produced 34/2/1 with a 92-open-eye validation set — with only 37 groups a
uniform hash is not stratified, so it was replaced.
