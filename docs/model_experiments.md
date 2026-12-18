# Model improvement experiments

Status: the v5 candidate was built and flashed on 2026-12-05, but the
2026-12-06 FL3D target-domain evidence rejects promotion: v4 beats v5 at 0.50
on the official test and on the larger train support set. **The firmware embeds
v4 again** (verified 2026-12-06: `firmware/models/ocec.espdl`,
SHA-256 prefix `3125fff3456e6e84`), and v5 remains on disk only as a candidate.
These are bounded experiments, not deployment claims. Every run keeps the v1
firmware backup untouched.

## Important naming correction

The firmware model was **v4** before 2026-12-05, briefly held the v5 candidate,
and holds **v4 again** as of 2026-12-06 (verified from the built image and the
source file):

- `firmware/models/ocec.espdl` is byte-identical to `data/models/v4/ocec.espdl`
  (SHA-256 prefix `3125fff3456e6e84`, file dated 2026-11-19). The v5 candidate
  (`B3435D5C...`) was never promoted; v4 is also preserved in
  `backup/firmware-v4-20261205-200723/`.
- `data/models/ocec.*` is **v2** (SHA-256 prefix `28671e14a3a2ee3f`), and most
  of `docs/results.md` was written against that top-level copy.
- `v3` is the earlier MRL + self_bright fine-tune (best epoch 1; MRL test
  94.53%). `v4` is a later checkpoint in the same data/statistics family
  (epoch 2, same `mean`/`std`), and its `.json` is a PPQ quantisation config,
  not an evaluation report. Its exact training command was not logged.

The experiments below were started against v2 for continuity with
`docs/results.md`. A candidate must beat **v4**, not v2. Measured v4 (int8
`ocec_int8ready.onnx`) is:

| Evaluation | v2 (docs/top-level) | v4 (previous firmware) |
|---|---:|---:|
| MRL test (4 held-out subjects) | 94.78% | **95.38%** |
| RT-BENE test (4 held-out subjects) | 84.03% | **85.93%** |
| RPi5 target proxy (patch-pooled) | 85.33% | **87.39%** |
| CEW (patch-pooled) | **87.17%** | 86.04% |
| Eyeblink8 (patch-pooled) | **87.79%** | 86.45% |

The MRL all-37 grouped CV result for v2 remains the relevant per-subject
estimate: 94.57% pooled / 92.73% per-subject mean / 72.82% worst subject.
There is no equivalent v4 CV run; v4 was compared on the 4-subject test and
external sets.

## Baseline (v2, top-level/docs)

| Evaluation | Balanced accuracy |
|---|---:|
| MRL test (4 held-out subjects) | 94.78% |
| RT-BENE test (4 held-out subjects) | 84.03% |
| RPi5 target proxy (patch-pooled) | 85.33% |
| CEW (patch-pooled) | 87.17% |
| Eyeblink8 (patch-pooled) | 87.79% |

## Experiment 1: RT-BENE fine-tune, no class weighting

- Init: v2; MRL train + RT-BENE train; 3 epochs; lr 5e-4.
- Output: `data/models/exp_rtbene_ft/`.

| Evaluation | v2 | this run |
|---|---:|---:|
| MRL test | 94.78% | 95.09% |
| RT-BENE test @0.50 | 84.03% | 80.13% |
| RT-BENE per-subject mean | 79.17% | 74.41% |
| RT-BENE AUC | 0.9326 | 0.9804 |
| RT-BENE calibration valid | 0/4 | 1/4 |

Rejected. Fine-tuning improved RT-BENE ranking but shifted the fixed-0.50
operating point. Lowering the global threshold to 0.10 is not allowed.

## Experiment 2: global positive-class weight

- Init: v2; same data; 3 epochs; lr 5e-4; `--pos-weight 2.8`.
- Output: `data/models/exp_rtbene_ft_pw28/`.

| Evaluation | v2 | this run |
|---|---:|---:|
| MRL test | 94.78% | 93.21% |
| MRL FPR | 8.57% | 12.07% |
| RT-BENE test @0.50 | 84.03% | 85.40% |
| RT-BENE per-subject mean | 79.17% | 80.49% |
| RT-BENE worst subject | 72.41% | 70.97% |
| RT-BENE AUC | 0.9326 | 0.9821 |

Rejected. It lifts RT-BENE but violates the MRL guardrail (-1.57 pp) and
raises MRL false alarms.

## Experiment 3: oversample only RT-BENE closed rows (3x)

- Init: v2; MRL train + RT-BENE train with closed rows duplicated 3x; 3 epochs.
- Output: `data/models/exp_rtbene_c3/`.
- Generated manifest: `data/models/exp_rtbene_c3_manifest.csv`.

| Evaluation | v2 | this run |
|---|---:|---:|
| MRL test | 94.78% | 94.31% |
| RT-BENE test @0.50 | 84.03% | 88.90% |
| RT-BENE per-subject mean | 79.17% | 84.60% |
| RT-BENE worst subject | 72.41% | 75.82% |
| RT-BENE AUC | 0.9326 | 0.9819 |
| RPi5 patch-pooled | 85.33% | 87.69% |
| CEW patch-pooled | 87.17% | 76.62% |
| Eyeblink8 patch-pooled | 87.79% | 47.64% |

Rejected. RT-BENE and RPi5 improve, but CEW and Eyeblink8 collapse. This is
domain overfitting, not a general improvement.

## Experiment 4: multi-domain replay (add self_bright)

- Init: v2; MRL + self_bright (4x) + RT-BENE closed-3x; 3 epochs; lr 5e-4.
- Output: `data/models/exp_multidomain/`.

| Evaluation | v2 | this run |
|---|---:|---:|
| MRL test | 94.78% | 94.38% |
| RT-BENE test @0.50 | 84.03% | 87.17% |
| RPi5 patch-pooled | 85.33% | 87.06% |
| CEW patch-pooled | 87.17% | 78.45% |
| Eyeblink8 patch-pooled | 87.79% | 54.90% |

Rejected. Self replay reduces the damage but does not restore the visible-light
stress tests.

## Experiment 5: one low-LR epoch

- Init: v2; same multi-domain mix; 1 epoch; lr 2e-4.
- Output: `data/models/exp_multidomain_1ep/`.

| Evaluation | v2 | this run |
|---|---:|---:|
| MRL test | 94.78% | 95.34% |
| RT-BENE test @0.50 | 84.03% | 81.70% |
| RPi5 patch-pooled | 85.33% | 85.05% |
| CEW patch-pooled | 87.17% | 75.26% |
| Eyeblink8 patch-pooled | 87.79% | 53.89% |

Rejected. Even one low-LR epoch loses CEW/Eyeblink8; the MRL gain is not
enough to justify the regression.

## Conclusion

RT-BENE fine-tuning is a dead end for the current deployment target. It moves
in-domain and RPi5 metrics in the right direction while breaking CEW/Eyeblink8,
which are the only broad visible-light checks available. Do not ship any of
these checkpoints.

No threshold was copied from CEW/Eyeblink8, no external test data was used for
training, and no v1 firmware file was changed.

## Experiment 6: width 1.5, no RT-BENE

- From scratch (`--width 1.5`); MRL + self_bright (4x); 8 epochs; lr 2e-3.
- Output: `data/models/exp_width15/`; 97.4k params vs 43.4k.
- Folded float ONNX: 383 KB (vs 172 KB for v2).

| Evaluation | v2 | width 1.5 |
|---|---:|---:|
| MRL test pooled | 94.78% | 95.26% |
| MRL test per-subject mean | 89.61% | 88.99% |
| MRL test worst subject | 75.40% | 75.98% |
| RT-BENE test @0.50 | 84.03% | 87.92% |
| RT-BENE per-subject mean | 79.17% | 83.78% |
| RT-BENE worst subject | 72.41% | 75.61% |
| RPi5 patch-pooled | 85.33% | 87.04% |
| CEW patch-pooled | 87.17% | 87.81% |
| Eyeblink8 patch-pooled | 87.79% | 86.69% |
| RT-BENE calibration valid | 0/4 | 0/4 |
| RPi5 calibration valid | 1/47 | 1/47 |

Preliminary only. The MRL pooled gain hides a **per-subject mean drop** (one
small subject, `mrl_s0020`, fell from 89.12% to 85.19%). This is exactly why
the 4-subject test is not enough.

The 5-fold subject-grouped CV (12 epochs, same folds as v2) settled it:

| MRL grouped CV | v2 | width 1.5 |
|---|---:|---:|
| Pooled balanced (all patches) | 94.57% | **94.80%** |
| Per-subject mean | **92.73%** | 92.55% |
| Worst subject | **72.82%** | 71.29% |

Rejected: pooled goes up, but the subject-level mean and worst go down. A
two-model v2+width ensemble on the OOF predictions reached 93.15% mean but
71.67% worst and would double MCU inference cost; also rejected.

## Promotion gates for width 1.5

- MRL grouped-CV per-subject mean and worst not worse than v4 (a v4 CV run is
  still needed for an exact comparison).
- No CEW/Eyeblink8 collapse.
- RT-BENE not worse than v4.
- Int8 size/latency still acceptable for the S3.
- No changes to v1 or the frozen backup.

## v4 retraining attempt (2026-12-04)

Because v4 had no saved training log, I tried to reconstruct its recipe.

- `data/models/v4_retrain/`: from scratch, MRL + `self_bright` repeat `1 3`,
  5 epochs, seed 0, default LR. Best epoch 2, exactly like v4; same train
  pixel `mean`/`std`.
- Weights are very close but not identical to v4 (`relative L2 = 0.0067`).
- The ranking is essentially the same (MRL AUC 0.9919 in both), but the
  operating point is shifted: v4 gets 95.38% at threshold 0.50, while the
  retrain gets 93.86% at 0.50 and 95.30% at 0.70. This is a calibration
  difference, not a different model family.
- External checks are slightly worse: RT-BENE 86.16%, RPi5 86.48%, CEW
  84.92%, Eyeblink8 84.49% (v4: 85.93 / 87.39 / 86.04 / 86.45).

A second attempt initialized from v3 and trained 2 epochs reached MRL 95.43%
(AUC 0.9943), but external checks fell to RT-BENE 83.98%, RPi5 86.89%, CEW
86.08%, Eyeblink8 82.66%; its weights are far from v4, and it is rejected.

Conclusion: the from-scratch MRL+self_bright run is almost certainly the v4
recipe, but the exact v4 checkpoint is a calibration-selected variant and was
not bit-reproduced. `v4` remains the firmware baseline; `v4_retrain` is a
useful control, not a replacement.

## Root cause of the worst MRL subjects (2026-12-04)

The grouped-CV out-of-fold predictions were joined to the manifest attributes
(`python -m tools.adapt.attribute_report`). The failure is concentrated, not
random:

| Group (MRL OOF, v2) | n | balanced | closed recall | open-eye FPR |
|---|---:|---:|---:|---:|
| all | 84,898 | 94.57% | 93.79% | 4.66% |
| no glasses | 60,897 | **96.56%** | 95.61% | **2.48%** |
| glasses | 24,001 | 89.09% | 90.26% | **12.08%** |
| high reflections | 12,709 | 89.54% | 89.15% | **10.08%** |
| no reflections | 66,227 | 96.03% | 95.32% | 3.26% |

The worst subjects are almost entirely a glasses/reflection failure:

| Subject | no-glasses FPR | glasses FPR |
|---|---:|---:|
| `mrl_s0018` | 0.80% | **74.64%** |
| `mrl_s0021` | 0.00% | **76.63%** |
| `mrl_s0022` | 41.0% | 43.0% |

`s0018` and `s0021` are excellent without glasses and near-useless with them.
`s0022` is not explained by glasses; that remains an open case. The v4 firmware
model shows the same pattern on `s0018`: no-glasses FPR 1.34%, glasses FPR
67.72%.

A threshold cannot repair the glasses group. At an oracle open-eye FPR <= 5%,
closed recall is 97.67% without glasses but only **60.58%** with glasses
(threshold 0.925). The ranking itself is weak, not just the operating point.

Fixes that were tried and did **not** solve it:

- **Clip highlights at p95:** all 95.10%, glasses 90.65%, high reflections
  90.44%; FPR still 12.13% / 9.96%. Small, mixed gain.
- **CLAHE:** glasses FPR 6.81% but closed recall falls to 83.14% and balanced
  to 88.16%. Reject.
- **Border mask (6 px):** all 94.73%, glasses 88.93%, FPR 12.45%. Reject.
- **2x glasses oversampling, fold 0:** balanced 95.29% vs 94.46%, but glasses
  FPR 31.60% vs 26.44%; high-reflection FPR 24.75% vs 22.05%. It buys recall
  by raising false alarms. Reject.

Conclusion: the remaining MRL headroom is a **glasses/high-reflection
robustness problem**, not a global threshold or calibration problem. It needs
glasses/reflection-specific data or a reflection-removal/preprocessing stage.
Another global threshold sweep would only hide it.

## Against the actual firmware v4

- **RT-BENE closed-3x:** MRL 94.31% < v4 95.38%; CEW 76.62% < 86.04% and
  Eyeblink8 47.64% < 86.45%. Reject.
- **Width 1.5:** MRL 95.26% < v4 95.38%; RPi5 87.04% < 87.39%; RT-BENE 87.92%
  > 85.93%; CEW 87.81% > 86.04%; Eyeblink8 86.69% > 86.45%. Mixed, with the
  two MRL/RPi5 primary checks slightly worse. There is no v4 grouped-CV run to
  compare the subject-level spread. Reject.
- **Ensemble:** 93.15% OOF mean but 71.67% worst and two models on MCU. Reject.

At that point no candidate had replaced v4. Stop architecture/fine-tune sweeps
and treat the current model as data-limited rather than keep tuning on the same
public sets.

## 48x48 resolution pilot (2026-12-05)

The 32x32 crop is a real bottleneck behind glasses, not a label bug. The
original 85x85 MRL images for `s0018`'s high-reflection, label-open frames show
open eyes and a visible iris (`data/audit/glasses_resolution/`). The 32x32
version loses that iris behind the specular glint; the model calls it closed.
The same hold-out subject has glasses balanced 0.659 / high-reflection FPR
0.677 with v4 at p >= 0.50.

Decision: test whether the 32x32 input, not the data labels, is the limiting
factor. I re-imported MRL at 48x48 from the original archive (same split seed,
same 84,898 rows: train 72,126 / val 7,312 / test 5,460) and trained the same
family with `size=48`. The head is `48 * 6 * 6` instead of `48 * 4 * 4`; the
model is 74.1k params and 292 KB fp32.

Command:

```powershell
python -m tools.train.train_ocec `
  --manifests data/manifests/mrl48.csv data/manifests/self_bright.csv `
  --repeat 1 3 --size 48 --epochs 5 --seed 0 `
  --out-dir data/models/exp_glasses/r48
```

Best epoch 4 (val balanced 0.9648). MRL test results:

| model | p >= | all | glasses | no glasses | closed recall | open FPR | AUC |
|---|---:|---:|---:|---:|---:|---:|---:|
| v4 32 | 0.50 | 0.9538 | 0.9359 | 0.9620 | 0.9784 | 0.0708 | 0.9919 |
| r48 48 | 0.50 | **0.9731** | **0.9616** | **0.9789** | 0.9636 | 0.0175 | **0.9963** |
| r48 48 | 0.20 | 0.9657 | 0.9526 | 0.9719 | 0.9820 | 0.0507 | **0.9963** |

`s0018` (val, high reflection) improves from balanced 0.677 / FPR 0.626 with
v4 to 0.789 / FPR 0.354 with r48 at 0.50. It is not fixed, but the
false-alarm mode is much smaller.

The ranking also improved on every external set available at the time, even
though the external patches are 32x32 and were upsampled for the 48 model. The
later FL3D night-driving set breaks that pattern; see the FL3D section below.

| set | v4 AUC | r48 AUC |
|---|---:|---:|
| MRL test | 0.9919 | **0.9963** |
| RT-BENE test | 0.9335 | **0.9564** |
| RPi5 test | 0.9506 | **0.9575** |
| CEW | 0.9628 | **0.9681** |
| Eyeblink8 | 0.9798 | **0.9853** |

At the fixed 0.50 point r48 is too conservative outside MRL: RT-BENE 0.8187 vs
0.8593, RPi5 0.8498 vs 0.8739, CEW 0.8359 vs 0.8604, Eyeblink8 0.7735 vs
0.8645. On the later FL3D target-domain official test it is 0.8275 vs v4's
0.9298. At p >= 0.20 it clears every metric in this earlier table:

| set | v4 at 0.50 | r48 at 0.20 | delta |
|---|---:|---:|---:|
| MRL test | 0.9538 | 0.9657 | +1.19 pp |
| MRL glasses | 0.9359 | 0.9526 | +1.67 pp |
| RT-BENE | 0.8593 | 0.8729 | +1.36 pp |
| RPi5 | 0.8739 | 0.8953 | +2.14 pp |
| RPi5 glasses | 0.8379 | 0.8456 | +0.77 pp |
| CEW | 0.8604 | 0.8892 | +2.88 pp |
| Eyeblink8 | 0.8645 | 0.8807 | +1.62 pp |
| self glasses 1 | 0.9565 | 0.9717 | +1.52 pp |
| self glasses 2 | 0.9667 | 0.9855 | +1.88 pp |

The `0.20` number is **not a clean deployment threshold**. It was found by
sweeping the test sets; it also happens to be CEW's old best point, and the
rules explicitly forbid copying 0.20/0.15 into firmware. At 0.25, Eyeblink8
falls to 0.8546 and RPi5 glasses to 0.8298, so the operating point is fragile.
The r48 model was the better ranker on the earlier sets, but its score
distribution differs by domain; FL3D later shows a lower AUC on night driving.
It needs a target-domain calibration session (or an int8/device calibration
run) before it can replace v4. The self/device clips independently support a
lower threshold and improve at 0.20/0.25, but they are one subject and
MediaPipe-derived labels.

Rejected controls on the same 4-subject MRL test:

| attempt | change | test balanced | glasses | s0018 high balanced | verdict |
|---|---|---:|---:|---:|---|
| C0 | v4-init fine-tune, 2 epochs, lr 2e-4 | 0.9469 | 0.9265 | 0.687 | reject |
| C1 | C0 + 2x open/high-glasses rows | 0.9458 | 0.9183 | 0.689 | reject |

C0/C1 show that more fine-tuning on the existing 32px data is not the fix; the
resolution path is the first candidate that improves both MRL and the ranking
on every external set available at the time. The later FL3D target-domain set
breaks the ranking claim. The 48px path is now in the firmware and has a
single-subject device smoke test; the one-clip target calibration below is a
proxy, not a multi-driver session.

Int8 export does fit: `ocec.espdl` is **84.9 KB** (v4: 54.9 KB). A 2,000-patch
mixed MRL/self int8 check gives balanced 0.9826 vs fp32 0.9854 (`-0.28 pp`) and
AUC 0.9984 vs 0.9986 (`-0.0002`), so quantisation does not erase the gain.
Device latency and the 48x48 crop path were measured on COM9: 3.03-3.62 fps
with a face and 52.4-135.2 ms per eye pair (typical 90-135 ms). That is one
board and one subject, not a performance guarantee.

Artifacts: `data/models/exp_glasses/r48/`, `data/manifests/mrl48.csv`,
`data/manifests/rtbene48.csv`, and `data/audit/glasses_resolution/`.

## v5 candidate packaging and target calibration (2026-12-05)

`r48` is packaged in `data/models/v5_candidate/`. The package holds `ocec.pt`,
`ocec_folded.onnx`, `ocec_dynamic.onnx`, `ocec.espdl`, `ocec.json`,
`ocec.info`, `model_card.json`, `MODEL_CARD.md`, `metrics_summary.json`,
`config.json`, `DECISION.md`, and `SHA256SUMS.txt`. The firmware source now
embeds this model; v4 remains the rollback in
`backup/firmware-v4-20261205-200723/`.

The target calibration used `face_glass_1`. The clip is 86.985 s long. The tool
sorts by `t_sec`, drops the 41 unlabelled rows, and splits at 42.89 s. The
calibration half has 846 patches (227 closed), the held-out half 847 (331
closed). Labels are MediaPipe EAR pseudo-labels.

| Result | v4 32 | r48 48 |
|---|---:|---:|
| Calibration gate | `gain_below_gate` | `gain_below_gate` |
| Fitted threshold | 0.1765 | 0.6151 |
| Calibration gain over 0.50 | +3.00 pp | +0.16 pp |
| Held-out balanced at 0.50 | 0.9477 | **0.9716** |
| Held-out closed recall at 0.50 | 0.8973 | **0.9607** |
| Held-out open FPR at 0.50 | **0.0019** | 0.0174 |
| Held-out AUC | 0.9923 | **0.9941** |

The gate requires a 5 pp gain. Neither model clears it, so the applied threshold
stays 0.50. The fitted 0.6151 point scores 97.01% on the held-out half, slightly
below 0.50. r48 at 0.20 scores 95.78% with 5.43% FPR, so the target clip does
not support the test-swept 0.20 point.

A second clip, `face_glass_2`, is the same `self` subject and is not an
independent subject. Its chronological split has 820 calibration and 821
held-out patches (58 closed). At 0.50, v4 scores 0.9741 balanced / 0.9483 closed
recall / 0.0000 FPR; r48 scores 0.9921 / 1.0000 / 0.0157. AUC is 0.9992 vs
0.9996. The calibration gate still returns `gain_below_gate` for both.

A re-quantized int8 sanity check, built from the package folded ONNX with the
MRL48 and `self_bright` calibration manifests, scores 97.07% at 0.50, 0.09 pp
below fp32. It is not the packaged `.espdl`, and it is not a device result.

Command:

```powershell
python -m tools.adapt.target_clip_calibration `
  --manifest data/manifests/face_glass_1.csv `
  --onnx data/models/v5_candidate/ocec_folded.onnx `
  --size 48 `
  --label-source "MediaPipe EAR pseudo-label, not human ground truth" `
  --out-json data/models/v5_candidate/eval_face_glass_1_r48.json `
  --out-txt data/models/v5_candidate/eval_face_glass_1_r48.txt
```

### FL3D target-domain evaluation (2026-12-06)

The first directly downloadable target-domain dataset found after the
2026-12-04 shortlist was FL3D: 53,331 night-time, real-car frames sampled from
NITYMED, with frame-level `alert` / `microsleep` / `yawning` labels. It is
CC BY-SA 4.0, covers 21 drivers, and is not the project camera. The import uses
the five FL3D landmarks and the target crop ratio (`0.604 * IOD`) to make 48x48
eye patches. Yawning rows are label `-1` and are dropped. The threshold stayed
at **0.50**; nothing was trained, fine-tuned, calibrated, or threshold-tuned.

The official test split is 5 video IDs. Only 2 of them contain microsleep; the
other 3 are open-eye FPR only. The card says 3 new + 2 repeat drivers but does
not map IDs to drivers, so this is video-disjoint, not verified
subject-disjoint. v4 uses the int8-ready ONNX; v5 uses the folded fp32 graph. The
v5 int8 self-clip sanity changed only 0.09 pp, far less than the FL3D gap.

| Official test at 0.50 | Pooled balanced | Closed recall | Open FPR | AUC |
|---|---:|---:|---:|---:|
| v4 32 | **0.9298** | 0.8966 | **0.0370** | **0.9838** |
| r48 48 | 0.8275 | **0.9519** | 0.2969 | 0.9549 |

The larger FL3D train split is a support set, not a clean test (39 video IDs,
not 39 drivers). It has 87,114 alert/microsleep patches and 17/39 IDs with
microsleep:

| Train support at 0.50 | Pooled balanced | Closed recall | Open FPR | AUC |
|---|---:|---:|---:|---:|
| v4 32 | **0.8926** | 0.8951 | **0.1099** | **0.9518** |
| r48 48 | 0.8567 | **0.9449** | 0.2315 | 0.9379 |

r48 wins balanced accuracy on only 2 of the 17 train-split video IDs with both
classes; v4 wins 15. r48's recall gain comes with about twice the open-eye
false-alarm rate, and its AUC is lower on both splits. This is a target-domain
ranking regression, not just an operating-point shift, so a threshold change
cannot make r48 the target-domain winner. **v5 is held; v4 remains the safer
default and 0.50 stays.**

Evidence and caveats: `data/audit/fl3d/README.md` and
`data/raw/fl3d/README.md`. Raw metadata:
`data/raw/fl3d/FL3D_METADATA.json`. The command is:

```powershell
.\.venv-ppq\Scripts\python.exe -m tools.data.fl3d --split test
.\.venv-ppq\Scripts\python.exe -m tools.adapt.fl3d_report `
  --manifest data/manifests/fl3d_test.csv `
  --onnx data/models/v5_candidate/ocec_folded.onnx --size 48 `
  --out-json data/models/v5_candidate/eval_fl3d_test_r48.json
```

### Firmware integration (2026-12-05)

The 48x48 path is in the source and the image builds:

- `firmware/main/eye_state.hpp` defines `EyeStateClassifier::kInputSide = 48`;
  the dump buffer is sized from it, and `app_main.cpp` derives `EYE_PATCH` from
  the same constant.
- `firmware/main/eye_state.cpp` rejects a model whose input is not 48x48.
- `firmware/models/ocec.espdl` is the v5 candidate
  (`B3435D5C725467D18CE02CE94E65F39A4AF0721A4F1F4FB7E30D2AFA13B99DEB`).
- `tools/deploy/verify_dump.py` infers 32 or 48 from the dump length.

ESP-IDF 5.3.5 `idf.py build` passes. The final image is 3,885,696 bytes
(`0x3b4a80`), 26% of the 5 MB OTA slot free, SHA-256
`A824E1180157BF541A9C212071BDABAFCC772DBAA5DB4BCA4A5027BBDE7EB843`. The
image contains the v5 model and no v4 model. Static DIRAM is unchanged; the
stack-local classifier grows by 1,280 bytes. The first device run left only
1,036 B of the 12,288 B main stack free, so the stack was raised to 16,384 B;
the final run leaves 5,132 B. The 1,392 host checks pass. The ready-to-flash
bundle is `backup/firmware-v5-20261205-2132/`.

The final image was flashed to the ESP32-S3 on COM9 (MAC
`e0:72:a1:da:0c:4c`). Boot logs show `MSR input 120x160x3`, `MNP input
48x48x3`, and `ocec: input 48x48x1 dtype=3 exp=1`, with no panic or watchdog
reset. A controlled single-subject test separated open from closed eyes on the
packaged int8 model: open `p_left/p_right` was 0.000-0.080, closed was
0.953-0.999. A 5 s closure produced MICROSLEEP at 2,181 ms and a CONTINUOUS
alarm; reopening led to SILENT at 24.6 s, then DROWSY/SLOW_BEEP until 37.7 s.
Runtime was 3.03-3.62 fps with a face, 52.4-135.2 ms per eye pair (typical
90-135 ms), 94,971 B minimum internal heap, and 6,017,156 B free PSRAM. Logs are
`backup/monitor-v5-stack16k-test.log` and
`backup/monitor-v5-final-eye-test.log`. This is one subject on one board, not
production validation.

The candidate is not production-ready. It is worse than v4 on every external
set at 0.50, and the new FL3D target-domain comparison also favours v4; v5 is
held. The target calibration uses one subject and pseudo-labels, and commercial
use, consent/privacy, and `/api/ack` security remain unresolved. See
`data/models/v5_candidate/DECISION.md` for the full gate list.

> **Reversion (2026-12-07).** Everything above describes the 2026-12-05 build and
> is kept as the record of that experiment. The source has since been reverted:
> `firmware/models/ocec.espdl` is v4 again (54,976 B, sha256 `3125fff3…`,
> byte-identical to `data/models/v4/ocec.espdl`), `EyeStateClassifier` no longer
> defines `kInputSide` and its buffer is `uint8_t[32*32]`, `app_main.cpp` has
> `EYE_PATCH = 32`, and `firmware/prebuilt/drowsiness.bin` (3,856,992 B,
> `0x3ada60`) was checked to contain the v4 blob and not the v5 one. So the
> "48x48 in the source" bullets above are history, not current state. Host
> checks are now 1,438.

Artifacts: `data/models/v5_candidate/` and
`tools/adapt/target_clip_calibration.py`.

