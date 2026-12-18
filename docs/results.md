# Results

Every number here was produced by a command in this repository, on this
machine, from the data listed in `docs/datasets.md`. Nothing is quoted from
the literature. The single-subject caveat is stated wherever it applies.

> **Model-version note.** The headline numbers in this file were measured on
> the top-level `data/models/ocec.*` copy, which is **v2** (local-only, not
> committed). The firmware blob
> `firmware/models/ocec.espdl` is **v4** (32x32, 54,976 B, sha256 `3125fff3…`),
> byte-identical to `data/models/v4/ocec.espdl`; `firmware/prebuilt/drowsiness.bin`
> was checked to contain that v4 blob. The **held v5 candidate** (`r48`, 48x48,
> `B3435D5C…`) lives only in the local-only (uncommitted)
> `data/models/v5_candidate/`; the repo commits only the final v4 artifacts
> under `data/models/v4/` and `firmware/models/ocec.espdl`. v4 is the safer
> default: the new FL3D
> target-domain evaluation favours v4 at 0.50 (see
> `data/audit/fl3d/README.md`). Do not describe the v2 numbers as the firmware
> model or as the v5 candidate without checking which artifact is referenced.

## 1. Device-domain simulation of the two bare-faced self-recorded clips

`python -m tools.label.probe data/raw/self`

The phone clips are portrait and zoomed in; the device sees 640×480 landscape.
A uniform per-clip rescale puts the median inter-ocular distance at the
operating point of the FOV design (`DEVICE_IOD_PX = 62 px`), then the frame is
padded/cropped to VGA and JPEG round-tripped at q60.

| | clip 1 (dim) | clip 2 (bright) |
|---|---|---|
| source | 728×1092 @ 29.89 fps, 2747 frames, 91.9 s | 638×948 @ 29.96 fps, 3694 frames, 123.3 s |
| native IOD p10/med/p90 | 224.2 / 235.7 / 241.8 px | 178.0 / 191.6 / 195.3 px |
| per-clip fit scale | 62.0 / 235.7 = **0.2631** | 62.0 / 191.6 = **0.3236** |
| device IOD p10/med/p90 | 58.4 / **61.3** / 63.3 px | 58.8 / **61.3** / 62.7 px |
| eye width in patch source | 25.3 px into 32×32 | 24.9 px into 32×32 |
| patch luma median | 22.6 | 88.6 |
| usable patches | 47.4 % (dark 63, blur 19) | 100 % |
| frame luma median (device) | 63.1 | 183.4 |

Two things this settles:

* the FOV/rescale rule reproduces the intended operating point (61.3 px vs the
  62 px target, spread ±2 px inside a clip), so the 68° lens choice is
  consistent with the model's training resolution;
* the dim clip is genuinely below the quality gate — 44 % of its eye crops are
  rejected as `dark`/`blur` **before** training, which is the observability
  path doing its job rather than a silent accuracy loss.

The two glasses clips were probed the same way; their numbers are in §6.1
(device IOD p10/med/p90 55.7/61.6/63.3 and 56.7/61.9/65.2 px, 100 % usable).

## 2. Eye-crop datasets

`python -m tools.label.make_dataset --input <clip> --stride 3` (10 Hz)

| session | condition | split | frames | patches | closed | open | uncertain | rejects |
|---|---|---|---|---|---|---|---|---|
| `self_bright` | bright / white background | train | 1232 | 2464 | 592 | 1814 | 58 | none |
| `self_dim` | dim indoor | test | 916 | 969 | 316 | 638 | 15 | dark 666, blur 101, no-face 48 |
| `face_glass_1` | indoor, spectacles | eval only | 867 | 1734 | 558 | 1135 | 41 | none |
| `face_glass_2` | indoor, spectacles | eval only | 838 | 1676 | 225 | 1416 | 35 | none |
| MRL (imported) | IR, 37 subjects (test split = 4) | 72 126 / 7 312 / 5 460 | — | 84 898 | 41 946 | 42 952 | 0 | — |
| RT-BENE (imported) | visible, noglasses, 16 subjects (test = 4) | 74 072 / 87 262 / 66 940 | 114 137 | 228 274 | 9 114 | 205 586 | 13 574 | — |

Combined self data: 3 433 patches, IOD p05/p50/p95 = 56.7 / 61.5 / 66.5 px,
`box_side/IOD` median 0.604 (p10 0.591, p90 0.646) — the number that sets the
firmware crop constant.

## 3. Cross-domain gap, and what closed it

`python -m tools.deploy.eval_domain` — the model trained on MRL (IR, 37
subjects) evaluated on device-domain visible-light patches from a person it has
never seen.

| model | test set | accuracy | balanced acc | recall closed | recall open | AUC |
|---|---|---|---|---|---|---|
| v1 (MRL only) | MRL test (4 subjects, IR; all-37 CV in §3.2) | 0.9473 | 0.9468 | 0.9751 | 0.9184 | 0.9890 |
| v1 | `self_bright` | 0.9331 | 0.8731 | 0.7551 | 0.9912 | 0.9869 |
| v1 | `self_dim` | 0.8805 | 0.8220 | 0.6487 | 0.9953 | 0.9930 |
| **v2** (fine-tuned) | MRL test (4 subjects) | 0.9484 | **0.9478** | 0.9813 | 0.9143 | 0.9938 |
| **v2** | `self_dim` (held out) | 0.9874 | **0.9826** | 0.9684 | 0.9969 | 0.9989 |

The gap was not a broken model but a shifted operating point: on the self clips
v1 had AUC 0.987 while its decision at p ≥ 0.5 was badly biased towards "open".

| threshold | v1 on `self_dim` bal | v1 on MRL test bal |
|---|---|---|
| p ≥ 0.10 | 0.9676 | 0.8995 |
| p ≥ 0.25 | 0.9423 | 0.9293 |
| p ≥ 0.50 | 0.8220 | 0.9468 |
| p ≥ 0.70 | 0.7160 | 0.9508 |

No single threshold serves both domains, so a threshold shift would have been a
workaround, not a fix. The model was fine-tuned instead
(`--manifests mrl.csv self_bright.csv --repeat 1 4 --init data/models/v1/ocec.pt`,
8 epochs, lr 5e-4) and **`self_dim` was never seen in training**. After
fine-tuning, one threshold (0.50) is near-optimal in both domains, which is why
the firmware keeps `closed_p = 0.50`.

`self_dim` is the same person as the training clip, in a different lighting
condition. It measures domain/condition transfer, **not** person
generalisation; the person-generalisation number remains MRL. The shipped
model's 4-subject test split is above; the all-37 estimate is the
subject-grouped 5-fold CV in §3.2 (**pooled 94.57 %**, per-subject mean
**92.73 %**, worst **72.82 %**). The pooled CV is close to the 4-subject
pooled 94.78 %, so that split was not unusually kind; the subject spread is
the real limitation.

### 3.1 RT-BENE: a second visible-light domain (zero-shot)

`python -m tools.adapt.mrl_report --name rtbene --split test` and
`python -m tools.deploy.eval_domain --manifests data/manifests/rtbene.csv`.

The v2 model was **not** trained or fine-tuned on RT-BENE. The primary test
split is the four official validation subjects; the 0.5 annotator-disagreement
patches are excluded. "Closed" means blink/closed.

| subject | patches | closed | closed recall | open recall | balanced | AUC | closed recall @ FPR ≤ 5% (oracle) |
|---|---|---|---|---|---|---|---|
| `rtbene_s000` | 25 730 | 1 862 | 79.59 % | 92.38 % | 85.99 % | 0.9537 | 72.2 % |
| `rtbene_s011` | 25 634 | 1 384 | 73.55 % | 96.76 % | 85.16 % | 0.9549 | 78.9 % |
| `rtbene_s015` | 3 620 | 58 | 93.10 % | 51.71 % | 72.41 % | 0.8495 | 41.4 % |
| `rtbene_s016` | 9 098 | 84 | 57.14 % | 89.14 % | 73.14 % | 0.8950 | 38.1 % |
| **pooled** | 64 082 | 3 388 | 76.80 % | 91.26 % | **84.03 %** | 0.9326 | — |

Per-subject balanced accuracy: mean 79.17 %, std 7.40 %, min 72.41 %, max
85.99 %. This is below the MRL test split (pooled 94.78 %, per-subject mean
89.61 %), which is what a second domain should do.

At the firmware operating point p ≥ 0.50, 23.2 % of closed patches are missed
and 8.7 % of open patches raise a false alarm. Lowering the global threshold
to 0.10 raises closed recall to 90.6 % but raises false alarms to 17.0 %; there
is no single threshold that is safe for all four subjects. At a stricter 5 %
open-eye FPR, closed recall still ranges from 38.1 % (`s016`) to 78.9 %
(`s011`) — and that threshold was picked on the same data, so the number is
optimistic. This is the case for a per-driver threshold with an AUC/recall/FPR
gate, not a new global number.

Running that gate (`python -m tools.adapt.run_lab --section rtbene`, 50/50
calibration split) gives **0/4 valid calibrations**:

| subject | calibration result |
|---|---|
| `s000` | rejected: `fpr_above_0.05` (AUC 0.954 but no threshold meets 95 % closed recall and ≤ 5 % FPR) |
| `s011` | rejected: `fpr_above_0.05` (AUC 0.955) |
| `s015` | rejected: `auc_below_0.90` (AUC 0.884 on the calibration half) |
| `s016` | rejected: `auc_below_0.90` (AUC 0.892) |

The correct output is therefore the existing `UNRELIABLE` path and the 0.50
fallback, not a threshold copied from another subject. A monotone threshold
cannot turn a 72–79 % recall-at-5 % FPR into a safe calibration; this domain
needs fine-tuning or a different sensor, not just calibration.

Balanced accuracy by patch-luma tercile is 0.831 (dark), 0.909 (mid), 0.783
(bright); the **bright** bin is worst, and `corr(luma, p_closed) = -0.066`, so
this is not a simple brightness shortcut. The 4 test subjects have very
different closed-eye priors (`s015`: 58 closed patches, `s016`: 84; `s000`:
1 862), so the per-subject recall values on those two have wide intervals.

A secondary check on the other 12 subjects (also unseen by v2, but reserved as
RT-BENE train/val folds for future fine-tuning) shows the same spread:
per-subject balanced accuracy 51.4–92.5 %, AUC 0.559–0.996. Two failure modes
appear separately:

- `rtbene_s008`: AUC 0.9439 but only 2.94 % closed recall at p ≥ 0.50, i.e. the
  ranking is usable and the operating point is wrong — a calibration problem.
- `rtbene_s003`: AUC 0.5590, i.e. the ranking itself is near chance — no
  threshold can fix it; this subject should be `UNRELIABLE`/abstain.

The pooled per-frame numbers also hide a per-eye asymmetry. On the four test
subjects, left/right AUC is 0.978/0.937 (`s000`), 0.984/0.954 (`s011`),
0.894/0.843 (`s015`) and 0.945/0.848 (`s016`); the right eye is consistently
weaker. At p ≥ 0.50 the left/right closed recall is 80.0/79.2 % (`s000`),
94.2/52.9 % (`s011`), 100/86.2 % (`s015`) and 71.4/42.9 % (`s016`). Pooling
the eyes hides a large right-eye miss rate. On `s003`, the left eye has AUC 0.650 and the right eye **0.416** —
below chance. The per-frame AUC of 0.559 does not show that the right-eye
ranking is inverted. Any gate should be checked per eye as well as per subject;
a horizontal flip is a possible augmentation, but it did not fix `s003`
right-eye ranking in a quick test (0.416 → 0.433), so it is not used.
Reproduce with `mrl_report --name rtbene --split test --eye left` (or
`--eye right`).

RT-BENE is the `noglasses` subset, with tight 60×36 visible-light crops padded
to device framing. It is not the target camera, not in-vehicle, and not a
glasses test. Licence: CC BY-NC-SA 4.0 (non-commercial). See
[`datasets.md`](datasets.md) for download and import.

Its current role is **zero-shot test only**. A fine-tune on the RT-BENE
train/val folds is deliberately not run yet: the labelled prior is only
9,114 closed patches out of 228,274 (4.0 %), the domain is noglasses visible
light, and the target is a different camera in a car cabin. Fine-tuning would
need class weighting or balanced sampling, and then a fresh MRL + RT-BENE
evaluation before it could be called an improvement.

### 3.2 Subject-grouped 5-fold CV on all 37 MRL subjects

`python -m tools.train.grouped_cv` (12 epochs/fold, MRL only, from scratch).
This is the honest replacement for "0.948 on 37 subjects": the shipped test
split has four subjects, while this protocol holds out every subject exactly
once.

Protocol: for fold `f`, `test` = fold `f`, `val` = fold `f+1`, `train` = the
other three folds. The folds are subject-disjoint and stratified by
closed-eye prior (MRL subject priors range from 1.8 % to 100 % closed).
No RT-BENE or self-recorded data is used. Each fold model sees 40–58 k
training patches, less than the 72 k in the shipped model, so this is a
conservative estimate of the *protocol*, not a replacement checkpoint.

| fold | test subjects | n | closed | closed recall | open recall | balanced | AUC |
|---|---|---|---|---:|---:|---:|---:|---:|
| 0 | 7 | 23 335 | 11 265 | 95.44 % | 93.49 % | 94.46 % | 0.9818 |
| 1 | 7 | 13 295 | 7 994 | 98.56 % | 94.10 % | 96.33 % | 0.9956 |
| 2 | 7 | 16 794 | 8 571 | 91.11 % | 97.19 % | 94.15 % | 0.9896 |
| 3 | 8 | 10 093 | 5 637 | 99.11 % | 94.95 % | 97.03 % | 0.9981 |
| 4 | 8 | 21 381 | 8 479 | 86.27 % | 96.55 % | 91.41 % | 0.9775 |
| **out-of-fold** | **37** | **84 898** | **41 946** | **93.79 %** | **95.34 %** | **94.57 %** | **0.9857** |

The out-of-fold row concatenates each subject's predictions from the one fold
where it was held out; it is a cross-validated estimate, not one deployable
model. Pooled balanced accuracy is **94.57 %** with **FPR 4.66 %** at p ≥ 0.50.
The 4-subject shipped test is 94.78 %; the two agree, which is useful — the
old split was not cherry-picked.

The pooled number still hides the per-driver spread:

| subject | patches | closed / open | closed recall | balanced | AUC | FPR at 0.50 |
|---|---|---:|---:|---:|---:|---:|
| `mrl_s0021` | 987 | 135 / 852 | 92.59 % | **72.82 %** | 0.8853 | 46.95 % |
| `mrl_s0022` | 382 | 126 / 256 | 92.86 % | **75.53 %** | 0.8522 | 41.80 % |
| `mrl_s0018` | 4 410 | 3 689 / 721 | 99.32 % | 81.49 % | 0.9096 | 36.34 % |
| `mrl_s0027` | 665 | 92 / 573 | 81.52 % | 84.91 % | 0.9456 | 11.69 % |
| `mrl_s0031` | 1 738 | 241 / 1 497 | 76.76 % | 88.18 % | 0.9935 | 0.40 % |
| `mrl_s0003` | 679 | 559 / 120 | 100.00 % | 88.75 % | 0.9986 | 22.50 % |
| `mrl_s0030` | 1 384 | 331 / 1 053 | 86.10 % | 88.87 % | 0.9598 | 8.36 % |
| `mrl_s0033` | 681 | 109 / 572 | 78.90 % | 89.10 % | 0.9941 | 0.70 % |

These are the eight weakest of the **32 subjects with at least 20 patches in
each class** (the CV aggregate's floor; the calibration gate applies that same
20-per-class floor to its calibration half, which is stricter). Across those
32: balanced accuracy **92.73 % ± 6.71 %**, worst **72.82 %**; AUC
**0.9810 ± 0.0352**, worst **0.8522**. Across all 35 subjects that have both
classes (including the one-open-patch case) the mean is 91.24 % ± 12.64 %,
but that mean is not a fair per-driver number because one subject has a
single open patch.

Five subjects are excluded from the balanced/AUC aggregate, not silently
dropped:

| subject | closed / open | closed recall | why no balanced score |
|---|---:|---:|---|
| `mrl_s0004` | 1 069 / 0 | 98.04 % | no open patches |
| `mrl_s0008` | 832 / 0 | 95.67 % | no open patches |
| `mrl_s0006` | 1 011 / 1 | **58.26 %** | one open patch; closed recall is real, balanced is degenerate |
| `mrl_s0007` | 613 / 11 | 99.67 % | 11 open patches (< 20) |
| `mrl_s0028` | 13 / 723 | 100.00 % | 13 closed patches (< 20) |

`mrl_s0006` deserves its own warning: the model misses **41.7 % of 1,011
closed patches** on that subject. The balanced number cannot express this
because there is one open patch, but the miss rate is not a metric artefact.

The original four test subjects, when each is held out in CV, average
**90.61 % ± 10.63 %** (vs 89.61 % ± 10.43 % in the shipped split). So the
four-subject split was representative; the problem is the model's spread, not
the split.

Some of these are exactly the calibration-gate failures: `s0021` (AUC 0.885)
and `s0022` (0.852) are below the 0.90 gate, and `s0018` has AUC 0.910 but only
37.8 % closed recall at a 5 % open-eye FPR. A per-driver gate must reject or
abstain on these, exactly as it does on RT-BENE. A pooled 94.57 % does not
mean every driver gets 94.57 %.

#### Per-driver calibration on the out-of-fold scores

`python -m tools.adapt.cv_calibration` reuses the same held-out predictions.
For each subject it makes a deterministic 50/50 random patch split, fits the
one-threshold calibration on one half with the AUC >= 0.90, recall >= 0.95,
FPR <= 0.05 and >= 20 samples/class gates, and also requires the chosen point
to improve balanced accuracy by at least **5 pp over the fixed 0.50 point on
the calibration half**. It then scores the other half. This simulates a short
calibration session, not a fresh recording; adjacent video frames are
correlated, so it is optimistic about a real session.

A chronological split cannot be built from this manifest. After sorting each
subject by frame number, every subject that has both classes (35 of 37) has
exactly one label change, because all closed frames are numbered before all
open frames: for example, `mrl_s0014` is 3,768 closed then 5,116 open, and
`mrl_s0032` is 143 closed then 6,019 open. The other two are all-closed. A
first-half/second-half split would therefore put one class in each half and
could neither fit nor evaluate the threshold. The random patch split is the
only available surrogate; it must not be read as a chronological calibration
session.

| calibration outcome (all 37) | subjects |
|---|---:|
| gate passed | 5 |
| rejected: `gain_below_gate` | 14 |
| rejected: `fpr_above_0.05` | 7 |
| rejected: `auc_below_0.90` | 2 |
| rejected: `too_few_per_class` | 6 |
| rejected: `too_few_samples` | 3 |
| **evaluable for a balanced score** | **35** |

The three `too_few_samples` subjects are `mrl_s0004` and `mrl_s0008` (all
closed, no open patch at all) and `mrl_s0006` (one open patch, none in its
calibration half); the first two are outside the 35. Of the 35 evaluable
subjects, only 5 pass and 30 fall back: 14 for no meaningful gain, 7 for FPR,
2 for AUC, 6 for the per-class floor and 1 for too few calibration samples.
The 5pp gain floor is what turns a permissive operating-point fit into a
change with a demonstrated reason: most of the 14 rejected fits moved the
threshold but did not make the calibration half meaningfully better than 0.50.

In the checked-in seed-0 split, held-out balanced accuracy on the 5 passing
subjects rises from **90.07 % to 96.54 %** (closed recall 87.38 % -> 97.32 %,
FPR 7.25 % -> 4.24 %); all five improve. Applying the policy (calibrate only
when every gate passes, otherwise keep 0.50 and report `UNRELIABLE`) across
all 35 evaluable subjects gives 91.07 % -> 92.00 %, recall 92.30 % -> 93.72 %
and FPR 10.16 % -> 9.73 %. That small aggregate is deliberate: a driver whose
0.50 point already works keeps it. One of the 35 is `mrl_s0006` (one open
patch, only 55.8 % closed recall); excluding it gives 92.93 % -> 93.88 %
(+0.95 pp). The fallback path is a declared failure (`UNRELIABLE`), not a safe
detector.

That single split is optimistic, so the audit was repeated over 50
deterministic seeds (`--sweep 50`). The policy gain is positive in all 50
splits: **+0.86 pp mean**, range +0.56 to +1.31 pp. The mean gain on passing
subjects is **+6.50 pp**, range +4.45 to +10.71 pp. Only **2-7 of 35** subjects
pass per split (mean 4.64), and only **one of 232 passing subject-splits**
worsens: `mrl_s0002` by 0.30 pp. No split has more than one harmed passer.
The gain floor is doing the work: without it the old gate passed 19/35 and
added +1.52 pp in the seed-0 split, but 138/1,700 subject-splits worsened,
with a worst case of -8.76 pp. Safety wins over coverage.

The gate was fixed before an independent confirmatory sweep on seeds 50-99
(`--seed 50 --sweep 50`); that run gives +0.80 pp policy gain, +6.38 pp on
passers, 2-7 valid subjects and **zero** harmed passing subject-splits. The
zero-harm result replicates, but it remains a simulation on MRL patches, not
a target-domain calibration session.

The per-subject view of those 50 splits is now stable. Only 8 of 35 subjects
ever pass: `s0003` (50/50), `s0010` (37), `s0013` (31), `s0031` (24), `s0033`
(48), `s0036` (24), `s0002` (9) and `s0029` (9). `s0003` is the only subject
that passes every split; no always-pass subject worsens on any split. `s0002`
accounts for the single harmed pass. The five previously flagged subjects
(`s0006`, `s0018`, `s0020`, `s0021`, `s0022`) pass in none of the 50 splits;
`s0006` is evaluable only 19 times. The average policy gain therefore comes
from a small, well-supported subset, not from applying a threshold to every
driver. Per-subject counts are in
[`cv_calibration_stability.csv`](cv_calibration_stability.csv).

The per-class floor is not cosmetic. Before it was enforced, `mrl_s0028`
(13 closed / 723 open patches) passed the gate on a calibration half with six
closures, and its held-out balanced accuracy fell from 96.95 % to 85.44 %.
With >= 20/class it is rejected as `too_few_per_class`, as are `s0005`,
`s0007`, `s0009`, `s0020` and `s0035`. The two AUC rejects are the known
`s0021` (0.890 on its calibration half) and `s0022` (0.870); `s0018` is
rejected for FPR. This is the architecture working: abstain rather than place
a threshold on a handful of frames.

The gate is measured on the calibration half, so a pass is not a deployment
guarantee. Two passing subjects still exceed the 5 % FPR target on the
evaluation half: `mrl_s0003` (6.25 %) and `mrl_s0031` (6.83 %). The 5pp gain
floor removes most observed harm but cannot promise zero on a new recording;
the target-domain session is still the missing validation. Full rows:
[`cv_calibration_subjects.csv`](cv_calibration_subjects.csv).

Caveats: the CV models are MRL-only and are not the shipped v2 checkpoint
(which was fine-tuned on `self_bright`); each fold is a different model;
out-of-fold pooling is an estimate, not an ensemble. `s0021`/`s0022` have
382–987 test patches, so their confidence intervals are wider than
`s0014`/`s0037`. Full per-subject data:
[`cv_mrl_subjects.csv`](cv_mrl_subjects.csv) (and
`data/models/cv/summary.json`).

### 3.3 External target-domain proxy: Bina Nusantara Raspberry Pi 5 (zero-shot)

This is the first public set that matches the deployment geometry closely
enough to be a useful **pre-target** test: vehicle dashboard, 60 cm face
distance, 640×480 @ 30 fps, visible + 850 nm IR, 0-615 lux, 32 participants
from Southeast Asia. It is **not** the project camera, not Vietnamese drivers,
and the vehicle is stationary. The archive has **no participant ID**, so the
47 timestamped sessions are session-disjoint, not subject-disjoint. This is a
target-domain *proxy*; it is not a 32-subject generalisation result.

`python -m tools.deploy.eval_domain --manifests data/manifests/rpi_drowsy.csv`
on the shipped `ocec_int8ready.onnx` gives:

| metric | value |
|---|---:|
| eye patches | 33,430 (4,388 closed / 29,042 open) |
| balanced accuracy | **85.33 %** |
| closed recall / open recall | 85.46 % / 85.19 % |
| false-alarm rate | 14.81 % (at 0.50) |
| AUC | **0.9278** |
| per-session balanced, mean ± sd | **83.88 % ± 9.66 %** (47 sessions) |
| per-session range | 57.44 % – 96.79 % |
| corr(patch luma, p_closed) | +0.007 |

The condition breakdown explains most of the spread:

| slice | n | balanced | closed recall | open recall | FPR | AUC |
|---|---:|---:|---:|---:|---:|---:|
| 0 lux | 6,306 | **77.92 %** | 92.42 % | 63.42 % | **36.58 %** | 0.9060 |
| 28 lux | 2,151 | 92.37 % | 96.04 % | 88.69 % | 11.31 % | 0.9706 |
| 45 lux | 7,852 | 89.17 % | 87.11 % | 91.23 % | 8.77 % | 0.9557 |
| 86 lux | 7,166 | 84.42 % | 75.80 % | 93.03 % | 6.97 % | 0.9373 |
| 615 lux | 9,955 | 81.76 % | 77.76 % | 85.77 % | 14.23 % | 0.9081 |
| no accessory | 8,549 | 87.86 % | 88.25 % | 87.46 % | 12.54 % | 0.9396 |
| glasses | 10,632 | 82.03 % | 77.36 % | 86.70 % | 13.30 % | 0.9048 |
| hat | 10,004 | 82.77 % | 86.92 % | 78.62 % | **21.38 %** | 0.9110 |
| hijab | 4,245 | 94.15 % | 95.45 % | 92.85 % | 7.15 % | 0.9805 |

The worst session is `rpi_20250127_134941` (615 lux, bottom camera, glasses):
57.44 % balanced, only **20.51 % closed recall** at 94.37 % open recall,
AUC 0.8058. That is a real failure mode, not a metric artefact; it is exactly
the kind of session a per-driver gate must reject rather than calibrate.

The calibration audit (`run_lab --section rpi`) is equally conservative:
the fixed 0.50 point on the 50/50 half is 85.72 %, the policy is 85.75 %
(**+0.03 pp**), and only **1/47** sessions passes every gate. That one session
goes from 91.05 % to 93.47 % on its evaluation half (n=360), but a single
session is not evidence for a looser gate. The 5 pp gain floor is doing what it
was added to do: abstain when the fixed point is already near the best
available and the calibration half does not demonstrate a meaningful gain.

Per-session rows: [`rpi_drowsy_report.csv`](../data/models/cv/rpi_drowsy_report.csv).
Source, download commands and the full caveat:
[`target_domain_sources.md`](target_domain_sources.md).

### 3.4 CEW: visible-light image-level eye-state stress test

CEW (Closed Eyes in the Wild) is a 2,423-subject, research-only set of 24×24
web eye patches: 2,384 closed / 2,462 open after importing left and right eyes.
It is not a cabin/video domain, but it is a useful high-variance visible-light
test. `python -m tools.data.cew` then `eval_domain --manifests
data/manifests/cew.csv` on the shipped model gives:

| metric | value |
|---|---:|
| patches | 4,846 (2,384 closed) |
| balanced accuracy | **87.17 %** |
| closed recall / open recall | 79.78 % / 94.56 % |
| FPR | 5.44 % (at 0.50) |
| AUC | **0.9552** |
| best sweep point | 0.20 -> 89.42 % |
| corr(patch luma, p_closed) | **+0.332** |
| dark tercile | 78.5 % balanced, 63.8 % closed recall |

This is a different warning from RPi5: on CEW the fixed 0.50 point is too
conservative for closed eyes (79.78 % recall) while the ranking remains strong
(AUC 0.9552). The best threshold moves to 0.20, and the +0.332 luma
correlation shows a visible-light shortcut/operating-point shift. Do **not**
copy 0.20 into firmware: CEW is tiny web imagery, not the deployment camera,
and the same low threshold would be unsafe on MRL/self clips. It is test-only;
no training and no global threshold change. The set has 2,423 subjects but only
one/two images each, so no meaningful subject-disjoint calibration audit is
possible.

### 3.5 Eyeblink8: video-domain stress test

Eyeblink8 (GPL-3.0, 8 videos / 4 individuals, 408 blinks, 640×480) is the
first external set here with **continuous video and per-frame eye-state
annotations**. The archive folder IDs are not participant IDs, so this is
session-disjoint at best. The importer keeps every fifth frame and both eyes:
`python -m tools.data.eyeblink8` then `eval_domain --manifests
data/manifests/eyeblink8.csv`. The shipped model gives:

| metric | value |
|---|---:|
| eye patches | 28,378 (721 closed / 27,657 open) |
| balanced accuracy | **87.79 %** |
| closed recall / open recall | 77.67 % / 97.90 % |
| FPR | 2.10 % (at 0.50) |
| AUC | **0.9789** |
| per-session balanced, mean ± sd | 87.11 % ± 5.55 % (8 folders) |
| per-session range | 75.19 % – 93.07 % |
| best sweep point | 0.15 -> 93.02 % |
| corr(patch luma, p_closed) | +0.206 |
| dark tercile | 82.8 % balanced, 66.7 % closed recall |

Per-folder rows: `python -m tools.adapt.mrl_report --name eyeblink8` (read-only,
no CSV). The 2.5 % closed prior matters: raw accuracy is 97.39 %, below the
always-open baseline (97.46 %), so balanced accuracy and AUC are the honest
numbers. **Annotation caveat:** label 1 is Eyeblink8's `FC == C`
fully-closed flag; label 0 means "not fully closed" and includes partial
closures. This is therefore a frame-level blink stress test, not a clean
open/closed label source like MRL/RT-BENE. The 0.50 point is again conservative
for fully closed eyes; the best sweep point is 0.15, and the +0.206 luma
correlation shows the same operating-point/illumination sensitivity as CEW.

The 50/50 per-folder calibration audit
(`python -m tools.adapt.run_lab --section eyeblink8`) looks tempting
(+3.08 pp) but only **1/8** folders passes every gate. That one folder chooses
0.133 and goes from 89.83 % to 96.52 % on its evaluation half; the other seven
stay at 0.50. A
single valid folder is not evidence for a global change, and the 0.50 point
stays. Eyeblink8 is test-only: no training, no threshold copying. Because there
are only four individuals and no participant ID, it cannot support a
subject-generalisation claim either.

## 4. Int8 quantisation

`.venv-ppq\Scripts\python.exe -m tools.deploy.eval_int8`

| test set | fp32 balanced acc | int8 balanced acc | Δ | fp32 AUC | int8 AUC |
|---|---|---|---|---|---|
| MRL test subset (n = 2000) | 0.9434 | 0.9458 | **+0.0025** | 0.9975 | 0.9970 |
| `self_dim` (n = 954) | 0.9826 | 0.9765 | **−0.0062** | 0.9989 | 0.9988 |

Worst layerwise noise:signal ratio 0.115 % (first conv), every other layer
≤ 0.003 %. Model size 54 960 B.

The int8 model gains recall on closed eyes in the visible-light domain
(0.968 → 0.994) and loses a little on open eyes (0.997 → 0.959); AUC is
unchanged, so the ranking survives quantisation.

## 5. Is `perclos_enter = 0.15` the right number?

The default came from the literature (0.15 over ~60 s). It can be checked
against the recordings by replaying the firmware rule over the stored labels
(time from `t_sec`, so the 10 Hz stride does not distort the window):

| clip | stretch | rolling 60 s PERCLOS |
|---|---|---|
| `self_bright` | first 3–12 s, normal gaze | p50 **0.036**, max 0.050 |
| `self_bright` | whole clip (blinks, 3 s closures, yawns) | p50 0.219, p90 0.298, max 0.323 |
| `self_dim` | first 3–12 s | p50 0.167, max 0.317 (this clip opens mid-behaviour, no clean baseline) |
| `self_dim` | whole clip | p50 0.225, p90 0.283, max 0.317 |

Normal gaze sits 3× *below* the 0.15 threshold; sustained drowsy behaviour
sits ~1.5× *above* it. That is the separation the threshold needs, so
`perclos_enter = 0.15` / `perclos_exit = 0.10` stay. Two caveats: the clips are
only 92–123 s long, so a 60 s window is never more than half full, and this
check uses teacher labels rather than the classifier.

`microsleep_ms = 1000` was checked the same way but through the whole stack
instead of the teacher — see §6.

## 6. End-to-end replay (model + observability + PERCLOS), no camera

`python -m tools.deploy.replay_clip` mirrors `drowsiness.cpp` in Python, feeds
it the real per-frame OCEC probabilities, and reports what the firmware would
have decided. Ground truth is the teacher's label; a "closure event" is a
teacher-closed stretch of ≥ 1.2 s.

| clip | AWAKE | DROWSY | MICROSLEEP | UNRELIABLE | closures hit | microsleep episodes | unexplained | final PERCLOS / coverage |
|---|---|---|---|---|---|---|---|---|
| `self_dim` | 14.3 % | 65.7 % | 11.9 % | 4.7 % | 7/8 | 11 | **0** | 0.285 / 0.93 |
| `self_bright`* | 29.7 % | 50.3 % | 14.0 % | 3.5 % | 9/9 | 12 | **0** | 0.284 / 0.99 |
| `face_glass_1` | 17.9 % | 49.5 % | 24.2 % | 5.0 % | 8/8 | 9 | **0** | 0.453 / 1.00 |
| `face_glass_2` | 12.8 % | 69.7 % | 8.8 % | 5.1 % | 4/4 | 4 | **0** | 0.151 / 0.99 |

\* this clip was used in fine-tuning, so its column is optimistic.

Reading of the two results that matter:

* **no unexplained microsleep episode** in any of the four clips: every
  MICROSLEEP the stack produced sat on a real teacher-closed stretch, i.e. the
  pipeline did not manufacture a false alarm on this data (including the 44 % of
  frames the dim clip loses to `EYES_HIDDEN`/`UNRELIABLE`);
* the single miss (dim clip, 70.5–72.4 s) was reported as `DROWSY`, not
  `AWAKE` — the alarm state was raised, only the microsleep criterion was not
  met. A miss inside an already-drowsy state is the benign direction.

One design consequence: the level changes 8–16 times per minute, because
`MICROSLEEP` ends the moment a single frame looks open. The alarm module
therefore holds an alarm for a minimum time (1.5 s) and requires 3 s of
non-alarming level before releasing, instead of sounding on the level
directly — otherwise the buzzer chatters at every blink. `firmware/main/alarm.cpp`
implements this and `firmware/test/alarm_test.cpp` pins it down.

### 6.1 Glasses: does the model still see the eye?

The question this was meant to answer: **do we need a glasses dataset?** Two
clips were recorded wearing spectacle frames and pushed through the same
pipeline (probe → device-domain patches → replay). Measured on the device
domain, per clip:

| clip | face found | device IOD p10 / med / p90 (px) | patch quality | teacher closed | model sees closed | sees *open with confidence* |
|---|---|---|---|---|---|---|
| `face_glass_1` | 73/82 (89 %) | 55.7 / 61.6 / 63.3 | 100 % usable, sharpness p50 744 | 283 frames | 97.9 % | **1.8 %** |
| `face_glass_2` | 82/82 (100 %) | 56.7 / 61.9 / 65.2 | 100 % usable, sharpness p50 590 | 121 frames | 99.2 % | **0.0 %** |

Read as three separate requirements:

* **Detection still finds the face.** 89 % / 100 % of sampled frames — the
  lower clip loses frames to motion, not to the glasses.
* **The eye is still big enough.** Median device IOD 61.6/61.9 px against the
  `IOD ≥ 55 px` gate; the p10 is 55.7/56.7, so a small fraction of frames sits
  at the boundary and would be reported `TOO_SMALL`. That is the observability
  FSM working, not a false alarm.
* **The eye is still readable.** The failure that matters is the gate-proof
  one: a shut eye that the model calls *open with confidence* (`p < 0.42`), so
  `|p − 0.5|` admits it as OBSERVABLE and it counts as awake. That is 1.8 % and
  0.0 % of closed frames. The opposite error — an open eye read as confidently
  closed — is 2.3 % / 0.1 %, which is the harmless direction (it can only
  raise the alarm earlier) and is what specular edges on the frames would
  produce.

All four clips, `|p − 0.5|` at p05 is 0.38/0.45 with no glasses and 0.15/0.25
with them: the decision margin shrinks (glare and frame edges make the crop
noisier) but stays far from the 0.08 gate, and only 2.8 % / 0.6 % of frames
would be classed `EYES_HIDDEN`.

**Conclusion: no glasses dataset and no retraining.** The operating point was
chosen on eye appearance, not on face appearance, and the measurement says it
survives the frames. What would change the answer is a *human*-labelled glasses
set — the "teacher closed" column above still comes from MediaPipe's EAR, and
MediaPipe is the component most likely to be confused by a spectacle frame, so
these numbers say the model agrees with the teacher under glasses, not that the
teacher is right. `data/raw/self/glass_verify.csv` (60 rows) is the start of
that check, and `data/raw/self/sheet_glass.html` is the contact sheet for it.

If a true generalisation number is ever wanted (different people, IR, night),
the dataset for it is NTHU-DDD, not a third clip of the same face.

## 7. Firmware

| item | value |
|---|---|
| image size | 3 856 992 B (0x3ada60), 26 % of the 5 MB OTA slot free (v4 embedded; the held v5 build was 3 885 696 B / 0x3b4a80) |
| models embedded | MSR 61 168 B + MNP 129 968 B + OCEC 54 976 B + PFLD-68 831 808 B = 1.03 MB |
| host unit tests | **1 438 checks**, 0 failures, 11 suites (`firmware/test/run_tests.ps1`) |
| OCEC int8 contract | input `INT8 1×32×32×1 exp=+1` (one int8 step = 2 grey levels), output `logit INT8 exp=−4` |
| crop geometry | side = 1.5 × 0.403 × IOD = 0.604 × IOD, matching the training crops |
| alarm timing | hold 1500 ms, release 3000 ms, ack 10 s, beep 1 Hz / 120 ms, microsleep continuous, unverified prompt 400 ms (§7.5.6). Microsleep latches: it is held until 500 ms of attested open or 3 000 ms unobserved (`micro_release_open_ms` / `micro_release_unobs_ms`), and `max_dt_ms = 400` so 240–690 ms frames are not under-credited (§11.11) |
| PFLD contract | input `INT8 1×112×112×3 exp=−7` (RGB, ÷255), output `head_conv 1×136 exp=−7`, normalised to the crop |
| PFLD cost | 146 MMAC against OCEC's 2.2 MMAC — hence 2 Hz, off the eye path |
| head pose | 6-point PnP on the same 2 Hz PFLD landmarks; 30 damped Gauss–Newton steps in `double` |
| telemetry payload | ≈ 250 B flat JSON, fits one UDP datagram with room to spare |
| transports | WiFi station + UDP 5 Hz + MQTT QoS1/LWT + TCP snapshot/backfill + local HTTP |
| server | `server/`: 335 host checks with SQL Server (233 with SQLite only); live run 165 telemetry rows / 6 events / 6 PUBACKs / LWT (§10) |
| partition table | two 5 MB OTA slots (was 3.75 MB; WiFi/MQTT/HTTP outgrew it) |

### 7.1 The camera on the real board

Measured on the ESP32-S3-N16R8 with the OV5640 DVP module, room light, one
subject. The configuration itself is documented in
[`architecture.md`](architecture.md) §2.1.1; this section is what the numbers
turned out to be.

| quantity | measured | how |
|---|---|---|
| frame period | **90.1 ms = 11.1 fps** | 984 lines × 91.56 µs, timed with `esp_timer` over 5 frames (median) |
| line time | **91.56 µs** | 2060 px / (2 × 11.25 MHz), 2×2 binning |
| PCLK | 11.25 MHz | driver's own PLL log; agrees with the measured line time |
| exposure ceiling | **79.8 ms (872 lines)** | 8 × 109, after the banding fix |
| loop (`dec+det+eye`) | **98-130 ms = 7.7 Hz** | with a face |
| PFLD + PnP (`lm=`) | **163-179 ms** every 500 ms | 6 clips, with a face |
| eye-crop coverage | **61 %** both eyes, no lamps | 33 consecutive 1 Hz lines, zero false alarms |
| IOD at 68 deg FOV | **55 px target met**, 40 px floor | `iod=` in the 1 Hz line |

Two defects were found here and are fixed:

**The AEC never saw the room.** `aec = 885` in 118 of 118 logged 1 Hz lines, at
gains 5-16 and in five rooms. 885 = 3 × 295, and 295 is the driver's 50 Hz step
for its own 33.9 µs line; the AEC's 50 Hz ceiling was therefore a fixed
`3 bands × 295` regardless of VTS, which is why stretching VTS produced no extra
light at all. Init now implements OmniVision's `OV5640_set_bandingfilter()`
against the measured line time (§2.1.1), and `flk=1` in the log means the
exposure really is a whole number of 10 ms mains periods.

**Over-exposure read as "closed".** An exposure sweep on the bench caught an
open eye reported as `p(closed) = 0.83` at crop mean 177 / contrast 20: the lid
margin had been compressed into the skin by the JPEG at high luma, which is the
one signature that looks like a closed eye. The crop gate now has an upper
brightness bound (`MAX_MEAN = 135`, reject code `w`) in addition to the dark,
flat, clipped, edge and no-valley tests, with a host test pinning it
(`test_washed_patch_is_rejected`).

### 7.2 What a longer exposure can and cannot do

Two sweeps drove exposure by hand, past the AEC ceiling, with the subject holding
his eyes open. This was the experiment that decided `CAM_VTS_SCALE`. The
exposure in lines is what was written; the milliseconds are those lines at the
91.56 µs line time measured afterwards (the sweep's own labels were computed
from the biased 4-frame mean of §2.1.1, so they read ~25 % low - the reason that
measurement is now a median).

| lines | exposure | image mean / p99 | lit eye | shadowed eye |
|---|---|---|---|---|
| 885 | 81 ms | 154 / 254 | 106 / 45, p=0.000 | 70 / 29, p=0.004 |
| 1168 | 107 ms | 127 / 254 | 41 / 46 (face dropped for one line) | 4 / 1 |
| 1752 | **160 ms** | 213 / 254 | 177 / 20 → **p=0.83 "closed"** | 140 / **11** (flat) |
| 2336 | **214 ms** | 238 / 254 | 227 / 7 (clipped) | 207 / **5** (clipped) |
| 2920 | 267 ms | 246 / 254 | face lost | face lost |
| 3504 | 321 ms | — | face lost | face lost |
| 1168 | 107 ms (control) | 139 / 254 | 63 / 49 | 4 / 3 |

The frame is already clipped at p99 252-254 at 81 ms, so there is no headroom to
spend: 2× the integration time turns the shadowed eye from black into flat grey
(contrast 11 → 5), which is not information. That is a *lighting* limit - the
room light is behind the subject - and the fix is front-on diffuse light, not
software. It is also why VTS ×3 was reverted: it bought 0 photons and cost 3/4
of the blink samples (11.1 → 3.7 fps).

The control step matters: returning to 107 ms brought the lit eye back from
227 to 63, i.e. the effect is exposure and not drift. It also shows how easily
the classifier is fooled in the other direction, which is what the `Washed`
gate exists for.

What is still not measured: nod detection (no clip contains a real nod, §8.7),
a person-independent visible-light claim (one subject, one camera), and the
network paths at that date. *Superseded on 2026-11-25: the transports ran on
hardware over a 2.4 GHz phone hotspot (§11.3).*


## 7.3 The alarm path on hardware: a real both-eyes-closed closure

Measured on the ESP32-S3-N16R8 + OV5640, room light, one subject, no preview
open, at the operating point of §7.1 (≈3.3 fps with a face). The subject sat
still, then closed **both** eyes for about 14 s and opened them again. This is
the first run in which the alarm path itself — not just the classifier — was
exercised end to end.

| t (ms) | state | `run` (ms) | `perclos` | L / R | alarm |
|---|---|---|---|---|---|
| 23 073 | closure starts | 250 | 0.057 | 0.69 / 0.78 | SILENT |
| **24 233** | **MICROSLEEP** | **1 190** | 0.148 | 0.976 / 0.993 | **CONTINUOUS** |
| 27 613 | MICROSLEEP | 3 962 | 0.336 | 0.998 / 0.950 | CONTINUOUS |
| 32 153 | MICROSLEEP | 7 664 | 0.488 | 0.999 / 0.940 | CONTINUOUS |
| 36 733 | MICROSLEEP | 11 397 | 0.584 | 0.994 / 0.867 | CONTINUOUS |
| 40 143 | MICROSLEEP | 14 177 | 0.634 | 0.998 / 0.996 | CONTINUOUS |
| 41 303 | eyes open → DROWSY | 0 | 0.609 | 0.045 / 0.392 | CONTINUOUS (held) |
| 47 143 | `UNRELIABLE` (face lost) | 0 | 0.592 | −1 / −1 | SILENT |

What this establishes:

* **The alarm fires 1.2 s after a genuine bilateral closure**, consistent with
  `microsleep_ms = 1000` plus frame granularity.
* It **stays in MICROSLEEP for the whole 14.2 s closure**; `alarm=CONTINUOUS`
  throughout.
* The coverage gate is deliberately bypassed: at the alarm `cov = 0.48` (< 0.60)
  because the 60 s window was still filling, but Microsleep is *direct evidence*
  and is checked before the reliability gate. This is the behaviour that makes a
  short first closure still alarm.
* After the eyes reopen, PERCLOS 0.61 keeps the level at `DROWSY` and the alarm
  held; it silenced only after the face left the frame and the level fell to
  `UNRELIABLE` (3 s quiet + 1.5 s hold). That is the existing alarm policy, not a
  new one.
* Both eyes read closed with high confidence throughout (L ≈ 0.99, R 0.87–0.99),
  including the side that had been 2× darker in §7.1 — the classifier is not
  limited by the shadowed crop.

### 7.3.1 The defect this run found

The first attempt at this test accumulated `run = 9 440 ms` with `OBSERVABLE`
eyes and PERCLOS 0.94, yet stayed `UNRELIABLE` and never sounded. The cause was
in the decision logic, not the model: `DrowsinessMonitor::update()` compared
**credited observation time** against **raw wall-clock span**.

```cpp
// before
run_span  = now_ms - m_run_start;              // real time, ~300 ms/frame
run_dense = m_run_obs >= 0.85f * run_span;     // m_run_obs capped at 250 ms/frame
```

With `max_dt_ms = 250` and ~300 ms frames, credited time grows at only ~0.80 of
real time (measured 0.79–0.82 over the closure), which is below
`min_run_density = 0.85`. At the achieved frame rate the condition was therefore
**unsatisfiable for any closure length** — a 9.4 s closure scored 0.79 and a 60 s
closure would score the same.

The fix makes both sides use the same capped `dt`: a new `m_run_span` accumulates
`dt` for every frame of the run (closed frames add to both; a bridged gap adds to
the span only). Frame-rate and jitter then cancel out. All-closed gives density
1.0; alternating closed/blind gives 0.5 and is still refused, so the guard against
"cannot see" becoming an alarm is unchanged. The floor was lowered to 0.80 on
2026-12-07 for the weak-pair gate's hidden frames (§11.10); the argument here is
unchanged.

The regression is pinned on the host by
`test_microsleep_at_low_frame_rate` (`firmware/test/monitor_test.cpp`), which
replays the measured ~300 ms cadence with jitter. On the old logic it computes
0.82 and stays `UNRELIABLE`; on the fixed logic it reaches `MICROSLEEP`. The full
host suite is now **1 438 checks, 0 failures** (§7.5).

### 7.3.2 Still unverified

* **The ACK button was not exercised.** The log shows `ack=0` and no
  `alarm acknowledged` line: the episode auto-released before the BOOT press
  registered. The on-board BOOT button (GPIO0) remains the one input on the
  alarm path that has not been seen working on hardware; a later attempt was
  skipped entirely at the owner's request (§7.4.4).
* **Two earlier attempts at this test were void**: one had the face out of frame
  for most of the run, the other never closed the eyes. Neither was a firmware
  fault, but they are why the closure cadence is now cued live rather than
  pre-scheduled.

### 7.4 Three separate hardware tests, one behaviour each (2026-11-23)

The run in §7.3 mixed three behaviours in one recording (a still face, a
bilateral closure, and reopening), which makes a failure ambiguous. Each
behaviour was therefore tested in its own recording on the same board, camera,
subject and room light, with no preview open. The operator read each instruction
on the screen and reported back before the next step, so the closure and the
yawn were cued live rather than pre-scheduled. **The BOOT-button ACK test was
skipped at the owner's request**; it is still unexercised (§7.4.4).

#### 7.4.1 Eyes open: no alarm on a clean baseline

Log: `t1_open.log`, 44.6 s. The first ~9.5 s are warm-up and the coverage gate
filling; the evaluation window is the remaining 35 s.

| quantity | result |
|---|---|
| level | `AWAKE` on every line from t = 9.5 s to the end |
| PERCLOS | **0.000** on all 30 post-warm-up lines |
| L / R | 0.001–0.023; no line approached the 0.50 disagreement limit |
| coverage | mean 0.724, min 0.610 (after warm-up) |
| alarm | **SILENT** throughout |

This is the control for the other two tests: with both eyes plainly open, the
decision stays `AWAKE`, PERCLOS does not accumulate, and nothing sounds.

#### 7.4.2 Both eyes closed, then reopened: alarm, release, and no re-arm

Log: `t2d_closed.log`, 114.9 s. The subject sat with eyes open, closed both eyes
when cued, held them closed, then reopened and stayed seated and awake.

| t (ms) | state | `run` (ms) | `perclos` | L / R | alarm |
|---|---|---|---|---|---|
| 31 133 | closure starts | 250 | 0.043 | 0.988 / 0.999 | SILENT |
| **32 323** | **MICROSLEEP** | **1 200** | 0.093 | 0.987 / 0.963 | **CONTINUOUS** |
| 47 653 | MICROSLEEP | 13 486 | 0.457 | 0.978 / 0.996 | CONTINUOUS |
| 48 843 | eyes reopen → DROWSY | 0 | 0.465 | 0.004 / 0.009 | CONTINUOUS (held) |
| 55 013 | AWAKE | 0 | 0.404 | 0.001 / 0.002 | CONTINUOUS (release pending) |
| 58 683 | AWAKE | 0 | 0.375 | 0.002 / 0.002 | **SILENT** |
| 101 233 | AWAKE | 0 | 0.155 | 0.023 / 0.024 | SILENT |
| 113 633 | AWAKE | 0 | 0.026 | 0.031 / 0.307 | SILENT |

What this establishes:

* **The alarm fires 1.2 s after a genuine bilateral closure**, matching
  `microsleep_ms = 1000` plus frame granularity, and stays `CONTINUOUS` while
  the eyes are closed. The closure lasted ~17.7 s by wall clock; the credited
  `run` reached 13.486 s because credited time is capped per frame.
* **Both eyes read closed with high confidence** (L ≈ 0.89–0.99, R 0.96–0.999)
  for the whole closure, at coverage 0.64–0.70. The earlier lighting/pose
  problem that produced `|L − R| > 0.50` did not occur in this run.
* **The drowsy latch releases without waiting for PERCLOS to fall below the
  enter threshold.** Six seconds of observed open eyes (48.8 → 55.0 s) moved
  the level to `AWAKE` while PERCLOS was still 0.404, the alarm released after
  its 3 s quiet period, and it stayed silent for the remaining 55 s of the
  capture. Single-frame closed reads at 74.2 s and 88.9 s produced `run = 250 ms`
  and no alarm, as the 1000 ms microsleep rule requires.
* **The old firmware would have re-armed here.** §7.3 ended with the level held
  at `DROWSY` by PERCLOS 0.61 until the face left the frame. In a later session
  (`stream1.log`) that stale window re-latched `DROWSY` ~18 s after the eyes
  reopened and sounded `SLOW_BEEP` for ~29 s while the subject was awake. The
  fix is a 5 s continuous observed-open recovery (`wake_reset_ms = 5000`) that
  holds the latch off until PERCLOS has drained to ≤ `perclos_enter`; Microsleep
  is still checked first and is unaffected. The host regression
  `test_no_rearm_while_awake_after_recovery` replays the sequence and fails on
  the old logic. The old firmware was not re-flashed for an on-hardware A/B, so
  the hardware evidence for the fix is the absence of a re-arm in the 55 s
  window above plus the host regression.

Three earlier recordings of this test were **void, not passes**: in one the eyes
closed before the cue; in one the eyes never closed at all; and in one the left
crop read 0.10–0.83 while the right read 0.85–0.99 during the closure, so
`|L − R| > 0.50` made the frames `EYES_HIDDEN` and the run never reached
1000 ms. Re-seating the light front-on lifted both eyes to 0.95–0.99.
**`EYE_DISAGREE_LIMIT` was not relaxed to make the test pass** — the gate is
what stops a single bad crop from becoming an alarm.

#### 7.4.3 Yawn: one real yawn, counted once, no alarm

Log: `t3_yawn.log`, 119.2 s. The subject kept his eyes open, yawned slowly at
about 6–7 s, then closed his mouth and sat still.

| t (ms) | `mar` | `yawn` (total/recent) | alarm |
|---|---|---|---|
| 3 973 | 0.230 | 0 / 0 | SILENT |
| **6 173** | — | **1 / 1** | SILENT |
| 9 973 | 0.273 | 1 / 1 | SILENT |
| 65 213 | — | 1 / 0 (60 s window emptied) | SILENT |
| 95 513–119 223 | 0.049–0.063 (mouth closed) | 1 / 0 | SILENT |

* The counter incremented **exactly once**, at t = 6.17 s; the operator
  confirmed the yawn occurred at that moment. The later 0.273 sample at 9.97 s
  did not create a second yawn: isolated samples cannot accumulate the 800 ms
  open time the rule requires.
* The two non-blank MAR samples are 0.230 and 0.273, both above the 0.20 enter
  threshold; the later closed-mouth samples are 0.049–0.063, below the 0.12
  exit threshold. Most 1 Hz status lines print `mar=-1.000` because `mar` is a
  per-frame value and is not held between the 2 Hz PFLD runs (unlike `nod`/`yaw`,
  which come from `pose_held`); `pok=1` and the changing pose fields show PFLD
  was running.
* The 60 s rolling window emptied at 65.2 s and the total stayed 1.
* **The alarm stayed `SILENT` for the whole session** — the yawn count is a
  secondary cue, not an alarm trigger (§8.6).

#### 7.4.4 Still unverified after these tests

* **The ACK button was skipped at the owner's request**, so `ack=0` and the
  on-board BOOT button (GPIO0) remains the one input on the alarm path not seen
  working on hardware.
* **The buzzer's audible output was not verified.** The bench had no buzzer;
  `snd=` is the logical GPIO21 drive duration, not an acoustic measurement.
* **Nod was still reported, not judged** at this date: `nod=` was the PnP pitch
  with no dip-and-recovery rule. *Superseded on 2026-11-24 — the nod counter now
  exists and is verified on the board (§7.6).*
* **One subject, one camera, room light.** No person-independent visible-light
  claim is made.
* **The network paths were untested** because no 2.4 GHz AP was available at
  that date. *Superseded on 2026-11-25 (§11.3).*
* **The on-hardware A/B of the re-arm fix was not run** (old firmware was not
  re-flashed); the host regression reproduces the defect.

### 7.5 The P0 safety tests and the head-down timer (2026-11-24)

§7.4 tested the alarm path. P0 asked the opposite question — can "I cannot see
the eyes" ever be turned into a drowsiness alarm? — and added a third verdict,
UNVERIFIED, for a head-down episode in which the eyes cannot be checked at all.
Fifteen fresh captures were taken on the same board, camera and subject,
each behaviour cued live (three of them are the repeated-cycle attempts in
§7.5.7, two are the yawn attempts in §7.5.8, and four are the glasses/distance
attempts in §7.5.9–7.5.10). The firmware is the 2026-11-24 build that carries
`observability.hpp` (the gate chain as a pure function), the strong-run
microsleep rule and the `UnverifiedTimer`.

#### 7.5.1 Eyes open for ten minutes: nothing fires

`t_p0_1_open_10min.log`, 614.9 s.

| quantity | result |
|---|---|
| rows | 525 (one stray line from a previous 68-minute uptime is dropped) |
| level | `AWAKE` / `UNRELIABLE` only — no `DROWSY`, no `MICROSLEEP` |
| alarm | `SILENT` on every row |
| PERCLOS | **max 0.023** at 128.4 s, p50 0.006 |
| coverage | p50 0.78 |

The baseline for the next three: a long, still, open-eyed session never leaves
`AWAKE` and never sounds.

#### 7.5.2 A hand over the lens: nothing fires

`t_p0_2a_cover5.log`, 125.1 s, 106 rows. The subject covered the lens with his
hand for 10 s, then sat normally.

| quantity | result |
|---|---|
| level | `AWAKE` / `UNRELIABLE` |
| alarm | `SILENT` on **all 106 rows** |
| obs | includes `FACE_LOST` and `EYES_HIDDEN`, both non-alarming |
| PERCLOS | max 0.110 (window filling), coverage p50 0.54 |

A blocked lens is `FACE_LOST`, not "eyes closed": no alarm.

#### 7.5.3 The head turned both ways: nothing fires

`t_p0_2b_facelost2.log`, 124.9 s, 105 rows.

| quantity | result |
|---|---|
| level | `AWAKE` / `UNRELIABLE` |
| alarm | `SILENT` on **all 105 rows** |
| `srun` | **max 0 ms** — no strong closure run ever started |
| PERCLOS | max 0.246, coverage p50 0.66 |

This is the motion that previously false-alarmed at yaw 25–31° with both crops
at 0.99 (the P0-2b defect). After the pose gate the same head turn produced no
strong run at all.

#### 7.5.4 One run with an open-eye look-down *and* a real closure

`cal_veto_closure3.log`, 65.6 s. The subject looked down with the eyes open for
~5 s, then closed both eyes for real.

| t (ms) | state | `run` / `srun` (ms) | `perclos` | L / R | alarm |
|---|---|---|---|---|---|
| 21 953 | one closed read | 250 / 0 | 0.020 | 0.743 / 0.407 | SILENT |
| 24 383–29 403 | look-down, eyes open | 0 / 0 | 0.033–0.064 | 0.10 / 0.82–0.99 | SILENT |
| **33 183** | **first strong lid evidence** | 958 / 958 | 0.129 | 0.363 / 0.967 | SILENT |
| **34 423** | **MICROSLEEP** | **1 917 / 1 917** | 0.176 | 0.335 / 0.953 | **CONTINUOUS** |
| 52 803 | MICROSLEEP | 5 424 / 4 951 | 0.420 | 0.983 / 0.987 | CONTINUOUS |
| 64 503–67 163 | MICROSLEEP again | 2 167 / 1 205 | 0.498 | 0.983 / 0.996 | CONTINUOUS |

Two things this pins down:

* **The open-eye look-down contributes nothing.** The grayscale crop reads
  "closed" for a glance down as well as for shut lids, but the landmarks attest
  open lids, so the frame is `EYES_HIDDEN` (reason `BandVeto`) and PERCLOS moves
  only 0.02 → 0.064 over the five seconds — not the 0.015 → 0.142 that started
  this work.
* **A real closure still alarms, with the veto not interfering.** MICROSLEEP
  lands 1.24 s after the first strong lid sample, and on every closure row
  `srst = 0/0/0`, `ph = 0`, `bv = 0`: the strong-run reset, the pose gate and
  the band veto all stayed out of the way of the closure.

#### 7.5.5 The head-down timer, negative control

`t_unv_neg.log`, 50.0 s. The subject sat upright with the eyes readable, then
let the head drop in a way the FSM reported as `EYES_HIDDEN` for ~12 s.

| quantity | result |
|---|---|
| `unv` | `IDLE` on every row |
| `uvs` | **max 0 ms** |
| alarm | `SILENT` on all 43 rows |
| level | `UNRELIABLE` |
| `srun` | max 204 ms |

Twelve seconds of "seen but not readable" does not start the timer, because
nothing confirmed a head-down first (the face was upright).

#### 7.5.6 The head-down timer, positive control

`t_unv_pos3.log`, 95.3 s. The subject dropped the head fully out of frame for
about two-thirds of the capture, then sat up and opened the eyes.

| t | event | evidence |
|---|---|---|
| 24.5 s | timer starts | `nod = 44.6°`, `obs = EYES_HIDDEN`, `uvs` begins to climb |
| **34.55 s** | **PROMPT** (+10.06 s) | `unv=PROMPT uvs=10062`; one row carries `alarm=PROMPT` |
| **54.98 s** | **ALARM** (+30.5 s) | `unv=ALARM uvs=30491`, `alarm=CONTINUOUS` |
| 54.98–92.0 s | continuous alarm | ~37 s |
| **~92.98 s** | **clear** | `obs=OBSERVABLE unv=IDLE uvs=0`, ≈1.0 s after the eyes return |

The 10 s and 30 s thresholds are hit to within one frame and the clear takes
exactly `clear_ms`. Two properties matter more than the times:

* **The verdict is never DROWSY.** `level` is `UNRELIABLE` on every row of the
  run, and `MICROSLEEP`/`DROWSY` never appear. PERCLOS reaches 0.792 at one
  point, but at `coverage = 0.02` the reliability gate keeps the level at
  `UNRELIABLE` — exactly the path this feature exists to protect. UNVERIFIED
  sounds the buzzer without ever being stored as a drowsiness level.
* **An independent replay agrees.** `replay_unverified.py` re-runs the shipped
  policy over the 1 Hz rows alone (a pessimistic lower bound, since a 1 Hz log
  cannot see a sub-second clear): peak 65.5 s, prompt reached, alarm reached.

**The prompt is one 400 ms tone.** Exactly one 1 Hz row lands inside it
(`alarm=PROMPT` at 34.554 s), so the logical drive is captured; the acoustic
output is not (§7.5.11). Before the prompt the timer is cancelled by a single
measured frame (the "policy B" decision); this is why the partial head-tilt over
the first 24 s kept it at 0 — the eyes were still readable — and only the deep
slump started the count.

#### 7.5.7 Repeated closure cycles: the microsleep needs attested lids

P0-3 asked for three deliberate close/reopen cycles and exposed a limit that
§7.5.4 had left implicit. Three attempts were made on the same rig — two that
produced no microsleep and one that did — and the log says exactly why.

| run | EAR min | rows EAR ≤ 0.145 | right-crop mean (left) | strong-run max | MICROSLEEP |
|---|---|---|---|---|---|
| `t_p0_3_cycles.log` | 0.135 | 1 | 36 (57) | 250 ms | no |
| `t_p0_3_retry.log` | 0.151 | 0 | 35 (55) | 250 ms | no |
| `t_p0_3_deep.log` | **0.114** | 4 | 36 (51) | **1 952 ms** | **yes** |

(The first run still reached `DROWSY`/`SLOW_BEEP` at 24.8 s through PERCLOS and
released it at 47.5 s; the retry stayed `AWAKE`/`SILENT`, perclos max 0.367.)

The microsleep gate is deliberately symmetric: **both** crops ≥ 0.85
(`microsleep_closed_p`) for ≥ 1 000 ms, **or** the lids attested shut by PFLD
(`EAR ≤ 0.145`, `EAR_CLOSED_MAX`) — in which case the crops are floored to 0.90
and a dark or contradictory crop cannot veto it (§7.5.4: `L = 0.335` still
alarmed because `EAR = 0.128`). In the two failed attempts the closure was
shallow: the landmark EAR never crossed 0.145 (min 0.135 and 0.151), so no
attestation applied, and the right-eye crop ran ~15–20 levels darker than the
left (mean 35–36 vs 51–57) and fell below 0.85 on the frames that mattered, so
the strong run never got past 250 ms.

The third attempt closed the lids fully. On the deep closure at 53–56 s:

| t (ms) | level | `run` / `srun` | EAR | L / R | alarm |
|---|---|---|---|---|---|
| 54 494 | UNRELIABLE | 979 / 979 | **0.114** | 0.997 / 0.057 | SILENT |
| **55 724** | **MICROSLEEP** | **1 952 / 1 952** | 0.166 | 0.989 / 0.955 | **CONTINUOUS** |
| 56 944 | UNRELIABLE | 2 908 / 250 | 0.169 | 0.983 / 0.967 | CONTINUOUS |
| 60 664 | UNRELIABLE | 0 / 0 | 0.332 | 0.003 / 0.107 | SILENT |

The continuous tone held `snd = 4 619 ms` and cleared about 5 s after the eyes
reopened. `unv` stayed `IDLE` throughout and the level never became `DROWSY`.

One honest gap remains. A long but *shallow* closure earlier in the same run
(`run` 4 160 ms, 38–47 s) produced no alarm at all: the right crop only reached
0.67–0.84, so the strong gate could not build, and `coverage = 0.57` sat just
under the 0.60 reliability floor so DROWSY was blocked too. The subject
confirmed that frame was a deliberate partial closure (squinting at the screen),
which the EAR agrees with — but the case shows the alarm is carried by the lid
attestation, and the visible-light crop on the darker eye is not yet a
reliable second witness.

#### 7.5.8 Three yawns: counted three times, no alarm

`t_p0_4_yawns2.log`, 80.0 s (62 session rows; the first line is a leftover from
the previous session). Three deliberate wide yawns, 15 s apart.

| t (ms) | `yawn` (total / recent) | `alarm` |
|---|---|---|
| 13 474 | 1 / 1 | SILENT |
| 25 964 | 2 / 2 | SILENT |
| 44 844 | 3 / 3 | SILENT |

All three were counted exactly once, and `alarm` was `SILENT` on every row;
level stayed `INIT`/`UNRELIABLE`/`AWAKE` (no `DROWSY`, no `MICROSLEEP`) — a yawn
is a drowsiness *sign*, not an alarm. An earlier attempt
(`t_p0_4_yawns.log`) counted only **2 of 3**, because the third mouth opening was
not wide or long enough to cross MAR 0.20 for 800 ms; the rule matched what was
actually performed rather than miscounting.

One caveat for anyone reading these logs: the 1 Hz row is out of phase with the
2 Hz PFLD frames, so `mar=` prints `-1.000` on most rows (only the frame that
ran PFLD carries a value). The `yawn` counter is unaffected — the state machine
is fed on every frame — but a per-frame MAR trace needs a build that logs the
PFLD frames themselves.

#### 7.5.9 Glasses: no false alarm; readability depends on the light

Two captures with the same glasses and the same one-closure protocol. They
disagree, and the difference is the light, so both are reported.

| quantity | `t_p0_5_glasses.log` | `t_p0_5_glasses2.log` |
|---|---|---|
| alarm | `SILENT` 57/57 | `CONTINUOUS` (2 `MICROSLEEP` rows), back to `SILENT` |
| level | `INIT` 3, `UNRELIABLE` 54 — no `AWAKE` | `INIT` 3, `UNRELIABLE` 34, `AWAKE` 17, `MICROSLEEP` 2 |
| coverage (min/med/max) | 0.00 / 0.21 / 0.30 | 0.00 / 0.58 / 0.64 |
| crop L / R mean | 41.3 / 36.2 | 50.8 / 60.1 |
| mean \|L−R\| | 0.420 | 0.216 |
| `disagree` (sum over frames) | 77 | 19 |
| frames both ≥ 0.85 | 3 | 7 |
| IOD | 71–85 px | 71–91 px |

The safe property held in both: glasses never turned "cannot see the eyes"
into an alarm. What differed is whether the eyes stayed *readable*, and that
is set by the light on the darker eye, not by the glasses as such. In the first
run the right-eye crop was dark (mean 36) and the two crops disagreed
(`mean |L−R| = 0.42`), so most frames were `EYES_HIDDEN`/`Disagree`, coverage
collapsed to ~0.2, the level stayed `UNRELIABLE`, and the closure was not read.
In the second run the lamp was aimed straight at the face: the right-eye crop
rose to mean 60, the crops agreed (`mean |L−R| = 0.22`), and the same closure
was read on **both** crops (`L = 0.995, R = 0.976` at 27.4 s) — a 2 288 ms
strong run, `MICROSLEEP` and a continuous tone, released ~33 s.

That second alarm was *correct*, not a false positive: the landmark EAR is
independent of the crop and reads shut through the same window (mean EAR 0.121
at 32.1 s, 0.28 by 33.3 s). Offline the classifier read glasses closures 12/12
(§6.1); live, the blocker is only ever the darker crop, so good direct light
recovers it.

#### 7.5.10 Distance: usable down to IOD ≈ 40

Two captures. The first attempt (`t_p0_5_distance.log`) only nudged back —
IOD 87 → 80 — and a closure still raised `MICROSLEEP` (1 170 ms at IOD ≈ 75)
with `alarm` silent either side. The second (`t_p0_5_distance2.log`) sat at
about 1.25 m: IOD median 40, dipping to 30.

| quantity | result |
|---|---|
| IOD | median 40, min 30 (near-bench IOD is ~100) |
| obs | `OBSERVABLE` 30, `TOO_SMALL` 25, `EYES_HIDDEN` 8, `FACE_LOST` 1 |
| level | `AWAKE` 8 (early, coverage 0.69), `UNRELIABLE` 54 |
| alarm | `SILENT` on all 65 rows |
| strong run | 0 ms |

`IOD_MIN_PX = 40`, and at that distance the frame straddles it: IOD 40–45 is
`OBSERVABLE` (the first ~14 s still reached `AWAKE` at coverage 0.69), IOD ≤ 39
is `TOO_SMALL`. So ~1.25 m is the usable edge on this lens; past it the face is
still found but the eye box is below the pixel budget and the frame is
`TOO_SMALL`, which is not evidence of anything. At IOD 40–100 the only
`MICROSLEEP` was the first attempt's real closure; nothing false. The close end
was not covered: at IOD 140 (≈20 cm) a downward gaze produced a false
`MICROSLEEP` on 2026-11-27 — see §11.9.

#### 7.5.11 Still unverified after 2026-11-24

* **Nod is counted, not judged for drowsiness.** The dip-and-recovery counter is
  verified on the board (§7.6), but it is reported and counted only and is never
  fed into PERCLOS or `DROWSY`.
* **The ACK button** has still not been seen working on hardware. *Superseded
  for the HTTP path on 2026-11-25: `POST /api/ack` cleared a live alarm (§11.3);
  the BOOT-button press is still uncaptured.*
* **The buzzer's audible output** is a logical line, not a measurement.
* **One subject, one camera, room light.** No person-independent claim.
* **The network paths** were untested at that date. *Superseded 2026-11-25
  (§11.3).*

#### 7.5.12 An empty chair does not alarm — and what the opposite report was
(2026-12-08, re-checked 2026-12-10)

A report circulated that the buzzer had sounded with nobody at the desk: a boot
with `unv=ALARM` for ~12 s while `obs=FACE_LOST`, `pl=-1`, `alm=false`,
`snd=0`. That reading was wrong, and the correction is worth keeping because it
names a real limit.

**What the timer can start on.** `UnverifiedTimer::update()` enters an episode
only on `head_down` this frame, or on a lost/unusable face within
`face_lost_grace_ms` (2 s) of a **confirmed dip** (`dip_confirmed`, the
nose-mouth drop of `EYE_NM_DIP_DELTA = 0.06` or pitch ≥ `EYE_DIP_PITCH_DEG =
20°`). Plain `!face` is never an entry condition. Because `m_ms` is computed as
`now - m_start_ms`, an episode that could start on "no face" would credit every
second of an absent driver; the dip anchor is what prevents that.

**Proved on the shipped code, not a model of it.** Linking the real
`firmware/main/unverified.hpp` and feeding five sequences:

| sequence | peak stage | expected |
|---|---|---|
| empty chair, 300 s, no face ever | `IDLE` | `IDLE` |
| moved camera: 3 s no face, 114 s hole, 60 s no face | `IDLE` | `IDLE` |
| upright, face present, eyes hidden 12 s | `IDLE` | `IDLE` |
| real dip with unreadable eyes, then face gone 40 s | `ALARM` | `ALARM` |
| real dip, then the eyes become measurable again | `IDLE` | `IDLE` |

All five pass. So the 2026-12-08 stage was not invented by the absence of a
face — it was anchored by a dip that happened in the part of the episode the
desktop never stored.

**Why the telemetry looked like the opposite.** That boot has 633 rows for a
310 s session, with the first four frames at 2.4 / 3.5 / 4.6 / 5.7 s and
nothing until 120.0 s — a 114.3 s hole while the camera was physically moved.
The board was not idle in that window: the sequence number goes 13 → 401, i.e.
388 frames were produced and 384 never reached the desktop. The record cannot
say whether the app was stopped or the link dropped; what it does say is that
the gap is in the recording, not in the device. Every stored row of that boot
is `FACE_LOST`, so the dip that armed the episode is not in the record.

**The real limit, stated plainly.** A genuine slump that carries the head out
of frame alarms and **does not cancel while the chair stays empty**: `enter` is
re-checked every frame, `down_recent` expires after 2 s, but `m_running` stays
true and only `clear_now` (measured eyes, or a face demonstrably back up) ends
the episode. In this boot the stage held for 42 stored rows, 120.0 → 131.9 s,
with `obs=FACE_LOST`, `alarm=0`, `sounding_ms=0`, and cleared when the face
returned. The board's own stage machine has no self-cancel on "no person".
Whether a *permanent* absence — driver left the vehicle — should eventually
self-cancel is an open product decision, deliberately not changed here.

**What this does not claim.** That the 2026-12-08 dip was a real drowsiness
event: the frames that would show it were never stored. The episode is
consistent with the shipped policy and with the operator's own account of
hunching over the camera while moving it, and inconsistent with "nobody was
there and the timer started from nothing".

### 7.6 Head-nod on the real board: a dip-and-recovery counter (2026-11-24)

The nod rule exists now, and it is verified on the board. A nod is defined as a
*transient*: a pitch dip above the seated baseline that recovers inside a bounded
time. The same excursion held for seconds is a posture, which the head-down timer
already covers, so **duration** is what separates a nod from a held head-down.

| parameter | value | why |
|---|---|---|
| enter | baseline + 20° | measured nod peaks are baseline + 28..+50; upright never reaches +20 |
| exit | baseline + 10° | hysteresis, so one wobble at the top does not split a nod |
| duration band | 700–3 000 ms | one 2 Hz sample is ~500 ms; a real nod is 1–2 s, a posture > 3 s |
| refractory | 1 500 ms | one nod must not be counted twice |
| stale | 1 500 ms | an unobserved dip is not credited |
| baseline | online median of a 64-sample pitch ring | follows the seated pose, not a fixed zero |

It is **not** wired into the alarm: a nod is counted and reported, never fed into
PERCLOS or `DROWSY`.

The 1 Hz status log cannot resolve a 1–2 s event, so the firmware also emits one
`NODEV` line per completed dip (duration, peak, baseline, decision). A first run
with only the 1 Hz log showed the counter move 0 → 2 on real short dips, but that
log could not confirm the exact count, which is why the per-dip instrument was
added. With it (`t_p2_nod_ev2.log`, 65 s, five deliberate fast nods, eyes open,
face in frame on 52 of 54 rows):

| # | t | duration | peak | baseline | decision |
|---|---|---|---|---|---|
| 1 | 14.2 s | 2 947 ms | +28.0° | −8.6° | **counted** |
| 2 | 20.2 s | 1 880 ms | +42.5° | −8.6° | **counted** |
| 3 | 26.2 s | 1 827 ms | +40.8° | −7.7° | **counted** |
| 4 | 33.9 s | 3 073 ms | +43.4° | −7.7° | excluded (over the 3 000 ms cap) |
| 5 | 42.3 s | 2 510 ms | +43.4° | −6.1° | **counted** |

`nodc` rose 0 → 4, one per sub-3 s dip; the single 3 073 ms dip is a near-posture
and is correctly left out; `alarm=SILENT` on every row and the level never left
`UNRELIABLE`. The one dip that recovered on the sample *just past* the cap also
exposed a **label** bug — it was tagged `too_short` instead of `too_long`. It
never changed the count, and it is fixed in source with a host test that
reproduces the hardware case (`nod` suite, 62 checks); the board at the bench
still runs the pre-fix label.

What this does *not* claim: the counter is validated against **deliberate** nods,
not against drowsy driving, and it is not an alarm input. The offline rule it
mirrors, replayed over the 1 Hz logs, counts a nod on `t_p2_nod2.log` (5/5 real)
and 0 on the eleven other captures, including held postures, yawns and face-loss
(§8.7).

### 8.1 Why a geometric rule instead of a classifier

The eye model is a classifier because eyelid appearance at 32×32 carries more
information than eyelid distance. The mouth is the opposite case: an open mouth
is a large, unambiguous geometric change. Measured on the two clips in the
device domain (MediaPipe teacher, stride 3 ≈ 10 Hz):

| clip | frames with a face | MAR p50 | p90 | p99 | max | open ≥ 0.35 |
|---|---|---|---|---|---|---|
| `face_1` | 858 | 0.009 | 0.022 | 0.586 | 0.613 | 7.7 % |
| `face_2` | 1232 | 0.015 | 0.039 | 0.416 | 0.498 | 4.0 % |

Closed mouth sits at 0.009–0.015 (p90 ≤ 0.039); the yawns reach 0.42–0.61.
That is more than an order of magnitude of separation, so no training data is
needed — a threshold and a duration are, and both are measured. This mattered
practically: there is no usable public mouth dataset (CEW returns HTTP 412,
YawDD's host is dead) and one subject cannot train a classifier.

Five candidate episodes ≥ 0.35 were found (1.50–2.31 s, peaks 0.42–0.61) and
every one was checked by eye in `data/raw/self/mouth_face_{1,2}.jpg`: all five
are wide-open yawns, and nothing else in either clip crosses 0.35.

Lowering the reference threshold to 0.30 exposes **two more** 2 s openings in
`face_2` (peaks 0.33–0.39, checked frame by frame). They are clearly a mouth
held open — far more than speech — but shallower than the five wide yawns, and
geometrically indistinguishable from a soft yawn. That is a real limit of a
threshold rule, and the reason the yawn count is a *secondary* cue rather than
an alarm trigger (see §8.6).

### 8.2 The definition crosses two landmark spaces

The teacher (MediaPipe, 478 points) and the device (PFLD, 68 iBUG points) index
the face differently, so both are reduced to the same two measurements:

```
MAR = |p62 − p66| / |p48 − p54|        iBUG-68 (device)
    = |p13 − p14| / |p61 − p291|       MediaPipe (calibration)
```

inner-lip opening over outer-mouth width. Both distances scale with the face,
so MAR is invariant to distance from the lens — and because it is a ratio, it
also survives a crop box that is 10 % wrong.

### 8.3 Validating the device definition on device-domain frames

`tools/deploy/validate_mar.py` runs the actual fp32 source of the shipped
model (`pfld68.onnx`) on 640×480 JPEG-round-tripped frames, computes MAR from
iBUG 48/54/62/66 exactly as `firmware/main/geometry.cpp` does, and compares it
with the MediaPipe MAR of the same frame (n = 1253):

| quantity | value |
|---|---|
| Pearson r (PFLD vs MediaPipe) | **+0.930** |
| PFLD MAR on closed-reference frames (n = 1164) | p50 0.04, p99 0.09, **max 0.092** |
| PFLD MAR on open-reference frames (n = 89) | **min 0.172**, p10 0.217, p50 0.322 |
| decision agreement at 0.20 | 98.3 % |
| episodes at 0.20, threshold only | 7/7 reference events, 0 unmatched |

The overlay `data/raw/self/mar_pfld_check.jpg` confirms the 68-point mapping is
correct (eyes 36–47, nose 27–35, mouth 48–67 all land where they should).

The same script then replays the *shipping* rule (hysteresis, 800 ms,
refractory, stale timeout — `tools/deploy/yawn_rule.py`, a mirror of
`yawn.cpp`) over the same series:

| clip | reference (MediaPipe) | shipping rule (PFLD) | matched | unmatched |
|---|---|---|---|---|
| `face_1` | 3 | 3 | 3/3 | 0 |
| `face_2` | 4 | 4 | 4/4 | 0 |

with counted times 48.01 / 52.53 / 57.38 s and 64.92 / 72.26 / 79.60 / 85.27 s,
peak MAR 0.345–0.580, episode lengths 1.67–2.34 s. So the full rule — not just
a threshold — reproduces the reference events with no extras on this data.

Hence the shipped thresholds: **enter 0.20, exit 0.12**. 0.20 sits between the
closed maximum (0.092) and the lowest open frame (0.172); 0.12 is above the
closed maximum so a real closure always ends the episode, while leaving room
for the mid-yawn dips that the hysteresis is there to absorb.

### 8.4 The duration rule

Threshold alone is not enough: speech opens the mouth too. What separates a
yawn is duration — the measured episodes are 1.5–2.3 s at near-maximum
opening — so the rule is *open, continuously, for ≥ 800 ms*, with:

| parameter | value | why |
|---|---|---|
| `min_ms` | 800 | below every measured episode (1.50 s), above a spoken syllable |
| `mar_enter` / `mar_exit` | 0.20 / 0.12 | measured gap, §8.3 |
| `refractory_ms` | 2000 | a wobbling mouth must not count one yawn twice |
| `stale_ms` | 1500 | no landmarks → end the episode, credit nothing |
| sample period | 500 ms | 2 Hz PFLD; detection lands ~1 s into a 1.5–2.3 s yawn |
| rolling window | 60 s | "repeated yawning" cue for the report |

The open time accumulates between *usable* samples only, capped at one
sampling interval per gap, so a 2 s blindness cannot be credited as 2 s of
open mouth. `firmware/test/yawn_test.cpp` pins down all of it: a 500 ms open
mouth is not a yawn, a 3 s yawn is one yawn, a dip to 0.15 mid-yawn does not
split it, a re-open inside the refractory window does not double count, stale
landmarks end the episode without counting, and the 60 s window empties while
the total count stays.

### 8.5 Cost

PFLD-68 measures **145.9 MMAC** (0.74 M parameters) against OCEC's 2.2 MMAC and
MSR+MNP's cost. Old-project runtime for the 376 MMAC 98-point model was 519 ms;
scaling by MAC count puts the 68-point model near 200 ms. That is why it runs
at 2 Hz rather than per frame: 146 MMAC on the eye path would drop the eye
signal below the rate PERCLOS needs. The actual per-inference time on this
board is *[MEASURE]* — the `lm=` field in the log prints it.

### 8.6 What this does *not* claim

* **One subject.** The threshold and the duration were measured on one person's
  clips. The MAR definition transfers because it is a ratio, but a different
  mouth shape, a beard or a different camera height is unmeasured.
* **A shallow sustained opening is not separable from a soft yawn** (§8.1).
  Speech is shorter and is rejected by the 800 ms rule; a deliberately held
  open mouth is not. The count is therefore a slow drowsiness cue, not an
  alarm trigger.
* **The yawn count is not wired into the alarm.** The alarm remains
  eyes-only (PERCLOS + microsleep), which is the signal the clips actually
  support. A yawn-based score would need more than one subject before it
  should be allowed to buzz.
* **The head-nod counter is reported, not judged for drowsiness.** It is
  verified on the board (§7.6), but the clips contain only a held head-down, so
  it is validated against deliberate nods, not drowsy driving, and it never
  feeds PERCLOS or `DROWSY`.

### 8.7 Head pose: what the clips contain, and what the solver measures

The obvious nod signal is a 2D distance, and the first attempt to measure one
produced a wrong answer for an instructive reason. `tools/label/nod_probe.py`
compares the two candidates — `nose_mouth = (mouth_y − nose_y)/IOD` and
`eye_nose = (nose_y − eye_mid_y)/IOD`, both divided by IOD so they are
distance-invariant — with MediaPipe's 3D facial transform. It originally
computed pitch as `atan2(−R[2][0], hypot(R[2][1], R[2][2]))`, which is the **yaw**
axis under the usual decomposition; the pitch axis is `atan2(R[2][1], R[2][2])`.
Nothing in the matrix can tell you which is which, because the canonical frame
has its own axis directions, so this was settled by experiment:
`tools/deploy/mp_axis_sign.py` warps a frame by a known 15° rotation about the
camera x axis and watches which column moves. It is `atan2(R[2][1], R[2][2])`;
the other column moves by less than 1°. The magnitude is attenuated to about a
third, because MediaPipe re-fits its own model to the warped frame — the axis,
not the gain, is what that experiment settles.

Measured against the correct axis, the correlations are strong, not weak
(`--csv data/raw/self/nod.csv`):

| clip | r(pitch, nose_mouth) | r(pitch, eye_nose) | r(pitch, eye_nose/nose_mouth) |
|---|---|---|---|
| `face_1` | −0.91 | +0.88 | +0.92 |
| `face_2` | −0.96 | +0.94 | +0.88 |
| `face_glass_1` | −0.95 | +0.96 | +0.81 |
| `face_glass_2` | −0.86 | +0.98 | +0.92 |

and `nose_mouth` separates a sustained 15° head-down from upright **perfectly**
on all three clips that contain one (`tools/label/nod_proxy_separation.py`):
AUC 1.000 over 102 / 166 / 154 nod frames, and **0 %** of the mouth-open frames
fall on the nod side. The physical reason is that a nod foreshortens the lower
face — `nose_mouth` falls from 0.42–0.53 upright to 0.10–0.18 — while opening the
mouth *lengthens* it. A yawn therefore pushes the signal in the opposite
direction from a nod, which is the safe direction. These numbers use the
teacher's landmarks; the device computes the same two ratios from MNP's five
keypoints at 15 Hz, and that version stays unmeasured until the camera arrives.

**But that is posture, not nodding.** The episodes are 4.6 s (`face_1`) and
6.3 s (`face_2`) long: this is the subject looking down at the phone or at his
hands, held for seconds. A drowsiness nod is a dip and a partial recovery over
roughly 0.5–2 s, and no clip contains that. A rule calibrated on this data would
fire whenever the driver looks at the radio — the worst kind of false positive,
because it is the one a driver produces deliberately. That is why no nod
threshold was calibrated on these clips, and the earlier version of this section
was wrong to say the ratios "cannot" work: they work well, on a behaviour these
clips do not contain. (Superseded on 2026-11-24: the counter that ships keys on
the *duration* of a pitch dip, measured on the board rather than on these clips —
§7.6.)

**What ships is a measurement, not a judgement.** `firmware/main/pnp.cpp` solves
a 6-parameter PnP (rotation vector + translation) over the six stable iBUG points
30/8/36/45/48/54, using the generic face model the firmware carries, a pinhole
camera built from the module's 68° diagonal FOV (f ≈ 593 px at 640×480), a
damped Gauss–Newton with a numeric Jacobian and a 6×6 solve — no OpenCV, no
per-unit calibration. It runs on the landmarks PFLD already produces at 2 Hz, so
it costs one small solve on top of a model that is already resident. `pitch =
atan2(R[2][1], R[2][2])`, positive = chin towards the chest; the model is +X
right, **+Y down**, +Z away, so an upright frontal face is R ≈ I.

**The solver is measured on the landmarks the device gets, by the code the device
runs.** Two references, both recorded as CSVs of 640×480 device-domain landmarks
so anyone can re-run the measurement:

* `data/raw/self/pnp_landmarks.csv` — 561 frames from the four clips, with
  MediaPipe's pitch. This asks whether the estimate tracks a real head.
* `data/raw/self/pnp_sweep_landmarks.csv` — the same frames, each warped by
  nine known rotations (`H = K R K⁻¹`, `tools/deploy/pnp_rotation_sweep.py`),
  with PFLD re-run on the warped image. This asks whether the *scale* is right,
  and it is the only reference here that no estimator produced.

`firmware/test/pnp_real_check.cpp` calls `head_pose_from_68` on both files and
applies the same gates the firmware does. Against the teacher, with each clip's
median removed:

| clip | frames | published | r | MAE | slope | rms p50/p95 (px) |
|---|---|---|---|---|---|---|
| `face_1` | 127 | 89 % | +0.761 | 2.61° | 1.05 | 3.11 / 6.18 |
| `face_2` | 185 | 91 % | +0.975 | 1.72° | 0.95 | 3.55 / 6.49 |
| `face_glass_1` | 123 | 90 % | +0.981 | 1.59° | 1.08 | 2.80 / 7.50 |
| `face_glass_2` | 126 | 85 % | +0.916 | 1.03° | 1.00 | 2.57 / 6.91 |
| **pooled** | **561** | **89 %** | **+0.922** | **1.74°** | **0.989** | — |

A slope of 0.99 is the important number: the generic face model and the nominal
focal length do **not** stretch the angle, they only offset it, and the offset is
absorbed by a per-clip baseline. The whole tilt range of these clips
(sd ≈ 8–10°) is recovered with ~2° of error, at the device operating point of
IOD ≈ 62 px.

Why the shipping solver and not OpenCV matters here: run on the *same* six points
with a matching model, OpenCV's `solvePnP` agrees with the teacher where it
converges (r = +0.97, MAE 1.5°) but clears the same 4 px gate on only **37 %** of
the frames (207 of 561), against 89 % for `pnp.cpp`. A near-coplanar six-point set
is precisely where a general-purpose solver and a damped Gauss–Newton started from
R = I diverge, so a measurement made with the former would understate the device
by a factor of two in availability. (The first version of that check fed OpenCV a
+Y-up model while reading angles with the +Y-down formula, which reported angles
near 180° and looked like a solver failure. A convention mismatch is
indistinguishable from a broken estimator in the output, which is why the axis and
the model now each have an experiment behind them.)

Against a rotation applied by construction, differenced within each frame (so the
frame's own pose cancels and only the applied change is left):

| applied | −15° | −10° | −5° | +5° | +10° | +15° | +20° |
|---|---|---|---|---|---|---|---|
| mean change | −7.46° | −10.41° | −5.11° | +5.15° | +10.09° | +15.29° | +15.26° |
| scatter (sd) | 24.52° | 1.11° | 0.67° | 0.88° | 0.78° | 0.89° | 8.21° |
| MAE vs applied | 12.79° | 0.85° | 0.53° | 0.57° | 0.63° | 0.70° | 5.95° |
| frames paired | 17 | 73 | 80 | 80 | 80 | 79 | 78 |

From −10° to +15° the recovered change matches the applied rotation to within
0.5° on average with under 1.1° of scatter. The outer points are not the same
kind of evidence: the sweep rotates the *camera about its optical centre*, which
slides the face across a fixed 640×480 frame, so at −15° only 17 of 81 frames
survive the gate — the crop clips the face and PFLD's landmarks go bad. Those
points measure the warp, not the solver, and are reported rather than hidden.

**The 2D ratios are also a usable signal, and the firmware does not use them.**
Their measured separation is at least as clean as the PnP's, they cost nothing,
and they are available at 15 Hz from MNP's five keypoints instead of 2 Hz from
PFLD. What they cannot do is say *how far* the head went, which a duration rule
does not actually need. The PnP is what was built because it is the measurement
that can be defended on a physical scale, and because two independent estimates of
the same quantity are what makes a runtime sanity check possible later. The
ratios stay in the console log as `nm=`/`en=` until a clip with real nods exists
to choose between the two routes on evidence.

**A defect this measurement found, and why the tests had not.** The generic model
in `pnp.cpp` had its z column inverted: with +Z away from the camera, the eyes,
mouth and chin are *behind* the nose tip, so their z must be positive. Negative
values make a concave mask, and on real frames the fit then settles on a mirrored
pose: measured over the same 561 frames, r = **−0.93** and MAE **8.4°** before the
fix, r = **+0.92** and MAE **1.7°** after it. The synthetic tests passed both
ways, because they project the same table they solve against — an inverse-
projection test cannot see a model that is wrong in a physically consistent
direction. `pnp_test.cpp` now asserts the depth ordering itself, and the constant
is commented with the measurement that caught it.

Two limits remain:

* **The clip set contains head-down *posture*, not nodding** (4.6 s and 6.3 s
  episodes), so nothing here validates a nod *detector*. What is validated is the
  measurement.
* The `rms < 4 px` gate refuses ~11 % of real frames, and the fit sits at a
  median of 2.6–3.6 px, so the gate is not generous. It stays as it is for now:
  an angle published from a bad fit is worse than a missing sample, and a gate
  tuned on MediaPipe landmarks rather than on camera frames would be tuning to
  the wrong input.

Therefore `nod` ships as a **number in degrees** in telemetry (null when the fit
fails) and in `/api/status`, and **not as an alarm input** — the same stance as
the yawn count. Two different fixes are needed before that changes: a clip that
contains real nods (dip and recovery, not a held head-down) to put a duration
rule on, and a second subject, because both the ratio route and the PnP route
depend on face geometry the calibration does not know.

## 9. Protocols: payloads, pacing, backfill

`firmware/main/reporter.cpp` decides *what* is sent and *when*; a transport
only decides *how*. Splitting it there is what makes the pacing and numbering
rules testable on a PC — those are exactly the bugs that a serial log hides
until a link goes down for a minute. The transports themselves are in
`net.cpp`, `udp_sink.cpp`, `mqtt_sink.cpp`, `tcp_link.cpp` and `http_api.cpp`,
and the full wire spec is [`protocol.md`](protocol.md).

### 9.1 Wire format

Flat JSON, one row per packet, no nested objects: both a MySQL `JSON` column and
a plain column mapping can consume it without a schema walker, and a bounded
writer can format it without allocation. Keys are short because a UDP datagram
is 5 Hz forever.

Telemetry (UDP datagram, and the body of a TCP snapshot):

```json
{"v":1,"dev":"esp32-a1b2c3","boot":2801847,"seq":42,"t":12345,
 "st":"DROWSY","obs":"OBSERVABLE","pcl":0.213,"cov":0.97,"iod":61.5,
 "pl":0.912,"pr":0.104,"mar":0.456,"yw":3,"yw60":2,"alm":true,
 "snd":1500,"nod":0.625,"yaw":0.031}
```

| key | meaning |
|---|---|
| `dev` | last three MAC bytes; the server's primary key for a device |
| `boot` | random 32-bit id of this power-on, so two boots cannot be confused |
| `seq` | telemetry counter, wraps; a gap means loss, which is expected on UDP |
| `t` | device uptime in ms, the only clock the device has |
| `st` / `obs` | the enum's *own name* (`DROWSY`, `EYES_HIDDEN`, …), never a number |
| `pcl` / `cov` | PERCLOS and how much of the window was observable |
| `mar` | `null` when PFLD had nothing usable, never a plausible negative ratio |

Two choices are deliberate:

* **Levels and observability are strings, not enums-as-ints.** A firmware update
  that adds a level must not silently arrive at the server as an unknown number.
  The writer maps back through `level_name()`/`obs_name()`, so the wire format
  cannot drift from the C++ enum.
* **`obs` travels on every packet.** A PERCLOS value without the observability
  it was computed under is not comparable, and the server must be able to drop
  `EYES_HIDDEN` windows instead of averaging them in.

Events (MQTT QoS1 payload, and the body of a TCP backfill record) carry
`seq`, `kind`, `st`, `obs`, `aux`, where `aux` is `sounding_ms` for
`alarm_on`/`alarm_off`, the running total for `yawn`, and the *previous* `obs`
for `obs_change` — enough to reconstruct the transition without a join. The
kinds are `boot`, `alarm_on`, `alarm_off`, `yawn`, `obs_change`. The MQTT
last-will is pushed at connect time, not at death, and says `offline`.

### 9.2 Pacing: no catch-up burst

`Reporter` sends telemetry at 5 Hz, but **never more than one packet per due
slot**. If a PFLD inference or a JPEG decode eats 300 ms, the next frame sends
one packet, not two to "make up" for the lost slot. A burst would hit the
server with a spike exactly when the device was already struggling, and the
information in the dropped sample is stale by then anyway. The test
`test_no_catch_up_burst` pins this down: a one-second stall produces one packet.

The first packet after boot is sent immediately, so the server learns the device
exists without waiting a period.

### 9.3 Events: never renumbered, never silently dropped

Telemetry is periodic and lossy by design. Events are not: an alarm that
started is a fact that must reach the database even if the link was down when it
happened.

* the device keeps a **48-entry ring** of unacknowledged events, in seq order;
* `ack_through(seq)` moves a watermark forward and **never backwards**, so a
  duplicated or stale acknowledgement cannot resurrect delivered events;
* if the link is down long enough to overflow the ring, the oldest event is
  dropped and `dropped()` counts it. Events are **never renumbered**: the
  server sees a gap in `seq` and knows exactly how many it missed, instead of a
  complete-looking log with a hole in it;
* a jump in the yawn counter (a long stall) becomes **one** event carrying the
  new total, not N events.

This is the property that makes the TCP backfill possible: the server sends its
last stored `seq`, the device replays from there, and a `dropped` count tells
the server that the backfill is provably incomplete rather than silently short.

### 9.4 The transports, and what they add

`docs/protocol.md` is the full wire spec. In one paragraph: telemetry goes out
as a ~250 B UDP datagram at 5 Hz; events go out on MQTT at QoS1 and are only
forgotten when the broker's `PUBACK` for that publish arrives (an `AckTracker`
maps `msg_id` → `seq`, wrap-safe, because the id is 16 bits); TCP carries a
1 Hz snapshot plus a **server-driven** backfill (`B <seq>` = resend after seq,
`A <seq>` = forget through seq) over newline-delimited lines; and a local HTTP
page shows the state and can acknowledge the alarm, because the ack button is
the one control a demo needs to reach.

Three decisions in the transports are deliberate:

* **The device dials out on every channel.** A car has no inbound route, so
  nothing on the server can open a connection to it.
* **The MQTT ack is applied by the main loop, not the MQTT task.** The task
  stores an atomic watermark and the loop applies it one frame later: `Reporter`
  is mutated by exactly one task, which is what makes the ring safe without a
  lock, and `ack_through()` is forward-only so a late application cannot undo
  anything.
* **The HTTP endpoint has no camera route yet.** Serving a JPEG means copying
  the frame the detector is holding; that copy must be proven not to steal
  frames from the detection loop before it ships. Status and ack only.

### 9.5 What is still missing

On the device: OTA over HTTP, the SD card ring buffer, and `/api/snapshot` +
MJPEG. The transports themselves have never exchanged a byte from a board:
there is no camera and no WiFi credentials on this machine, so `net.cpp`,
`udp_sink.cpp`, `mqtt_sink.cpp`, `tcp_link.cpp` and `http_api.cpp` compile but
are untested on hardware. The first things to check when the board powers on
are listed in `docs/protocol.md` §10.

On the server: MySQL is implemented but has never been executed (§10.2). SQL
Server, the export and MQTT *have* now run against the real engines here; what
is still unverified is the device's own MQTT client.

The `reporter_test` suite (161 checks) covers the writer (escaping, non-finite
numbers, overflow detection, misuse), the payloads (field presence, `null` MAR and
`null` pose, a quote inside the device id), the pacing (5 Hz, no burst, immediate first
send), the ring (boot event, baseline first frame, one event per transition,
forward-only ack, overflow counted) and the `AckTracker` (ordering, duplicate
acks, the 16-bit `msg_id` wrap, bounded capacity).

## 10. Server

`server/` implements §9 of `docs/protocol.md`. It is Python 3.11 with the
standard library plus `paho-mqtt` and one driver per engine; SQLite is the
default so a reader can run it with nothing installed.

| item | value |
|---|---|
| self-test | 335 checks, 0 failures with a local SQL Server; 233 / 0 with SQLite only |
| engines executed | SQLite, SQL Server 2008 SP1 Express (10.0.2531.0, ODBC Driver 17) |
| engine implemented, not executed | MySQL 8 |
| store contract | dedupe, `t0`, loss, aggregates, prune, TCP `B`/`A` — run twice: SQLite **and** SQL Server |
| MQTT | real Mosquitto: 6 QoS1 events, 6 PUBACK, 1 Hz snapshots |
| last will | publisher killed with `Stop-Process -Force` → broker delivered it → `offline_reason = link_lost` |
| live run (28 s) | 165 telemetry rows (137 UDP + 28 MQTT), 6 events (MQTT), 6 duplicates (TCP replay), 6 acks, 1 backfill, 0 rejects |
| observability split | 143/165 rows observable (0.867) across a 4 s `FACE_LOST` window |
| PERCLOS aggregate | avg 0.107, max 0.22, over observable rows only |
| 5 s export | 8 buckets, 8 events, 2 sessions → 6 T-SQL statements, applied twice with no duplicates |

### 10.1 What the live run demonstrated

The fake device speaks `reporter.cpp`'s payloads and `tcp_link.cpp`'s framing,
so the run exercises the real parser, real sockets and a real broker:

* **Three channels at once, one row set.** UDP carried 5 Hz telemetry, MQTT
  carried the events, TCP carried the replay. The event that arrived live on
  MQTT and again on TCP was stored once — the primary key did the dedupe, and
  the duplicate counter (6) stayed separate from the gap counter (0).
* **`B 0` on a first sighting, `B 2` on a reconnect.** The watermark came out of
  the database, not out of process memory.
* **The ring drained.** Each `A` removed exactly the acknowledged entries from
  the fake's 48-entry ring; nothing overflowed in 28 s.
* **The will is real.** The broker published it because the publisher's socket
  died, and the server wrote `link_lost` into the session row without the
  device doing anything.
* **`FACE_LOST` is in the database but not in the average.** The export marks
  that bucket `observable_f = 0.21` with the PERCLOS average computed only over
  the observable samples.

The export also found three SQL Server–specific defects that a dry run cannot
see: `MAX(bit)` is invalid (the sticky alarm is aggregated as `MAX(alarm + 0)`),
strict `GROUP BY` rejects a parameterised `t.t_ms / ?` in the SELECT list when
the same expression is grouped (error 8120), and `MERGE` needs its terminating
semicolon — while the script's header comment used to swallow the first
`CREATE TABLE`. All three are fixed and the "apply twice to a real server" test
now covers them.

### 10.2 Why SQL Server ran and MySQL did not

There is no MySQL on this machine and `pymysql` is not installed, but SQL Server
Express was already there and answering. So the source of truth for the live run
is a SQL Server database (`drowsy`) and the reporting copy is a second one
(`drowsy_dwh`) on the same engine: the two-layer architecture is unchanged, only
the OLTP engine is. That is a substitution to state in the report, not a
different design — `docs/protocol.md` §9.4 lists the three mechanical
differences and `server/schema.mysql.sql` still holds the design's DDL with the
same columns in the same order.

Writing two divergent schemas would have been the real mistake; instead one set
of statement strings runs on three engines, and the backend classes are the only
place that knows about `INSERT IGNORE`, `LIMIT` and `AUTO_INCREMENT`.

### 10.3 What this section does *not* claim

Not that the device works: no camera, so no real frame ever reached this
pipeline. Not that the firmware's MQTT client works: `mqtt_sink.cpp` has never
spoken to a broker — the verified half is the server plus the fake device, both
against the real broker. Not that MySQL works here. Not that a fleet works: two
fake devices, two boots, ~37 seconds.

The alarm is unaffected by all of it, by design — a dead network cannot make the
device quieter.

## 11. Desktop app (2026-11-24, extended 2026-11-25 and 2026-11-27)

`desktop/` is a second receiving end: a WinForms app on .NET Framework 4.6.2
that *replaces* `server/` at the bench. It is not a client of the Python server;
it binds the device ports itself, so the two must not run together.

| item | value |
|---|---|
| build | MSBuild 18, four projects in Release; no .NET SDK, no NuGet, no Internet |
| host tests | **301 checks, 0 failures** — json, wire, store, maintenance, config, camera, overlay, jpeg/avi, scan, session/backfill, MQTT codec, TCP framing |
| loopback self-test | **22 checks, 0 failures**, synthetic device on ports 15000/15001 |
| MQTT (real broker) | **13 checks, 0 failures** against Mosquitto on loopback 11883: telemetry, QoS1 event + duplicate, last will, malformed payload |
| UDP | one real datagram: IP learned, telemetry row stored, latest `seq=0`, source `udp` |
| TCP | `hello` → `B 0`; `E 0` → `A 0`; `E 1` stored; `backfill_end` → forced `A 1`; duplicate `E 1` stored once |
| counters | `tcp_events=3`, `events_new=2`, `events_duplicate=1`, `tcp_snapshots=0` |
| SQLite | loss high-water 1 / missing 0; one session; `tcp_connected=1` |
| stop with a live TCP client | client closed, process survives, same ports bind again |
| board → app (2026-11-25) | UDP 5 056 rows, TCP 1 547 snapshots + 2 events, MQTT 1 133 events, `GET /api/status` 200, `POST /api/ack` `{"ok":true}` |

The schema is a port of `server/schema.sqlite.sql` column for column, with the
`nod`/`yaw` columns the device has carried since the PnP head pose landed. The
`A` pacing is the protocol's 1 s floor, and the watermark is read from SQLite,
so a reconnect resumes from the database rather than process memory.

### 11.1 The one assertion that was wrong

The first run was 19 checks / 1 failure: `tcp events seen (3 == 2)`. The test
sends three `E` lines — event 0, event 1, and a duplicate of event 1 — and
`tcp_events` is a raw wire counter, so 3 is correct; `events_new=2` and
`events_duplicate=1` already carry the split. The expectation was stale, not the
counter. Corrected to 3 and re-run to 19/0. Recorded because a "seen" counter
that silently excluded duplicates would hide exactly the replay traffic the
dedupe path exists for.

### 11.2 The real broker

`desktop/broker-test.ps1` starts a private Mosquitto on `127.0.0.1:11883`
(`allow_anonymous true`, `persistence false`), then runs
`Drowsy.SelfTest.exe --mqtt`: the app's own `MqttClient` subscribes to
`+/event`, `+/status` and `+/telemetry`, while a test-only publisher built from
the same `MqttWire` encoders connects as a second client. **13 checks, 0
failures:**

| check | result |
|---|---|
| subscriber / publisher connected | yes |
| telemetry on `<dev>/telemetry` | stored, `source = mqtt` |
| QoS1 event on `<dev>/event` | stored; publisher received its PUBACK |
| the same event again | `events_duplicate = 1`, still one row |
| last will on `<dev>/status` | `offline_reason = link_lost`, session updated |
| malformed payload on a valid topic | rejected, not stored |
| totals | 5 messages sent, 5 received |

Two test defects were found and are worth recording because neither was
broker-side. The first attempt published the TCP line (`E{...}\n`) as the MQTT
payload, so the app correctly rejected it as not JSON; the test now strips the
prefix. The second was a `WaitFor(rejected == 1)` that could no longer hold
after a second bad payload existed; the assertion is now exact. **No core code
changed** — the subscriber, session registry and store behaved as specified on
the first run that sent valid payloads.

### 11.3 The board, finally

On 2026-11-25 the ESP32-S3 was put on a 2.4 GHz phone hotspot (channel 11,
WPA2, RSSI −44 dBm) at `10.215.255.37`; the PC was at `10.215.255.172`; the
desktop app bound UDP 5000 / TCP 5001 and subscribed to Mosquitto on
`127.0.0.1:1194`. **All four paths ran from the device**, not a synthetic
client. The SQLite counts below accumulated over the session; the firmware was
not reflashed during it.

| path | observed |
|---|---|
| UDP 5000 | 5 056 telemetry rows, `source = udp` |
| TCP 5001 | 1 547 `S` snapshots + 2 `E` events; `hello` → `B`, backfill resumed from SQLite |
| MQTT | 1 133 events, `source = mqtt` |
| HTTP | `GET /api/status` → 200; `POST /api/ack` → `{"ok":true}` |

The device's own console agreed: `net: online ip=10.215.255.37`,
`tcp: connected`, `mqtt: connected`, and the 5 s line read
`net=10.215.255.37 tx=58/0 mqtt=62/37`. Frame rate was **3.4–3.5 fps** in the
dark condition of the run — the same operating point as §7.3 (~3.3 fps) — so
enabling telemetry, TCP and MQTT did not cost detection rate.

The session also produced a genuine alarm while the app was attached:
`level=MICROSLEEP`, `perclos=0.601`, `alarm=true`, `sounding_ms=1638`. The
`POST /api/ack` above cleared it (`alarm=false`, `sounding_ms=0`), which closes
the HTTP-ACK path; the BOOT-button ACK and the buzzer's audible level are still
not measured.

### 11.4 The window, and the stop that killed it

The operator window was rebuilt around the question "is the device being
watched, and what does it say now?" — a dark header with `RUNNING`/`STOPPED`,
four channel cards (UDP/TCP/MQTT/HTTP) with a coloured dot and a live count, and
a large state banner with a four-chip ladder (`AWAKE` green, `DROWSY` amber,
`MICROSLEEP` red, `UNRELIABLE` slate), a plain-language reason, an alarm pill,
and PERCLOS / COVER / EYES L / R / NOD / YAW / OBS. A raw nod ≥ 15° (exit 9°)
adds an amber `HEAD DOWN` pill and a seconds counter immediately, while the
firmware's UNVERIFIED `PROMPT`/`ALARM` stages, when present in the payload, take
over the reason. After a 10 s telemetry gap the banner changes to `LAST STATE`,
the numbers become `-`, and the reason names the outage, so a stale row is never
mistaken for a live verdict. The Live grid colours `state` and `alarm` cells with
the same rule. The cards and banner are painted in `app/Theme.cs`; no package
was added.

The MQTT port now defaults to `1194`, matching the project broker; the field
stays editable for a standard 1883 broker.

On 2026-11-26 the firmware coverage floor was lowered from `0.60` to `0.50`
(`drowsiness.hpp`), and the desktop reason/amber threshold follows it. With the
camera at coverage 0.55–0.62 the live banner now reaches `AWAKE` at
PERCLOS < 15 %; at 0.13–0.40 it stays `UNRELIABLE` and says “move closer”.
The 0.50 floor is a deliberate sensitivity trade, not a validated replacement
for the 0.60 result in §8.

The same test found a real crash. Pressing Stop with the board connected killed
the process:

```
System.InvalidOperationException
  at Drowsy.Native.Prepare(IntPtr, String)
  at Drowsy.Store.Execute(String, Object[])
  at Drowsy.Store.SetTcpConnected(String, Int64, Boolean)
  at Drowsy.TcpReceiver.Serve(TcpClient, String)
```

`IngestService.Stop` disposed the listener and then the Store, but accepted
sockets were untracked, so a worker was still inside `Serve` and its `finally`
wrote `tcp_connected = 0` through a closed SQLite handle. On a thread-pool
thread that exception ends the process. The fix tracks accepted clients, closes
them on Stop, waits up to 3 s for the active count to drain before the Store is
disposed, and guards the `finally` as a backstop. Three checks were added to the
self-test: Stop closes a live TCP client, the process survives, and the same
UDP/TCP ports bind again — **22 checks, 0 failures**.

A separate crash was root-caused on 2026-11-26 and is **fixed by running the
app 64-bit**. It was never an app bug.

Evidence, in order:

1. **A dump was finally captured.** WER `LocalDumps` (elevated, `DumpType=2`)
   wrote a full 208.5 MB dump for pid 1116. Symbolising `clr.dll` 4.8.9222.0
   via `msdl.microsoft.com` (`clr.pdb`, RSDS key from the local image) gave the
   real chain — a GC, not an exception:

   ```
   System.Windows.Forms.ni / System.Drawing.ni   (UI thread, painting)
     JIT_New -> Alloc -> GCHeap::Alloc -> trigger_gc_for_alloc
     -> gc_heap::garbage_collect -> mark_phase -> GcScanRoots
     -> standalone::ScanStackRoots -> Thread::StackWalkFrames
     -> CrawlFrame::SetCurGSCookie -> __report_gsfailure
   ```

   So: a GC walked a thread's stack, the walker's own `/GS` cookie check
   failed, and the CLR killed the process. That is why there is no managed
   stack trace and why the exit looks random: it needs a GC to land while
   another thread is inside a native call.

2. **Reproduced without the GUI.** A 32-bit console harness that only drives
   `Store` with the same statements dies with the identical signature
   (`clr.dll+0x005df455`, subcode 2) in 1–10 min, while x64 runs the same
   harness for 60 min clean (`insert` 7,064 rounds, `mix` 4,683 rounds).

3. **Bisection** (all 32-bit, 12 min each unless noted): the same SQL text
   through raw `winsqlite3` P/Invoke is clean, both `journal_mode=WAL` and
   `DELETE`; a plain 4-bind table with 775 k inserts is clean in both
   architectures and both journal modes; `GetTickCount` called 6.4 billion
   times while another thread calls `GC.Collect()` in a loop is clean. What
   does die is SQLite work on a **worker** thread while the **main** thread
   allocates: the write path dies in ~1 min, a ~33 statement/s worker in
   9.5 min, while the same work on the same thread that triggers the GC
   (`query`, `perclos`) survives 40 min. The trigger is the native call being
   long enough for the GC to suspend the thread inside it, not any statement.

The x86 CLR's stack walker validates `Frame` GS cookies
(`CrawlFrame::SetCurGSCookie`); x64 walks with unwind info and never takes
that path, so it cannot fail this way. `winsqlite3.dll` ships for both
architectures, and the binding uses only `int`/`long`/`IntPtr`, so nothing
else had to change:

```xml
<PlatformTarget>x64</PlatformTarget>
<Prefer32Bit>false</Prefer32Bit>
```

`Drowsy.exe` now builds as `PE32+ (x64)`, suite still **147 checks,
0 failures**. On the 32-bit build the same binary shape (AnyCPU +
`Prefer32Bit`) is what made every run a gamble; short runs were only safe
because they were short.

### 11.5 What §11 does *not* claim

* **One hotspot session, not a soak.** UDP/TCP/MQTT/HTTP have now met the
  board, but over one 2.4 GHz phone hotspot at −44 dBm. Reconnect storms, packet
  loss under motion, and a 24 h run are unmeasured.
* **MQTT is loopback and anonymous.** A real Mosquitto did deliver every
  message, but with `allow_anonymous true` and no TLS on 127.0.0.1; TLS,
  credentials, a second broker and lossy WiFi are unmeasured.
* **SQLite only.** No SQL Server/MySQL backend, no 5 s ETL, and no read-only
  HTTP API or snapshot/MJPEG — this app's HTTP is an outbound `/api` client.
  Those stay in `server/`.
* **No new model or alarm claim.** Sections 1–8 are unchanged; this app only
  records and displays what they produce.

### 11.6 Where the state lives, and what survives a crash

The 32-bit fix in §11.4 answers "why did it die". It does not answer "where is
the evidence next time" — a crash at 03:00 with the window closed left nothing
behind, and the database itself moved depending on how the exe was launched.
Four changes close that gap; all four are in the app/core libraries, none
changes the wire protocol or the schema.

1. **The database has one absolute home.** `drowsy.db` used to be resolved
   against the working directory, so launching from the repo root and
   double-clicking the exe produced two different files (3.0 MB and 8.6 MB,
   both still on disk when this was written). The default is now
   `%LOCALAPPDATA%\Drowsy\drowsy.db`; the setting on the SQLITE field shows
   that full path. On first start the app copies the **newest** old
   `drowsy.db` it can find (working directory, exe folder, or up to three
   parents of it) into the new location, checkpointing the write-ahead log
   first so the copy is one consistent file. The old file is left in place —
   this is a migration, not a cleanup. `DROWSY_DB` overrides the path.

2. **The log is on disk, not only in the window.** Everything that already
   went to the on-screen tail (`AppLog.Line`) is now also appended to
   `%LOCALAPPDATA%\Drowsy\logs\app-YYYY-MM-DD.log`, flushed per line so a
   crash keeps the last entries. One file per day, rolled at 8 MB, files
   older than 14 days deleted on start. A failing disk or a locked file
   disables the file sink instead of throwing from a receiver thread.

3. **Unhandled exceptions are logged, and a dump is requested.** Startup
   registers `Application.ThreadException`, `AppDomain.UnhandledException`
   and `TaskScheduler.UnobservedTaskException`; each writes the exception and
   its stack to the file above. `WerRegisterAppLocalDump` then points Windows
   Error Reporting at `%LOCALAPPDATA%\Drowsy\CrashDumps` for this process
   only, which needs no `HKLM` key and no administrator — the reason the
   §11.4 dump had to be collected by hand.

4. **The database stops growing without bound.** A timer in `IngestService`
   runs a minute after Start and then every ten minutes. Once an hour it
   deletes telemetry (and events) older than seven days, 20 000 rows per
   transaction and at most 1 000 000 per pass, so a first cleanup cannot hold
   the write lock for minutes; it then folds the WAL back with
   `wal_checkpoint(TRUNCATE)`, and checkpoints early if the `-wal` passes
   32 MB. `DROWSY_RETENTION_DAYS` overrides the window (0 keeps everything).
   At the board's ~3.4 rows/s, seven days is roughly 1 GB; the log prints the
   file size on the first pass and after every non-empty prune, so the choice
   can be made from data rather than a guess. The timer and `Stop()` share
   one gate, so the callback can never touch a closed connection.

Verified here: the first start moved the 3.0 MB repository database to
`%LOCALAPPDATA%\Drowsy\drowsy.db` (identical byte count, no leftover `-wal`),
and the log recorded the version, the SQLite version, the dump folder, the
migration source and the absolute database path. Suite: **180 checks,
0 failures** (33 new: log file contents, path resolution and `DROWSY_DB`,
migration picking the newest candidate and leaving the original, prune
counts and batch limit, checkpoint truncating the `-wal`).

Still unproven: a multi-hour run with the retention timer firing on real
history, and a deliberate crash to confirm a dump lands in
`%LOCALAPPDATA%\Drowsy\CrashDumps`.

### 11.7 The window remembers, and there is only one of it

Three smaller things that a window meant to be left running needed, all in the
app layer, none touching the protocol or the schema:

1. **The strip survives a restart.** The ports, the three transport flags, the
   broker address, the device HTTP port and the database field are saved as
   JSON in `%APPDATA%\Drowsy\config.json` on every start, every stop and on
   close — written to a temporary file and renamed, so a power cut cannot
   leave half a file. Reading is defensive: a missing file, a truncated file,
   a port of `0` or `70000`, a host that is a number and a boolean that is the
   string `"yes"` all fall back to the default instead of failing. The one
   piece of behaviour in there is `autostart`: it is true when the ingest was
   running as the window closed, so relaunching an app that was watching the
   board resumes watching; pressing **Stop monitoring** once clears it. The
   window logs which file it read, and whether it was running.

2. **A second copy cannot fight over the ports.** Startup takes
   `Local\Drowsy.App.Monitor`; if it is already held, the new process raises
   the existing window (`ShowWindow` + `SetForegroundWindow`) and exits in
   under a second, with one log line saying which pid it raised. Before this,
   the second copy opened the same database, failed to bind UDP 5000/TCP 5001
   and showed an error that read like a bug.

3. **The window is drawn at the display's real scale.** The app was
   DPI-unaware and a 125% panel left Windows bitmap-stretching it, which is
   what made text soft. `app.manifest` now asks for per-monitor v2 awareness
   and `MainForm` uses `AutoScaleMode.Dpi`. Two details cost a round each and
   are worth recording:

   * `AutoScaleDimensions` must be assigned **after** the controls are built.
     Set together with `AutoScaleMode` at the top of the constructor, the
     first layout pass overwrote it with the current DPI (`autoscale 1.00,
     current 120.0, dims 120.0`), so the factor was 1.0: the fonts, which are
     in points, grew by 25% while every pixel width stayed — the strip
     clipped `UDP` to `UD` and cut the database path mid-word. Setting it
     last gives the intended factor of 1.25.
   * the constructor picks a window size in 96 dpi pixels, and auto-scaling
     runs later, so on 125% the result (1050 px tall) was taller than the
     work area; `OnShown` clamps it to the working area and re-centres.

Measured on this 1920×1080 display at 125%: `ui: 120 dpi, scale 1.25, client
1528×991` (was 1222×793 unscaled with 25% larger fonts), the whole strip and
all tabs visible with nothing clipped, and the columns of the live grid
proportional. Suite with these changes: **206 checks, 0 failures**, now
including a maintenance suite (log file, path rules, legacy-database move,
prune counts and batch limit, WAL truncation) and a config suite (JSON round
trip, wrong types, out-of-range values, truncated file).

Not claimed: 100% and 150% scaling, and dragging the window between monitors,
were not looked at — only the single 125% case above. The crash dump is still
registered rather than demonstrated: `WerRegisterAppLocalDump` returns `S_OK`
and the folder is logged, but no deliberate crash has been used to prove a
file appears there.

### 11.8 The camera tab, and why it polls instead of streaming

The board has served a live preview since the camera work: `GET /snapshot`
(one JPEG of the frame the detector just used) and `GET /stream`
(`multipart/x-mixed-replace` of the same frames). Neither was used by the
desktop app. A preview is not decoration here: the most common live failure is
a verdict of `UNRELIABLE` with `coverage` far below 50%, which usually means a
covered lens, a face lit from behind, or a camera aimed at the ceiling, and one
glance answers it.

**Measured first, on the running board** (2026-11-27, `esp32-da0c4c` on the
phone hotspot):

| probe | result |
|---|---|
| `GET /snapshot` | 640×480 JPEG, 18 209–19 600 bytes, 10 distinct frames in 3.36 s |
| snapshot rate | ~2.6 fps from the app (request ~250 ms + 280 ms gap); the device's own loop is 3.4 fps |
| bandwidth at that rate | ~50 KB/s (~0.4 Mbit/s) next to ~1 KB/s of telemetry |
| `GET /stream` | opens, `multipart/x-mixed-replace; boundary=frame`, one client only |
| `GET /api/status` **while** a stream is open | **timed out after 4 027 ms** |
| `GET /api/status` 1 s after the stream closed | **200 in 152 ms** |
| `GET /api/status` while `/snapshot` is polled every 280 ms | 25 calls, 0 errors, min 92 / avg 150 / max 272 ms |

The reason is in the firmware source: the ESP-IDF HTTP server handles one
request at a time, and `stream_get` keeps the handler for the life of the
connection. An MJPEG viewer in the app would therefore stop the 1 s status poll
and the operator's ack, and the phone's own status page would not work at the
same time either. Polling `/snapshot` costs a request every 280 ms and leaves
both working — the table above is the check, not an assumption. This is why the
app has no MJPEG client, and why `docs/protocol.md` §7 now documents both
endpoints and the constraint instead of saying they do not exist.

**What was built.** `core/CameraClient.cs` is one request (`/frame` for the
overlay, `/snapshot` as the fallback): no `System.Drawing` in Core, it returns
the JPEG bytes and keeps the content type so a wrong answer can be named ("not a
JPEG (text/html, 120 bytes)", "HTTP 404 Not Found", "timeout after 2500 ms").
`app/CameraPanel.cs` is the tab: a `PictureBox`, a `Live preview` checkbox, an
`Overlay` checkbox, the endpoint, and one status line
(`640x480 · 19.5 KB/frame · 2.6 fps · 50 KB/s · 272 frames`). The worker thread
only fetches and stores the newest JPEG under a lock; the UI thread decodes and
paints it, and the picture timer runs at 120 ms while the preview is live. A
slow paint drops a frame instead of queueing one, and **no `Join` happens on the
UI thread**: stopping the worker is a flag, so switching tabs can never block
inside a window notification. Which tab is showing is asked of the
`TabControl.SelectedTab` at each tick rather than cached from
`SelectedIndexChanged` — WinForms raises that event while pages create their
handles, so a cached flag can stick on a page nobody is looking at. Polling
starts only when the ingest is running, the box is ticked and the Camera tab is
selected; it stops on **Stop monitoring**, and the transitions are logged once
each (`camera: preview started …`, `camera: preview paused (tab hidden)`), never
per frame. Nothing is written to disk: the preview is display-only, and the
ethics note in `docs/ethics.md` about images of the driver is unchanged because
storing a frame would be a different product decision.

**Verified.** On the final x64 build: the tab renders live 640×480 frames
(screenshot, 8 frames in ~3 s at 2.6 fps), the status line tracks frames/bytes
and says `no frame: … (retrying)` on failure, the device is found from the
UDP/TCP source IP on the HTTP port in the strip, and the preview runs only
while the tab is selected. A temporary sweep that switched tabs 16 times in 25 s
with the preview running produced 8 clean start/pause pairs in the log, no
unhandled exception and a live process. `test.ps1` is now **228 checks, 0
failures** across nine suites: the new `camera` suite covers URL building
(bare host, scheme, path, host:port, spaces, empty) and, against a loopback
`TcpListener`, a real JPEG body, an HTML error page, `404`, a server that never
answers (timeout in <1.5 s) and a closed port.

**Landmark and PnP overlay (2026-11-27).** A preview that shows only the
picture cannot answer "is the classifier looking at the eye or at the eyebrow?",
which is the other half of the same debugging question. The frame loop already
computes a face box, five MNP keypoints, two eye crops and their closed
probabilities every frame, and 68 PFLD points plus a PnP head pose at 2 Hz; none
of it left the device. `GET /frame` now returns those 360 bytes in front of the
JPEG they describe (layout in `docs/protocol.md` §7). The pair is exact by
construction: `publish_frame` stages the JPEG at grab time, `commit_frame`
attaches the geometry after detection and only then makes the frame visible, so
a client can never draw frame N's boxes on frame N+1's pixels.

Drawing is entirely on the desktop (`OverlayData.cs` parses,
`CameraPanel.Paint` draws in the same letterbox the PictureBox uses), so the
inference path and the fps are untouched: the block is built once per frame
(360 B) and costs nothing measurable. The firmware did gain one axis projection
in `pnp.cpp`, computed from the solved rotation, so the app never has to
re-derive a convention from three Euler angles.

Measured on the running board with a face in frame: `flags 0x0F`, 68 points,
380 ms old, `p_eye` 0.21/0.34 (both eyes open), angles `p -2 y -5 r +2`, and the
drawn boxes sat on the eyes (screenshot). `/api/status` under `/frame` polled
every 280 ms: 25 calls, 0 errors, 91-493 ms, so the extra 360 bytes did not
change the contention picture.

The first live run found a defect worth writing down: after the face was lost,
`/frame` still carried `flags 0x08` (pose only) because `pose_held` survives a
lost face by design, and the app drew a tripod and "p +18 y +35 r -4" over an
empty chair. It was fixed on the device, not papered over in the app: the pose
and the 68 points are now only published when the current frame has a face and
the solve is at most `POSE_STALE_MS` (1.5 s) old. The 68 points are still 2 Hz,
so the overlay labels their age (`68pt 0.4s`); interpolating them to 3 fps would
be invented data.

`test.ps1` is now **301 checks, 0 failures**. The overlay suite added the
360-byte header packed by hand at the firmware's offsets and parsed back through
`CameraClient.Frame`, negative probabilities, landmark age, a 404, and the
letterbox mapping for wide, narrow and degenerate boxes; the close-range work
added `TOO_CLOSE` to the wire vocabulary checks; the jpeg/avi suite parses a
JPEG SOF and checks the RIFF/AVI/MJPG/index output of the Bản 2 writer.
`selftest.ps1` stayed at 22/22.

Not claimed for the overlay: that it is a measurement (the tripod's length
follows an approximate focal length; the angles are the `nod` channel), that it
is real-time (68 points at 2 Hz, pose held between solves), that it works on the
phone page (still `/stream`, no overlay), or that drawing into the JPEG on the
device was tried - that would cost a decode and an encode per frame.

**A harness crash, recorded because the WER log now has it.** Driving the tab
strip by posting `WM_LBUTTONDOWN`/`WM_LBUTTONUP` to the native
`SysTabControl32` (to avoid moving the physical mouse) killed the app twice in
`comctl32.dll` (`0xc0000005` at a fixed offset, then `0xc000041d` while WER held
the process), with the managed stack in `TabControl.WndProc →
DefWndProc → CallWindowProc`. A real click at the same coordinates switched tabs
cleanly, as did the in-app sweep. The lesson is only about testing: synthetic
mouse messages are not equivalent to input for a tab control, and the app has no
code path that posts them. `AppLog` is flushed per line (`AutoFlush = true`), so
the tail of the log during that crash is the last thing the UI thread wrote.

Not claimed: frame *rate* above the device's own 3.4 fps (it is a preview, not
video); audio (there is no microphone in the pipeline); `/stream` from the app;
several viewers at once (the device allows one stream client, and a snapshot
request at a time); recording; and any use of the preview as evidence — it shows
what the detector saw a fraction of a second ago, not the frame that produced a
given row in SQLite. The overlay does not change that: its points come from the
same frame as the pixels, but the 68 landmarks can be half a second old and the
pose up to 1.5 s, so it is a debug drawing, not a measurement of where the eye
was when a row was written.

### 11.9 A false MICROSLEEP at close range (2026-11-27)

While checking the per-eye overlay values, the operator leaned close to the
camera and looked down at the screen — awake, eyes open. The board raised
**MICROSLEEP** (`perclos 0.940`, `coverage 0.55`, `iod 140 px`, `nod 30.4°`,
`sounding_ms 21 921`). The operator confirmed the eyes were not shut. That is a
false alarm, and it is a limit of the lid-geometry path, not of the overlay.

**Why that frame passed.** A microsleep frame needs a frontal pose. With the
strict limit (`EYE_FRONTAL_PITCH_DEG = 25°`) a 30.4° head-down frame cannot
count. The only path that admits it is `closure_evidence_grade(...,
lids_shut = true)`, which raises the pitch limit to `EYE_VISIBLE_PITCH_DEG =
35°`. The logged level therefore shows that `dec.ear_shut` was true on that
frame: the 68-point EAR mean was at or below `EAR_CLOSED_MAX = 0.145`, i.e. the
landmarks attested shut lids while the eyes were open. The 32×32 crops also
read closed on the down-gaze (the PERCLOS window reached 0.94), so the crop
witness agreed with the EAR. `ear_closure` then floors the per-eye
probabilities to 0.90, which made the symmetric 0.85 test unable to veto the
frame. The strong run had two "agreeing" witnesses that were both wrong.

The EAR thresholds were fitted at the seated distance: in the
`cal_ear_lookdown` log, head-down shut reads 0.088–0.137 and head-down open
0.151–0.225. At `iod = 140 px` the face is about 20 cm from this lens (the
firmware README's 50–60 cm target corresponds to roughly 55–66 px; the bench
IOD is ~100). At that range, with the eyes looking down at a close screen, the
visible aperture no longer separates open from shut, and the crop cannot
separate them either. The firmware has only a far limit (`IOD_MIN_PX = 40`);
the close end was never gated.

**What the same session did at the seated distance.**

- A 16 s capture at the seated distance produced 87 face frames; the status at
  that point read `AWAKE`, `perclos 0.000`, `coverage 0.74`, `iod 87 px`.
  83/87 frames had both eyes below 0.5. The four exceptions were single frames
  — two with the left eye at or above 0.5, two with the right — i.e. blinks,
  not a closure run.
- A 90 s serial capture at `iod 106–123 px` with the head 8–16°: when the
  nose-mouth dip fired, the look-down frames were `DipHidden` (up to 4 per
  second), the EAR mean stayed above 0.145 (per-eye 0.16–0.27 in most frames,
  lowest mean ~0.15), no closure run was built, and the level stayed
  `UNRELIABLE` at coverage ~0.2. No alarm. The board did not reset during the
  capture (`up_ms` 1 198 789 → 1 300 362).
- The attempt to reproduce at 140 px did not keep the face in frame: leaning
  in dropped the detection (`iod = 0`), so the exact close posture was not
  re-captured. The mechanism above is inferred from the logged event — the
  pitch/level pair forces `ear_shut` — not from a replayed close-range
  closure.

**The left/right asymmetry that started this.** In the 16 s capture the two
eyes disagreed on only four single frames. Over 12 frames, the drawn
crop-box centre against the 68-point eye-contour centroid measured
`dx = -3.9 px` (left), `+0.5 px` (right), `dy = +7.9 / +5.8 px`, box ~74 px.
The horizontal alignment is within ~4 px (5 % of the box); the vertical offset
is the known PFLD lid-centroid bias, not a left/right error. The asymmetry is
in the eyes — a downward gaze with asymmetric lids — not in the drawing.

**Decision (2026-11-28).** No code change at that time. A guard that treats
"face much closer than the calibrated range" as unobservable, instead of
closure evidence, was considered and is the natural next step, but it changes
inference behaviour and needs its own host tests and a close-range capture.
The documented operating point stayed the seated distance.

**Follow-up (2026-11-30, final 2026-12-01).** Implemented `TOO_CLOSE` with the
final `IOD_MAX_PX = 125` and release at `IOD_MAX_EXIT_PX = 115`, checked before
the eye-crop gates. A frame above the ceiling contributes nothing to PERCLOS or
the microsleep run, and the desktop app shows `CLOSE` with a "move back to
50-60 cm" reason. Host tests cover the gate, the hysteresis latch, and the
monitor's refusal to turn a close-range closed read into MICROSLEEP (88
observability checks, 83 monitor checks). On 2026-12-01 the guard was checked on
hardware: at 20 cm the board reported `TOO_CLOSE`, PERCLOS stayed 0, and no
alarm sounded; at 50 cm the same board stayed `OBSERVABLE`. The 50 cm IOD range
was about 88-116 px and the 20 cm range about 137-155 px.

Not claimed: that the close-range false alarm is fixed for every face/lens
geometry (only the tested 20 cm point was checked); that the EAR value at the
original event was measured (it is forced by the level but was not logged); that
the close range is safe for drowsiness evidence; or that this explains every
per-eye difference (the blink count and the crop geometry are
separate evidence).

**Desktop test mode: Bản 2 video/report and Bản 3 batch (2026-12-01).**

The desktop test window was exercised end-to-end against a fake `test-dev` UDP
stream and a loopback `/snapshot` camera. The 12 Vietnamese cues were
regenerated with `vi-VN-HoaiMyNeural` at 24 kHz mono PCM; no runtime TTS or
installed Windows voice is used. `SoundPlayer.Load()` accepted all 12 files,
and the scripted runs played them without a missing-cue exception. A
four-scenario Bản 3 batch (`bare-50cm-closure`, `glasses-20cm-too-close`,
`glasses-50cm-closure`, `glasses-50cm-open`) completed **4/4 ĐẠT**: 149/125/151/
150 telemetry rows; PERCLOS max 0.35/0/0.35/0; the 20 cm run held `TOO_CLOSE`,
IOD 150, coverage 0 and no alarm; the two closure runs released the alarm after
5033/5034 ms; the open run stayed at PERCLOS 0. It is in
`output/batch-20261201-042500/` with `batch.json`, `batch.csv`, `summary.txt`
and `report.html`.

Every run wrote `report.html`, `telemetry.csv`, `events.csv`, `result.json` and
`summary.txt`; the Bản 2 recorder wrote 92/77/93/93 JPEG frames plus an MJPEG
`video.avi` (640x480, ~3.04 fps). OpenCV decoded the four AVIs back to the same
frame counts, so the container is not just a renamed JPEG stream. The batch
runner changed the fake sender's IOD between prechecks exactly as an operator
must move between the 50 cm and 20 cm positions. The host suite passed 284
checks and the UDP/TCP self-test passed 22 checks, both with 0 failures.

Not claimed: that the loopback camera proves device-side frame timing on the
real OV5640 under load; that the operator's physical movement will always hit
the precheck window first time; or that the AVI is a substitute for the
on-device recording path (the firmware still has no recorder).

### 11.10 A real closure went silent at the working posture (2026-12-07)

The operator reported the one failure that matters: sitting normally and
closing both eyes did **not** raise `MICROSLEEP` or even `DROWSY`; it stayed
`AWAKE` or `UNRELIABLE`. Only a hunched closure eventually reached `DROWSY`, and
that turned out to be PERCLOS accumulated from earlier attempts, not the hunched
frames. They called it dangerously wrong, and they were right.

**What was measured.** A 300 s serial capture plus the same boot's full-rate
telemetry (`3.5 fps`, 4571 frames) recorded five closures. Per attempt, over the
closure window:

| attempt | posture | crop mean > 0.5 | BOTH crops ≥ 0.85 | gate observable |
|---|---|---|---|---|
| 1 | upright | 53 % | 2 % | 58 % |
| 2 | upright | 46 % | 0 % | 68 % |
| 3 | upright | 75 % | 0 % | 33 % |
| 4 | hunched | 86 % | 14 % | 17 % |
| 5 | hunched | 74 % | 16 % | 28 % |
| awake baseline | — | 5 % | 0 % | 95 % |
| away, no face | — | 2 % | 0 % | 97 % |

Two independent defects, both now fixed:

1. **The alarm required both crops ≥ 0.85 on the same frame, every frame.**
   The crop stream flickers asynchronously — one eye 0.97 while the other is
   0.83, then the reverse. `both ≥ 0.85` held on 0–16 % of frames, so the
   strong run reset almost every frame and never reached 1 s. Replaying the
   real frame stream through the old monitor reproduces **0/5** alarms.
2. **The gate hid the strongest frames.** PFLD's EAR read 0.18–0.25 during these
   closures — above `EAR_OPEN_MIN = 0.155`, i.e. "attested open" — so the
   shallow-band veto and the dip branch discarded them as a down-gaze
   (`BandVeto` / `DipHidden`). EAR cannot arbitrate at this posture; that is the
   same bias the 2026-11-24 logs already documented.

**The fix.**

- `observability.hpp`: a frame whose **weaker** eye is ≥ `strong_closed_p`
  (0.65) is closure evidence (`DipCropClosure`), even when the EAR says
  "open", and the shallow-band veto skips it. The measured open-eyed look-down
  artifact is one-eyed (0.10 / 0.82–0.99, `cal_veto_closure3`), while real
  closures reached 0.72–0.98 on both, so the weak eye is the discriminator.
- `drowsiness.cpp`: the fast run keys on the crop **mean smoothed by a 400 ms
  EMA** (a raw-closed frame also counts), so a one-frame dip no longer resets
  it. The alarm still needs `microsleep_ms` of sustained closure, a frontal
  head, and at least one frame in the run where **both** eyes reach 0.80 — the
  P0-2a occlusion pair was 0.731 / 0.971, so that shape cannot alarm. The run
  density floor is 0.80, not 0.85: at 3.5 fps one frame in five of a real
  closure is still hidden by the weak-pair gate, and 0.85 lost two more.

Replaying the same five attempts through the compiled monitor (not a model of
it): **4/5** fire — attempts 1, 3, 4 and 5, with **0** false fires across the
awake baseline, the 150–300 s no-face stretch, and the remaining 1000 s of the
boot. The miss is attempt 2, whose own crop stream never held a sustained
closure: it was closed on 46 % of frames with two or three open frames between
each flash (best run 962 ms). That is a flutter, not a four-second closure; the
other upright attempts fire. Host tests: 125 observability + 86 monitor checks,
0 failures; the full suite passes.

**Trade and what is not claimed.** A sustained both-eyes-closed down-gaze in the
shallow band can now accumulate closure evidence. With the EAR unusable there
(open-eyed down-gaze reads 0.151–0.225, shut lids at this posture read
0.18–0.25) the two are not separable frame by frame; the alarm prefers a false
positive to a silent closure. Not claimed: that 0.65/0.80/400 ms are optimal —
they are the values that separate this recording; that the P0-2c both-eye
0.95/0.97 shape is impossible on the current model (it is the accepted risk);
or that the operator's next session reproduces this replay exactly.

### 11.11 Alarm latency at the working posture (2026-12-07)

§11.10 fixed *whether* a real closure alarms. This entry is about *how fast*,
because the operator's next report was that it worked but was late ("báo hơi
chậm"), and the re-framed requirement became fast **and** correct rather than
merely sensitive.

**The model was ruled out first.** The deployed v4 `.espdl` was run over
recorded camera frames with the firmware's exact preprocessing (32x32, the
model's own exponent, `mean=0, std=1`) and reached AUC 0.9994 on `self_dim`,
1.0000 on `self_bright` and 0.9838 on the FL3D test videos. A ranking that
separates closed from open that cleanly cannot be why a 1 m closure waited.

**What the latency actually was.** Eight of ten measured closures fired
1.2–1.9 s after the run started; the two ~5 s outliers were dropout/density
resets, not slow inference. Three policy defects accounted for the gap, all
fixed:

| defect | effect | fix |
|---|---|---|
| `max_dt_ms = 250` while real frames are 240–690 ms | credited time grew slower than wall clock, so `microsleep_ms` was reached late | raised to **400**; the density term already uses the same capped `dt` (§7.3.1) |
| a sustained closure kept losing its run to one hidden frame | the run restarted and the 1 s never accumulated | 400 ms EMA on the crop mean, `min_run_density = 0.80` (§11.10) |
| one `EYES_HIDDEN` frame after the alarm cleared the level | a fresh alarm blanked itself | **latch**: once `MICROSLEEP` is set it holds until `micro_release_open_ms` (500 ms of attested open) or `micro_release_unobs_ms` (3 000 ms unobserved) |

**Where the remaining time goes.** The sensor runs ~11 fps at 20 MHz XCLK VGA,
but the loop achieves ~2.75 fps: the frame interval is p50 363 ms / p90 550 ms,
with decode + face-detect + eye-read measuring p50 188 ms / p90 239 ms, leaving
~175 ms per frame unattributed. So the ceiling is the single-threaded loop, not
the sensor, and not the model. The software floor is the 1 s `microsleep_ms`
window plus the EMA tail.

**Deliberately not done.**

- `microsleep_ms` 1000 → 800 was tried and **rejected**: at 3 fps one open
  frame leaves the EMA at 0.526 (α = dt/(400+dt)), so four host tests fired
  `MICROSLEEP` off the EMA tail alone. The 1 s window stays.
- The gate was not loosened. A candidate run sat 2.8 s in an awake down-gaze
  and lowering `strong_closed_p` turned that into an alarm.
- The ~3 fps path was not pursued in this round. The measured order, if it is
  ever picked up: identify the 175 ms tail, skip face detection while a face is
  tracked, make `image_stats` conditional, then QVGA decode only after
  measuring p(closed) on real frames — and only then consider τ 400 → 250 and
  the window 1000 → 800.

**Status of these values.** `max_dt_ms = 400` and the microsleep latch are in
the source, pass all 1,438 host checks, and are what the 1.2–1.9 s measurement
was taken with. They are **not finalised**: the owner has not ratified either
number, so treat them as the current code state rather than a settled policy
decision. Reverting is a one-line change in `drowsiness.hpp`
(`max_dt_ms`), plus the release block in `drowsiness.cpp` for the latch.

**What this does not claim.** That 1.0–1.1 s is achieved: that is the predicted
result of the safe order above, not a measurement. The measured result is
1.2–1.9 s at the working posture, on one subject and one camera.





