# Public glasses / eye-state datasets

Status: **2026-12-06 — shortlist updated with one imported target-domain set.**
FL3D is now downloaded and evaluated, but it is **not a glasses-specific eye-state
dataset** and it is not a subject-disjoint test. It does not replace the
shortlist below. The canonical model decision remains **v4**: the new FL3D
target-domain data at 0.50 favours v4 over the v5 candidate, so v5 is held. See
`data/audit/fl3d/README.md`. The purpose of this note is still to answer the
narrower question: *which public sources could actually add
glasses/reflection eye-state data, and what blocks each one?*

This note complements [`target_domain_sources.md`](target_domain_sources.md)
(which is about testing the deployed eye-state path) and
[`datasets.md`](datasets.md) (which describes the data already imported).

## Hard constraints

- **MRL is the only current training source.** RT-BENE is a no-glasses
  visible-light domain; CEW, Eyeblink8 and RPi5 are **test-only**.
- MRL already contains **24,001 glasses patches** (14,268 closed / 9,733 open).
  A 2× glasses oversampling run was rejected: balanced accuracy rose
  94.46 %→95.29 % but glasses FPR rose 26.44 %→31.60 %. More MRL glasses is not
  the missing piece; the missing piece is glasses/reflection data from a
  different capture domain.
- No training, fine-tuning, threshold copying or calibration fitting on
  CEW/Eyeblink8/RPi5. No NTHU-DDD, Kaggle NTHU mirror or full UTA-RLDD archive.
- Any new set must be **subject-disjoint** from validation/test. Video IDs are
  not automatically subject IDs; confirm before splitting.
- Do not lower the global 0.50 threshold or claim target-domain, production or
  36-subject generalisation from a public set.
- Licence, consent, retention and redistribution need to be resolved before a
  download is imported. Commercial use is unresolved for this project.
- Further architecture/fine-tune sweeps over existing public data are stopped.
  A new set is only a reason to run a **gated** experiment, not a reason to
  reopen broad sweeps.

## Shortlist

| Priority | Dataset | Positive for this project | Glasses | Labels | Access / licence | Verdict |
|---|---|---|---|---|---|---|
| 1 | **FatigueView** | Driver/DMS domain, IR + RGB, 10 cameras, >50 % glasses, explicit IR light spots on glasses | >50 % of 80 participants | Per-frame eye status (open / closure / squinting), eye landmarks, blinking, drowsiness; 68 face landmarks | Videos via Baidu (code `qwba`), 1,000+ h; only yawning JSON is public; eye-status JSON not yet released; repo MIT, dataset terms not explicit | **Best target-domain match, not yet usable.** Request a small glasses subset + eye-status/blink annotations. Do not download the full archive. |
| 2 | **mEBAL2** | Largest labelled glasses source; NIR + RGB; 58 glasses subjects | 58 / 180 (32.2 %) | 21,100 blink / no-blink crops; 19-frame events; eye crops, 68 landmarks, boxes | Signed licence agreement to `atvs@uam.es`; research use | **Best auxiliary-training candidate.** Verify that the 21,100 crops include glasses subjects and that labels can be mapped to the manifest schema. Domain is e-learning, not cabin. |
| 3 | **Researcher's Night** | Real-world clutter, head motion, occlusion, ~20 % glasses; per-eye closure flags | ~20 % of people; no per-video glasses flag | Per-frame per-eye `FC=C` (fully closed) / `NV`; face and eye boxes; blink intervals | GPL-3.0; available on demand from `blinkingmatters.com` | **Best real-world glasses set.** Full closure can be used as closed; open frames outside blink intervals; skip partial/uncertain frames. Confirm video-to-subject mapping. |
| 4 | **SPECFACE** | 60 subjects, **all** wearing spectacles; natural glare/secondary reflection; open and closed eyes | 60 / 60 | Image-level open/closed eye; illumination, pose, expression, occlusion | Request form to the “concerned authority”; licence not stated in the paper | **Best all-glasses stress test.** Still images, not video; treat as external test, not a training replacement. Request label/folder mapping and licence. |
| 5 | **ZJU Eyeblink** | Frontal with/without glasses and upward view; controlled comparison | 20 subjects × 4 clips | 261 annotated blinks; intervals | GPL-3.0; on demand | **Small cross-glasses smoke test only.** 320×240; too small for training; no subject-generalisation claim. |
| 6 | **Indian facial database (spectacle problems)** | 58 subjects, 123,213 images, with/without spectacles, 3 illumination levels, glare/occlusion | 58 subjects | **No eye-state labels** in released metadata (gender, illumination, spectacles, session only) | CC BY; direct Google Drive; v1 271 images, v2 ~1.9 GB | **Not a drop-in eye-state set.** Potentially useful for reflection augmentation or hard negatives only after labels are audited. |
| 7 | **PopEYE** | Clean NIR ocular images, open/closed, CC BY 4.0 | Not a glasses set | Per-image open/closed | Zenodo, direct; ~3.66 GB | NIR eye-state diversity only. Does not address the glasses/reflection failure. |

## Direct-download / no-request track

If the requirement is “do not spend time on licence requests”, these are the
direct-download options found. The glasses/eye-state rows do **not** replace the
shortlist above; they are auxiliary/augmentation material at best. FL3D is
different: it is a target-domain driver-state evaluation set, not a
glasses-specific eye-state set.

| Source | What is downloadable | Eye-state labels | Glasses | Main problem |
|---|---|---|---|---|
| **Kaggle Open/Closed Eyes** <br>`sehriyarmemmedli/open-closed-eyes-dataset` | 174,756 cropped 90×90 RGB images (133,103 open / 41,653 closed), 1.52 GB; Apache 2.0; Kaggle account required, no licence email | Yes, image-level open/closed | Mixed; the data card explicitly includes “has glasses but eye clearly visible” as open and “has glasses and eye totally invisible” as closed | **No subject IDs**; provenance/consent not documented; “closed behind glasses” is often unreadable, not a clean closure; train/val/test are shuffled by image, so identity leakage is possible |
| **MeGlass** <br>`mantasu/meglass` | 47,917 face images from 1,710 identities (14,832 black-eyeglasses / 33,085 no-glasses); test 6,840; CC BY-NC 4.0; 14.3 GB | **No** | Yes, per-image glasses label and subject ID | Face-recognition images, not eye crops; eye state not labelled; only potentially useful as **open-eye glasses hard negatives** after auditing |
| **Indian facial database** | 58 subjects, 123,213 images, with/without spectacles, glare/occlusion; CC BY; Google Drive | **No** | Yes | No eye-state labels; cannot train OCEC as-is |
| **SynGlass** <br>`asergiu/SynGlass` | 128 avatars × 867 eyeglass models; 22,304 test renders; lens/frame masks; CC BY-NC 4.0; test shards direct | **No** | Yes, synthetic glasses/lens masks | 1.3 TB total; synthetic, near-frontal; useful only for **synthetic reflection augmentation** on MRL, not as labelled eye-state data |
| **PopEYE** | 14,976 NIR ocular images (1,790 closed); CC BY 4.0; Zenodo direct | Yes | **No** | Not a glasses/reflection solution |
| **FL3D** <br>`matjazmuc/frame-level-driver-drowsiness-detection-fl3d` | 53,331 night-time in-car frames, 645 MB; CC BY-SA 4.0; Kaggle direct | Driver-state alert/microsleep, not per-eye | Some NITYMED drivers wear glasses; no per-frame glasses label | Official test is 5 video IDs (3 new + 2 repeat), only 2 with microsleep; video IDs are not verified participant IDs; at 0.50 v4 beats v5 |

The important negative result still holds for the glasses question: **no
direct-download set has glasses + clean per-frame per-eye state + subject IDs.**
FL3D adds a direct target-domain **driver-state** set, but its labels are not
per-eye and it does not identify glasses per frame. The Kaggle Open/Closed set
is the only direct set with both glasses and per-eye labels, but it cannot
support a subject-disjoint claim and its “closed” class includes eyes that are
merely hidden behind glasses. If it is used at all, it must be a one-off
auxiliary ablation, with MRL/RPi5 as the evaluation, and **no
subject-generalisation claim**. It must not be used to pick a firmware
threshold.

For hard negatives, **MeGlass** is more defensible than the Kaggle set because
it has 1,710 identity IDs and a glasses label. It still has no closed-eye
labels, so a hard-negative-only run is a bias experiment, not a replacement
training set.

## What each source actually contains

### 1. FatigueView — target-domain driver data

- **Paper:** *FatigueView: A Multi-Camera Video Dataset for Vision-based
  Drowsiness Detection*, IEEE T-ITS 24(1), 2023, DOI
  `10.1109/TITS.2022.3216017`;
  <https://github.com/FatigueView/fatigueview>.
- **Managers:** Chenyu Zhu `<zhuchyusebastian@gmail.com>` and Cong Yang
  `<yangcong955@126.com>` (listed in the public README).
- **People:** 60 training participants (36 M / 24 F) and 20 test participants
  (10 M / 10 F); **more than half wore glasses**. The paper explicitly says IR
  light spots on glasses degrade eye-based features.
- **Capture:** 5 RGB + 5 IR cameras (front, left, top-left, up, down); 640×480
  at 25 fps; 50–70 cm; 1,384 h (≈124 M frames); training is acted in a
  simulated DMS, test includes simulated and **Test-Real** driving.
- **Annotations:** hierarchical, per-frame elements include eye status
  (open / closure / squinting), eye and face landmarks, head pose, face/hand
  boxes; sets/events include blinking, yawning, nodding and drowsiness levels.
  The paper benchmarks eye status on RGB-Front and IR-Front in a
  subject- and camera-independent protocol.
- **Reality check:** the GitHub release only has **yawning.json** at present;
  `blinking.json` is still unchecked. The full videos are on Baidu and the
  archive is too large to download “just to inspect”. The repository is MIT,
  but the dataset's own terms are not stated; the paper says participants
  consented to public research use.
- **What to do:** ask the managers (Chenyu Zhu / Cong Yang) for (a) the
  eye-status and blinking annotation files and (b) a **5–10 subject, glasses-
  positive, IR-Front + RGB-Front subset** from Test-Real. Evaluate v4 zero-shot
  first. Do not train on it until the annotations and terms are confirmed.

### 2. mEBAL2 — labelled glasses auxiliary set

- **Paper:** Daza et al., *mEBAL2 Database and Benchmark: Image-based
  Multispectral Eyeblink Detection*, Pattern Recognition Letters, 2024;
  <https://github.com/BiDAlab/mEBAL2>.
- **People:** 180 students; **58 (32.2 %) wear glasses**; average age 22.2.
- **Content:** 21,100 events (10,550 blink / 10,550 no-blink); 19 frames per
  event; 1 RGB + 2 NIR cameras at 1280×720 / 30 Hz; 2.4 M frames in total;
  per-frame face boxes, 68 landmarks and cropped eye regions; EEG metadata.
- **Access:** download the licence agreement, sign/scan it, email it to
  `atvs@uam.es` with the requested details, then use the issued credentials.
  Research use; do not assume commercial rights.
- **Why it matters:** it is the largest public source with both **labelled
  blink/no-blink data** and a meaningful glasses subset. The NIR arm is closer
  to the MRL/OV5640 domain than RGB-only web sets.
- **Caveats:** e-learning capture, close camera, young seated subjects; not a
  cabin. The 21,100 crops are event-level, not a continuous video label stream.
  Glasses metadata is per subject; verify that the released crops actually
  include the 58 glasses subjects. Do not train on the test subjects of any
  MRL split.

### 3. Researcher's Night — real-world per-eye closure

- **Source:** <https://www.blinkingmatters.com/research> (GPL-3.0; on demand).
- **Content:** 107 videos, ~223,000 frames, 640×480, 15 and 30 fps variants;
  1,849 annotated blinks; around **20 % of people wear glasses**; cluttered
  background, natural head motion, occlusion, talking, voluntary long blinks.
- **Labels:** annotation rows contain frame ID, blink ID, non-frontal flag,
  `LE_FC`/`RE_FC` (fully closed, 90–100 %), `LE_NV`/`RE_NV` (not visible),
  face box and eye corners. This permits a useful **full-closure vs open**
  label: closed where `FC=C`; open outside blink intervals; drop `NV` and
  partial/uncertain frames.
- **Caveats:** the labels are per blink interval, not a clean continuous
  open/closed mask; some people are in the same video; confirm video→subject
  IDs before splitting. Home/event domain, not car. GPL-3.0 is permissive but
  privacy/consent and GPL obligations still need review.
- **What to do:** request it, compare v4 on the glasses videos zero-shot, then
  decide whether it is worth adding as an auxiliary training set. It is a much
  better hard-domain test than another CEW/Eyeblink8 sweep.

### 4. SPECFACE — all-glasses reflection test

- **Paper:** Dasgupta et al., *SPECFACE — A Dataset of Human Faces Wearing
  Spectacles*, arXiv:1509.04853.
- **Content:** 60 subjects, all wearing spectacles; natural and controlled
  glare/secondary reflection; **open and closed eye** images; illumination
  80–8,000 lux; pose, expression, occlusion and spectacle variations; two
  smartphone resolutions (640×480 and 1920×1260).
- **Access:** an online request form/link is released to the “concerned
  authority”; the paper does not state a licence. The public page may be stale.
- **Why it matters:** it directly targets the failure mode — glasses + glare +
  closed eyes — with 60 subjects, not one self-recording. It is the best
  external **false-positive/recall** check for the glasses subset.
- **Caveat:** still images, not a video stream; no per-frame sequence; subject /
  illumination / pose / state mapping must be obtained. Use as **test-only**.
  Do not tune the global threshold on it.

### 5. ZJU Eyeblink — small glasses smoke test

- **Content:** 20 individuals, 80 short videos, 4 clips per person (frontal
  without glasses, two frontal glasses types, upward view); 320×240 at a
  nominal 30 fps; 261 annotated blinks.
- **Access:** GPL-3.0, on demand from the same `blinkingmatters.com` page.
- **Use:** a cheap cross-glasses sanity check. It is too small and too
  low-resolution to train or to support a subject-generalisation claim.

### 6. Indian facial database — direct, but no eye-state labels

- **Paper/source:** *An Indian facial database highlighting the Spectacle
  Problems*, IEEE DataPort, DOI `10.21227/ay8v-kj06`.
- **Content:** 58 subjects; v2 has 123,213 images with/without spectacles,
  high/medium/low illumination, two sessions, occlusion/glare/secondary
  reflection; v1 has 271 images. Files are on Google Drive; **CC BY**.
- **Blocker:** the released metadata is `SXX_G_I_S_NUM_A` — subject, gender,
  illumination, spectacles, image number, session. It does **not** encode eye
  open/closed. It is a face/spectacle database, not an eye-state database.
- **Possible use:** hard negatives for open eyes behind glasses, or a source
  for synthetic reflection augmentation, **only after** eye state is audited.
  It cannot train OCEC as-is. Do not treat “with spectacles” as “closed”.

### 7. PopEYE — NIR eye-state only

- 22 subjects, 14,976 NIR ocular images (1,790 closed), 772×520, CC BY 4.0,
  <https://zenodo.org/records/18595048>.
- Useful for NIR open/closed diversity, but it is **not** a glasses/reflection
  solution. Do not prioritise it over mEBAL2/FatigueView.

## Sources considered and not selected

- **NTHU-DDD / Kaggle NTHU mirror / full UTA-RLDD**: prohibited or excluded by
  the project constraints above. Do not download them for this task.
- **HUST-LEBW / MPEblink**: in-the-wild clip-level blink detection, no
  per-frame open/closed labels and no usable glasses annotation; evaluation
  only, and not better than the current CEW/Eyeblink8 checks.
- **DROZY / YawDD / DMD**: useful for NIR/lab, yawning or behaviour-level
  evidence, but not a frame-level glasses eye-state source. Keep them as
  secondary evidence.
- **OpenEDS / OpenEDS2020**: VR HMD, NIR, glasses metadata and closed-eye
  segmentation, but request-only and a very different camera geometry. Watch
  it; do not make it the first acquisition.
- **CEW / Eyeblink8 / RPi5**: already imported as test-only. Do not train on
  them; CEW/Eyeblink8 have only a small glasses subset, and RPi5 is a
  session-disjoint cabin proxy without participant IDs.

## Recommended acquisition order

1. **mEBAL2** — request the licence and ask two concrete questions: (a) do the
   21,100 crops include the 58 glasses subjects, and (b) are frame-level
   labels available for the 19-frame events? This is the most practical
   auxiliary-training set.
2. **SPECFACE** — request access and the label/folder map. This is the most
   direct all-glasses/glare test. Run v4 zero-shot; do not tune on it.
3. **FatigueView** — contact the managers for eye-status/blinking annotations
   and a small glasses-positive Test-Real subset. Only after that is it a
   target-domain evaluation; the full 1,000+ h archive is not a sensible first
   download.
4. **Researcher's Night / ZJU** — request both; use Researcher's Night as a
   real-world hard test (and possibly auxiliary training), ZJU as a small
   cross-glasses smoke test.
5. **Indian facial database** — download only if a concrete hard-negative or
   reflection-augmentation experiment is designed; it has no eye-state labels.

If none of the requests succeeds, the fallback is **not** another sweep over
MRL/RT-BENE. Use the already planned self-collection protocol (6–8 subjects,
two sessions, three glasses types, two lighting/reflection conditions,
subject-disjoint split) or a synthetic reflection augmentation experiment with
an explicit ablation. Either way, v4 stays canonical unless a new,
subject-disjoint evaluation shows a real gain.

## Gate before any training

1. Licence/consent recorded, raw data outside the repo, no redistribution. The
   FL3D evaluation copy under `data/raw/fl3d` is evaluation-only, not a training
   set; if it is ever used for training, move the raw copy outside the repo and
   record the CC BY-SA obligations.
2. Subject IDs confirmed; all frames from one person in one split.
3. Labels mapped to the manifest schema and audited; `-1` for uncertain.
4. Add `--aux-manifest` to `tools/train/grouped_cv.py` only when there is a
   real imported set; do not train on the test manifests.
5. Train with a small auxiliary weight, then evaluate **all** of: MRL grouped
   CV, RT-BENE, RPi5, CEW, Eyeblink8. Reject on any material regression; do not
   copy a new threshold into firmware.
6. The firmware currently embeds the **held v5 candidate**; v4 remains the safer
   default and the rollback in `backup/firmware-v4-20261205-200723/`. Do not
   promote or replace the model again unless the new evidence is strong and the
   deployment trade-off is explicit. If reverting, use the v4 bundle.
