# v5 candidate decision

Status: integrated into the firmware source, built, flashed to the ESP32-S3 on `COM9`, and smoke-tested with one subject. It is **held as a candidate**, not production firmware. The new FL3D target-domain evaluation on 2026-12-06 favours v4 at 0.50, so v4 remains the safer default and the rollback baseline.

## What the candidate is

The v5 candidate is the `r48` 48x48 OCEC model. It keeps the TinyOCEC family, the 0.50 decision threshold, and the v4 alarm policy. The only model change is the input size, from 32x32 to 48x48.

The candidate directory is `data/models/v5_candidate/`. It now supplies `firmware/models/ocec.espdl`; `data/models/v4/` and the v4 backup remain the rollback.

## Evidence

The same subject-disjoint MRL split is used for v4 and the candidate. External sets are test-only. FL3D was added on 2026-12-06 as an evaluation-only target-domain set; it was not used for training or calibration.

| Check | v4 at 0.50 | v5 candidate at 0.50 | Delta |
|---|---:|---:|---:|
| MRL test balanced | 95.38% | 97.31% | +1.93 pp |
| MRL test glasses balanced | 93.59% | 96.16% | +2.57 pp |
| `face_glass_1` held-out balanced | 94.77% | 97.16% | +2.39 pp |
| RT-BENE test balanced | 85.93% | 81.87% | -4.06 pp |
| RPi5 proxy balanced | 87.39% | 84.98% | -2.41 pp |
| CEW balanced | 86.04% | 83.59% | -2.45 pp |
| Eyeblink8 balanced | 86.45% | 77.35% | -9.10 pp |
| MRL test AUC | 0.9919 | 0.9963 | +0.0044 |
| RT-BENE AUC | 0.9335 | 0.9564 | +0.0229 |
| RPi5 AUC | 0.9506 | 0.9575 | +0.0069 |
| CEW AUC | 0.9628 | 0.9681 | +0.0053 |
| Eyeblink8 AUC | 0.9798 | 0.9853 | +0.0055 |

The candidate ranked better on every earlier external set (RT-BENE, RPi5, CEW, Eyeblink8). The later FL3D target-domain set breaks that: v5 has lower AUC and much higher open-eye FPR than v4 on both the official test and the larger train support set. Its 0.50 operating point is better on MRL and on the self-camera target clips, and worse on the external sets. A lower global threshold recovers some external sets, but it was found by sweeping those test sets and is not deployable policy.

The target calibration used `face_glass_1`, a real target-camera clip. The first 42.89 s was the calibration half, and the rest was held out. Labels are MediaPipe EAR pseudo-labels, not human ground truth.

| Target result | v4 | v5 candidate |
|---|---:|---:|
| Calibration gate | refused, `gain_below_gate` | refused, `gain_below_gate` |
| Fitted threshold | 0.1765 | 0.6151 |
| Calibration-half gain over 0.50 | +3.00 pp | +0.16 pp |
| Held-out balanced at 0.50 | 94.77% | 97.16% |
| Held-out closed recall at 0.50 | 89.73% | 96.07% |
| Held-out open FPR at 0.50 | 0.19% | 1.74% |

The gate requires a 5 pp gain on the calibration half. Neither model clears it, so the correct action is to keep 0.50. The fitted 0.6151 threshold scores 97.01% on the held-out half, which is slightly worse than 0.50. The candidate at 0.20 scores 95.78% and has 5.43% FPR, so the external-set 0.20 point is also wrong for this clip.

A second target clip, `face_glass_2`, is the same `self` subject with glasses; it is not an independent subject. On its chronological held-out half (821 samples, 58 closed), v5 scores 99.21% balanced, 100.00% closed recall, 1.57% open FPR, and 0.9996 AUC. v4 scores 97.41%, 94.83%, 0.00%, and 0.9992. The candidate again improves balanced accuracy but raises open FPR on an open-heavy clip. The calibration gate still returns `gain_below_gate` for both models.

## FL3D target-domain evaluation (2026-12-06)

FL3D is the first directly downloadable target-domain set found after the
2026-12-04 shortlist: 53,331 night-time, real-car frames from NITYMED, with
frame-level `alert` / `microsleep` / `yawning` labels, CC BY-SA 4.0. It covers 21
drivers and is not the project camera. The official test is 5 video IDs; only 2
contain microsleep, and the card says 3 new + 2 repeat drivers without mapping
IDs to drivers. It is video-disjoint, not a clean subject-disjoint test. Yawning
was dropped and the threshold stayed at 0.50; nothing was trained or
threshold-tuned on FL3D.

| Set | Model | Pooled balanced | Closed recall | Open FPR | AUC |
|---|---|---:|---:|---:|---:|
| Official test (4,288 patches) | v4 | **92.98%** | 89.66% | **3.70%** | **0.9838** |
| Official test | v5 | 82.75% | **95.19%** | 29.69% | 0.9549 |
| Train support (87,114 patches) | v4 | **89.26%** | 89.51% | **10.99%** | **0.9518** |
| Train support | v5 | 85.67% | **94.49%** | 23.15% | 0.9379 |

v4 wins balanced accuracy on 15 of the 17 train-split video IDs that contain
both classes. v5 buys closed recall with about twice the open-eye false-alarm
rate, and its AUC is lower on both splits. This is a target-domain ranking
regression, not just an operating-point shift. Evidence:
`data/audit/fl3d/README.md` and `data/raw/fl3d/README.md`.

An int8 sanity check re-quantized from the packaged folded ONNX scored 97.07% on the held-out self-clip half at 0.50, 0.09 pp below fp32. The int8 loss is far smaller than the FL3D gap, and this is not the packaged `.espdl` or a device measurement.

## Firmware integration (2026-12-05)

The 48x48 input path is implemented and the candidate is embedded:

- `firmware/main/eye_state.hpp` defines `EyeStateClassifier::kInputSide = 48`; the dump buffer is sized from it.
- `firmware/main/app_main.cpp` derives `EYE_PATCH` from that constant.
- `firmware/main/eye_state.cpp` rejects a model whose input is not 48x48.
- `firmware/models/ocec.espdl` is the candidate, SHA-256 `B3435D5C725467D18CE02CE94E65F39A4AF0721A4F1F4FB7E30D2AFA13B99DEB`.
- `tools/deploy/verify_dump.py` infers 32 or 48 from the dump length.

ESP-IDF 5.3.5 `idf.py build` passes. The final image is 3,885,696 bytes (`0x3b4a80`), 26% of the 5 MB OTA slot free, SHA-256 `A824E1180157BF541A9C212071BDABAFCC772DBAA5DB4BCA4A5027BBDE7EB843`. The image contains the v5 model and no v4 model. Static DIRAM is unchanged; the stack-local classifier grows by 1,280 bytes. The main task stack was raised from 12,288 to 16,384 bytes after the first device run showed only 1,036 bytes free; the final run shows 5,132 bytes free. The final ready-to-flash bundle is in `backup/firmware-v5-20261205-2132/`.

## Device validation (2026-12-05)

The final image was flashed to the ESP32-S3 on `COM9` (MAC `e0:72:a1:da:0c:4c`). Boot logs show `MSR input 120x160x3`, `MNP input 48x48x3`, and `ocec: input 48x48x1 dtype=3 exp=1`; the camera and all models initialise without a panic or watchdog reset. The 48x48 camera path is therefore exercised, not just compiled.

A controlled single-subject test used voice prompts on the final build: open eyes, close for 5 s, open again. The packaged int8 `.espdl` separated the states on the device. Open-eye `p_left/p_right` was 0.000-0.080 after acquisition (two transitional frames were 0.281 and 0.438); closed-eye was 0.953-0.999 after the transition. The closure produced `MICROSLEEP` at 2,181 ms with a `CONTINUOUS` alarm. After the eyes reopened, the alarm went `SILENT` at 24.6 s, then the existing PERCLOS policy produced `DROWSY`/`SLOW_BEEP` until 37.7 s, when it went silent. The final state was `AWAKE`.

Runtime measurements from the same board:

| Metric | Result |
|---|---:|
| Pipeline rate with a face | 3.03-3.62 fps |
| Eye-pair time (`eye=`) | 52.4-135.2 ms; typical 90-135 ms |
| Internal heap free, runtime | 110,151 B |
| Internal heap minimum, worst observed | 94,971 B |
| PSRAM free, worst observed | 6,017,156 B |
| Main task stack | 16,384 B |
| Stack high-water free | 5,132 B |

The v4 comparison is observational, not a controlled benchmark: v4 on the same board showed `eye=` 42-76 ms and 3.1-3.6 fps. v5 is typically 90-135 ms per eye pair (52 ms when one eye is skipped); the full pipeline remains at about 3 fps because MSR/MNP and PFLD dominate. This is a smoke test, not a performance guarantee.

Logs: `backup/flash-v5-stack16k-com9.log`, `backup/monitor-v5-stack16k-test.log`, and `backup/monitor-v5-final-eye-test.log`.

## Decision

1. Package the candidate as v5 candidate.
2. Add the 48x48 input path and embed the candidate in `firmware/models/ocec.espdl`; keep v4 in the rollback snapshot.
3. Keep the 0.50 threshold for the candidate. Do not copy 0.20 or 0.15 into firmware.
4. Keep per-driver calibration gated. The target clip refuses a per-driver move.
5. Do not ship this build as production firmware. The device smoke test passed; the target-label, external-set, consent, and API-security gates are still open.
6. **Hold v5; do not promote it.** The 2026-12-06 FL3D target-domain result favours v4 at 0.50 (official test: 92.98% vs 82.75% balanced; 3.70% vs 29.69% FPR; 0.9838 vs 0.9549 AUC). v4 remains the safer default.
7. The 2026-12-06 data pass changed no firmware, API, security, WiFi, or unrelated code. The board still runs the validated v5 candidate; the v4 rollback bundle is ready.

## Why the candidate is not production-ready

- Device validation is one subject on one board. It proves the 48x48 path, the packaged int8 model, latency, RAM, stack headroom, and the alarm path, but it is not production validation.
- The target calibration uses one subject and pseudo-labels. It is a real target-camera clip, but it is not a human-labelled multi-driver session.
- The candidate is worse than v4 on every external set available at the time at 0.50, and the new FL3D target-domain set also favours v4 while showing lower v5 AUC. That trade needs a target-domain reason, and the new target data does not supply one.
- Commercial use, consent/privacy, and `/api/ack` security remain unresolved.

## Reproduce

```powershell
python -m tools.adapt.target_clip_calibration `
  --manifest data/manifests/face_glass_1.csv `
  --onnx data/models/v5_candidate/ocec_folded.onnx `
  --size 48 `
  --label-source "MediaPipe EAR pseudo-label, not human ground truth" `
  --out-json data/models/v5_candidate/eval_face_glass_1_r48.json `
  --out-txt data/models/v5_candidate/eval_face_glass_1_r48.txt
```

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

## Rollback

The v4 model is unchanged at `data/models/v4/ocec.espdl`, hash `3125FFF3456E6E84BA68F159C816B07E45FC801C1492760D8FA618720F48C867`. A source and model snapshot is in `backup/firmware-v4-20261205-200723/`; it includes `app_main.cpp`, `eye_state.hpp`, `eye_state.cpp`, `verify_dump.py`, the v4 `ocec.espdl`, and the pre-change `drowsiness-v4.bin`. To roll back, copy those files back to their paths and rebuild with `idf.py build`.
