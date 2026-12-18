# Desktop operator app — ingest + UI

A WinForms application that **replaces the Python server at the bench**: this
window owns the four device channels, writes every row to SQLite, shows the
live state, and (on the Camera tab) the device's own camera preview. It is
.NET Framework 4.6.2, built with the MSBuild 18 that is already installed — no
.NET SDK, no NuGet, no Internet.

The Python `server/` is still the reference for SQL Server/MySQL and the 5 s
ETL export; this app is SQLite-only. Run one or the other, never both: they
would collide on UDP 5000 and TCP 5001.

## Run

```powershell
.\desktop\build.ps1      # core, tests, app, selftest -> Release
.\desktop\run.ps1        # build, then start app\bin\Drowsy.exe
.\desktop\test.ps1       # host tests (no sockets, no broker)
.\desktop\selftest.ps1   # loopback UDP/TCP end-to-end (ports 15000/15001)
.\desktop\broker-test.ps1  # real Mosquitto on 127.0.0.1:11883 (MQTT only)
```

`run.ps1` starts the window with all three receivers enabled: UDP 5000,
TCP 5001, MQTT `127.0.0.1:1194` (the field is editable; 1194 is the project
broker). The **Start monitoring** button binds them;
**Stop monitoring** releases the ports. The device HTTP port (default 80) is
used by the *Device HTTP* tab to `GET /api/status` and `POST /api/ack`, and by
the *Camera* tab to `GET /frame`.

Only one window runs per session: starting a second copy raises the first and
exits, instead of failing to bind 5000/5001.

## Test mode (Bản 1 + 2 + 3)

Start monitoring first, then press **Test mode**. The test window shares the
running `IngestService`; it never opens a second UDP/TCP listener. It speaks
the offline Vietnamese cue pack, records telemetry and a pass/fail result
(Bản 1), records JPEG frames + MJPEG AVI + `report.html` (Bản 2), and can run
the whole scenario queue sequentially and write a comparison report (Bản 3).
Pick the device in the test window's device combo, pick one of the four
scripted scenarios, confirm the live precheck, then press **Bắt đầu đo** or
**Chạy tất cả**.

| scenario | what it exercises |
|---|---|
| `glasses-50cm-open` | 30 s awake at 50 cm; no alarm, bounded PERCLOS |
| `glasses-50cm-closure` / `bare-50cm-closure` | 10 s awake, 5 s closure, 15 s awake; MICROSLEEP + alarm, alarm releases |
| `glasses-20cm-too-close` | 20 cm close guard; `TOO_CLOSE`, PERCLOS 0, no alarm |

The precheck checks `OBS` first, so a missing face is never reported as "move
closer", and it also rejects stale telemetry and an alarm that is still
sounding. It does not gate on inter-ocular distance: distance is measured and
reported, but the operator is not told "move closer/farther" by a px threshold
that was measured to vary 84-107 px at 50 cm and 110-144 px at 20 cm. In batch
mode it waits for the correct position before every scenario; the **Lặp**
selector repeats the queue 1–5 times.

A single run writes at the project root:

```
output/test-<scenario-id>-<yyyyMMdd-HHmmss>/
  telemetry.csv    every test-device row in the run
  events.csv       step marks, alarm transitions and the end reason
  frames.csv       video frame timestamp/size map
  frames/           one JPEG per captured frame
  video.avi        MJPEG AVI of the same frames
  meta.json        scenario, device, start/end, camera, video
  result.json      pass/fail, metrics, reasons, video size
  summary.txt      human-readable result for the report
  report.html      self-contained verdict + PERCLOS chart + frame links
```

Bản 3 writes the batch under `output/batch-<yyyyMMdd-HHmmss>/` with each run
in its own `NN-test-...` folder, plus:

```
batch.json       machine-readable comparison
batch.csv        one row per run for Excel
summary.txt      human-readable comparison
report.html      comparison table with a link to every run report
```

A run passes only when the expected observation and state were seen, the alarm
turned on when required (and released within the scenario's limit), PERCLOS/IOD
stay inside the expected ranges, and at least one telemetry row was recorded.
The video is best-effort: a missing camera does not fake a frame count, and the
report says so. The Vietnamese cues are pre-generated `vi-VN-HoaiMyNeural`
PCM WAV files under `cues/vi/`; playback uses `System.Media.SoundPlayer`, so no
runtime TTS, Windows voice, or network is needed.

`DROWSY_TEST_DEVICE` selects a fake UDP device; `DROWSY_TEST_CAMERA` points the
recorder at a fake HTTP camera; `DROWSY_OPEN_TEST=1` and
`DROWSY_TEST_AUTO=batch` are developer/automation seams used by the host-side
run. None are needed for normal bench use.

## Where the app keeps its state

Everything lives in the user profile, never in the working directory, so
`run.ps1` and a double-click on `app\bin\Drowsy.exe` use the same files:

| path | what |
|---|---|
| `%LOCALAPPDATA%\Drowsy\drowsy.db` | the database (WAL; one file once closed) |
| `%LOCALAPPDATA%\Drowsy\logs\app-YYYY-MM-DD.log` | every line, flushed; 14 days, 8 MB/day roll |
| `%LOCALAPPDATA%\Drowsy\CrashDumps` | WER dumps for this process, no admin needed |
| `%APPDATA%\Drowsy\config.json` | the strip's settings, plus `autostart` |

The first start copies an older working-directory `drowsy.db` into
`%LOCALAPPDATA%\Drowsy` (the newest of the candidates wins; the old file is
left untouched). `DROWSY_DB` overrides the database path;
`DROWSY_RETENTION_DAYS` overrides the retention window (default 7 days;
`0` keeps everything). Telemetry older than the window is deleted hourly in
bounded batches, then the WAL is truncated.

The strip is saved on every start/stop and on close. `autostart` is true when
the ingest was running as the window closed, so the next launch binds the
ports by itself — press **Stop monitoring** once to stop that.

## What the window shows

The top strip is the state an operator needs first, not the raw protocol:

* a dark header with a `RUNNING` / `STOPPED` pill and the start/stop button;
* four channel cards — UDP, TCP, MQTT, device HTTP — each with a coloured dot
  (`receiving`, `connected`, `waiting`, `down`), a live count and the endpoint;
* a large state banner: `AWAKE` (green), `DROWSY` (amber), `MICROSLEEP`
  (red), `UNRELIABLE` (slate), with a four-chip ladder, a plain-language
  reason, the alarm pill, a `HEAD DOWN` pill (raw nod ≥ 15°), and
  PERCLOS / COVER / EYES L / R / NOD / YAW / YAWN / YAWN 60s / OBS. After a 10 s telemetry gap
  the label becomes `LAST STATE`, the numbers become `-`, and the reason says
  the device is offline; a stale row is never shown as a live verdict;
* eight tabs for the raw rows and the camera: Live, Camera, PERCLOS, Events,
  TCP sessions, MQTT, Device HTTP, Protocol log. `state` cells are coloured by
  the same rule in the Live grid.

The look is painted in `app/Theme.cs` (rounded cards, pill, banner) with no
extra package; all sizes are in the .NET 4.6.2 in-box controls.

## Channels

| channel | direction | what it carries |
|---|---|---|
| UDP 5000 | in | 5 Hz telemetry JSON; the source IP is learned here |
| TCP 5001 | in/out | `hello` → `B <seq>`, `S` snapshots, `E` events → `A <seq>`, `backfill_end` forces the held ack |
| MQTT | in | `<dev>/event` (QoS1), `<dev>/status` last will, `<dev>/telemetry` |
| HTTP client | out | `/api/status` poll (1 s when auto) and `/api/ack` — the operator ACK |

Acknowledgement pacing matches the protocol: one `A` per second at most, unless
a `backfill_end` forces it. The watermark is read from SQLite, so reconnecting
resumes from the database, not from process memory.

## Camera

The **Camera** tab shows what the device's detector is seeing, as one response
from `GET /frame`: a 360-byte geometry block followed by the 640×480 JPEG it
describes (~17-22 KB, ~1.3-2.5 fps, ~30-50 KB/s on the LAN). It exists to
answer the question a live verdict cannot: why is the state `UNRELIABLE` with
`coverage 7%`? Usually the lens is covered, the face is back lit, or the camera
is pointed elsewhere, and one glance says which.

`Overlay` (on by default) draws what the pipeline already computed for that
exact frame:

* blue box — the detector's face box;
* cyan dots — the 5 MNP keypoints;
* green/orange boxes — the two eye crops the classifier actually read, orange
  when its closed probability is at or above 0.5;
* white dots — PFLD's 68 landmarks, labelled with their age (`68pt 0.4s`)
  because that model runs at 2 Hz, not per frame;
* red/green/blue tripod — the PnP head axes (X right, Y down, Z away) with
  `p +4° y -2° r +1°` next to the nose. The angles are the `nod` channel; the
  tripod's length is not a measurement (the focal length is approximate).

**Distance and the per-eye values.** `pl`/`pr` in the Live tab and the eye
boxes here are the classifier's closed probability for each crop (image-left /
image-right; `-1` means the crop was not classified). One eye at or above 0.5
is often a blink or a downward glance; the firmware drops frames whose eyes
disagree, and only a sustained both-eye closure feeds the alarm. The values
were calibrated with the face at the seated distance (the firmware README's
50–60 cm target; bench IOD ~87–123 px in the 2026-11-27 sessions). On that
date, at `iod 140 px` (≈20 cm) with the eyes looking down, an open eye's EAR
fell into the shut range and the board raised a **false MICROSLEEP** while the
operator was awake (`../docs/results.md` §11.9). A close-range guard now marks
`iod >= 125 px` as `TOO_CLOSE` (release at 115 px), so that frame cannot feed
PERCLOS or the microsleep run; the operator app shows `CLOSE` and asks to move
back. This is a range limit, not a correction to the classifier, so a real
closure outside the 50-60 cm range is deliberately not alarmed. Keep the face at
the calibrated distance and the camera near eye level, and do not lean into the
lens while looking down. The drawn box is not the cause — over
12 frames its centre was within ~4 px of the 68-point eye contour
horizontally.

The endpoint is the device's IP (learned from UDP/TCP telemetry, the same one
the channel cards show) on the port in the `HTTP` box — displayed in the tab as
`http://<ip>:<port>/frame`. `Live preview` (on by default) starts polling
when three things are true: monitoring is running, the box is ticked, and the
Camera tab is the selected one. Switching away stops the requests; **Stop
monitoring** also stops them. The tab shows frames, bytes per frame, fps,
KB/s and a running frame count, or the reason it has no picture
(`no frame: HTTP 404 Not Found (retrying)`, `timeout after 2500 ms`,
`not a JPEG (text/html, 120 bytes)`).

The geometry and the JPEG arrive in the **same response**, so a point can never
be drawn on a later frame than the pixels. Firmware without `/frame` answers
404; the panel then falls back to `/snapshot` (logging `camera: device has no
/frame endpoint; preview without landmarks`) and the status line says
`no overlay (old firmware)`. A 404 at boot means "no frame yet", not "no
endpoint", so the fallback only switches after `/snapshot` returns a frame.

Why not the device's `/stream` (MJPEG)? Its HTTP server handles one request at
a time, so an open stream stopped `/api/status` (measured: timed out after
4 s, 152 ms once closed). A short frame request leaves the 1 s status poll
and the operator ack working — measured with both running: 25 status calls,
0 errors, 91-493 ms. Details and the numbers are in
[`../docs/results.md`](../docs/results.md) §11.8.

Three consequences worth knowing:

* the picture is a preview, not video: the device's own loop is 3.4 fps and the
  poll adds a request gap, so motion looks like ~1.3-2.5 fps; the 68 points move
  at their own 2 Hz and are labelled with their age;
* the pose is held between landmark frames (the firmware's design), so the
  tripod steps about twice a second. It is only sent when the current frame has
  a face and the solve is at most 1.5 s old, so a lost face leaves the image
  clean instead of leaving a tripod on an empty chair;
* the Camera tab records nothing. The frame is decoded, drawn, and replaced;
  the overlay is painted over the image, not into it, and no image or point is
  written to the database, the log, or disk. Only the opt-in test window's Bản 2
  recorder writes frames, and it does so under an explicit run directory (see
  `docs/ethics.md`).

Frames are fetched on a background thread and decoded on the UI thread; the
newest frame wins, so a busy UI drops frames instead of queueing them. The
worker is stopped with a flag (never a `Join` on the UI thread), which keeps a
tab switch out of the window-notification path.

## Layout

```
core/       JSON, wire validation, SQLite (P/Invoke), session/backfill,
            MQTT 3.1.1 subscriber, TCP framing, UDP/TCP receivers, ingest service,
            camera client, OverlayData (the 360-byte /frame header),
            MjpegAviWriter/JpegInfo (dependency-free MJPEG AVI container)
app/        MainForm: header, channel cards, live banner, eight tabs
            CameraPanel.cs: the Camera tab (preview + geometry overlay)
            Theme.cs: painted Card / Pill / HeroCard (no extra package)
            TestForm.cs / TestRunner.cs / TestScenario.cs / VoiceCues.cs:
              scripted Bản 1–3 test mode, live precheck, CSV/result writers
            CameraRecorder.cs: Bản 2 JPEG frames + MJPEG AVI
            TestReport.cs: Bản 2 report.html + Bản 3 comparison report
            TestBatch.cs: Bản 3 batch.json / batch.csv / summary.txt
            scenarios/*.json: the four scripted bench scenarios
            cues/vi/*.wav: pre-generated Vietnamese cues (24 kHz PCM)
tests/      host tests: json, wire, store, maintenance, config, camera, overlay,
            jpeg/avi, session, mqtt, tcp
selftest/   loopback end-to-end (real sockets, fake device, SQLite assertions)
            and --mqtt mode: the subscriber + a test publisher via a real broker
broker-test.ps1  starts a private Mosquitto and runs the --mqtt mode
```

The SQLite schema is kept column-for-column with `server/schema.sqlite.sql`;
the only additions are `nod`/`yaw`, which the device has carried since the PnP
head pose landed.

## Verified here, and not

Verified on this machine:

* test mode, 2026-12-01, against the loopback `test-dev` sender and a loopback
  `/snapshot` camera: a four-scenario Bản 3 batch passed 4/4 in
  `output/batch-20261201-042500/` (149/125/151/150 rows; PERCLOS max
  0.35/0/0.35/0; the 20 cm run held `TOO_CLOSE`, IOD 150, coverage 0 and no
  alarm; alarm released after 5033/5034 ms in the closure runs). Each run wrote
  `report.html`, `telemetry.csv`, `events.csv`, `result.json`, `summary.txt`,
  77–93 JPEG frames and a `video.avi`; OpenCV decoded every AVI at 640×480,
  ~3.04 fps. All 12 Vietnamese WAV cues are present in `app/bin/cues/vi/`;
  `SoundPlayer` loaded all 12 without a missing-cue or playback exception. The
  cues were regenerated with `vi-VN-HoaiMyNeural`, so this was not an audible
  test of every sentence.
* `test.ps1` - **301 checks, 0 failures** across twelve suites (json, wire,
  store, maintenance, config, camera, overlay, jpeg/avi, scan, session, mqtt,
  tcp).
  The maintenance suite
  covers the log file, the path rules, the legacy-database move, prune
  counts plus the batch limit, and WAL truncation; the config suite covers the
  JSON round trip plus wrong-typed and out-of-range values; the camera suite
  covers URL building and, against a loopback `TcpListener`, a JPEG body, an
  HTML error page, `404`, a server that never answers, and a closed port. The
  overlay suite hand-packs the 360-byte block at the firmware's offsets,
  parses it back through `CameraClient.Frame` (JPEG after the header, flags,
  negative probabilities, landmark age, 404), and checks the letterbox mapping
  for wide, narrow and degenerate window shapes.
* `selftest.ps1` — **22 checks, 0 failures**: a telemetry row is stored from a
  real UDP datagram, `hello` answers `B 0`, events `0`/`1` are acked, a
  duplicate event is stored once (`tcp_events` counts all three wire events,
  `events_new = 2`, `events_duplicate = 1`), `backfill_end` forces the held
  `A 1`, one session ends with `tcp_connected = 1`, and **Stop with a live TCP
  client** closes it, returns without the worker touching a closed SQLite
  handle, and lets the same ports bind again.
* `broker-test.ps1` — **13 checks, 0 failures** against a real Mosquitto on
  loopback: the subscriber receives telemetry, a QoS1 event and its duplicate
  (stored once, `events_duplicate = 1`), the `<dev>/status` last will
  (`offline_reason = link_lost`), and a malformed payload is rejected; five
  messages sent, five received.
* the window, on this 125% scaled 1920×1080 display: the app is per-monitor
  DPI aware and scales its own layout (`ui: 120 dpi, scale 1.25`, client
  1528×991) instead of being bitmap-stretched by Windows; the strip, the
  cards and the grid are drawn at real pixels and nothing is clipped.
* the Camera tab, on 2026-11-27 against `esp32-da0c4c` on the phone hotspot:
  640×480 JPEG frames at `19.5 KB/frame · 2.6 fps · 50 KB/s`, the endpoint
  taken from the telemetry IP and the `HTTP` port, polling only while the tab
  is selected, and 16 in-app tab switches in 25 s with the preview thread
  starting and stopping cleanly (no exception, process alive). `/api/status`
  stayed healthy while `/snapshot` was polled every 280 ms: 25 calls, 0
  errors, 92-272 ms. An open `/stream` blocked it (4 s timeout), which is why
  the app does not use it — numbers in `../docs/results.md` §11.8.
* the camera **overlay**, on 2026-11-27 with a face in frame: the tab drew the
  blue face box, both eye crops in green (closed probability 0.21 and 0.34,
  i.e. open), the 5 cyan keypoints, the 68 white landmarks labelled `68pt`, and
  the PnP tripod with `p -2° y -5° r +2°`; the packet for that moment read
  `flags 0x0F`, 68 points, 380 ms old. `/api/status` answered 25/25 calls while
  `/frame` was polled every 280 ms: min 91 / avg 169 / max 493 ms, 0 errors.
  The first live run exposed a real defect — a **stale** pose (`flags 0x08`)
  was published after the face was lost, so a tripod was drawn on an empty
  chair; the firmware now requires the current frame to have a face and the
  solve to be at most 1.5 s old. The no-face case was not re-observed after
  that fix (the face stayed in view), so it is covered by the firmware gate and
  by the `flags == 0` unit case, not by a screenshot.
* one instance: a second copy exits in under a second, raises the existing
  window, and the first keeps its ports. `config.json` round-trips —
  autostart on → **Stop monitoring** → autostart off → relaunch stays
  stopped.

On hardware, on 2026-11-25, with the board on a 2.4 GHz phone hotspot
(channel 11, RSSI −44 dBm) and the app binding the real ports:

| path | observed |
|---|---|
| UDP 5000 | 5 056 telemetry rows stored, `source = udp` |
| TCP 5001 | 1 547 snapshots + 2 events; `hello` answered, backfill resumed from SQLite |
| MQTT | 1 133 events, `source = mqtt`, broker on `127.0.0.1:1194` |
| HTTP | `GET /api/status` → 200 JSON; `POST /api/ack` → `{"ok":true}`, alarm cleared, `sounding_ms` back to 0 |

The board ran at `fps 3.4–3.5` in the dark condition of the run, which is the
same operating point as §7.3 (~3.3 fps); enabling the network did not lower it.
The desktop app and the Python server were never running together.

Not verified yet:

* a long soak over lossy WiFi: the run above was one hotspot session, no
  reconnect storm, no 24 h test;
* a multi-hour run with the retention timer firing on real history, and a
  deliberate crash to confirm a dump lands in
  `%LOCALAPPDATA%\Drowsy\CrashDumps` (the WER registration itself returns
  `S_OK` and is logged);
* DPI at 100% and 150%, and dragging the window between monitors: only the
  125% single-monitor case above was looked at;
* MQTT beyond an anonymous loopback broker: no TLS, no credentials, and no
  broker other than Mosquitto has been tried;
* SQL Server, MySQL and the 5 s ETL export (use `server/` for those);
* video rather than a preview: the tab polls `/frame` at 280 ms against the
  device's own ~3.4 fps, with no audio, no recording, and no MJPEG `/stream`
  client (that endpoint blocks the device's single-request HTTP server —
  §11.8);
* the overlay outside the easy range: only a frontal, upright face at the
  centre of the frame was looked at; extreme yaw/roll, glasses or occlusion,
  and a face at the frame edge were not, and the 68 points are PFLD's raw
  output (no smoothing or interpolation);
* an overlay on the phone page: it still shows `/stream` without one, because
  burning the drawing into the JPEG would cost a decode + encode per frame on
  the device (the app draws over the decoded image instead);
* a second simultaneous viewer (the device serves one stream client, and
  snapshot/frame requests one at a time), and any authentication on the
  device's camera endpoints — they are LAN-only and unauthenticated, as is
  `/api/status`;
* hardware validation of the close-range guard: the 2026-11-27 false
  MICROSLEEP at `iod 140 px` (≈20 cm) is documented in `../docs/results.md`
  §11.9. The firmware now marks `iod >= 125 px` as `TOO_CLOSE` (release at
  115 px) and the host tests pin that state, but the band between the bench
  distance (~88-116 px) and the 20 cm geometry (~137-155 px) has not been
  mapped on hardware.

These limits are repeated in [`../docs/results.md`](../docs/results.md) §11.
