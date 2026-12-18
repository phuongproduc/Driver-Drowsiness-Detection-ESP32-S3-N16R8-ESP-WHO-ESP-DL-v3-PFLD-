# Drowsiness detection — ESP32-S3-N16R8

On-device driver drowsiness detection: face → eye state + yawn + head pose →
PERCLOS → local alert. Offline by design. Head-nod is counted from a dip-and-
recovery rule, reported only, never an alarm input.

Status: **data pipeline + model + firmware + server, now running on the
ESP32-S3-N16R8 + OV5640**. ESP-IDF v5.3.5 is installed; `firmware/` builds a
3.857 MB image with 26 % of the 5 MB OTA slot free, embedding **v4** (32x32) as
`firmware/models/ocec.espdl`. The 48x48 v5 candidate was built and briefly
flashed on 2026-12-05, then held back: on the FL3D target-domain test v4 wins at
0.50, so the source is reverted to v4 and only the final v4 model is committed
under `data/models/v4/` (the v5 checkpoint stays local-only). The detection path
(eye-state
model → observability → PERCLOS → level → held alarm, plus PFLD-68 MAR → yawn
count and a 6-point PnP head pitch) has been validated over four self-recorded
clips, replayed on the host, and exercised on the board in three separate
hardware runs: eyes open (no alarm), both eyes closed (microsleep at 1.2 s,
release, no re-arm), and a real yawn (counted once, no alarm). See
[`docs/results.md`](docs/results.md) §7. On 2026-11-24 the P0 safety suite was
added — eyes open for ten minutes, a covered lens, a turned head, an open-eye
look-down, a head-down timer, repeated closure cycles, and three yawns — none of
which turned "cannot see the eyes" into an alarm, and the yawns stayed silent.
Glasses were safe either way but only stayed readable under direct light, and
detection held to about 1.25 m before the eye box fell below the pixel budget
(§7.5). On the same day the head-nod counter was instrumented per dip and
verified on the board: five deliberate fast nods counted 4/4 sub-3 s dips, the
one 3 073 ms dip correctly excluded, `alarm=SILENT` throughout (§7.6).

All four transports are implemented on top of a host-tested payload layer —
UDP at 5 Hz, MQTT QoS1 events with a last-will, a TCP snapshot stream with a
server-driven resumable backfill, and a local HTTP status page. On 2026-11-25
they ran from the board over a 2.4 GHz hotspot: 5 056 UDP rows, 1 547 TCP
snapshots, 1 133 MQTT events, and HTTP 200 for `/api/status` and `/api/ack`
(§11.3). Wire spec: [`docs/protocol.md`](docs/protocol.md). The alarm is local
and never depends on any of it.

The receiving end now exists: `server/` ingests UDP, MQTT and TCP into one
schema (SQLite for a zero-install run, SQL Server on this machine, the same
statements on MySQL), answers the backfill protocol, serves a read-only HTTP
API, and exports 5 s buckets to SQL Server. It has been exercised end to end
against a fake device that speaks the firmware's exact wire format
(`server/drowsy/fake_device.py`) over a real Mosquitto broker and a real SQL
Server database: 165 telemetry rows (UDP + MQTT snapshots), 6 events with 6
PUBACKs, 6 duplicate replays deduped, a last will delivered after the publisher
was killed, and the 5 s export applied twice with no duplicates.

At the bench that Python server now has a native alternative: `desktop/` is a
WinForms .NET Framework 4.6.2 app that *is* the ingest — it binds UDP 5000 and
TCP 5001, subscribes to MQTT, polls the device's `/api/status`, answers `B`/`A`
from the SQLite watermark, and shows the channels on colour-coded status cards
plus a large live-state banner. It builds with the MSBuild 18 already on the
machine (no SDK, no NuGet), its host suite is 301 checks, its loopback
self-test moves real UDP/TCP bytes and passes 22 checks, and a real Mosquitto on
loopback delivers all five MQTT messages for 13 more checks. It is SQLite-only;
SQL Server, MySQL and the ETL stay in `server/`.
See [`desktop/README.md`](desktop/README.md).

**Where the numbers are: [`docs/results.md`](docs/results.md).** Short version:
balanced accuracy 0.948 on the 4-subject MRL test split; a subject-grouped
5-fold CV over all 37 MRL subjects gives **0.946 pooled**, but only
**0.927 per-subject mean** with a **0.728 worst subject**, so the pooled number
is not a per-driver guarantee. A per-driver calibration audit on those
out-of-fold scores passes the safety gates on **5 of 35 evaluable subjects**
(2-7 across 50 seed splits); the 5 pp gain floor requires a demonstrated
benefit and rejects small or no-op changes. On average calibration adds
**+6.5 pp** balanced accuracy on passing subjects and **+0.9 pp** across all
evaluable subjects.
Only **8 of 35** subjects ever pass, only **1** passes every split, and just
**one of 232 passing subject-splits** worsened, so the gate is now a strong
filter rather than a no-harm guarantee. The other 30 fall back to
`UNRELIABLE` rather than a guessed threshold. The held-out
visible-light clip is 0.983, and
there is no unexplained microsleep episode in any of the four replays (two
bare-faced, two with glasses). A separate visible-light RT-BENE test (4
subjects, zero-shot) is **0.840** balanced; the subject spread is in
[`docs/results.md`](docs/results.md) §3.1 and the CV is in §3.2.

A public stationary-vehicle Raspberry Pi 5 dataset (47 sessions, 33,430 eye
patches, 0–615 lux) is the closest external target-domain proxy found so far:
zero-shot **0.853** balanced / **0.928** AUC, but per-session mean 0.839 and a
57.4 % worst session. It has **no participant IDs**, so it is session- not
subject-disjoint; calibration passes only **1 of 47** sessions. That is a
target-proxy audit, not a 32-subject claim. Source and caveats:
[`docs/target_domain_sources.md`](docs/target_domain_sources.md); full result:
[`docs/results.md`](docs/results.md) §3.3.

A CEW image-level stress test (2,423 subjects, 4,846 web eye patches) gives
**0.872** balanced / **0.955** AUC, but the best sweep point moves to 0.20 and
the luma correlation is +0.332. It is test-only; neither 0.20 nor any global
threshold is copied into firmware. See §3.4.

Eyeblink8 adds continuous home video (8 videos, 4 individuals): **0.878**
balanced / **0.979** AUC, closed recall 77.67 % at 0.50, best point 0.15.
Per-folder range is 75.19–93.07 %, and only 1/8 folders passes the calibration
gate. It is not a subject-generalisation claim; the archive has no participant
IDs. See §3.5.

Lab environment note: the current `.venv-ppq` is Python 3.11 and includes
MediaPipe for the label/teacher path. If it is missing, install the pinned
version before running `tools.label.*`:

```powershell
.\.venv-ppq\Scripts\python.exe -m pip install mediapipe==1.2.3
```

`tools.label.selftest` now passes in this environment; it is the check that
catches a missing or broken MediaPipe install.

How the pieces connect — one frame, the alarm, the ring, the backfill, the
schema, and the timing budget — is [`docs/architecture.md`](docs/architecture.md).
Consent, retention and the network posture are
[`docs/ethics.md`](docs/ethics.md).

## What actually runs today

| Step | Command | State |
|---|---|---|
| Labelling pipeline self-test | `python -m tools.label.selftest` | passes |
| Probe a clip in both domains | `python -m tools.label.probe data/raw/self` | done, `data/raw/self/probe.json` (4 clips) |
| Build eye-crop dataset from video | `python -m tools.label.make_dataset --input <video>` | done: 3 433 patches from 2 clips |
| Glasses clips (measurement only) | `python -m tools.label.make_dataset --input data/raw/self/face_glass_1.mp4 --glasses 1` | done: 3 410 patches, eval-only manifests |
| Import MRL eye dataset | `python -m tools.data.mrl` | done, 84 898 patches |
| Import RT-BENE eye dataset | `python -m tools.data.rtbene` | done: visible-light cross-domain manifest |
| Import RPi5 target proxy | `.venv-ppq\Scripts\python.exe -m tools.data.rpi_drowsy --zip data/raw/rpi_drowsy/other_testing.zip` | done: 33,430 patches / 47 sessions; session-disjoint only |
| RPi5 target-proxy report | `.venv-ppq\Scripts\python.exe -m tools.adapt.rpi_report` | done: 0.853 pooled, 0.839 per-session, 0.574 worst (§3.3) |
| RPi5 calibration audit | `.venv-ppq\Scripts\python.exe -m tools.adapt.run_lab --section rpi` | done: 1/47 valid, policy +0.03 pp |
| Import CEW eye patches | `.venv-ppq\Scripts\python.exe -m tools.data.cew --raw data/raw/cew/dataset_B_Eye_Images` | done: 4,846 patches, 2,423 subjects; test only |
| CEW external eval | `.venv-ppq\Scripts\python.exe -m tools.deploy.eval_domain --manifests data/manifests/cew.csv --data-root data --sweep` | done: 0.872 balanced, 0.955 AUC, best threshold 0.20 (§3.4) |
| Import Eyeblink8 | `.venv-ppq\Scripts\python.exe -m tools.data.eyeblink8 --raw data/raw/eyeblink8/eyeblink8` | done: 28,378 patches, 8 folders; test only |
| Eyeblink8 external eval | `.venv-ppq\Scripts\python.exe -m tools.deploy.eval_domain --manifests data/manifests/eyeblink8.csv --data-root data --sweep` | done: 0.878 balanced, 0.979 AUC, best threshold 0.15 (§3.5) |
| Eyeblink8 calibration audit | `.venv-ppq\Scripts\python.exe -m tools.adapt.run_lab --section eyeblink8` | done: 1/8 valid, 0.50 stays (§3.5) |
| Dataset audit + contact sheet | `python -m tools.label.audit_dataset` | done |
| Train / fine-tune OCEC | `python -m tools.train.train_ocec --init ... --repeat 1 4` | done: MRL 0.9478, held-out clip 0.9826 |
| Subject-grouped 5-fold CV | `python -m tools.train.grouped_cv` | done: 37 subjects / 84 898 OOF patches, 0.9457 pooled, 0.9273 mean, 0.7282 worst (results §3.2) |
| CV per-driver calibration audit | `python -m tools.adapt.cv_calibration` | done: 5/35 pass the gates in the seed-0 split; 50-seed policy gain +0.9 pp, 30 fall back (results §3.2) |
| Trainer self-test | `python -m tools.train.selftest` | passes |
| Cross-domain evaluation | `python -m tools.deploy.eval_domain --sweep` | done: gap 0.9478 → 0.9826 after fine-tune |
| End-to-end replay of a clip | `python -m tools.deploy.replay_clip --manifests ...` | done: 4 clips, 0 unexplained microsleep |
| Glasses replay + confidence split | `python -m tools.deploy.replay_clip --manifests data/manifests/face_glass_*.csv` | done: 12/12 closures, 1.8 % / 0.0 % confidently-open closed eyes |
| Fold BN + input norm for int8 | `python -m tools.deploy.fold_export --selftest` | passes, max dlogit 6.2e-6 |
| Quantise to `.espdl` | `.venv-ppq\Scripts\python.exe -m tools.deploy.quantize_ocec` | done: v4 54,976 B (32x32, embedded); v5 candidate 86,976 B (48x48, held) |
| int8 vs fp32 | `python -m tools.deploy.eval_int8` | done, −0.6 pp balanced acc worst case |
| Measure mouth openness / yawns | `python -m tools.label.mouth_probe data/raw/self` | done: 5 wide yawns (MAR 0.42–0.61), 2 shallower 2 s openings |
| Validate PFLD MAR vs teacher | `python -m tools.deploy.validate_mar --clips data/raw/self` | done: r = +0.93; shipping rule 7/7, 0 unmatched |
| Yawn rule self-test | `python -m tools.deploy.yawn_rule` | passes (mirror of `yawn.cpp`) |
| Measure 2D nod proxies | `python -m tools.label.nod_probe data/raw/self` | done: AUC 1.000 for a sustained 15° head-down; a yawn pushes them the other way |
| Prove which MediaPipe axis is pitch | `python -m tools.deploy.mp_axis_sign` | done: `atan2(R[2][1], R[2][2])` — the earlier label was yaw |
| Measure nod separation | `python -m tools.label.nod_proxy_separation` | done: 0 % mouth-open frames on the nod side |
| Validate 6-point PnP pitch | `dump_landmarks.py` + `pnp_real_check.cpp` | done: r = +0.92, slope 0.99, MAE 1.7° vs the teacher |
| Protocol payload tests | — (part of host tests) | 161 checks: JSON, pacing, event ring, ack tracker |
| Firmware build | `cd firmware` then `idf.py build` | builds: 3.857 MB, 26 % of a 5 MB OTA slot free (v4 32x32 embedded) |
| Firmware host tests | `.\firmware\test\run_tests.ps1` | 1 438 checks pass across 11 suites (geometry, observability, unverified, eye_quality, monitor, calibration, alarm, yawn, nod, pnp, reporter) |
| Re-arm regression | `test_no_rearm_while_awake_after_recovery` | passes; hardware stayed `SILENT` for 55 s after reopening |
| Device ↔ server protocol | [`docs/protocol.md`](docs/protocol.md) | spec + server-side implementation; board ran UDP/TCP/MQTT/HTTP on 2026-11-25 (§11.3) |
| Server self-test | `cd server` then `python -m drowsy.selftest` | 335 checks pass with SQL Server, 233 with SQLite only (wire, store, backfill, framing, MQTT, HTTP, ETL) |
| Server + broker + SQL Server, live | `python -m drowsy.main --db "sqlserver:database=drowsy" --mqtt-port 1194` + `python -m drowsy.fake_device --mqtt-host 127.0.0.1 --mqtt-port 1194` | done: 165 rows (137 UDP + 28 MQTT), 6 events / 6 PUBACK, 6 duplicates deduped, 6 acks, LWT delivered |
| SQL Server export | `python -m drowsy.etl --db "sqlserver:database=drowsy" --dsn ...` | done: 8 buckets / 8 events / 2 sessions, applied twice with no duplicates |
| Desktop app (replaces the server at the bench) | `.\desktop\run.ps1` | builds; UDP/TCP/MQTT ingest + `/api/status`/`/api/ack` + SQLite; colour-coded channel cards and live-state banner |
| Desktop host tests | `.\desktop\test.ps1` | 301 checks pass (JSON, wire, store, session, MQTT codec, TCP framing, scan, camera, overlay, jpeg/avi, config, maintenance) |
| Desktop loopback self-test | `.\desktop\selftest.ps1` | 22 checks pass: real UDP/TCP, `B`/`A`, dedupe, forced ack, one session, stop-with-live-client |
| Desktop MQTT broker test | `.\desktop\broker-test.ps1` | 13 checks pass against real Mosquitto: telemetry, QoS1 event + duplicate, LWT, reject |
| Firmware on hardware | `idf.py flash monitor` | v4: eyes open, both closed, yawn tested separately on ESP32-S3 + OV5640 (results §7.4); P0 safety suite incl. repeated closure cycles on 2026-11-24 (§7.5); head-nod counter instrumented and verified (§7.6). The v5 48x48 build is not flashed. |
| Safety standard baseline | [`docs/safety_conformance.md`](docs/safety_conformance.md) | EU 2021/1341 (DDAW) + Euro NCAP 2026 Driver Monitoring: clauses quoted, measured gap per requirement. **Not conformant**; the binding constraint is evidence volume, not model quality |

## Why the pipeline looks like this

The single most expensive mistake in this kind of project is training on input
that the hardware cannot produce. A phone records 1080p; the ESP32 sees
640×480 JPEG at ~20 fps, where an eye is ~24 px wide. So the teacher
(MediaPipe) runs on the *degraded* frame — downscale to VGA, JPEG round-trip,
then crop. Never crop at 1080p and resize.

The second is reporting a number that means nothing. There is exactly one
subject available for self-recorded data, so self-recorded frames are used for
**calibration only**, never for a generalisation claim, and all splits are
subject-disjoint.

## Model

- Input: `1 × 32 × 32` grayscale (IR-upgrade invariant — the same graph works
  when the camera becomes NIR, no retraining of the input path).
- Output: **one logit** = P(closed). Not two softmax classes, because the
  device must distinguish "confidently open" from "I cannot see this eye".
  `|p − 0.5|` is the observability signal that gates the EYES_HIDDEN state.
- ~43k parameters, ~1.1 MMAC.
- Label smoothing (ε = 0.02) is deliberate: without it logits saturate and
  `|p − 0.5|` stops carrying information.
- Trained on MRL (IR, 37 subjects) and fine-tuned with one visible-light clip
  oversampled 4×. Before the fine-tune the model ranked visible-light eyes well
  (AUC 0.987) but decided at a biased operating point (closed recall 0.65); the
  fine-tune fixed the operating point without touching MRL accuracy. One
  threshold (0.50) is then near-optimal in both domains, which is why the
  firmware keeps `closed_p = 0.50`.
- Crop framing is anchored to the data: `side = 0.604 × IOD`, measured as
  `box_side/IOD` median over the clips, not assumed.

## Yawn

A yawn is geometric, so it needs no model: `MAR = |p62 − p66| / |p48 − p54|`
on iBUG-68 landmarks (inner-lip opening over mouth width), open for ≥ 800 ms.
Measured in the device domain, a closed mouth is 0.04–0.09 and a yawn
0.15–0.58, so the threshold is read off the gap rather than chosen. The
landmarks come from PFLD-68 at 2 Hz — 146 MMAC against the eye model's 2.2, so
it runs off the eye hot path. It is validated against MediaPipe on real frames
(r = +0.93, 7/7 episodes), not transferred from a textbook. Details in
[`docs/results.md`](docs/results.md) §8.

## Head pose

`nod` is a real rotation, not a 2D ratio: a 6-point PnP over iBUG 30/8/36/45/48/54
with a generic face model, a pinhole camera from the module's 68° FOV, and a
damped Gauss–Newton started from R = I — no OpenCV, no per-unit calibration, no
extra model. It runs on the same 2 Hz PFLD landmarks as the yawn rule. Measured
on 561 real frames (device domain, own PFLD landmarks): **r = +0.92, slope 0.99,
MAE 1.7°** against MediaPipe, 89 % of frames clearing the reprojection gate. The
scale is also checked against rotations applied by construction: from −10° to
+15° the recovered change is within 0.5° of the applied angle.

The interesting part of that sentence is the slope of 0.99 — the angle is not
stretched by the generic model. Getting there found a real bug: the model's depth
column had the wrong sign, which made the fit land on a mirrored pose on real
frames (r = −0.93, MAE 8.4°) while the synthetic tests passed, because they
project the same table they solve against. `pnp_test.cpp` now asserts the depth
ordering itself.

A nod *counter* ships, because the clips contain head-down postures held for
4–6 s while a real nod is the 0.5–2 s dip-and-recovery — duration is what
separates them. The rule enters at baseline + 20°, exits at + 10°, and counts
only a recovery inside 700–3 000 ms (1 500 ms refractory, 1 500 ms staleness, an
online median baseline that follows the seated pose). It is instrumented per dip
and verified on the board: five deliberate fast nods gave `nodc` 0 → 4, the one
3 073 ms dip was excluded as a near-posture, and `alarm=SILENT` on every row. The
pitch itself is reported (telemetry, `/api/status`, console, null when the fit
fails); the count is reported and counted only and is not an alarm input. Details
in [`docs/results.md`](docs/results.md) §7.6 and §8.7.

## Datasets and licences

| Dataset | Use | Licence |
|---|---|---|
| MRL Eye (84,898 IR crops, 37 subjects) | training | research use |
| RT-BENE (228,274 visible eye patches, 16 usable subjects) | zero-shot cross-domain test; fine-tune deferred | CC BY-NC-SA 4.0 — research only |
| Bina Nusantara / RPi5 (47 sessions, 33,430 patches) | zero-shot target proxy; test only | CC BY 4.0 |
| CEW (4,846 web eye patches, 2,423 subjects) | visible-light stress test; test only | research only |
| Eyeblink8 (8 videos, 4 individuals, 28,378 sampled patches) | video stress test; test only | GPL-3.0 |
| Self-recorded phone video (2 clips) | calibration only | mine |
| Self-recorded glasses clips (2 clips, 3 410 patches) | evaluation only — never trained on | mine |
| NTHU-DDD / YawDD | *not used* | non-commercial / no eye-closure labels |

No clips, crops, manifests or dataset downloads under `data/` are committed.
See `docs/datasets.md` and `docs/ethics.md`.

## Layout

```
tools/label/     eye crops, geometry, deployment-domain degradation, probe, audit
tools/data/      public-dataset importers (MRL, RT-BENE, RPi5, CEW, Eyeblink8)
tools/train/     OCEC training / fine-tuning, grouped CV + self-test
tools/deploy/    folding, int8 quantisation, cross-domain eval, clip replay
firmware/        ESP-IDF app: camera, MSR+MNP, OCEC, PFLD/MAR, PERCLOS, alarm, transports, host tests
server/          ingest (UDP/MQTT/TCP), SQLite/MySQL/SQL Server schema, HTTP API, SQL Server export, fake device
desktop/         WinForms .NET 4.6.2 operator app: UDP/TCP/MQTT ingest, SQLite, /api client, colour-coded state UI
docs/            architecture, ethics, datasets, quantisation, results, device↔server protocol, safety conformance
data/            raw downloads, patches, manifests, models (partly git-ignored)
reference/       previous project, read-only reference
```

## Known limitations

- One subject for self-collected data → no person-independent claim possible
  from it. The visible-light numbers are domain/condition transfer, not
  person generalisation. The shipped MRL test split has 4 subjects; the
  all-37 subject-grouped 5-fold CV gives 0.946 pooled but 0.927 mean and a
  0.728 worst subject (`mrl_s0021`), so 0.946 is not a per-driver guarantee.
  Five subjects have too few open/closed patches for a balanced score; one of
  them (`mrl_s0006`) still misses 41.7 % of 1,011 closed patches.
- MRL is IR imagery; visible-light VGA is a different domain. The gap was
  measured (balanced accuracy 0.822 on the held-out clip before fine-tuning)
  and narrowed (0.983 after), but a different face in a different car is still
  unmeasured.
- RT-BENE adds a second, subject-disjoint visible-light dataset with 16 usable
  subjects. It is a cross-domain check, not the target camera: the `noglasses`
  subset has no spectacles, the images are tight 60×36 eye crops, and the
  licence is non-commercial. Its zero-shot numbers are reported separately and
  are not merged into the MRL result.
- RPi5 is the closest public cabin proxy (47 sessions, 33,430 patches), but the
  archive has no participant IDs; it is session-disjoint, not a 32-subject
  result. CEW and Eyeblink8 are further visible-light stress tests: both have
  strong ranking (AUC 0.955/0.979) but a lower best-sweep threshold than 0.50,
  so they are reported test-only and do not change the global threshold. Their
  results are in `docs/results.md` §3.3-3.5.
- Glasses were measured, not assumed: two spectacle-frame clips survive the
  operating point (closed recall 97.9 % / 99.2 %, confidently-open closed eyes
  1.8 % / 0.0 %), so no glasses dataset and no retraining. But the "teacher
  closed" label still comes from MediaPipe's EAR, so this says the eye model
  agrees with the teacher under frames, not that the teacher is right; 60 hand
  labels in `data/raw/self/glass_verify.csv` are the start of that check.
- Head pose is measured, and the nod counter is verified against deliberate
  nods on the board (§7.6), but it is reported and counted only: it is not
  validated against drowsy driving and it does not drive the alarm, which stays
  eyes-only.
- Two alarm-path items are still unverified on hardware: the BOOT-button ACK
  was skipped at the owner's request, and the buzzer's audible output was not
  measured (`snd=` is a logical GPIO duration; the bench had no buzzer). The
  HTTP `POST /api/ack` path *is* verified: it cleared a live `MICROSLEEP` alarm
  (`alarm=false`, `sounding_ms=0`).
- The head-down timer (UNVERIFIED) cannot start from "no face": it needs a dip
  within the last 2 s. An empty chair, a covered lens or a moved camera stays
  silent (§7.5.12). The open case is the other direction — a driver who slumps
  out of frame and then leaves keeps the episode running, because that slump is
  the hazard the timer exists for; a permanent absence has no self-cancel yet.
  This was first reported backwards on 2026-12-08 and is corrected in §7.5.12.
- Backlight, in-vehicle framing and night/IR are still unmeasured, so realistic
  IOD/pose distributions and the `EYES_HIDDEN` path remain clip-derived only.
- NTHU-DDD still needs a signed licence/email; YawDD is open but has no
  eye-closure labels. CEW and Eyeblink8 are now downloaded and evaluated
  test-only, not as target-domain or training sets.
- The transports have now run on hardware, but over one 2.4 GHz phone hotspot
  session (channel 11, −44 dBm): UDP 5 056 rows, TCP 1 547 snapshots + 2 events,
  1 133 MQTT events, HTTP 200 for status and ack in the desktop app
  (`docs/results.md` §11.3). Reconnect storms, motion loss and a 24 h soak are
  still unmeasured, and frame rate stayed at the dark-light operating point
  (~3.5 fps, §7.3).
- The server's MySQL backend is unexecuted: no MySQL and no `pymysql` here.
  SQLite and SQL Server run the identical statements, and `drowsy.etl` applied
  its generated T-SQL to a real SQL Server twice.
- MQTT has now published from the device to a real Mosquitto broker and into
  the desktop app (1 133 events, QoS1 + PUBACK + last will), but only on
  loopback with `allow_anonymous true`: no TLS, no credentials, no second
  broker.
- The desktop app is verified by host tests, a 22-check loopback self-test and a
  13-check real-Mosquitto run, and has received all four channels from the
  board. It is SQLite-only, with no ETL, no SQL Server/MySQL and no read-only
  HTTP API; those remain in `server/`.
