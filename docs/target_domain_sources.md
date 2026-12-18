# Where to get target-domain data

This file answers a narrower question than [datasets.md](datasets.md): which
public sources can test the **deployed** eye-state path, and which still cannot
replace a real target-domain recording.

The short answer:

1. **FL3D** is the first new directly downloadable target-domain driver-state
   set found after the 2026-12-04 shortlist. It is real night-time in-car video
   with frame-level alert/microsleep labels and five held-out video IDs. It is
   **evaluation only**, not a subject-disjoint test: only 2/5 official-test IDs
   contain microsleep; the other 3 are open-eye FPR only, and the card does not
   map IDs to new/repeat drivers. At 0.50 v4 beats v5 on this set; see
   `data/audit/fl3d/README.md`.
2. **Bina Nusantara / Raspberry Pi 5** remains the closest
   deployment-geometry proxy. It is public and immediately downloadable, but it
   has no participant IDs, so it is session-disjoint only.
3. **NTHU-DDD** and **DMD** are the closest request-gated in-car/in-cabin IR
   sources, but neither is a drop-in eye-state dataset.
4. **UTA-RLDD**, **DROZY** and **YawDD** are secondary evidence. They do not
   provide frame-level eye closure in the target framing.
5. A true per-driver calibration claim still needs **local recordings from
   15-20 drivers**, but that is only for an exact deployment claim. It is not a
   requirement for finding a usable dataset: nationality, the OV5640 and the
   exact cabin mount are **not** dataset filters. For training/evaluation, use
   any public source whose labels match the task.
6. **Glasses/reflection sources do exist**, but none is imported yet:
   **FatigueView** is the closest target-domain match (driver/DMS, IR, >50 %
   glasses, explicit IR spots), while **mEBAL2**, **Researcher's Night**,
   **SPECFACE** and **ZJU** provide labelled glasses/eye-state data at different
   levels of access. See
   [`public_glasses_datasets.md`](public_glasses_datasets.md) for the shortlist,
   licences and blockers. None of them changes the v4 model without a gated
   subject-disjoint evaluation.

In other words: "usable dataset" and "exact target-domain claim" are two
different bars. This file lists both, but it does not require the second one
before downloading data.

## 1a. FL3D (public, direct, evaluation only, found 2026-12-06)

**The new target-domain dataset.** FL3D samples 53,331 night-time, real-car
frames from NITYMED and labels each one `alert`, `microsleep`, or `yawning`.
Microsleep frames are closed-eye by construction; blinks were removed.

| Item | Value |
|---|---|
| Record | <https://www.kaggle.com/datasets/matjazmuc/frame-level-driver-drowsiness-detection-fl3d> |
| Licence | **CC BY-SA 4.0** (source NITYMED is CC BY 4.0) |
| Source domain | 21 drivers, real cars, night-time, 25 fps, dashboard camera |
| Official test | 2,502 frames, 5 video IDs, 4,288 alert/microsleep eye patches after dropping yawning; only 2/5 IDs have microsleep |
| Train split | 48,327 frames, 39 video IDs, 87,114 alert/microsleep eye patches; 17/39 IDs have microsleep |
| Import | `python -m tools.data.fl3d --split test`, `--split train` |
| Evidence | `data/audit/fl3d/README.md`, `data/raw/fl3d/README.md` |

At the fixed 0.50 threshold, with yawning dropped:

| Split | Model | Pooled balanced | Closed recall | Open FPR | AUC |
|---|---|---:|---:|---:|---:|
| Official test | v4 | **92.98%** | 89.66% | **3.70%** | **0.9838** |
| Official test | v5 r48 | 82.75% | **95.19%** | 29.69% | 0.9549 |
| Train support | v4 | **89.26%** | 89.51% | **10.99%** | **0.9518** |
| Train support | v5 r48 | 85.67% | **94.49%** | 23.15% | 0.9379 |

v4 also wins balanced accuracy on 15 of the 17 train-split video IDs that have
both classes. The v5 recall gain costs roughly twice the open-eye false-alarm
rate and v5 has the lower AUC on both splits. This is a target-domain ranking
regression, not only a threshold shift. **Do not promote v5; keep v4 and 0.50.**

Caveats that travel with every number: the labels are driver-state labels, not
per-eye human annotations; video IDs are not verified participant IDs; the
official test has only 2/5 IDs with microsleep; the 3 open-only IDs cannot
measure closed recall, and the card does not map them to new/repeat drivers. The
train split can contain repeated drivers. FL3D is evaluation-only in this
project: no training, fine-tuning, threshold fitting, or calibration.

## 1. Bina Nusantara / Raspberry Pi 5 (public, immediate)

**Use it first.** This is the source behind the external result in
[`results.md`](results.md) section 3.3.

| Item | Value |
|---|---|
| Paper | *Annotated drowsiness detection dataset captured using Raspberry Pi 5* |
| Record | <https://data.mendeley.com/datasets/chvz7vh2dc/1> |
| DOI | `10.17632/chvz7vh2dc.1` |
| Licence | **CC BY 4.0** (checked in the Mendeley record) |
| Full test archive | `other_testing.zip`, 1.16 GB |
| Content | 32 participants, 47 timestamped sessions, 16,844 labelled frames, 33,430 extracted eye patches (29,042 open / 4,388 closed) |
| Capture | Raspberry Pi 5 + Camera Module 3, 640x480, 30 fps, vehicle dashboard, 60 cm, 850 nm IR, five illumination levels (0, 28, 45, 86, 615 lux) |
| Variants | top/bottom camera angle, no accessory / glasses / hat / hijab, male/female |

Why it matters: it is the first public set that matches the **camera geometry,
resolution, frame rate, face distance and day/night range** closely enough to
be useful before the real target data exists. It also has per-frame eye boxes,
so no teacher model is needed for the labels.

Download and import:

```powershell
New-Item -ItemType Directory -Force data\raw\rpi_drowsy | Out-Null
curl.exe -L -o data\raw\rpi_drowsy\other_testing.zip `
  "https://data.mendeley.com/public-files/datasets/chvz7vh2dc/files/0194ae03-b9bd-4c95-a6a2-080c5338594e/file_downloaded"

.\.venv-ppq\Scripts\python.exe -m tools.data.rpi_drowsy `
  --zip data\raw\rpi_drowsy\other_testing.zip
```

The record also has `training.zip` / `testing.zip`. Those are small Edge
Impulse exports from three named people; do **not** use them as the 32-subject
target-proxy test. Use `other_testing.zip`.

Evaluation:

```powershell
.\.venv-ppq\Scripts\python.exe -m tools.deploy.eval_domain `
  --onnx data/models/v4/ocec_int8ready.onnx `
  --manifests data/manifests/rpi_drowsy.csv --data-root data --sweep

.\.venv-ppq\Scripts\python.exe -m tools.adapt.rpi_report
.\.venv-ppq\Scripts\python.exe -m tools.adapt.mrl_report --name rpi_drowsy
.\.venv-ppq\Scripts\python.exe -m tools.adapt.run_lab --section rpi
```

**Caveat that must travel with every number:** the public archive has **no
participant ID**. The 47 sessions are timestamped and include repeated captures;
therefore a split here is session-disjoint, **not subject-disjoint**. Do not
turn the 47 sessions into "32-subject generalisation". The vehicle is
stationary, the camera is not the OV5640, and the drivers are not Vietnamese.
This is a target-domain proxy and nothing more.

## 2. NTHU-DDD (closest in-car IR, request required)

| Item | Value |
|---|---|
| Content | 36 subjects, about 9.5 h of simulated driving, day/night, bare face / glasses / sunglasses, IR |
| Labels | drowsiness-related video annotations, not a ready-made per-frame eye open/closed label |
| Access | licence PDF + email request from the NTHU page |
| Page | <http://cv.cs.nthu.edu.tw/php/callforpaper/datasets/DDD/> |
| Licence | non-commercial research; no redistribution |

Why it still matters: it is the best public match for **in-cabin IR and
day/night variation**. It is not a drop-in OCEC test set: the annotations are
for drowsiness behaviour, so eye-state labels would have to be derived (with a
teacher) and audited, which weakens any claim. Request it for robustness work,
not as a substitute for local calibration data.

A Kaggle mirror was audited on 2026-12-04 and is **not used for benchmark
claims**: 66,521 full-frame JPEGs under `train/`, only **four subject IDs**
(`001`, `002`, `005`, `006`), no validation/test split, no annotation files,
license **Unknown**, and labels only `drowsy`/`notdrowsy` with behaviour
subfolders. The four IDs appear to belong to real NTHU subjects, but a
four-subject, train-only subset is not the official 36-subject set, has no
public test labels, and cannot support eye-state validation.

## 3. DMD / Driver Monitoring Dataset (real car, request required)

| Item | Value |
|---|---|
| Content | 37 drivers, 41 h, face/body/hands cameras, real and simulated driving, drowsiness subset, RGB/IR/depth in the paper |
| Access | request/download links from Vicomtech; academic use |
| Page | <https://dmd.vicomtech.org/> |
| Drowsiness subset | <https://opendatasets.vicomtech.org/di21-dmd-dataset-drowsiness/99e2fbd7> |
| Licence | **CC BY-NC-ND 4.0**; check what the current release contains |

Caveat: the public GitHub note says some simulator and IR/depth streams were
removed. Verify the current release before planning an IR evaluation. Like
NTHU-DDD, it is video/behaviour-level; it is not a frame-level eye-state test
set.

## 4. UTA-RLDD (public, but not in-car eye data)

| Item | Value |
|---|---|
| Content | 60 subjects, about 30 h of RGB video, three video-level states: alert, low vigilance, drowsy |
| Access | Google Drive links from the project page; roughly 111 GB |
| Page | <https://sites.google.com/view/utarldd/home> |

Use it for **temporal drowsiness policy** and for checking whether a
video-level decision survives a new person. Do not use it as an eye-state
dataset: its labels are whole-video drowsiness labels, not per-frame lid state,
and the capture is not the target car camera. Downloading the official archive
is slow; a Kaggle mirror exists but check its provenance before using it.

Do not download the full ~111 GB archive just to inspect it. The official
Google Drive folder exposes individual videos; a 2-subject x 3-class subset
(6 videos, roughly 3-4 GB) is enough for a qualitative smoke test, and one
complete 12-subject fold (36 videos, roughly 20 GB) is the minimum for a
fold-level experiment. Any subset result is exploratory only. Keep the full
5-fold protocol for a temporal model, not for the current eye-state model.

## 5. DROZY (NIR/visible, lab)

| Item | Value |
|---|---|
| Content | 14 subjects, NIR and visible cameras, multiple modalities, drowsiness/alertness annotations |
| Access | ORBi record and the DROZY site |
| Pages | <https://www.drozy.uliege.be/> and <https://orbi.uliege.be/handle/2268/191620> |
| Caveat | laboratory capture, not in-car; check the exact per-frame labels and licence before use |

This is useful for a **second NIR sensor/domain** check, not for the target
cabin geometry.

## 6. YawDD (in-car, yawning only)

| Item | Value |
|---|---|
| Content | 322 in-car videos: normal driving, talking/singing, yawning; male/female, glasses/sunglasses, different ethnicities |
| Access | open access on IEEE DataPort, `YawDD.rar.gz`, 4.94 GB |
| Page | <https://ieee-dataport.org/open-access/yawdd-yawning-detection-dataset> |
| Caveat | no eye-closure labels |

YawDD is useful for **face/head/yawn robustness** in a real car. It cannot
measure eye-state accuracy. Do not relabel its "normal" videos as open eyes.

## 6a. If the cabin constraint is relaxed: eye-state-only sources

These are not target-domain sources, but they are valid public eye-state
datasets and do not require a Vietnamese driver or an OV5640:

- **CEW (Closed Eyes in the Wild)** — 2,423 subjects, open/closed eye patches
  (24×24), research-only. Page:
  <http://parnec.nuaa.edu.cn/_upload/tpl/02/db/731/template731/pages/xtan/ClosedEyeDatabases.html>
- **Eyeblink8** — 8 videos, 4 people, 408 blinks over 70,992 frames, 640×480;
  page: <https://www.blinkingmatters.com/research>.
- **ZJU Eyeblink** — 80 short videos, 20 subjects, 320×240; link from the CEW
  page and <http://www.cs.zju.edu.cn/~gpan/database/db_blink.html>.
- **mEBAL** — 180 students, blink/no-blink events; code/data pointers:
  <https://github.com/BiDAlab/mEBAL>.

They are useful for checking whether the eye-state model learned lids rather
than the MRL IR texture. They are not cabin data and cannot support a
target-domain claim.

CEW and Eyeblink8 have now been imported and evaluated test-only:
CEW 0.872 balanced / 0.955 AUC; Eyeblink8 0.878 balanced / 0.979 AUC. Both
show a lower best-sweep threshold (0.20 and 0.15) and positive luma
correlation than the fixed 0.50 point; this is operating-point/domain
sensitivity, **not** a reason to lower the global threshold. Details:
[`results.md`](results.md) sections 3.4 and 3.5.

## 6b. Glasses / eye-state sources found 2026-12-04

These are not imported. They are the only public candidates found so far that
combine a real glasses subset with eye-state labels or a usable proxy. Full
detail and access steps are in
[`public_glasses_datasets.md`](public_glasses_datasets.md).

| Source | Why it is relevant | What blocks it |
|---|---|---|
| **FatigueView** | 80 participants, >50 % glasses, 5 RGB + 5 IR views, per-frame eye status (open/closure/squinting), explicit IR light spots on glasses; driver/DMS domain | Full archive is 1,000+ h on Baidu; only yawning JSON is public; eye-status/blink annotations not released; dataset terms need confirmation |
| **mEBAL2** | 180 students, 58 glasses, 21,100 labelled blink/no-blink crops, RGB + 2 NIR, eye crops/landmarks | Signed research licence to `atvs@uam.es`; e-learning domain; event-level labels |
| **Researcher's Night** | 107 videos, ~223k frames, ~20 % glasses, per-eye `FC=C` full-closure flags, real-world clutter | GPL-3.0 and on demand; blink-interval labels require deriving open frames; confirm video-to-subject IDs |
| **SPECFACE** | 60 subjects, all glasses, open/closed eyes, 80–8,000 lux, natural glare/reflection | Request form; licence not stated; still images, not video |
| **ZJU Eyeblink** | 20 subjects, with/without glasses, 80 clips, 261 blinks | GPL-3.0 and on demand; 320×240; too small for training |
| **Indian facial database** | 58 subjects, 123k images, with/without spectacles, glare/occlusion, direct CC BY | **No eye-state labels** in metadata; cannot train OCEC as-is |

Recommended next step: request **mEBAL2** for auxiliary training and
**SPECFACE** for an all-glasses stress test. Ask **FatigueView** for a small
Test-Real glasses subset plus eye-status annotations; it is the best target
match but not currently a drop-in dataset. Do not download the 1,000+ h archive
for an initial look. If licence requests are excluded, the Kaggle Open/Closed
Eyes set is the only direct glasses+eye-state option, but it has no subject IDs
and noisy “closed behind glasses” labels; use it as auxiliary/ablation only,
never as a subject-disjoint result. **v4 remains canonical.** FL3D was added on
2026-12-06 as a direct target-domain driver-state set; it is not a
glasses-specific set, and its fixed-0.50 result also keeps v4 (section 1a). The
firmware currently holds the **held v5 candidate**; v4 is the safer default and
the rollback in `backup/firmware-v4-20261205-200723/`.

## 7. UL-DD and other leads

- **UL-DD** (2025): multimodal video/biometric/behavioural drowsiness dataset;
  the Zenodo record is restricted: <https://zenodo.org/records/17978727>.
  Request access and check the licence.
- **NCKUDD**: about 25 parked-car subjects, day/dark; access unverified.
- **SUST-DDD**: real-drive drowsiness; access unverified.

These are worth tracking, but none is an immediate public download with the
labels this project needs.

## 8. If you need an exact target claim: local drivers

The public sets above are usable datasets in their own right. They cannot
validate a claim about the exact deployment camera, cabin and driver
population. If that claim is needed, local data is the only way; if the goal is
just to find and use a public dataset, skip this section.

Minimum useful protocol:

1. **15-20 drivers**, each recorded in at least two conditions: daylight/indoor
   and dim/night; with and without the glasses the driver actually wears.
2. **640x480 at 30 fps**, no digital zoom, dashboard/eye level, **50-60 cm**,
   face filling the same part of the frame as deployment.
3. **2-3 minutes per condition**: normal gaze and blinks, then deliberate
   **3-second closures**, then recovery. A calibration session needs at least
   **20 frames per class per driver**; more is better, but the gate is a floor,
   not a target.
4. Record raw video with **informed consent** and a retention/deletion plan.
   The ethics notes are in [ethics.md](ethics.md).
5. Build patches with the existing pipeline (`tools.label.make_dataset`), never
   by hand-cropping per frame. Keep **all frames from one driver in one split**.
6. Hold out whole drivers. Use one short session per driver for calibration and
   a **separate** session (different time, ideally different lighting) for
   evaluation. A 50/50 split of one session is a simulation, not a calibration
   session.

Until that exists, the honest statement is: **MRL 94.6 % pooled / 92.7 %
per-subject mean; RT-BENE 84.0 %; RPi5 target proxy 85.3 % pooled / 83.9 %
per-session mean; true target unknown. CEW and Eyeblink8 add test-only stress
checks (87.2 % / 87.8 % balanced, 0.955 / 0.979 AUC), not target claims.**

## 9. Recommended order

1. **RPi5 now** (done): immediate frame-level eye-state dataset and a cabin
   proxy; no subject IDs, so session-disjoint only.
2. **Public glasses/eye-state track**: request **mEBAL2** (auxiliary training)
   and **SPECFACE** (all-glasses test); ask **FatigueView** for a small
   Test-Real glasses subset and eye-status annotations; request **Researcher's
   Night** and **ZJU** for real-world/cross-glasses checks. See
   [`public_glasses_datasets.md`](public_glasses_datasets.md). No training
   until licence and labels are confirmed.
3. **DMD** after approval: real-driving/IR robustness. **NTHU-DDD is excluded
   by project policy**, so do not download it.
4. **UTA-RLDD / DROZY / YawDD**: secondary evidence, each with a different
   label type (video-level drowsiness, NIR lab, yawning).
5. **Local 15-20 drivers** only if an exact deployment claim or per-driver
   calibration claim is required. It is not a prerequisite for dataset work.

Do **not** lower the 5 pp calibration gain gate because only 1 of 47 RPi5
sessions passes it. That result says the fixed 0.50 point is already close and
the gate is abstaining; it is not evidence that a looser gate is safe.
