# Safety standard conformance

This file exists because "make it safe" is not a specification. Two published
documents do give numbers, and this project should be measured against them
instead of against our own judgement.

Nothing here is a certification claim. The point is to name the target, quote
the clause, and record the measured distance in one place, so that every later
change can be checked against a fixed reference rather than argued afresh.

## 1. Which standards, and what each one actually binds

| Document | Status | Binds us how |
|---|---|---|
| **Commission Delegated Regulation (EU) 2021/1341** (DDAW), supplementing Reg. (EU) 2019/2144 | **Mandatory.** The regulation itself states it applies from **2022-07-06**; the 2024-07-07 date for all new vehicles comes from the parent regulation, not from this text | Type approval. Actual legal gate if this ever goes in a vehicle. |
| **Euro NCAP Safe Driving — Driver Engagement v1.2** (July 2026) + **Technical Bulletin SD-201 v1.1** (Oct 2025) + **SD-202 v1.2** | **Voluntary** consumer rating, implementation 2026-01-01 | Driver Monitoring = 25 of the 100 points of the Safe Driving stage. Much stricter than DDAW on data volume and robustness. |

DDAW scope is **M and N vehicles with maximum design speed above 70 km/h**.
This board is not a vehicle, so neither applies **today**. They are used as the
specification because they are the only public documents that state what
"detects drowsiness well enough" means in numbers.

**They are not nested, and this matters for §6.** Euro NCAP states explicitly
that *"DDAW compliancy ≠ Euro NCAP drowsiness points"*. Passing DDAW does not
earn the Euro NCAP drowsiness point, and chasing Euro NCAP points does not give
you type approval. They are two parallel targets, not a ladder.

Important honesty about SD-201: the false-alert / true-positive table is
labelled in the source as *"indicative only and NOT a pass criteria"*. The real
criterion for non-transient states is a manufacturer dossier plus lab spot
checks. So those numbers are **internal engineering targets**, not a pass/fail
line. Do not quote them as requirements.

## 2. The numbers

### 2.1 Driver state definitions — Euro NCAP DE v1.2 §1.3

| State | Definition | Clauses |
|---|---|---|
| Drowsiness | driver reaches **KSS > 7**; functional from **50 km/h** | §1.3.2 |
| Microsleep | eye closure **1–2 s**; additional inputs optional | §1.3.3 |
| Sleep | continued eye closure **≥ 3 s** | §1.3.4 |
| Unresponsive | gaze not back on road within **3 s** of a distraction warning, **or** eyes closed **≥ 6 s** | §1.3.5 |

### 2.2 Performance targets — SD-201 (section number unverified; PDF not fetched)

Cells in the source table are pre-filled with *"guidance/recommended values"*.

| State | False alerts / hour | True positive rate |
|---|---|---|
| Impairment — drowsiness | **0.5** | **40 %** |
| Microsleep | **0.01** | **40 %** |
| Sleep | **0.005** | **40 %** |
| Unresponsive driver | **0.001** | **60 %** |

### 2.3 DDAW legal minimum — EU 2021/1341 Annex I

| Clause | Requirement |
|---|---|
| 3.3.1 | Warn at drowsiness equivalent to **KSS ≥ 8** (warning at 7 permitted) |
| **3.3.2** | Text: **"The DDAW system shall analyse other vehicle systems for detection of drowsy driving indicators"** — steering micro-corrections, lane-position variability. **But** see the note under this table: camera-only is accepted in practice |
| Part 2 §8.1(a) | **Mean sensitivity > 40 %** |
| Part 2 §8.1(b) | **Lower bound of the 90 % CI > 20 %** |
| Part 2 §8.1(c)/(d) | Both figures shift: **−5 / −2.5 points on open road** (≥ 35 %), **+5 / +2.5** if the measurement interval exceeds 15 min (≥ 45 %) |
| Part 2 §3.1 | ≥ **10 participants**, and ≥ **10 true-positive + false-negative events** in total; participants must not be on the development team (§3.4) |
| Part 2 §5.1.2 | KSS sampled about every **5 minutes**, each rating covering the previous 5 min |
| 3.1.4 / 3.1.5 | Auto-activate **above 70 km/h**; operate **65–130 km/h** |
| 3.1.6 | Less than **5-minute delay** between meeting activation criteria and active monitoring |
| 3.2.1 | Must operate **day and night** |
| 3.4.1.1 | Warning presented **"as soon as possible"** after the trigger behaviour, may cascade and intensify until acknowledged |
| 3.4.3.2 | A **majority** of the acoustic warning within **200–8 000 Hz** and **50–90 dB** (the text says dB, not dB(A)) |
| 3.5.1 / 3.5.3 | **Constant visual failure warning** on detected failure or non-electrical failure such as sensor obscuration |
| 3.5.4 | Detected failures must **persist across ignition cycles** while the fault remains |
| **2.3.1** | Must function **without biometric information, including facial recognition** |
| **2.3.2** | Must only record and retain data **necessary for the system, within a closed-loop system** |

**Read §3.3.2 carefully before treating it as a blocker.** The clause says
"shall", but the Commission's own stakeholder Q&A on 2021/1341 addresses whether
a driver-facing-camera system can be used for DDAW and answers that cameras are
*"not forbidden as such, what is forbidden is the identification of the person"*
— because §2.3.1 bans identification, not imaging. At least one aftermarket
product (Movon MDSM-22S) was DDAW-certified with a DFC. So camera-only DDAW does
exist in practice.

What §3.3.2 does keep is that the *drowsiness* threshold is defined on KSS and
scored on sensitivity from road testing. Camera or not, that is the wall.

### 2.4 Noise variables that must be covered — Euro NCAP DE v1.2 §1.1.1

| Variable | Range | Required |
|---|---|---|
| Lighting | daytime **100 000 lux** → night-time **1 lux** | Functional |
| Eyewear | clear sunglasses **> 70 %** transmittance (incl. thick rims) | Functional |
| Eyewear | sunglasses **< 15 %** transmittance | Inform if not functional |
| Eyelid aperture | **6.0 mm – 12.0 mm** | Functional |
| Skin complexion | **Fitzpatrick 1–6** (or other suitable scale) | Functional |
| Age | youthful **16–18** → aged **80** | Functional |
| Stature | **AF05 – AM95**, in all suitable seating positions | Functional |
| Sex | male, female | Functional |
| Facial hair | **< 20 mm** | Functional |
| Facial hair | **> 150 mm** | Functional |
| Facial occlusion | face mask | Functional |
| Facial occlusion | hats / caps | Inform if not functional |
| Facial occlusion | long head-hair fringe obscuring eyes | Inform if not functional |
| Hand on wheel | one hand at the 12 o'clock position | **Inform if not functional** |
| Eyelash makeup | thick | Inform if not functional |
| Behaviours | **talking** | Functional |
| Behaviours | eating, laughing, singing, smoking/vaping, eye rubbing, sneezing | N/A — but the manufacturer must describe whether and how each affects performance |

Note the eyewear footnote: transmittance is measured **at the wavelength the
camera operates at**, not in visible light. An IR system is judged on IR
transmittance, which is why black sunglasses can pass where visible light fails.

"Inform if not functional" = notify the driver with visual and/or auditory cues
**within ten seconds** of the occlusion. The *auditory* notice may be given only
once per journey; the *visual* notice must be shown permanently or every
**10 minutes** for as long as the system is non-functional.

### 2.5 Validation volume

| Source | Requirement |
|---|---|
| SD-201 §6 (search snippet only — PDF not fetched) | test drives **1 800–6 000 minutes** (30–100 h) day **and** night |
| DE v1.2 / 2026 5-star | **> 2 000 km on EU public roads** |

Keep these labelled as second-hand until someone opens SD-201 and reads §6.

## 3. Measured conformance

Measured on 2026-12-11 from the repository, not estimated.

| # | Requirement | Our state | Verdict |
|---|---|---|---|
| 1 | Drowsiness at KSS > 7 | PERCLOS 0.15 / `microsleep_ms` 1000. **No KSS anywhere** in the repo (0 occurrences) | **Not conformant.** No mapping exists from PERCLOS to KSS |
| 2 | Microsleep = 1–2 s closure | `microsleep_ms = 1000`, fired **1.2–1.9 s** after run start in 8/10 closures | Target met in duration; see #3 for timing |
| 3 | SD-202 microsleep timing tolerance `[0.2] s` | frame interval p50 **363 ms**, p90 **550 ms** (`docs/results.md` §11.11, measured at ~2.75 fps) | **Impossible** at the current frame rate: one frame of quantisation already exceeds 0.2 s. Caveat: the tolerance value came from a search snippet; the PDF could not be fetched, so what it is measured *against* is in a figure we have not read |
| 4 | Sleep = ≥ 3 s, warning *distinct and more urgent* than microsleep | `Level` enum has only `Microsleep`; `AlarmPattern` = Prompt / SlowBeep / Continuous. Sleep is not a separate state | **Not conformant** |
| 5 | Unresponsive: gaze back within 3 s, or eyes closed ≥ 6 s | no gaze-target / distraction detection at all; `UNVERIFIED` keys on head-down + unobservable eyes, a different trigger | **Not conformant.** `UNVERIFIED` is not this state |
| 6 | False alerts 0.5 / 0.01 / 0.005 per hour | **0.107 h** of self-recorded video total (4 clips, 386 s) | **Unmeasurable.** Need 30–100 h; we have 6.4 minutes |
| 7 | TPR ≥ 40 % across subjects | 1 subject in our own data. MRL, 32 eligible subjects: mean balanced accuracy **0.9273**, min **0.7282** (`mrl_s0021`), 5 of 37 excluded for having no usable class | Not established for this sensor/ODD. Note this is a *patch-classification* metric, not TPR on events |
| 8 | Day **and** night, 1 lux | night and IR **unmeasured**; no IR illuminator in the BOM | **Not conformant** |
| 9 | Sunglasses < 15 % transmittance (measured at the camera's wavelength) | tested clear/benign glasses only; no dark category-3 lens, and no IR source to test against | Unknown |
| 10 | Age 16–80, Fitzpatrick 1–6, stature AF05–AM95, eyelid aperture 6–12 mm | 1 subject. Eyelid aperture was **never measured or varied** — the `iod` telemetry field is interpupillary distance, a different quantity and not a substitute | **Not conformant** |
| 11 | Default ON; deactivation not possible with a momentary single push; sensitivity not manually adjustable | no such control exists, so trivially true; but also no "default ON" guarantee (monitoring begins only after an operator presses *Start monitoring*) | Must be designed, not inherited |
| 12 | Failure notification: constant visual signal, persists across ignition cycles, within 10 s | `ocec.init()` failure → `ESP_LOGE` then `return` at `app_main.cpp:731`; board dies silently. App cannot distinguish "failed" from "quiet" | **Not conformant.** Hard safety defect |
| 13 | Acoustic: majority 200–8 000 Hz, 50–90 dB | `snd=` is a logical GPIO duration; no frequency or level is measured anywhere | Unmeasured |
| 14 | Auto-activate > 70 km/h, operate 65–130 km/h | **no vehicle bus** (0 TWAI/CAN/speed references in firmware) | **Not conformant.** Architecture gap |
| 15 | No biometric *identification*; data only as needed, closed loop | no template, no embedding, no face ID → identification conformant. **But** `/snapshot`, `/stream`, `/frame` serve raw JPEG of the cabin with **no authentication of any kind**, and telemetry/events can leave the device over TCP/MQTT | **Partial.** Clause 2.3.1 met; clause 2.3.2 not met |
| 16 | Validation on 2 000 km public roads | bench only | Out of scope |
| 17 | §3.3.2 analyse **other vehicle systems** for drowsy driving indicators | only the face camera; no steering, no lane, no IMU | **Not conformant with the clause as written**, though camera-only has been certified in practice (see note in §2.3). Treat as a documentation/justification burden, not a hard blocker |

## 4. The three blockers that are not software bugs

These cannot be closed by tuning thresholds. Each changes the product.

1. **No vehicle speed.** Clauses 3.1.4/3.1.5 and the 50/20 km/h arming rules need
   CAN/TWAI or GPS. The firmware has no bus driver at all. Without this, the
   system cannot legally be "the DDAW". It can only be a bench/demo monitor.

2. **No night operation.** 1 lux is not reachable with the OV5640 in visible
   light. This needs an IR illuminator plus IR-pass filter, which then requires
   IEC 62471 photobiological assessment and re-validation of the model on IR —
   which is a new dataset, not a re-tune.

3. **No data volume.** 0.107 h against a 30–100 h requirement with 0.01 FA/h
   targets. At 0.01 / h you need ~100 h just to expect one event. This is the
   reason "train more" is not optional cosmetics: the standard defines the
   measurement and the measurement needs hours we do not have.

## 5. What can be closed without new hardware

Ordered by ratio of safety gained to effort. All are software.

| Gap | Fix | Why it is first |
|---|---|---|
| #12 silent failure | heartbeat + self-check → visible fault state on device and in the app | A monitor that dies quietly is worse than no monitor. Named requirement (3.5.1/3.5.3), must persist across power cycles (3.5.4) |
| #4 sleep ≠ microsleep | split `Level` into `Microsleep` (1–2 s) and `Sleep` (≥ 3 s), distinct patterns, higher urgency for sleep | Definitional, no new data needed. Two separate points in Euro NCAP |
| #15 unauthenticated JPEG | put the preview endpoints behind auth, or compile them out of a shipped build | Every other requirement is moot if the cabin video is on an open port |
| #1 KSS mapping | record KSS alongside self-collected clips, so the threshold is anchored to the standard's unit | Converts every future measurement into conformance evidence |
| #11 ON-by-default | make absence of a disable path explicit and tested, not incidental | Cheap, and stops being accidental |
| #10 subject diversity | the actual "train more": consented multi-subject target-domain data | Needed by #6/#7/#10 at once |

## 6. Decision this document is waiting on

The standards do not say "build a monitor". They specify two different
products, and neither is this board as it stands. The choice changes the BOM.

- **Target A — DDAW type approval (EU 2021/1341).** Camera-only is *not* the
  blocker it looks like: the Commission's Q&A allows a driver-facing camera, and
  Movon's MDSM-22S was certified that way. The real gates are KSS-anchored
  validation per Part 2 (≥ 10 non-developer participants, ~5-min KSS intervals,
  mean sensitivity > 40 % and CI lower bound > 20 %), CAN speed for the
  70 km/h activation, night operation, and a dossier. Legally meaningful.
  Expensive, but not architecturally impossible.
- **Target B — Euro NCAP Driver Monitoring points.** Also camera-attemptable.
  But points are awarded per state, and the drowsiness point is worth only
  **2 of 25** while microsleep, sleep and unresponsive are **2 each**. The gaps
  in #4 and #5 are therefore worth as much as the drowsiness threshold — and
  they are cheaper to close. Still cannot be claimed without a vehicle
  (20/50 km/h thresholds).
- **Target C — bench/demo quality monitor.** No claim of conformity. Uses the
  SD-201 numbers as an internal engineering budget. Cheap. Must never be
  described as DDAW-compliant or Euro NCAP-scoring.

The honest reading: **A is gated by evidence volume and vehicle signals, not by
the model.** The model is already strong on patch classification; what is missing
is KSS-anchored road data. B is reachable in principle but not without a car.
C is what exists today.

If the answer is C — which is what the repository currently is — then the
standards still do their job: they turn "improve the detector" into a finite list
(§5) and they stop anyone claiming a conformity the device does not have.

Until one is chosen, this file records the gap and nothing is claimed.

## Appendix — where each number came from

Two kinds of claim live in this file and they should not be confused.

| Source | Status | What it gives |
|---|---|---|
| EUR-Lex text of 2021/1341, Annex I Parts 1–2 and the Appendix (KSS table) | **Read directly**, multiple mirror confirmations | Every DDAW clause number and value in §2.3 |
| Euro NCAP Driver Engagement v1.2 §1.1.1, §1.3, scoring table, §1.4.2 | **Read directly** via search-indexed full text | State definitions, points, noise variables, general requirements |
| Euro NCAP SD-201 / SD-202 PDFs | **Not fetched** — the fetch tool rejects `application/pdf`. Values come from search snippets and from Euro NCAP's own roadmap slides | FA/hour and TPR table, the `[0.2] s` tolerance, the 1 800–6 000 min volume |
| Commission stakeholder Q&A on 2021/1341 | Snippet | That a driver-facing camera is not forbidden; only identification is |
| Movon MDSM-22S DDAW test report | Snippet | An existence proof that camera-only DDAW has been certified |
| Repository state (code, manifests, `summary.json`, video durations) | **Measured here** | Everything in §3 |

If a figure in this file is ever going to be quoted outside the project, it
must first move from row 3 to row 1. Downloading SD-201 and SD-202 and reading
them is a five-minute job and it is the cheapest remaining accuracy win.
