# Model card: v5 candidate (r48)

## Status

Integrated into the firmware source, built, flashed to the ESP32-S3 on `COM9`, and smoke-tested with one subject. It is **held as a candidate**, not production firmware. The 2026-12-06 FL3D target-domain evaluation favours v4 at 0.50, so v4 remains the safer default and the rollback baseline.

The candidate is the `r48` 48x48 open/closed eye classifier. It is packaged for evaluation and device integration work. It now supplies `firmware/models/ocec.espdl`; v4 remains in `data/models/v4/` and in the rollback snapshot.

ESP-IDF 5.3.5 builds the firmware image at 3,885,696 bytes (`0x3b4a80`), with 26% of the 5 MB OTA slot free, SHA-256 `A824E1180157BF541A9C212071BDABAFCC772DBAA5DB4BCA4A5027BBDE7EB843`. The 1,392 host checks pass. The image contains this model and no v4 model. It was flashed to `COM9` and booted with `ocec: input 48x48x1 dtype=3 exp=1`. The main task stack was raised from 12,288 to 16,384 bytes after the first run left only 1,036 B free; the final run leaves 5,132 B.

## Intended use

The model classifies one grayscale eye crop as open or closed. It feeds the existing v4 observability and alarm policy at a fixed 0.50 threshold.

Use it for:

- Offline evaluation on subject-disjoint data.
- Firmware integration and device smoke testing on the ESP32-S3; production validation is still pending.
- Target-camera calibration experiments.

Do not use it for:

- A production or safety claim.
- A claim of 36-subject or multi-driver generalisation.
- A claim that the 0.20 or 0.15 thresholds are safe.
- Any use that ignores consent, privacy, or the unresolved commercial terms.

## Input and output

| Item | Value |
|---|---|
| Input | 1 channel, 48x48, uint8, 0..255 |
| Layout | NCHW |
| Preprocessing | Folded into a 1x1 convolution at the graph head |
| Output | One logit |
| Decision | `sigmoid(logit) >= 0.5` |
| Crop | 0.604 x IOD, unchanged from v4 |

The firmware preprocessor reads the input shape from the model. The input side is defined once as `EyeStateClassifier::kInputSide = 48`; the dump buffer and `EYE_PATCH` derive from it. `init()` rejects a model whose input is not 48x48.

## Training data

The model was trained from the original MRL archive at 48x48, with the same subject-disjoint split as v4.

| Item | Value |
|---|---|
| Primary manifest | `data/manifests/mrl48.csv` |
| Extra manifest | `data/manifests/self_bright.csv`, repeat 3 |
| Rows | 84,898 (72,126 / 7,312 / 5,460) |
| Epochs | 5 |
| Seed | 0 |
| Best epoch | 4 |
| Best validation balanced | 96.48% |
| Parameters | 74,324 |
| Int8 size | 86,976 bytes (84.9 KB) |

`face_glass_1` and `face_glass_2` were not used for training. RPi5, CEW, and Eyeblink8 were test-only. FL3D was imported only on 2026-12-06 for evaluation; it was not used for training, fine-tuning, threshold fitting, or calibration.

## Evaluation

All numbers use the 0.50 threshold unless noted. MRL uses the same subject-disjoint test split for v4 and the candidate.

| Set | v4 balanced | Candidate balanced | Delta | v4 AUC | Candidate AUC |
|---|---:|---:|---:|---:|---:|
| MRL test | 95.38% | 97.31% | +1.93 pp | 0.9919 | 0.9963 |
| MRL glasses | 93.59% | 96.16% | +2.57 pp | - | 0.9915 |
| RT-BENE test | 85.93% | 81.87% | -4.06 pp | 0.9335 | 0.9564 |
| RPi5 proxy | 87.39% | 84.98% | -2.41 pp | 0.9506 | 0.9575 |
| CEW | 86.04% | 83.59% | -2.45 pp | 0.9628 | 0.9681 |
| Eyeblink8 | 86.45% | 77.35% | -9.10 pp | 0.9798 | 0.9853 |
| FL3D official test | **92.98%** | 82.75% | -10.23 pp | **0.9838** | 0.9549 |
| FL3D train support | **89.26%** | 85.67% | -3.59 pp | **0.9518** | 0.9379 |

The candidate ranked better on every external set available at the time. The new FL3D target-domain set breaks that: at 0.50 its operating point is better on MRL and the self-camera target clips, and worse on the external sets including FL3D.

At 0.20 the candidate beats v4 on every earlier external set, but that point was found by sweeping the test sets. It is close to the forbidden CEW 0.20 point. Do not copy it. FL3D was not used to choose a threshold.

## Target calibration

The target clip is `face_glass_1`, a real target-camera clip. The tool splits it by time. The first 42.89 s is the calibration half and the rest is held out.

Labels are MediaPipe EAR pseudo-labels, not human ground truth. This is a calibration check on a real clip, not a human-labelled validation.

| Result | v4 | Candidate |
|---|---:|---:|
| Calibration gate | `gain_below_gate` | `gain_below_gate` |
| Fitted threshold | 0.1765 | 0.6151 |
| Calibration gain over 0.50 | +3.00 pp | +0.16 pp |
| Held-out balanced at 0.50 | 94.77% | 97.16% |
| Held-out closed recall at 0.50 | 89.73% | 96.07% |
| Held-out open FPR at 0.50 | 0.19% | 1.74% |
| Held-out AUC | 0.9923 | 0.9941 |

A second target clip, `face_glass_2`, is the same `self` subject with glasses. It is a second clip, not an independent subject. On its chronological held-out half (821 samples, 58 closed):

| Result | v4 | Candidate |
|---|---:|---:|
| Held-out balanced at 0.50 | 97.41% | 99.21% |
| Held-out closed recall | 94.83% | 100.00% |
| Held-out open FPR | 0.00% | 1.57% |
| Held-out AUC | 0.9992 | 0.9996 |

The candidate again improves balanced accuracy, but it pays a higher open FPR on a very open-heavy clip. The calibration gate still returns `gain_below_gate` for both models.

The gate requires a 5 pp gain. Neither model clears it, so the applied threshold stays 0.50. The fitted 0.6151 point scores 97.01%, slightly worse than 0.50. The candidate at 0.20 scores 95.78% with 5.43% FPR. The target clip does not support a lower threshold.

## FL3D target-domain check (2026-12-06)

FL3D is a public night-time in-car driver-state dataset: 53,331 frames from
NITYMED, 21 drivers, frame-level `alert` / `microsleep` / `yawning` labels,
CC BY-SA 4.0. It is not the project camera, and the labels are driver-state, not
per-eye human annotations. The official test is 5 video IDs; only 2 have
microsleep, and the card says 3 new + 2 repeat drivers without mapping IDs to
drivers. It is video-disjoint, not a clean subject-disjoint test. Yawning was
dropped; the threshold stayed at 0.50; nothing was trained or calibrated on
FL3D.

| FL3D set and patches | Model | Pooled balanced | Closed recall | Open FPR | AUC |
|---|---|---:|---:|---:|---:|
| Official test, 4,288 | v4 | **92.98%** | 89.66% | **3.70%** | **0.9838** |
| Official test, 4,288 | v5 | 82.75% | **95.19%** | 29.69% | 0.9549 |
| Train support, 87,114 | v4 | **89.26%** | 89.51% | **10.99%** | **0.9518** |
| Train support, 87,114 | v5 | 85.67% | **94.49%** | 23.15% | 0.9379 |

v4 wins balanced accuracy on 15 of the 17 train-split video IDs that contain
both classes. v5 buys recall with about twice the open-eye false-alarm rate and
has lower AUC on both splits. This is a target-domain ranking regression, not
just an operating-point shift. **v5 is held; v4 remains the safer default.**
Evidence: `data/audit/fl3d/README.md` and
`data/models/v5_candidate/eval_fl3d_test_r48.json`.

## Int8 sanity check

A re-quantized int8 build scored 97.07% on the held-out half at 0.50, 0.09 pp below fp32. The calibration gate again refused a threshold move.

This check used the same training calibration manifests as the package. It is not the packaged `.espdl`, and it is not a device measurement.

## Device validation (2026-12-05)

The packaged `.espdl` was flashed to the ESP32-S3 on `COM9` and exercised with a live camera. Boot logs show `MSR input 120x160x3`, `MNP input 48x48x3`, and `ocec: input 48x48x1 dtype=3 exp=1`; there was no panic or watchdog reset.

A controlled single-subject test on the final build asked the user to open the eyes, close them for 5 s, then open them again. On-device int8 probabilities separated the states: open-eye `p_left/p_right` was 0.000-0.080 after acquisition (two transitional frames were 0.281 and 0.438), and closed-eye was 0.953-0.999 after the transition. The closure produced `MICROSLEEP` at 2,181 ms and a `CONTINUOUS` alarm; reopening led to `SILENT` at 24.6 s, then `DROWSY`/`SLOW_BEEP` under the existing PERCLOS policy until 37.7 s.

Runtime: 3.03-3.62 fps with a face, 52.4-135.2 ms per eye pair (typical 90-135 ms), 94,971 B minimum internal heap across runs, 6,017,156 B PSRAM free, and 5,132 B stack free on a 16,384 B main task stack. Logs are `backup/monitor-v5-stack16k-test.log` and `backup/monitor-v5-final-eye-test.log`.

This is one subject on one board. It proves the path and the packaged artifact, not production accuracy or multi-driver generalisation.

## Limitations

- Device validation is a single-subject smoke test on one board; it is not production validation.
- The observed 3.0-3.6 fps and 52-135 ms eye-pair latency (typical 90-135 ms) are not a performance guarantee.
- The target calibration uses one subject and pseudo-labels.
- The candidate is worse than v4 on every external set available at the time at 0.50. The new FL3D target-domain set also favours v4 and shows lower v5 AUC, so the new data does not justify promotion.
- FL3D is video-disjoint, not subject-disjoint. Only 2/5 official-test IDs have microsleep; the card does not prove which IDs are the new drivers, and the labels are driver-state, not per-eye human labels.
- Commercial use, consent, and data licence remain unresolved.

## Artifacts

| File | Purpose |
|---|---|
| `ocec.pt` | Training checkpoint |
| `ocec_folded.onnx` | Folded 0..255 graph for deployment |
| `ocec_dynamic.onnx` | Dynamic-batch graph for evaluation |
| `ocec.espdl` | Int8 model for ESP32-S3 |
| `ocec.json` | Quantisation config |
| `ocec.info` | Quantisation info |
| `metrics_summary.json` | Machine-readable metrics |
| `config.json` | Deployment config |
| `DECISION.md` | v4 versus v5 decision |
| `SHA256SUMS.txt` | Artifact hashes |
| `eval_face_glass_1_r48.json` | Target calibration, fp32 |
| `eval_face_glass_1_r48_int8.json` | Target sanity check, int8 |
| `eval_fl3d_test_r48.json` | FL3D target-domain official test, v5 |
| `eval_fl3d_test_v4.json` | FL3D target-domain official test, v4 |
| `eval_fl3d_test_*.txt` | FL3D readable reports |

The `eval_*.txt` files hold the readable reports. The MRL and external reports were run from the experiment copy of `ocec_folded.onnx`; the package copy is byte-identical, and the target reports use the package path. The larger FL3D train-support report is in `data/audit/fl3d/`.

## Reproduction

Run the target calibration:

```powershell
python -m tools.adapt.target_clip_calibration `
  --manifest data/manifests/face_glass_1.csv `
  --onnx data/models/v5_candidate/ocec_folded.onnx `
  --size 48 `
  --label-source "MediaPipe EAR pseudo-label, not human ground truth" `
  --out-json data/models/v5_candidate/eval_face_glass_1_r48.json `
  --out-txt data/models/v5_candidate/eval_face_glass_1_r48.txt
```

Run the MRL test:

```powershell
python -m tools.adapt.glasses_report `
  --onnx data/models/v5_candidate/ocec_folded.onnx `
  --manifest data/manifests/mrl48.csv `
  --size 48 --batch 256 --threshold 0.5
```

Run the FL3D target-domain comparison at fixed 0.50:

```powershell
python -m tools.adapt.fl3d_report `
  --manifest data/manifests/fl3d_test.csv `
  --onnx data/models/v5_candidate/ocec_folded.onnx --size 48 `
  --out-json data/models/v5_candidate/eval_fl3d_test_r48.json
```

## Licence and consent

The model inherits the data terms of MRL and the self-captured clips. MRL is research data. The self clips were captured locally. Commercial use, consent, retention, and redistribution are unresolved. Do not ship the model until those questions are settled.
