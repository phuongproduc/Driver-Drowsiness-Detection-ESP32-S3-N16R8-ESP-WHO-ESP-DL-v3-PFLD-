# Firmware - ESP32-S3-N16R8 + OV5640

Milestone 3: the complete on-device path runs end to end on the ESP32-S3-N16R8
with the OV5640, the detection, observability, alarm, yawn, head-nod counter and
head-down timer logic are unit-tested on the host, the outputs are wired into the
main loop, and the four transports (UDP/MQTT/TCP/HTTP) are implemented behind a
host-tested payload layer. The v4 firmware has run on hardware since 2026-11-23
(`docs/results.md` §7); the v5 48x48 candidate has also run on the same board
on COM9 since 2026-12-05, but only as a single-subject smoke test. Whatever is
still marked *[MEASURE]* below is what the board has not settled yet.

```
OV5640 VGA JPEG (in-sensor, fb_count=3, GRAB_LATEST)
  -> esp_new_jpeg decode to RGB888        camera.cpp
  -> MSR face proposals (160x120)         face_detector.cpp
  -> MNP boxes + 5 keypoints (48x48)      face_detector.cpp
  -> eye crops, 0.604 x IOD               geometry.cpp    [host-tested]
  -> OCEC int8, 32x32 gray -> P(closed)   eye_state.cpp
  -> observability FSM + PERCLOS          drowsiness.cpp  [host-tested]
  -> hold / release / ack -> buzzer, LED  alarm.cpp       [host-tested]
  -> PFLD-68 at 2 Hz -> MAR               landmark.cpp, geometry.cpp [host-tested]
  -> open >= 800 ms -> yawn count         yawn.cpp        [host-tested]
  -> pitch dip+recovery -> nod count      nod.cpp         [host-tested]
  -> snapshot / event / LWT payloads      reporter.cpp    [host-tested]
  -> UDP 5 Hz, MQTT QoS1, TCP, HTTP       net/udp/mqtt/tcp/http
```

The crop rule is measured, not assumed: `side = 1.5 x 0.403 x IOD`, because
`box_side/IOD` over the self-recorded clips has median 0.604 (p10 0.591,
p90 0.646). The earlier 0.44 produced a crop 10 % wider than the model saw
during training.

## Build

`idf.py` only exists inside the ESP-IDF environment shell:

```powershell
cd firmware
cmd /c "C:\Espressif\esp-idf\export.bat && idf.py set-target esp32s3 && idf.py build"
cmd /c "C:\Espressif\esp-idf\export.bat && idf.py -p COM9 flash monitor"
```

On this bench the board's USB-serial (CH343) enumerates as **COM9**; `COM5` is a
com0com virtual pair and flashing there fails with "Write timeout". Check Device
Manager if the number changes.

Result of the current build (**v4 model**): **3.857 MB** image (0x3ada60), 26 % of
the 5 MB OTA slot free. The four models account for ~1.03 MB of that; the
PFLD-68 landmark
model is 832 KB of it, and WiFi + MQTT + HTTP added ~680 KB (which is why
`partitions.csv` grew the OTA slots from 3.75 MB to 5 MB). The held v5 build was
3.886 MB (0x3b4a80) — 29 KB larger, because the 48x48 model is 32 KB bigger.

`firmware/models/` holds the embedded models:

| File | Bytes | Source |
|---|---|---|
| `human_face_detect_msr_s8_v1.espdl` | 61,168 | espressif/esp-dl, `models/human_face_detect/models/s3/` |
| `human_face_detect_mnp_s8_v1.espdl` | 129,968 | same |
| `ocec.espdl` | 54,976 | v4, 32x32 int8 (`data/models/v4/`, byte-identical: sha256 `3125fff3…`) |
| `pfld68.espdl` | 831,808 | `reference/prev-project/model/pfld68.espdl` (self-trained PFLD-68, iBUG mapping) |

`ocec.espdl` is **v4 at 32x32**. The v5 candidate (`r48`, 48x48, 86,976 B) is
held locally in `data/models/v5_candidate/` (not committed) and is *not* embedded: the FL3D
target-domain test favours v4 at 0.50 (`data/audit/fl3d/README.md`), and the
v5 image that was briefly flashed is preserved in
`backup/firmware-v5-20261205-2132/`. `firmware/prebuilt/drowsiness.bin` was
checked to contain the v4 blob and not the v5 one. The host checks pass, and
the v4 image was flashed to the ESP32-S3 on COM9. A
single-subject smoke test separated open-eye `p` 0.000-0.080 from closed-eye
0.953-0.999; a 5 s closure produced MICROSLEEP at 2,181 ms. Main stack is
16,384 B with 5,132 B free. This is not production validation.

The MSR/MNP postprocessors are instantiated directly with the same parameter
lists as espressif's `human_face_detect.cpp` (anchors, `top_k=10`, thresholds).
The `HumanFaceDetect` wrapper is not used: it needs one packed multi-model
`.espdl` plus its own Kconfig.

The tensor names the postprocessors look up were verified against the binaries
(they are flatbuffers, so the names are plain strings):

| File | Graph | Outputs found |
|---|---|---|
| MSR | `torch-jit-export` | `score0`, `box0`, `score1`, `box1` (+ unused `landmark0/1`) |
| MNP | `torch-jit-export` | `score`, `box`, `landmark` |
| OCEC | `main_graph` | `logit` |

Each file holds exactly one graph, which is what makes the two-argument
`dl::Model(addr, MODEL_LOCATION_IN_FLASH_RODATA)` correct here.

## Alert output (buzzer + LEDs)

All pins live in `main/board_pins.hpp`; nothing else hard-codes one.

| Signal | GPIO | Direction | Wiring |
|---|---|---|---|
| Buzzer | 21 | out | active buzzer through an NPN, or a piezo straight across the pin; active-high |
| Red LED | 47 | out | drowsy / microsleep |
| Green LED | 48 | out | awake |
| Ack button | 14 | in, pull-up | button from the pin to GND |

Why these: the DVP camera owns 4–13 and 15–18, 26–37 are flash and PSRAM on the
N16R8 module, 19/20 are native USB, 43/44 are the UART0 console, and 0/3/45/46
are strapping pins. Change the header if the carrier board disagrees. One
caveat: on many S3 dev boards GPIO 48 drives an on-board WS2812, which needs a
data protocol rather than a level — use an external LED with a series resistor
on whichever pin is actually free.

The behaviour is `alarm.cpp`, host-tested in `test/alarm_test.cpp`:

| Level / stage | Output |
|---|---|
| `INIT`, `AWAKE`, `UNRELIABLE` | silent |
| `DROWSY` | 1 Hz beep, 120 ms on |
| `MICROSLEEP` | continuous tone |
| UNVERIFIED `Prompt` (head-down timer ≥ 10 s) | one 400 ms tone |
| UNVERIFIED `Alarm` (head-down timer ≥ 30 s) | continuous tone |
| any alarm | held for at least 1500 ms, released only after 3000 ms of non-alarming level |
| ack pressed | silent for 10 s, then re-arms on its own if the driver is still drowsy |

Precedence is MICROSLEEP > UNVERIFIED alarm > DROWSY > UNVERIFIED prompt. The
two UNVERIFIED rows come from the head-down timer below, not from a drowsiness
level: an acknowledgement taken while only UNVERIFIED is active does not silence
a real MICROSLEEP/DROWSY that starts inside the ack window.

`UNRELIABLE` never starts or extends an alarm: losing the eyes is not evidence
of drowsiness, which is the requirement that drove the separate observability
state machine. A microsleep inside an episode keeps the episode at the
continuous pattern even after the level drops back to `AWAKE`.

The microsleep gate has two paths. **Ear path:** the lids attested shut by
PFLD (`EAR <= EAR_CLOSED_MAX`, 0.145) floors the crops to 0.90 so a dark or
contradictory crop cannot veto a real closure. Measured on hardware
(`docs/results.md` §7.5.7): a full closure with EAR 0.114 reached `MICROSLEEP`
in 1.95 s.

**Crop path (2026-12-07):** when the EAR does not attest shut — which is the
normal case at the user's posture, where PFLD reads 0.18–0.25 with the lids
closed — the gate admits a frame whose **weaker** eye is at or above
`strong_closed_p` (0.65). The measured open-eyed look-down artifact is one-eyed
(0.10 / 0.82–0.99), while real closures reached 0.72–0.98 on both, so the weak
eye is the discriminator. The monitor then smooths the crop mean with a 400 ms
EMA and alarms after `microsleep_ms` of sustained closure **plus** at least one
frame in the run where both eyes reach 0.80 (the P0-2a occlusion pair was
0.731 / 0.971). The old rule required both eyes ≥ 0.85 on every single frame;
during five recorded real closures that held on only 0–16 % of frames, so the
run reset almost every frame and the alarm never fired upright. See
`docs/results.md` §11.10.

Trade, stated plainly: a sustained both-eyes-closed down-gaze in the shallow
band can now accumulate closure evidence. With PFLD's EAR unusable there, that
and a real closure are not separable frame by frame; the alarm prefers the
false positive to a silent closure.

**Close-range limit (2026-11-27).** The EAR thresholds above were fitted at the
seated distance. At `iod = 140 px` (≈20 cm on this lens) with the head down 30°
and the eyes looking down at a close screen, an *open* eye read
`EAR <= 0.145`: the lid branch floored the crops to 0.90 and the `lids_shut`
pitch limit (35°) admitted the 30.4° frame, so the board raised a false
`MICROSLEEP` while the operator was awake (`docs/results.md` §11.9). The
PERCLOS window also reached 0.94 on the same down-gaze. In the same session, at
the seated `iod 106–123 px`, the nose-mouth dip hid the look-down frames
(`DipHidden`, up to 4 per second), the EAR stayed above 0.145, and the board
stayed silent at coverage ~0.2. A close-range guard was added after that run
(`IOD_MAX_PX = 100`, release at 90): frames above the ceiling become
`TOO_CLOSE` and contribute nothing, so the 20 cm geometry cannot feed PERCLOS
or the microsleep run. The ceiling is host-tested but has not been re-measured
on hardware; the operating point remains the calibrated seating (50–60 cm,
bench IOD ~100), and a real closure outside that range is deliberately not
alarmed. If close-range use is wanted, a new calibration is still future work.

Two things to know before wiring it:

* **Timing is frame-quantised.** `alarm.update()` runs once per processed frame
  (~10 Hz at VGA), so a 120 ms beep is one or two frames wide and the 1 Hz
  period jitters by up to 100 ms. It is correct, just coarse; move the buzzer
  to a timer ISR if that ever matters.
* **The ack button is a bare GPIO, not a debounced driver.** It is sampled for
  a press edge on every iteration — including when the camera stops producing
  frames, where the loop keeps the alarm clock and the button alive — so a few
  ms of contact bounce can look like several presses. A 100 nF capacitor
  across the button is enough.
* An alarm that is sounding when the camera dies keeps sounding (a dead camera
  is not evidence that the driver woke up). The ack button still silences it.

## Head-down / unverifiable timer (UNVERIFIED)

When the head is far enough down that neither the eye crops nor the lids can be
read, no model can answer "are the eyes shut". Time is the only evidence left,
so `unverified.hpp` gives that state its own two-stage verdict, deliberately
apart from DROWSY:

```
Idle  --10 s-->  Prompt  --30 s-->  Alarm
```

| Parameter | Value | Why |
|---|---|---|
| `prompt_ms` | 10 000 | below this a head-down may still be a glance |
| `alarm_ms` | 30 000 | continuous; the driver has been unchecked for half a minute |
| `clear_ms` | 1 000 | an announced episode needs a full second of measured eyes to cancel |
| `face_lost_grace_ms` | 2 000 | a lost face counts as the same episode only this soon after a confirmed dip |

`head_down` fuses two signals — this session's own nose-mouth median and the PnP
pitch (≥ 15°) — so the timer works before the nm ring has filled. Pitch is read
only while fresh (`POSE_STALE_MS = 1500`). Before the prompt a single measured
frame cancels the timer (a brief blind spot is not a sustained one); after the
prompt a full second is required. The state is reset only by evidence — measured
eyes, or a face demonstrably back up — never by the absence of evidence, so a
slump out of frame keeps the timer running.

**What starts an episode is a dip, not the absence of a face.** `enter` needs
`head_down` on this frame, or a lost/unusable face within
`face_lost_grace_ms` (2 s) of a confirmed dip. An empty chair, a covered lens or
a walk-away cannot start it: there is no dip to anchor to. This matters because
the episode clock is computed from timestamps, so if it ever started on "no
face" it would credit every intervening second of an absent driver. Measured
2026-12-08 (`docs/results.md` §7.5.12): a 5 s boot with no face, a 114 s gap
while the camera was physically moved, then a face returning at 120 s — the
stage was still `IDLE` on arrival, because the boot frames never contained a
dip.

The escalation is real, though, and has to be counted as a known limit rather
than a defect: **a genuine sustained head-down with the eyes unreadable and no
face returning does alarm, and nothing cancels it while the chair stays empty.**
In the same 2026-12-08 boot the subject slumped, `dip_confirmed` armed, the
head then fell fully out of frame, and `unv=ALARM` held from 120.0 s to 131.9 s
(42 stored rows) with `obs=FACE_LOST`, `alarm=0` and `sounding_ms=0` (so the
buzzer line, not the drowsiness level, was the output). It cleared only when the
face and eyes came back. That is the
designed precedents: the operator considered a driver who slumped out of sight
to be the exact failure the timer exists for, in the 2026-11-24 review, and
`dip_confirmed` deliberately arms the face-lost grace. Whether a *permanent*
absence (driver left the vehicle) should eventually self-cancel is an open
product decision, not something the current policy does.

It is host-tested in `test/unverified_test.cpp` (55 checks, including the
head-down fusion) and measured on hardware in `docs/results.md` §7.5.5–7.5.6: a
50 s upright session with a 12 s `EYES_HIDDEN` stretch stays at 0, while a real
slump out of frame prompts at 10.06 s, alarms at 30.5 s and clears ~1 s after
the eyes return — the level staying `UNRELIABLE` on every row.

## Yawn (MAR)

Yawns come from the mouth-opening ratio, not a classifier. Measured on the
clips in the device domain, a closed mouth gives MAR 0.04–0.09 and a yawn
0.15–0.58 (PFLD-68, see `docs/results.md` §8). That is enough separation for a
threshold, and there is no usable public mouth dataset to train on anyway.

The definition was cross-checked against the teacher on 1253 device-domain
frames: r = +0.93, and replaying the **shipping rule** (not just a threshold)
finds 7/7 reference openings with 0 extras. What it cannot do is separate a
shallow held-open mouth from a soft yawn, which is why the count is a
secondary cue and does not drive the buzzer.

`landmark.cpp` runs PFLD-68 at 2 Hz (`PFLD_PERIOD_MS = 500`), because it costs
146 MMAC against OCEC's 2.2 MMAC. It is deliberately **off the eye path**: a
frame that runs it takes ~200 ms longer, and the eye signal must not drop below
the rate PERCLOS needs. The crop is the detector box squared up with a 10 %
margin, which is the framing MAR was calibrated with.

`yawn.cpp` is the rule, host-tested in `test/yawn_test.cpp`:

| Parameter | Value | Why |
|---|---|---|
| `mar_enter` / `mar_exit` | 0.20 / 0.12 | measured gap (closed max 0.092, open min 0.172) |
| `min_ms` | 800 | measured yawns last 1.5–2.3 s; a spoken syllable is shorter |
| `refractory_ms` | 2000 | a wobbling mouth must not count one yawn twice |
| `stale_ms` | 1500 | no landmarks → end the episode, credit nothing |
| `window_ms` | 60000 | "repeated yawning" cue (`recent`) |

Two properties that matter more than the numbers:

* **Only observed time counts.** Open time accumulates between *usable*
  landmarks and is capped at one sampling interval per gap, so a 2 s stretch
  where PFLD failed is not credited as 2 s of open mouth.
* **A yawn is a duration, not a peak.** A single open sample is never a yawn;
  a 3 s open mouth is exactly one.

The log carries `mar=`, `yawn=<total>/<in 60 s window>` and `lm=<ms>` per
frame, so the real PFLD cost and real MAR distribution are the first things
visible on hardware.

## Head-nod counter

A nod is a *transient* head-down, not a posture. The same pitch excursion means
two different things by duration: a driver who tips their head forward for
0.5–2 s and snaps back has nodded, while a head held down for seconds is a
posture — which the head-down timer above already covers. A single threshold
cannot tell them apart, so `nod.hpp` defines a nod as a dip-and-recovery whose
duration falls inside a band, off the same 2 Hz PnP pitch the log reports.

| Parameter | Value | Why |
|---|---|---|
| `enter` / `exit` | baseline + 20° / + 10° | measured nod peaks are baseline + 28..+50°; upright never reaches +20° |
| `min_ms` / `max_ms` | 700 / 3 000 | one 2 Hz sample is ~500 ms; a real nod is 1–2 s, a posture > 3 s |
| `refractory_ms` | 1 500 | one nod must not be counted twice |
| `stale_ms` | 1 500 | a dip unobserved for this long is abandoned, not credited |
| baseline | online median of a 64-sample pitch ring | follows the seated pose, not a fixed zero |

It is deliberately **not** wired into the alarm: a nod is counted and reported,
never fed into PERCLOS or `DROWSY`. The 1 Hz status log cannot resolve a 1–2 s
event, so `nod.cpp` also emits one `NODEV` record per completed dip (duration,
peak, baseline, and the decision — `counted`, `too_short`, `too_long`,
`refractory`, `pose_stale`), which is what let the board prove its own counter:
five deliberate fast nods gave `nodc` 0 → 4, the one 3 073 ms dip was excluded,
and `alarm=SILENT` on every row (`docs/results.md` §7.6). The log field
`nodc=<total>/<window>` mirrors the yawn counter.

## Host tests

The modules that decide what the device reports have no ESP-IDF dependency, so
they run on a PC:

```powershell
python -m pip install ziglang    # one-off: bundles clang, needs no MSVC
.\firmware\test\run_tests.ps1
```

**1 438 checks across eleven suites**, 0 failures - `geometry` 202, `observability`
125, `unverified` 55, `eye_quality` 93, `monitor` 92,
`calibration` 44, `alarm` 410, `yawn` 72,
`nod` 62, `pnp` 119, `reporter` 164.

`geometry_test` (202 checks) - keypoint order is not trusted, eye crops are
square and centred, IOD floor, edge clamping, the nod/yaw proxies move in the
right direction, MAR is scale-invariant and rejects a degenerate mouth, and
`square_face_box` stays square through margins and clipping.
`monitor_test` (79 checks) - the cases that matter:

| Scenario | Required result |
|---|---|
| 61 s of open eyes | `AWAKE`, PERCLOS 0 |
| 600 ms closures at 60 % duty | `DROWSY`, no microsleep |
| 1.2 s continuous closure | `MICROSLEEP` |
| 50 s of `FACE_LOST` | `UNRELIABLE`, never `DROWSY` |
| 0.8 s closed / 1.2 s hidden, forever | PERCLOS 1.0 but `UNRELIABLE` |
| 40 s gap then one frame | gap not credited, `UNRELIABLE` |
| both eye crops uninformative | observed time stays 0 |
| one eye uninformative | the other eye decides |

The last four are the "must not become a false alarm when the eyes cannot be
seen" requirement, expressed as tests.

`alarm_test` (410 checks) — every level/chatter case, because the clip replay
measured 13–16 level changes per minute:

| Scenario | Required result |
|---|---|
| `AWAKE` for 10 s | silent, green LED only |
| `DROWSY` then `AWAKE` for 2.5 s | still sounding (release is 3000 ms) |
| 20 alternations of 100 ms drowsy/awake | never silent in between |
| `DROWSY` then `MICROSLEEP` | continuous tone; episode keeps the worst level |
| ack during an episode | silent, but `active()` still true |
| ack, then 11 s of `MICROSLEEP` | re-arms by itself |
| ack while `AWAKE` | ignored |
| 1 Hz slow beep | on for 120 ms of every 1000 ms, checked phase by phase |
| unverified `Prompt` | one 400 ms tone on the Idle→Prompt edge, then silent |
| unverified `Alarm` | continuous tone while the level is still `AWAKE` |
| ack while only UNVERIFIED, then `MICROSLEEP` starts | the ack does not silence the real alarm |

`yawn_test` (72 checks) — the duration bookkeeping, which is where a naive
implementation goes wrong:

| Scenario | Required result |
|---|---|
| 500 ms of open mouth | not a yawn |
| one open sample | never a yawn (nothing measured yet) |
| 1 s + open, held 4 s | exactly one yawn |
| dip to 0.15 mid-yawn | same yawn, not two |
| dip to 0.10 before 800 ms | episode restarts from 0 |
| re-open 500 ms after a yawn | blocked by the 2 s refractory |
| 2 s without landmarks | episode ends, gap not credited |
| 400 ms of missing landmarks | clock advances by 400 ms, not by call count |
| 3 yawns, then 70 s | `recent` empties, total stays 3 |
| clock wrapping at 2^32 ms | timing still correct |

`reporter_test` (161 checks) — the protocol payload layer, tested on a host
because these are the failures a serial log hides:

| Area | What is pinned down |
|---|---|
| JSON writer | escaping (`"`, `\`, newline, control), nesting, NaN/Inf → `null` |
| writer safety | a too-small buffer is *detected*, and the bytes past `cap` are untouched |
| writer misuse | unclosed object, two roots, key outside an object, `}` closing `[` |
| telemetry | every field present, level/obs as names, MAR as `null` when absent, < 300 B |
| events / LWT | `kind` names, `aux` carries the transition, a quote in `dev` does not break it |
| boot | seq 0 is `boot`; the first frame is a baseline, not a transition |
| pacing | 10 Hz frames → exactly 5 packets/s; the first send is immediate |
| no burst | a 1 s stall → one packet, not five |
| events | alarm on/off not duplicated, a yawn-counter jump is one event |
| ack | forward-only watermark; a stale ack is ignored; new events still work after a full ack |
| overflow | 48 kept, `dropped` counts the rest, `seq` is never renumbered |
| ack tracker | in-order retire, duplicate acks ignored, 16-bit `msg_id` wrap, bounded capacity |

Five suites cover the pieces the tables above do not. `observability_test` (76)
pins the gate chain of `observability.hpp` as a pure function — the *order* of
the gates is the safety property, so it must not be reachable only through the
firmware. `eye_quality_test` (93) covers the crop-quality rejects (dark, flat,
clipped, edge, no-valley, washed). `pnp_test` (110) checks the 6-point head-pose
solver, including the depth ordering that the synthetic projection tests alone
could not catch (`docs/results.md` §8.7). `unverified_test` (55) covers the
head-down timer, including the nm/pitch fusion. `nod_test` (62) covers the
dip-and-recovery counter: the duration band, refractory, staleness and the
per-dip event log — including the "recovered on the sample just past `max_ms`"
case that hardware exposed as a mislabel (it is a posture, `too_long`, not a
short dip).

## Protocols

`reporter.cpp` decides **what** is sent and **when**, `json_writer.cpp` builds
it, and a transport only decides **how**. The full wire spec is
`docs/protocol.md`; this is the summary.

```
{"v":1,"dev":"esp32-a1b2c3","boot":2801847,"seq":42,"t":12345,
 "st":"DROWSY","obs":"OBSERVABLE","pcl":0.213,"cov":0.97,"iod":61.5,
 "pl":0.912,"pr":0.104,"mar":0.456,"yw":3,"yw60":2,"alm":true,
 "snd":1500,"nod":0.625,"yaw":0.031}
```

| Channel | Role |
|---|---|
| UDP 5 Hz | telemetry, lossy by design; the next sample is 200 ms away |
| MQTT QoS1 | events + LWT on `<dev>/event`, `<dev>/status` |
| TCP | 1 Hz snapshot + server-driven backfill (`B <seq>` / `A <seq>`) |
| HTTP | `/` status page, `/api/status`, `POST /api/ack`, `/snapshot` (plain JPEG), `/frame` (JPEG + 360-byte geometry for the desktop Camera tab), `/stream` (MJPEG, one client) |

Four rules that come from failure modes, not taste:

* **No catch-up burst.** A 300 ms frame sends one packet, not two. A burst
  would hit the server at exactly the moment the device was struggling.
* **Events are never renumbered.** A 48-entry ring holds unacknowledged events;
  on overflow the oldest is dropped and `dropped()` counts it, so a gap in
  `seq` is visible instead of a complete-looking log with a hole.
* **An event leaves the ring on `PUBACK`, not on `publish()`.** The MQTT task
  records an atomic watermark and the main loop applies it one frame later, so
  `Reporter` still has exactly one writer.
* **`obs` travels with every PERCLOS value.** A PERCLOS computed under
  `EYES_HIDDEN` is not comparable and the server must be able to drop it.

`reporter.begin()` emits the `boot` event before the first frame, so "alive but
blind" (camera dead, device up) is distinguishable from "never powered on".

## Network configuration

Everything is Kconfig (`main/Kconfig.projbuild`), so no credential is in a
committed file:

```
idf.py menuconfig   ->  Drowsiness device  ->  WiFi (station) / Server
```

| Option | Default |
|---|---|
| `DROWSY_WIFI_SSID` / `PASSWORD` | empty = **fully offline** |
| `DROWSY_SERVER_HOST` | `192.168.1.100` |
| `DROWSY_UDP_PORT` / `MQTT_PORT` / `TCP_PORT` | 5000 / 1883 / 5001 |
| `DROWSY_HTTP_PORT` | 80 |

An empty SSID is a supported mode: the banner says so, nothing blocks at boot,
and detection + alarm keep working. The station starts before the camera so it
is associated by the time the first packet is due, but no code on the frame
path waits for it.

Payloads are always logged, so the format is visible with no server:
`udp> {...}` at 5 Hz, `mqtt> {...}` once per event while disconnected, and the
5 s summary carries `net=`, `tx=sent/failed`, `mqtt=published/acked`,
`pending=` and `dropped=`.

## INT8 contract (checked, not assumed)

From `data/models/v4/ocec.info`, for the shipped model:

```
%input[INT8, 1x32x32x1], exponents: [1]      -> scale 2.0, zero_point 0
%logit  INT8, 1x1,       exponents: [-4]     -> scale 0.0625
```

The device feeds `int8 = round(pixel / 2^exponent)`. The input exponent is +1,
so one int8 step is two grey levels. Nothing is hard-coded:
`ImagePreprocessor(model, mean=0, std=1)` computes
the scale from the tensor's own exponent, and `predict_logit` multiplies the
int8 output by `2^get_exponent()`. The identity mean/std is what lets the
graph's 1x1 head own the normalisation. Folding it into the 3x3 conv instead
was measured to skew logits by up to 3.1 (border taps), hence the 1x1 head and
the 6.2e-6 fold error reported by `fold_export.py --selftest`.

## Not verified yet - needs the camera

| Item | How it will be settled |
|---|---|
| JPEG decode + MSR + MNP + OCEC latency | per-frame log line (`dec=`, `det=`, `eye=`) |
| achieved fps at VGA | 5 s summary line |
| IOD at 50-60 cm with a 68 degree lens | `iod=` field; target >= 55 px |
| MSR/MNP detection rate on a real face | `face=yes/no` per frame |
| MNP eye keypoints really sit at the eye centres | if not, `eye_w = 0.403 x IOD` (measured from MediaPipe corners) needs a second correction; visible as crops off-centre on the eye |
| `set_vflip(1)` correct for this module | face found at all (upside-down face is never detected) |
| nod counter false-positive rate under real driving motion | needs a realistic driving clip; the counter is verified only against deliberate fast nods, and is reported, never an alarm input |
| buzzer / LED / ack pins on the real board | `alert pins: ...` line at boot; change `board_pins.hpp` if the carrier differs |
| beep audibility over engine/road noise | piezo vs active buzzer is a hardware decision, not a firmware one |
| PFLD-68 inference time and its effect on fps | `lm=` per frame and the 5 s fps line; if a 200 ms stall hurts, move it to a worker task |
| real MAR distribution / the 0.20 threshold on this lens | `mar=` per frame over a recorded session |
| mouth crop framing from real MNP boxes | `data/raw/self/mar_pfld_check.jpg` is the host equivalent; on device, watch for a consistently off-centre mouth |
| WiFi association and the reconnect backoff | `net: online: ip=...` at boot, then `net=` in the 5 s summary |
| UDP delivery and rate | `tx=sent/failed` in the summary; a matching row in the server |
| MQTT QoS1 ack path | `mqtt=published/acked` must converge; `pending=` must not grow |
| TCP backfill after an outage | restart the broker/server mid-session, check `backfill finished: N events` and `dropped=` |
| HTTP status page | `http://<ip>/` and `POST /api/ack` silencing a sounding alarm |

## Next

1. Router/camera on the bench: flash and check the items in the table above,
   starting with `MSR input 120x160x3`, `ocec input 32x32x1 exp=1`, `iod=` and
   `net=`. The server is ready for it (`server/`, `python -m drowsy.selftest`).
2. OTA over `/api/ota`, `/api/snapshot` + MJPEG, and the SD ring buffer on the
   device. Then a MySQL/SQL Server instance to run what `drowsy.etl` writes.
3. Calibration pass on the real camera: set `microsleep_ms` from measured
   distributions instead of the literature defaults (`perclos_enter = 0.15` is
   already checked against the clips, and the nod band is now measured, see
   `docs/results.md` §5 and §7.6).
4. Yawn is done (§8 of `docs/results.md`). The open question is only whether
   200 ms of PFLD at 2 Hz costs too much of the frame budget on the real
   board; if it does, it moves to a worker task and the main loop keeps the
   last MAR.
5. Latency: the measured 1.2–1.9 s at the working posture is policy-bound, not
   model-bound (§11.11). The safe order if it is picked up again: identify the
   ~175 ms/frame loop tail, skip face detection while a face is tracked, make
   `image_stats` conditional, and only then revisit `closure_ema_tau_ms` 400 →
   250 and `microsleep_ms` 1000 → 800. Lowering `microsleep_ms` on its own was
   tried and rejected — at 3 fps the EMA tail alone reached the threshold.
6. Model: further gains need a small, consented target-domain labelled set.
   More sweeps over the same public data have not produced one (see
   `docs/model_experiments.md`); the 48x48 v5 candidate loses to v4 on the FL3D
   target-domain test, which is why v4 is what is embedded.
7. A permanent absence has no self-cancel in the head-down timer (§7.5.12).
   If the product needs "driver left the vehicle" to expire, that is a new
   policy decision, not a bug fix.
