# v5 candidate: r48

Status: integrated into the firmware source, built, flashed to the ESP32-S3 on `COM9`, and smoke-tested with one subject. It is **held as a candidate**, not production firmware. The 2026-12-06 FL3D target-domain evaluation favours v4 at 0.50, so v4 remains the safer default and the rollback baseline.

This directory holds the `r48` 48x48 OCEC model, its int8 export, its model card, the target-clip calibration reports, and the FL3D target-domain reports. It now supplies `firmware/models/ocec.espdl`; `data/models/v4/` and the v4 backup remain the rollback.

## Quick facts

| Item | Value |
|---|---|
| Model | `r48`, TinyOCEC, 48x48 grayscale |
| Parameters | 74,324 |
| Int8 size | 86,976 bytes (84.9 KB) |
| Decision threshold | 0.50, unchanged from v4 |
| Target clip | `face_glass_1`, MediaPipe EAR pseudo-labels |
| Target held-out balanced at 0.50 | 97.16% for the candidate, 94.77% for v4 |
| FL3D official test at 0.50 | v4 92.98% balanced / 3.70% FPR; v5 82.75% / 29.69% |
| FL3D train support at 0.50 | v4 89.26% balanced / 10.99% FPR; v5 85.67% / 23.15% |
| Target-domain decision | v5 held; v4 remains safer default |
| Target calibration gate | refused, `gain_below_gate` |
| Firmware status | v5 candidate embedded in `firmware/models/ocec.espdl`, built, flashed, device smoke-tested |
| Firmware model hash | `B3435D5C725467D18CE02CE94E65F39A4AF0721A4F1F4FB7E30D2AFA13B99DEB` |
| Firmware build | 3,885,696 bytes (`0x3b4a80`), 26% of the 5 MB OTA slot free |
| Firmware build hash | `A824E1180157BF541A9C212071BDABAFCC772DBAA5DB4BCA4A5027BBDE7EB843` |
| Host checks | 1,392 checks, 11 suites, 0 failures |
| Device validation | COM9: 48x48 model loads; open 0.000-0.080, closed 0.953-0.999; 5 s closure -> MICROSLEEP at 2,181 ms; 5,132 B stack free |

## Firmware integration (2026-12-05)

The 48x48 path is in the firmware source:

- `firmware/main/eye_state.hpp` defines `EyeStateClassifier::kInputSide = 48`; the dump buffer is sized from it.
- `firmware/main/app_main.cpp` derives `EYE_PATCH` from that constant.
- `firmware/main/eye_state.cpp` rejects a model whose input is not 48x48.
- `firmware/models/ocec.espdl` is this package's model.
- `tools/deploy/verify_dump.py` infers 32 or 48 from the dump length.

ESP-IDF 5.3.5 builds the image. The build contains the v5 model and no v4 model. Static DIRAM is unchanged; the stack-local classifier grows by 1,280 bytes. The first device run left only 1,036 B of the 12,288 B main stack free, so the stack was raised to 16,384 B; the final run leaves 5,132 B. A ready-to-flash bundle is in `backup/firmware-v5-20261205-2132/`. The final image was flashed to `COM9` and exercised with a live camera. The packaged int8 model separated open-eye 0.000-0.080 from closed-eye 0.953-0.999, and a 5 s closure produced `MICROSLEEP` at 2,181 ms. Runtime heap minimum was 94,971 B internal and 6,017,156 B PSRAM free. This is a single-subject smoke test, not production validation; the final controlled run is `backup/monitor-v5-final-eye-test.log`.

## Files

| File | Purpose |
|---|---|
| `ocec.pt` | Training checkpoint |
| `ocec_folded.onnx` | Folded 0..255 graph for deployment |
| `ocec_dynamic.onnx` | Dynamic-batch graph for evaluation |
| `ocec.espdl` | Int8 model for ESP32-S3 |
| `ocec.json` | Quantisation config |
| `ocec.info` | Quantisation info |
| `model_card.json` | Machine-readable model card |
| `MODEL_CARD.md` | Human-readable model card |
| `metrics_summary.json` | Metrics for v4 and the candidate |
| `config.json` | Input, preprocessing, decision, and firmware requirements |
| `DECISION.md` | v4 versus v5 decision and promotion gates |
| `SHA256SUMS.txt` | SHA-256 hashes for package files |
| `eval_face_glass_1_r48.json` | Target calibration, fp32 |
| `eval_face_glass_1_r48_int8.json` | Target sanity check, int8 |
| `eval_face_glass_1_v4.json` | v4 baseline on the same target split |
| `eval_face_glass_2_r48.json` | Second target clip, fp32 |
| `eval_face_glass_2_v4.json` | v4 baseline on the second target split |
| `eval_fl3d_test_r48.json` | FL3D official test, v5 |
| `eval_fl3d_test_v4.json` | FL3D official test, v4 |
| `eval_*.txt` | Readable evaluation reports; the larger FL3D train report is in `data/audit/fl3d/` |

## Key results

At 0.50 the candidate improves MRL test, MRL glasses, and the target clip. It is worse than v4 on every external set.

| Set | v4 | Candidate | Delta |
|---|---:|---:|---:|
| MRL test | 95.38% | 97.31% | +1.93 pp |
| MRL glasses | 93.59% | 96.16% | +2.57 pp |
| `face_glass_1` held-out | 94.77% | 97.16% | +2.39 pp |
| `face_glass_2` held-out | 97.41% | 99.21% | +1.80 pp |
| RT-BENE test | 85.93% | 81.87% | -4.06 pp |
| RPi5 proxy | 87.39% | 84.98% | -2.41 pp |
| CEW | 86.04% | 83.59% | -2.45 pp |
| Eyeblink8 | 86.45% | 77.35% | -9.10 pp |
| FL3D official test | **92.98%** | 82.75% | -10.23 pp |
| FL3D train support | **89.26%** | 85.67% | -3.59 pp |

The candidate ranked better on every external set available at the time. FL3D, the new night-driving target-domain set, breaks that: v5 has lower AUC and much higher open-eye FPR than v4. The 0.20 operating point recovers some earlier external sets, but it was found by sweeping test data. The target clip scores 95.78% at 0.20 and has 5.43% FPR, so 0.20 is not a target threshold either. The applied threshold stays 0.50.

## Reproduce the target calibration

```powershell
python -m tools.adapt.target_clip_calibration `
  --manifest data/manifests/face_glass_1.csv `
  --onnx data/models/v5_candidate/ocec_folded.onnx `
  --size 48 `
  --label-source "MediaPipe EAR pseudo-label, not human ground truth" `
  --out-json data/models/v5_candidate/eval_face_glass_1_r48.json `
  --out-txt data/models/v5_candidate/eval_face_glass_1_r48.txt
```

## Promotion gates

The model is in the firmware and has a single-subject device smoke test. Do not ship it as production firmware until all of these are true:

1. [done] The 48x48 input path is implemented and the firmware host checks pass.
2. [done] Device latency, RAM, PSRAM, and stack high-water are measured: 3.03-3.62 fps, 52.4-135.2 ms eye pair, 94,971 B internal heap minimum, 5,132 B stack free.
3. [done] The packaged int8 `.espdl` ran on the ESP32-S3 and separated open/closed eyes in a controlled 5 s closure test.
4. [open] A human-labelled, **per-eye**, multi-driver target session confirms the 0.50 operating point. FL3D is multi-driver but video-disjoint, its labels are driver-state, and only 2/5 official-test IDs have closed-eye frames; the card does not prove which IDs are the new drivers.
5. [open] The external-set regression is explained or accepted for the target use. FL3D now favours v4 at 0.50; v5 is held.
6. [open] Commercial use, consent/privacy, and `/api/ack` security are resolved.

Read `DECISION.md` and `MODEL_CARD.md` before using the candidate.
