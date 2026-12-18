# Adaptive safety layer (v2): design and evidence

Status: **lab + host-tested calibration module**. The v1 app and the
backed-up build are untouched. `firmware/main/calibration.*` exists and passes
44 host checks, but is deliberately **not** in `firmware/main/CMakeLists.txt`
yet, so the shipped image cannot change by accident.

The goal is not "let the model learn by itself". The goal is a detector that
keeps a **fixed, auditable alarm policy** while its *perception* and
*operating point* are allowed to adapt, and that refuses to guess when the
input has left the domain it was calibrated on.

## 1. Why manual thresholds keep coming back

Three different things are currently collapsed into "the threshold":

| Layer | What it is | May it change at runtime? |
|---|---|---|
| Perception | 32x32 crop -> P(closed) | only by an OTA model, after evaluation |
| Calibration | P(closed) -> closed/open decision | yes, bounded, after a calibration session |
| Policy | closure duration, PERCLOS, release time | **no**, versioned and fixed |

A new room, a new driver or a new pair of glasses changes the *distribution*
of P(closed), so a global 0.5 lands on the wrong operating point. Turning that
into a hand-tuned constant per test is fitting the test set by hand; it does
not generalise and it leaves no audit trail.

## 2. Evidence (2026-12-02, `tools/adapt/`)

### 2.1 The "37-subject MRL test split" is a 4-subject split

`data/manifests/mrl.csv` has 84 898 rows from 37 subjects, split
72 126 / 7 312 / 5 460. The 5 460-row test split contains **four** subjects:
`s0001`, `s0015`, `s0020`, `s0022`. The other 33 are train/val.

Measured with the shipped `ocec_int8ready.onnx` at threshold 0.50
(`python -m tools.adapt.mrl_report`):

| subject | n | closed recall | open recall | balanced acc | AUC |
|---|---:|---:|---:|---:|---:|
| mrl_s0001 | 3242 | 99.13% | 89.15% | 94.14% | 0.9952 |
| mrl_s0015 | 1132 | 99.87% | 99.71% | 99.79% | 1.0000 |
| mrl_s0020 | 704 | 80.00% | 98.23% | 89.12% | 0.9917 |
| mrl_s0022 | 382 | 76.19% | 74.61% | **75.40%** | **0.8617** |
| pooled | 5460 | 98.13% | 91.43% | 94.78% | 0.9938 |

The pooled 0.9478 matches the README, but the per-subject mean is
89.61% ± 10.43%, and one of four held-out subjects is at 75.40% with AUC
0.8617. "0.948 on 37 subjects" is therefore not supported by this run.
The all-37 subject-grouped 5-fold CV is now in [`results.md`](results.md)
§3.2: **0.9457 pooled**, **0.9273 per-subject mean** (32 subjects with ≥20
patches/class), worst **0.7282** (`mrl_s0021`). The original four test
subjects average 90.61% when held out in CV versus 89.61% here, so the split
was representative, not cherry-picked. Pooling is stable; the per-driver
spread is the real limitation.

The four-subject validation split is similar: pooled 95.67%, per-subject mean
93.23% ± 6.19%, min 85.23%. Across all eight held-out subjects the honest range
is roughly 75-100%, not 94.8%; the all-37 CV extends the observed low end to
72.8%.

This is also the most likely explanation for the flaky live runs: the model is
strong on the faces it has seen and much weaker on a new face in a new light.
No threshold rule repairs a subject whose AUC is 0.86.

### 2.1a A second visible-light domain: RT-BENE

The 16 usable RT-BENE subjects are a separate, subject-disjoint visible-light
dataset (official test = 4 validation subjects). The frozen v2 model was not
trained or fine-tuned on it. Zero-shot, the official test split gives balanced
accuracy **84.03%** pooled and **79.17% ± 7.40%** per subject (range
72.41–85.99%), with AUC 0.9326; the MRL test split is 94.78% pooled. The gap is
real, and the per-subject spread is larger than the pooled number suggests.

Two failure modes appear on the other 12 subjects (also unseen by v2, reserved
for future train/val folds):

- `rtbene_s008`: AUC 0.9439 but **2.94%** closed recall at p ≥ 0.50 — the
  ranking is usable, the operating point is wrong. Per-driver calibration is
  the right repair.
- `rtbene_s003`: AUC **0.5590** — the ranking itself is near chance. No
  threshold helps; this subject must abstain.

The pooled numbers also hide a per-eye asymmetry. On the four test subjects,
left/right AUC is 0.978/0.937 (`s000`), 0.984/0.954 (`s011`), 0.894/0.843
(`s015`), 0.945/0.848 (`s016`); the right eye is consistently weaker. At
p ≥ 0.50 the right-eye closed recall is 52.9 % on `s011` (left 94.2 %) and
42.9 % on `s016` (left 71.4 %). On `s003` the left eye is 0.650 and the right
eye **0.416**, below chance — the pooled 0.559 hides an inverted right-eye
ranking. Gate and quality-check the eyes separately, not just the subject.

The existing calibration gate rejects **all four** RT-BENE test subjects
(`run_lab --section rtbene`): `s000`/`s011` fail `fpr_above_0.05` (AUC 0.954
but no threshold meets 95% recall and 5% FPR), `s015`/`s016` fail
`auc_below_0.90`. The correct result is `UNRELIABLE` + 0.50 fallback. That is
the architecture working, not a bug.

This is direct evidence for the design: calibrate only when AUC/recall/FPR
gates pass, otherwise `UNRELIABLE` + fallback. Full tables and caveats are in
[`results.md`](results.md) §3.1; download/import is in
[`datasets.md`](datasets.md).

### 2.2 One threshold per driver, with gates - not Platt

A diagnostic on the four test subjects (50/50 split, threshold chosen on the
first half, evaluated on the second) shows where the error lives:

| subject | eval AUC | bal @0.50 | bal @per-subject thr | threshold | calibration-half gain | gate |
|---|---:|---:|---:|---:|---:|---|
| mrl_s0001 | 0.9946 | 93.96% | 97.05% | 0.906 | +2.77 pp | `gain_below_gate` |
| mrl_s0015 | 0.9999 | 99.70% | 99.40% | 0.279 | +0.13 pp | `gain_below_gate` |
| mrl_s0020 | 0.9930 | 87.28% | - | - | - | `too_few_per_class` |
| mrl_s0022 | 0.8937 | 80.11% | - | - | - | `auc_below_0.90` |

`s0001` is the difficult case: high AUC and a 0.50 point that is 3.1 pp below
its per-subject threshold, but the measured gain on the calibration half is
only +2.77 pp, below the 5 pp floor. The method refuses to move the operating
point on that evidence. `s0015` is already at the ceiling, so its 99.70% ->
99.40% change is a couple of patches, not evidence of benefit. `s0020` shows
why the gate has a sample floor: its ranking is strong (AUC 0.993) and 0.50
gives 87.28%, but the calibration half has only 12 closures, below 20/class,
so the fit is refused as `too_few_per_class` rather than trusted. `s0022` is
the opposite: AUC 0.894 and no threshold fixes it; the correct output is
`UNRELIABLE`.

Applying the method across the four test subjects gives **0/4 valid
calibrations**, so pooled balanced accuracy stays at 94.90%. The only
plausible candidate is `s0001`, whose per-subject threshold is 3.1 pp better
on the evaluation half but only +2.77 pp better on the calibration half; that
is below the 5 pp evidence floor, so it is refused. The conservative gates are
AUC >= 0.90, >= 20/class, recall >= 0.95, FPR <= 0.05 and a >= 5 pp gain over
0.50; refused subjects fall back to 0.50, never to a guessed threshold.

Domain transfer:

* the source (`self_bright`) threshold is now refused (`gain_below_gate`);
  the old 0.637 threshold is not deployable policy. Applying it is recorded
  only as a negative result: `self_dim` 98.26% -> 96.84%, `face_glass_1`
  96.01% -> 96.93%, `face_glass_2` 98.71% -> 98.50%.
* a threshold fitted on each target oracle is also refused
  (`gain_below_gate`), because fixed 0.50 is already at 98.04% / 96.53% /
  98.80% on the three held-out halves. There is no target-domain gain that
  clears the 5 pp floor, so no target threshold is deployed.

Two-parameter Platt (`sigmoid(a*logit+b)`) was tested and rejected: on short
sessions it was unstable and sometimes worse than 0.50 (90.42% vs 96.41% on
`self_dim`). The ranking is already strong; a monotone warp adds variance.

Conclusion: one bounded threshold, fitted per session, gated by the sample
floor, AUC / recall / FPR and a meaningful gain over the fixed 0.50 point, is
the method. It is an operating-point adjustment, not a substitute for data,
and it must never be copied across domains.

### 2.2a The calibration gate on all 37 held-out subjects

The four-subject diagnostic above is now repeated on every subject's
out-of-fold CV scores with `python -m tools.adapt.cv_calibration`. Each subject
gets a 50/50 random patch split; the threshold and gates are fitted on one
half and scored on the other. This is a simulation of a short calibration
session, not a separate recording, and adjacent frames are correlated, so the
result is optimistic.

A chronological version of this audit is not possible with the MRL manifest.
Every subject with both classes (35 of 37) has class-blocked frame numbering:
all closed frames come before all open frames, with exactly one label
transition (for example, `mrl_s0014` is 3,768 closed then 5,116 open). A
first-half/second-half split would be single-class on each side, so the random
split is the only surrogate available and a real calibration-session recording
remains necessary.

Of all 37 subjects, **5 pass** the AUC >= 0.90 / recall >= 0.95 / FPR <= 0.05
/ >= 20 samples-per-class gates and the **>= 5 pp gain over fixed 0.50** gate;
14 fail the gain floor, 7 fail FPR, 2 fail AUC, 6 fail the per-class floor and
3 have too few/one-class samples. Two of the last group are all-closed and
have no balanced score, leaving 35 evaluable; of those, 5 pass and 30 fall
back (14 gain, 7 FPR, 2 AUC, 6 per-class, 1 sample floor). In the seed-0 split,
held-out balanced accuracy on the 5 passers rises from 90.07 % to 96.54 %,
recall from 87.38 % to 97.32 % and FPR falls from 7.25 % to 4.24 %; all five
improve. The policy over all 35 evaluable subjects (calibrate if valid, else
keep 0.50 and report `UNRELIABLE`) gives 91.07 % -> 92.00 %. That small
aggregate is the point: a driver whose 0.50 point already works is not
recalibrated. One of the 35 is `mrl_s0006` (one open patch, 55.8 % closed
recall); excluding it gives 92.93 % -> 93.88 % (+0.95 pp). The fallback is a
declared failure, not a safe detector.

That split is optimistic. Over 50 seeds, the policy gain is positive in all
50 (**+0.86 pp mean**, range +0.56 to +1.31), and the mean gain on passers is
+6.50 pp. Only 2-7 of 35 subjects pass per split (mean 4.64), and only **one
of 232 passing subject-splits** worsens: `mrl_s0002` by 0.30 pp. The gain
floor is what removes the previous no-harm problem: without it 19/35 passed
and the seed-0 policy gained +1.52 pp, but 138/1,700 subject-splits worsened,
worst -8.76 pp. An independent confirmatory sweep on seeds 50-99 (after the
gate was fixed) gives +0.80 pp policy gain, +6.38 pp on passers, 2-7 valid
subjects and zero harmed passing subject-splits. The result replicates; it is
still a patch-split simulation, not a target-domain session.

The per-subject stability counts are now selective rather than reassuring by
volume. Only 8 of 35 subjects ever pass: `s0003` (50/50), `s0010` (37),
`s0013` (31), `s0031` (24), `s0033` (48), `s0036` (24), `s0002` (9) and
`s0029` (9). `s0003` is the only subject that passes every split, and no
always-pass subject worsens on any split. `s0002` accounts for the single
harmed pass. A gate pass still means "eligible to calibrate", not "guaranteed
to help"; it is now a much stronger filter. See
[`cv_calibration_stability.csv`](cv_calibration_stability.csv).

The per-class floor was added after this audit found `mrl_s0028` (13 closed /
723 open patches) passing on a six-closure calibration half and then dropping
from 96.95 % to 85.44 % on the held-out half. It is now rejected as
`too_few_per_class`. `s0021` (AUC 0.890) and `s0022` (0.870) are the AUC
rejects; `s0018` is an FPR reject. Two passing subjects, `mrl_s0003` (6.25 %)
and `mrl_s0031` (6.83 %), still exceed 5 % FPR on the evaluation half, so a
pass is not a deployment guarantee. Full rows and caveats are in
[`results.md`](results.md) section 3.2 and
[`cv_calibration_subjects.csv`](cv_calibration_subjects.csv).

### 2.2b The same gate on a target-domain proxy (Raspberry Pi 5)

The Bina Nusantara/RPi5 archive is the first public set close to the deployment
geometry, but it has **no participant IDs**. Its 47 sessions are
session-disjoint, not subject-disjoint; every number below is a proxy audit,
not a 32-subject result. Source and download:
[`target_domain_sources.md`](target_domain_sources.md); full metrics:
[`results.md`](results.md) section 3.3.

At the fixed 0.50 point the shipped v2 model gets **85.33 %** pooled balanced
accuracy (AUC 0.9278, 14.81 % FPR) on 33,430 eye patches; per-session mean is
**83.88 % ± 9.66 %**, worst 57.44 %. A 50/50 split inside each session gives:

| path | n | balanced | closed recall | open recall | FPR |
|---|---:|---:|---:|---:|---:|
| fixed 0.50 | 16,756 | 85.72 % | 86.15 % | 85.29 % | 14.71 % |
| policy (calibrate only if valid) | 16,756 | 85.75 % | 86.24 % | 85.26 % | 14.74 % |

Only **1 of 47** sessions passes every gate. That one goes from 91.05 % to
93.47 % on its evaluation half (n=360), but a single session is not evidence
for a weaker gate. The policy gain is **+0.03 pp** because 46 sessions keep
0.50; the threshold spread over valid fits is 0.084. This is the intended
behaviour: the 5 pp gain floor refuses a change when the fixed point is already
close to the best available, and the fallback is explicit, not a guessed
threshold. Do not lower `min_gain` on the basis of this run.

The proxy also exposes the failure modes a real session must survive: 0 lux
drops open-eye recall to 63.42 % (FPR 36.58 %), hats push FPR to 21.38 %, and
the worst glasses session has 20.51 % closed recall. Those are reasons to
abstain, not to copy a threshold from another domain.

The CEW and Eyeblink8 stress sets point the same way, even more sharply: their
best sweep points are 0.20 and 0.15, but those are tiny web images and home
video, not the deployment camera. On Eyeblink8
(`run_lab --section eyeblink8`), 1 of 8 folders passes the calibration gate;
the apparent +3.08 pp aggregate comes from that one folder
(0.133 threshold, 89.83 % -> 96.52 % on its evaluation half), while the other
seven fall back to 0.50. One folder is not a valid policy result. Neither set
is used for training or calibration, and neither changes the 0.50 fallback
(`results.md` sections 3.4-3.5).

### 2.3 Drift must look at the distribution, not the mean

On the self clips the conditional score distributions move a lot while their
means barely move: KS(open)/KS(closed) = 0.54/0.56 on `self_dim`, 0.23/0.45 on
`face_glass_1`, 0.47/0.90 on `face_glass_2`, but a mean z-score stayed at
1.2-1.5. A mean-based monitor is blind to exactly the shift that matters.

A 16-bin histogram + PSI monitor on P(p | open) and P(p | closed):

| stream | first trigger (window 128, patience 8, PSI 0.20) | max PSI |
|---|---:|---:|
| `self_bright` holdout (same clip) | none | - |
| `self_dim` | 189 / 868 frames | 0.33 |
| `face_glass_2` | 54 / 838 frames | 0.86 |
| `face_glass_1` | 749 / 867 frames (too late) | 0.55 |

A shorter window (64, patience 4, PSI 0.15) detects `face_glass_1` earlier
but false-triggers on the bright holdout at 342/493 frames. The threshold
cannot be tuned honestly on three clips. The correct signal family is PSI on
the **conditional** distributions; the numeric limits need a dedicated
calibration/drift dataset with many subjects and lighting conditions.

### 2.4 The flywheel is cheap

At a 10% upload budget, margin/entropy selection captured 100% of the
confidently-wrong frames on `self_dim` and `face_glass_1`; random selection
captured 0-16.7%. Uploading only uncertain and confidently-wrong 32x32 crops
is enough to target the tail that actually breaks the detector.

## 3. Architecture

```
fast loop   (per frame, device)
  crop -> OCEC P(closed) -> calibrated operating point -> observability gate
        -> fixed policy (PERCLOS / microsleep) -> alarm
  abstain when quality, geometry or calibration evidence is insufficient

medium loop (per session, device)
  PSI drift monitor on P(p|open), P(p|closed)
  calibration protocol: ~30 s eyes open + 5 x 1 s closures
  fit ONE threshold (not Platt) at a recall floor
  require >= 5 pp gain over fixed 0.50 and all gates; store only on pass

slow loop   (server / offline)
  hard-example ring -> consent + encrypted upload -> human label
  -> retrain -> grouped evaluation (worst subject, not pooled)
  -> quantise -> shadow A/B -> OTA -> promote only on a locked eval set
```

## 4. Invariants

1. The alarm policy (`1 s` microsleep, `3 s` release, `0.15` PERCLOS) is
   fixed and versioned. Adaptation may not change it.
2. Calibration is used only when calibration-half AUC >= 0.90, the
   recall/FPR floors and the >= 20/class floor are met, and the chosen point
   beats fixed 0.50 by >= 5 pp balanced accuracy on that session; otherwise
   the state is `UNRELIABLE`, not a quieter alarm.
3. Drift raises "needs recalibration", never silently lowers the threshold.
4. Hard-example storage is crops only, opt-in, encrypted, with retention and
   deletion.
5. Promotion requires **worst-subject** balanced accuracy, FN/hour and
   coverage on a locked, subject-disjoint set. Pooled accuracy is not a gate.
6. Every model/config has a version and a one-step rollback.

## 5. Phases

0. **Evidence (this document).** Per-subject report, corrected claim, lab.
1. **Evaluation harness.** Grouped CV / retrain across subjects; per-subject
   confidence intervals; worst-subject gate in CI. This must land before more
   model or calibration work.
2. **Device v2.** Calibration protocol + NVS storage (**threshold fit done,
   44 host checks**), PSI drift flag, hard-example ring (6 MB SPIFFS is
   unused). Never modify the backed-up v1.
3. **Server flywheel.** Label UI, retrain, grouped evaluation, shadow A/B, OTA.
4. **Optional on-device adaptation.** Only after phase 3 has enough subjects;
   start with a 1-parameter head, never online SGD on pseudo-labels.

## 6. Commands

```
# honest per-subject evaluation
.venv-ppq\Scripts\python.exe -m tools.adapt.mrl_report

# RT-BENE zero-shot, per eye
.venv-ppq\Scripts\python.exe -m tools.adapt.mrl_report --name rtbene --split test --eye right

# calibration / domain / drift / hard-example lab
.venv-ppq\Scripts\python.exe -m tools.adapt.run_lab --section all

# test-only video stress audit (8 folders, not subject IDs)
.venv-ppq\Scripts\python.exe -m tools.adapt.run_lab --section eyeblink8

# per-driver calibration audit on all 37 grouped-CV subjects
.venv-ppq\Scripts\python.exe -m tools.adapt.cv_calibration
.venv-ppq\Scripts\python.exe -m tools.adapt.cv_calibration --sweep 50

# confirmatory seed holdout (gate was fixed before this run)
.venv-ppq\Scripts\python.exe -m tools.adapt.cv_calibration --seed 50 --sweep 50

# subject-grouped 5-fold CV on all 37 MRL subjects (slow: ~35 min)
.venv-ppq\Scripts\python.exe -m tools.train.grouped_cv --dry-run
.venv-ppq\Scripts\python.exe -m tools.train.grouped_cv
```

## 7. Open decisions

* Grouped CV is done (0.9457 pooled, 0.9273 mean, 0.7282 worst). The next
  decision is whether to fine-tune on RT-BENE train/val or more self data, or
  recruit target-domain subjects first. Any fine-tune must be re-evaluated on
  all 37 MRL subjects and RT-BENE, not just the old 4-subject split.
* Where does the calibration session live: a phone/desktop wizard, or the
  device's own UI/HTTP endpoint? The session must collect at least 20 frames
  per class; a shorter one must abstain.
* Consent, retention and encryption policy for the hard-example crops.
* Whether the product claim is "driver monitoring" or "eye-closure research
  prototype"; the current evidence supports the latter.
