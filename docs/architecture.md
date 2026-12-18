# Architecture, timing, and data model

Three views the report needs that the other documents do not carry: how the
device spends one frame, how a detection becomes an alarm and then a row in a
database, and what the databases are shaped like. Measured numbers live in
[`results.md`](results.md); the bytes on the wire live in
[`protocol.md`](protocol.md); this file is about structure and deadlines.

Every timing figure marked *[MEASURE]* is unknown until the camera arrives. The
figures that are not marked come from a constant in the firmware or from a host
test, and the constant is named.

## 1. System context

```mermaid
flowchart LR
    subgraph V["Vehicle / local network - trusted segment"]
        CAM["OV5640 DVP<br/>640x480 JPEG"] --> ESP["ESP32-S3<br/>detect / decide / alert"]
        ESP --> OUT["buzzer + red/green LED"]
        BROWSER["operator browser"] <-->|"/api/status, /api/ack<br/>local HTTP"| ESP
    end

    ESP -.->|"UDP 5 Hz telemetry"| SRV["ingest server"]
    ESP -.->|"TCP 1 Hz snapshot<br/>+ B/A backfill"| SRV
    ESP -.->|"MQTT QoS1 events<br/>+ last will"| MQ[("Mosquitto")]
    MQ -.->|"events, offline"| SRV
    BROWSER -->|"read-only /api/*"| SRV

    SRV --> OLTP[("OLTP<br/>drowsy")]
    SRV -->|"ETL, 5 s buckets"| DWH[("reporting copy<br/>drowsy_dwh")]
```

The device **dials out** on every uplink (UDP, MQTT, TCP). The only inbound
listener is the local HTTP page, which is why an empty SSID is a supported
offline mode while a browser on the same LAN can still read the status page.
A *remote* server has no route back to the device, so it can only *record* an
operator acknowledgement. The bench desktop app sits on the same LAN and did
reach the device: `POST /api/ack` returned `{"ok":true}` and cleared the alarm
(2026-11-25, §11.3 of `results.md`).

`SRV` is one of two interchangeable receivers, never both: `server/` (Python,
SQL Server/MySQL/ETL/read-only HTTP API) or `desktop/` (WinForms, SQLite only,
same four channels, colour-coded operator UI). They bind the same UDP 5000 /
TCP 5001, which is also why the desktop self-test uses 15000/15001. The alarm
never depends on either.

## 2. The device: one loop, three clocks

The firmware is a single synchronous frame loop. There is no frame queue and no
second inference thread, so nothing asynchronous can starve the eye path; the
price is that the synchronous PFLD run does delay it (§2.1). Three clocks run
inside the loop:

| clock | period | what it drives |
|---|---|---|
| frame | camera 90 ms (11.1 fps); loop **98-130 ms measured** (§3.2) | capture, detect, eye state, monitor, alarm |
| PFLD | 500 ms (`PFLD_PERIOD_MS`) | MAR (yawn), 6-point PnP (nod/yaw) |
| report | 200 ms (`telemetry_period_ms`) | one telemetry payload per period, if due |

`GRAB_LATEST` with `fb_count = 3` means a slow frame loses an old frame rather
than building latency: the loop always works on the newest image. The cost is
that fps falls before latency does, which is the right trade for a live alarm.

### 2.1 One frame

```mermaid
flowchart TD
    A["esp_camera_fb_get<br/>VGA JPEG"] --> B["sw_decode_jpeg<br/>RGB888 (t0 to t1)"]
    B --> C["MSR face detect<br/>120x160 (t1 to t2)"]
    C --> D{"a face?"}
    D -->|no| OBS1["Obs = FACE_LOST"]
    D -->|yes| E["MNP 5 keypoints<br/>eye boxes, IOD"]
    E --> F["2 x OCEC 32x32<br/>P(closed) (t2 to t3)"]
    F --> G{"IOD >= 40 px?"}
    G -->|no| OBS2["Obs = TOO_SMALL"]
    G -->|yes| G2{"IOD <= 125 px?<br/>release at 115"}
    G2 -->|no| OBS5["Obs = TOO_CLOSE"]
    G2 -->|yes| H{"both eyes near 0.5?"}
    H -->|yes| OBS3["Obs = EYES_HIDDEN"]
    H -->|no| OBS4["Obs = OBSERVABLE"]

    E -.->|"every 500 ms, if a face"| P["PFLD-68 112x112<br/>MAR + PnP (t3 to t4)"]
    P -.-> Y["YawnMonitor<br/>yawn count"]
    P -.-> Z["pose_valid<br/>nod / yaw"]

    OBS1 --> M["DrowsinessMonitor<br/>1 s buckets, 60 s window"]
    OBS2 --> M
    OBS3 --> M
    OBS4 --> M
    OBS5 --> M
    M --> L["level<br/>INIT / AWAKE / DROWSY / MICROSLEEP / UNRELIABLE"]
    L --> AL["AlarmController<br/>hold 1.5 s, release 3 s, ack 10 s"]
    AL --> IO["buzzer + LEDs, same frame"]
    M --> R["Reporter<br/>telemetry + event ring"]
    Y -.-> R
    Z -.-> R
    R --> NET["UDP / MQTT / TCP"]
```

The four timestamp markers `t0..t4` are exactly the ones the per-frame log
prints as `dec=`, `det=`, `eye=` and `lm=`. That is deliberate: the first
hardware bring-up reads the budget straight off the console instead of adding
instrumentation.

The three IOD numbers are different on purpose. **55 px** is the target that keeps
the 32x32 eye box at native resolution and is why the optics are specified at a
68° diagonal FOV; **40 px** is the floor below which the crop is an upsampled
blur, and crossing it turns the frame into `TOO_SMALL`. The warning at 55 px is
logged once and does not change the decision. **125 px** is the close-range
ceiling, with hysteresis down to **115 px**: the seated 50-60 cm range measured
about 88-116 px, while the 2026-11-27 false MICROSLEEP was recorded at ~20 cm /
140 px. A frame above the ceiling is `TOO_CLOSE` and contributes nothing; the
guard is a range limit, not a correction to the eye classifier.

Two consequences of the synchronous design:

* **PFLD stalls the eye loop for its own duration.** It runs at 2 Hz, not on a
  second core, so roughly one frame in eight to ten carries 146 MMAC of
  landmarks plus 30 Gauss-Newton steps. The monitor treats any interval longer
  than `max_dt_ms = 400` as a gap, so PFLD and PnP together must stay under
  400 ms or coverage starts to fall. That is a runtime requirement, not a
  preference.
* **A short stall is charged to the next frame's eye state.** `dt` is wall time
  between observations, credited to the later sample; the approximation is
  bounded by `max_dt_ms` and is the same one every sampled monitor makes.

MAR, the yawn count, the head-nod count, and `nod`/`yaw` reach the reporter and
the status page, not the `AlarmController`. The alarm is eyes-only: a nod
counter now exists and is verified on the board, but it is validated only
against deliberate nods, not drowsy driving, so it is still never fed into
PERCLOS or `DROWSY` ([`results.md`](results.md) §7.6, §8.7). The diagram
reflects that separation.

The local HTTP page is a pull, not a push: `/api/status` serialises a `View`
rebuilt each frame, so it does not appear as a reporter output.

### 2.1.1 Sensor configuration (OV5640)

The mode is chosen by the esp32-camera driver, not by this project: 640x480
at 2x2 binning from a 1280x960 window, JPEG, quality 12, three PSRAM buffers,
`GRAB_LATEST`. What the driver does *not* do is keep the sensor's exposure and
banding registers consistent with the clock it programs, so `camera.cpp` fixes
them at init and derives every time constant from one measurement.

**Geometry.** 20 MHz XCLK, PLL multiplier 180 / sys_div 4 / pre_div 2, i.e.
PCLK 11.25 MHz. Binning makes two pixels per PCLK per row, so one row is
`HTS / (2 x PCLK)` = `2060 / 22.5 MHz` = **91.56 us**. With VTS 984 a frame is
**90.1 ms = 11.1 fps**. The boot log prints this as
`banding: frame 90097 us = 984x91.56 us (HTS 2060, extra 0, 11.1 fps)`.

The frame period is measured, not derived, and the *median* of five intervals is
taken: with three DMA buffers and `GRAB_LATEST` one grab can return a buffer
that is already full, which reads as a zero interval. A mean over four frames
measured 203 ms where the truth was 270 ms (3/4 exactly) and produced a 68.67 us
line; that error is why the first exposure sweep mislabelled every step by 25 %.

**Banding filter.** The driver's default register table is written for its own
24 MHz / 33.9 us line: 50 Hz step 295 lines (0x3a08/0x3a09), 60 Hz step 246
(0x3a0a/0x3a0b), max 3 (0x3a0e) and 4 (0x3a0d) bands. Reprogramming the PLL
without recomputing them leaves the AEC stepping by 23.6 ms while thinking it
steps by 10 ms, and caps 50 Hz exposure at `3 x 295 = 885` lines. That number is
in 118 of 118 logged 1 Hz lines across five rooms and gains 5-16 - a constant of
the configuration, not a measurement of light, and it is why stretching VTS to
2952 changed nothing: the ceiling was the band count, not the frame.

Init now implements OmniVision's own `OV5640_set_bandingfilter()` against the
*measured* line time, and logs the result:

| register | meaning | value here |
|---|---|---|
| 0x3a08/0x3a09 | 50 Hz step, lines | 109 (= 10 ms) |
| 0x3a0a/0x3a0b | 60 Hz step, lines | 91 (= 8.33 ms) |
| 0x3a0e | 50 Hz max bands | 8 |
| 0x3a0d | 60 Hz max bands | 10 |
| 0x3a14/0x3a15 | 50 Hz max exposure | 872 (= 79.8 ms) |
| 0x3a02/0x3a03 | 60 Hz max exposure | 910 |
| 0x3a00 | bit5 banding on, bit2 night mode **off** | 0x78 |

Night mode is disabled on purpose: it inserts dummy lines to lengthen a frame in
the dark, which makes the frame period - and therefore the eye sampling interval
- unpredictable. A dark room should show up as "cannot see the eye", not as a
silently slower loop.

**Why the frame is 90 ms and not 33 ms.** VTS is the frame length, and the AEC
cannot integrate longer than one frame, so VTS sets the exposure ceiling
(79.8 ms here). A blink is 100-300 ms; at 11 fps a 300 ms blink spans three
frames and a 150 ms one about 1.6, which is the coarsest sampling this alarm can
tolerate. An earlier revision stretched VTS x3 for a 240 ms ceiling; two
exposure sweeps showed it bought no light (the frame was already clipped at
p99 254 at 81 ms, and 160-214 ms only crushed the eye contrast) and cost 3/4 of
the blink samples. `CAM_VTS_SCALE` is therefore 1.

**What is deliberately left alone.** Sharpening, SDE brightness/contrast
(0x5580 = 0x06), lens correction and AWB stay as the driver sets them, because
the OCEC and MSR/MNP training crops were captured through exactly this pipeline.
Changing the ISP would move the input distribution out from under the models;
the crop gate (`eye_quality.cpp`) is the right place to reject what the ISP
cannot deliver.

### 2.2 Boot

```mermaid
sequenceDiagram
    autonumber
    participant B as Board
    participant N as net
    participant C as camera
    participant M as models
    participant R as Reporter
    participant Q as Mosquitto
    participant S as server

    B->>B: nvs_flash_init()
    B->>N: net::start() - station, retry 0.5/1/2/4/8 s
    Note over N: non-blocking. A missing AP<br/>costs the alarm path nothing.
    B->>C: cam::init() VGA JPEG, fb=3, GRAB_LATEST
    B->>M: MSR, MNP, OCEC init, PFLD optional
    B->>R: begin(t), emits event seq 0 boot
    B->>Q: CONNECT, will on dev/status
    Q-->>B: CONNACK
    B->>S: TCP connect, hello {dropped}
    S-->>B: B (stored high-water)
```

`reporter.begin()` runs **before** the first frame: a boot event must exist even
if the camera never produces an image, because "alive but blind" is a different
failure from "never powered on".

### 2.3 A detection becomes an alarm and a database row

```mermaid
sequenceDiagram
    autonumber
    participant CAM as camera
    participant SW as frame loop
    participant DET as MSR + MNP
    participant EYE as OCEC
    participant LM as PFLD + PnP
    participant MON as DrowsinessMonitor
    participant ALM as AlarmController
    participant IO as pins
    participant REP as Reporter
    participant NET as transports

    CAM->>SW: JPEG frame
    SW->>DET: RGB888
    DET-->>SW: face box, 5 keypoints, IOD
    SW->>EYE: two eye crops
    EYE-->>SW: p_left, p_right
    opt 500 ms elapsed and a face
        SW->>LM: 112x112 squared crop
        LM-->>SW: MAR, pitch, yaw
    end
    SW->>MON: obs + probabilities
    MON-->>SW: level, PERCLOS, coverage
    SW->>ALM: level + ack edge
    ALM->>IO: buzzer / LED, same frame
    SW->>REP: Snapshot
    REP->>NET: telemetry if due, pending events
```

The alarm controller is called in the **same frame** that the monitor changes
level. Its hold/release logic is the only debounce, and it acts on the level,
not on the reporting path. Nothing between the verdict and the GPIO is
asynchronous, and nothing there depends on a transport.

### 2.4 Event delivery: the ring is the guarantee

```mermaid
sequenceDiagram
    autonumber
    participant MON as monitor
    participant ALM as alarm
    participant REP as Reporter ring
    participant MQ as mqtt_sink
    participant BR as broker
    participant S as server

    MON->>ALM: level = MICROSLEEP
    ALM->>ALM: episode starts, buzzing
    REP->>REP: on_frame sees alarm_active, push alarm_on (seq N)
    REP->>MQ: publish_event(json, N)
    MQ->>BR: PUBLISH dev/event QoS1
    Note over REP: seq N stays in the ring.<br/>Handing bytes to a socket<br/>is not delivery.
    BR-->>MQ: PUBACK
    MQ->>MQ: g_mqtt_ack_seq = N (atomic)
    REP->>REP: next frame, ack_through(N)
    BR->>S: deliver event
    S->>S: INSERT (dev, boot, seq), PK dedupes
```

The MQTT callback never touches the `Reporter`: it is written from the MQTT task
and the reporter is owned by the frame loop. The callback publishes an atomic
watermark; the loop applies it one frame later. `ack_through()` is forward-only,
so a duplicated or late acknowledgement cannot resurrect a dropped event.

There is no `A` line on this path, and none is needed: `PUBACK` is the delivery
proof the ring waits for. The TCP `A` in §2.5 is the other route to the same
watermark, for a device whose broker is unreachable but whose TCP link is up.

### 2.5 Reconnect and server-driven backfill

```mermaid
sequenceDiagram
    autonumber
    participant D as tcp_link (device)
    participant T as TcpSession
    participant G as SessionRegistry
    participant DB as OLTP

    D->>T: hello {dev, boot, dropped}
    T->>G: on_hello
    G->>DB: upsert session, tcp_connected = 1
    G->>DB: high_water(dev, boot)
    DB-->>G: 41
    G-->>T: B 41
    T-->>D: B 41
    loop 2 events per processed frame
        D->>T: E {seq 42}
        T->>G: on_event
        G->>DB: INSERT, PK dedupes a replay
        G-->>T: A 42 (at most 1/s)
        T-->>D: A 42
    end
    D->>T: backfill_end {sent 7}
    T->>G: on_backfill_end
    G->>DB: high_water
    G-->>T: A 48 (forced)
    T-->>D: A 48
```

`B` is answered from the database, never from memory: only the server knows what
it stored, including after its own database was restored. A 48-event ring drains
at two events per frame, i.e. about 24 frames or 1.2-1.6 s at 15-20 fps.

`A` is rate-limited to one per second and is suppressed when the same watermark
was already advanced by a PUBACK; `backfill_end` forces the final one. In the
broker-down case, which is the case this path exists for, the watermark only
moves here.

### 2.6 The last will, and the two different "acks"

```mermaid
sequenceDiagram
    autonumber
    participant D as device
    participant BR as broker
    participant S as server

    D->>BR: CONNECT (will = offline / link_lost)
    Note over D: power cut or crash -<br/>no DISCONNECT is sent
    BR--xS: will on dev/status
    S->>S: offline_reason = link_lost<br/>tcp_connected = 0
```

There are two acknowledgements in this system and they mean different things:

| acknowledgement | where | effect |
|---|---|---|
| `POST /api/ack` on the **device** | local page or button | silences the buzzer 10 s, then re-arms. Same code path as the physical button. |
| `POST /api/ack` on the **server** | operator console | inserts an `operator_ack` row. The server cannot silence the device; there is no inbound route. |

Recording that a human was told is not the same as a human having acted on the
device, so the two are not conflated in the schema.

## 3. Latency budget

Three different deadlines share one pipeline. Mixing them is how a project
reports a "latency" that is really a reporting interval.

### 3.1 Safety deadline: eye closure to sound

| path | bound | why |
|---|---|---|
| microsleep, steady state | **1.00 s of observed closure + 1 frame** | `microsleep_ms = 1000`; the level is evaluated on the frame that reaches it |
| microsleep, after power-on | **max(3.0 s, closure onset + 1.0 s) after the first frame** | `warmup_ms = 3000`; the microsleep check runs as soon as the span reaches it |
| drowsy (PERCLOS) | **≥ 20 s from the first frame, 60 s window** | `min_span_ms = 20000`, `window_ms = 60000`; a trend, not a reflex |
| alarm stops after the level clears | **3.0 s quiet** | `release_ms = 3000` (the 1.5 s hold is already satisfied) |
| acknowledge | same frame; re-arms after **10 s** | `ack_ms = 10000` |
| first audible beep | same frame | the slow-beep phase starts at 0, so the episode starts with a beep on |

So the honest headline is **about one second from sustained eye closure**, not
the 5 Hz telemetry rate and not the 60 s PERCLOS window. The 60 s window is the
evidence behind DROWSY; MICROSLEEP is direct evidence and does not wait for it.

A cold start is deliberately slower (3 s) because the first frames are spent
proving the pipeline is stable, and a boot-time false alarm would be worse than
a short delay.

### 3.2 Per-frame budget

The frame period is the budget. The design allocation was 50-67 ms (15-20 fps);
on the real board the loop measures **98-130 ms** per frame with a face, i.e.
7.7 Hz, and about 6 Hz while the 500 ms PFLD run is amortised in. The camera
itself delivers every 90 ms (§2.1.1), so the loop, not the sensor, is the limit.
The three per-frame splits below are now measurements from `dec/det/eye/lm` on
the console, not predictions.

| stage | measured | note |
|---|---|---|
| sensor readout + `fb_get` | 90 ms frame interval | `GRAB_LATEST` hides it behind the loop |
| VGA JPEG decode (`dec=`) | **53-58 ms** (193-220 with a JPEG dump on UART) | fixed by VGA + software decode |
| MSR detect + MNP keypoints (`det=`) | **44-85 ms**, typical 60-76 | runs every frame |
| 2 x crop + 2 x OCEC (`eye=`) | **6-25 ms** | 2.2 MMAC total |
| `dec + det + eye` | **98-130 ms** -> 7.7-8 Hz | the eye sampling rate |
| PFLD-68 + MAR + PnP (`lm=`) | **163-179 ms**, every 500 ms | under the 250 ms gap limit, with margin |
| monitor + alarm + JSON + UDP | not timed; fixed 384-byte buffer, no heap | |

So the eye path samples at about 7 Hz, and a 300 ms blink spans two samples
while a 150 ms one may span one. That is the floor this alarm tolerates: the
decision needs sustained closure (1 s), not a single blink. The 250 ms limit is
not a tuning choice: the monitor treats a longer interval as a gap
(`max_dt_ms`), so a slower PFLD would silently reduce coverage and make
`UNRELIABLE` more likely. If `lm=` approaches it on hardware, the fix is `float`
and a larger Jacobian step in the PnP, not a lower PFLD rate.

The obvious way to buy back sampling rate is to decode a smaller frame, but the
eye crops need VGA: at 68 deg FOV the inter-ocular distance is already only
~55 px at 640x480, and 320x240 would sit under the 40 px floor. The honest
statement is that this pipeline is loop-bound, not camera-bound, and the alarm
is still bounded by "closure + one frame" = about 1.1-1.3 s (§3.1).

### 3.3 Reporting and forensic deadlines

| path | bound | why |
|---|---|---|
| telemetry sample to UDP | **200 ms** pacing, then network | `telemetry_period_ms`; no catch-up burst after a stall |
| TCP snapshot | **1 s** | gated in `app_main`; carries the drop count |
| MQTT snapshots while alarming | **1 s** | context for the QoS1 events, which travelled on lossy datagrams |
| event to ring | same frame | pushed by `on_frame` |
| event to broker | same frame when the ring is empty; a full 48-event ring takes 12 frames (about 0.6-0.8 s at 4 per frame) | *[MEASURE]* for the RTT |
| TCP reconnect | 2 s, doubling to 30 s | `RECONNECT_MIN_MS` / `MAX` |
| WiFi reconnect | 0.5, 1, 2, 4, then every 8 s | `net.cpp` retry ladder |
| UDP socket retry | 5 s | `RETRY_PERIOD_US` |
| device status page | polls `/api/status` at 2 Hz | page script |
| server page | polls `/api/health` at 0.5 Hz | page script |
| raw telemetry to 5 s reporting bucket | 5 s + export interval | `BUCKET_MS = 5000` |

None of these can make the alarm quieter. A dead network, a dead broker and a
dead server all leave the buzzer on the same GPIO.

Telemetry is emitted *at most* once per 200 ms and only on a processed frame, so
15-20 fps gives 5 Hz; a slower loop reports slower rather than bursting to catch
up. The rate is a function of the frame clock, which is the honest way to state
it: there is no independent timer task.

## 4. Data model

The OLTP tables keep the same columns in the same order across SQLite, MySQL
and SQL Server, so one set of statement strings runs on all three. The executed
engines here are SQLite and SQL Server; MySQL is the design target and is
unexecuted. The reporting copy is a separate, transformed schema.

### 4.1 OLTP: one row per sample, one row per acknowledged event

```mermaid
erDiagram
    SESSION ||--o{ TELEMETRY : "dev + boot"
    SESSION ||--o{ EVENT : "dev + boot"
    SESSION |o--o{ OPERATOR_ACK : "dev, boot nullable"

    SESSION {
        varchar dev PK "esp32- plus 3 MAC bytes"
        int boot PK "random per power-on"
        bigint t0_epoch_ms "received - t_ms, fixed at first row"
        bigint first_seen_ms
        bigint last_seen_ms
        int last_t_ms
        int hello_dropped
        int hello_uptime_ms
        bool tcp_connected
        int tcp_connects
        varchar offline_reason
    }

    TELEMETRY {
        bigint id PK
        varchar dev "logical FK"
        int boot "logical FK"
        int seq "0,1,2... not unique"
        int t_ms "device uptime"
        varchar st
        varchar obs
        float perclos
        float coverage
        float iod
        float p_left
        float p_right
        float mar
        int yawns
        int yawns_60
        bool alarm
        int sounding_ms
        float nod
        float yaw
        varchar source "udp, mqtt, tcp"
        bigint received_ms
        json payload "raw object"
    }

    EVENT {
        varchar dev PK
        int boot PK
        int seq PK
        int t_ms
        varchar kind
        varchar st
        varchar obs
        int aux
        varchar source
        bigint received_ms
        json payload
    }

    INGEST_STAT {
        varchar name PK
        bigint value
    }

    OPERATOR_ACK {
        bigint id PK
        varchar dev "logical FK"
        int boot "nullable"
        bigint utc_ms
        varchar note
    }
```

Three things are load-bearing:

* **`session` is one boot, not one device.** A `boot` id is random, not stored in
  NVS, so two power-ons cannot be confused even if the device never shuts down
  cleanly. `t0_epoch_ms` is fixed by the first packet and never moved by a late
  one, which is what keeps the wall-clock join honest.
* **`event` has a natural primary key; `telemetry` does not.** `(dev, boot,
  seq)` dedupes a QoS1 redelivery or a TCP replay in the database rather than in
  application logic. Telemetry `seq` restarts and gaps are expected, so its key
  is a surrogate `id`.
* **`ingest_stat` is the loss ledger.** `event_gap`, `event_duplicate`,
  `backfill`, `ack`, `offline`, `bad_payload` are monotonic counters, alongside
  per-channel counts (`udp_ok`, `mqtt_telemetry`); the operator API reads them
  next to the data instead of inferring health.

`operator_ack.boot` is nullable on purpose: an operator may acknowledge a device
without knowing which boot they were looking at.

### 4.2 Reporting copy

```mermaid
erDiagram
    SESSIONS ||--o{ TELEMETRY_5S : "dev + boot"
    SESSIONS ||--o{ EVENTS : "dev + boot"

    SESSIONS {
        varchar dev PK
        int boot PK
        varchar started_utc
        varchar last_seen_utc
        int hello_dropped
        varchar offline_reason
    }

    TELEMETRY_5S {
        varchar dev PK
        int boot PK
        bigint bucket_ms PK
        varchar wall_utc
        int samples
        float perclos_avg "OBSERVABLE rows only"
        float perclos_max "OBSERVABLE rows only"
        float coverage_avg
        float observable_f
        int yawns
        bool alarm
    }

    EVENTS {
        varchar dev PK
        int boot PK
        int seq PK
        int t_ms
        varchar wall_utc
        varchar kind
        varchar st
        varchar obs
        int aux
    }
```

The copy is transformed, not mirrored:

* telemetry is reduced from 5 Hz to one row per **5 s** bucket, keyed on the
  device timeline (`t_ms / 5000`) so network jitter cannot split a blink across
  two rows;
* `perclos_avg` / `perclos_max` use `OBSERVABLE` rows only, and a bucket with no
  observable row gets `NULL`, not `0.0` and not the frozen value;
* `observable_f` keeps the denominator, so a low-PERCLOS bucket cannot be read
  as "awake" when the eyes were hidden half the time;
* events are copied whole, because they are the audit trail.

### 4.3 Relationships are logical, not foreign keys

No `FOREIGN KEY` is declared in any of the three schemas. That is a decision:

* the ETL applies three independent `MERGE` batches and, by construction, the
  telemetry batch runs before the session batch; an enforced FK would make the
  load order significant and turn a retry into a failure;
* ingestion dedupes by primary key and never joins a parent row to accept a
  sample, so an FK would add write-order coupling without adding integrity that
  the application does not already establish;
* retention (`Store.prune()`) deletes telemetry independently, and cascade
  semantics would have to be re-reasoned on three engines.

The relationships above are therefore reporting/query relationships. The server
upserts the session before each sample anyway, so the data is consistent; the
constraint is simply not the mechanism that makes it so.

## 5. Two storage layers

The design target is MySQL as OLTP and SQL Server as the reporting copy. On this
machine there is no MySQL, so the executed pair is SQL Server `drowsy` (OLTP) and
SQL Server `drowsy_dwh` (reporting). **The two-layer architecture is unchanged;
only the OLTP engine is substituted.** The mechanism and the engine-specific
defects are in [`protocol.md`](protocol.md) §9.4, and the engine differences are
confined to `SqliteBackend` / `MysqlBackend` / `SqlServerBackend`.

What the substitution does *not* change:

* the statement strings, the column order and the API;
* the dedupe key, the backfill decisions, or the loss ledger;
* the ETL transform: 5 s buckets, `OBSERVABLE`-only aggregates, `MERGE` keyed by
  `(dev, boot, bucket_ms)` / `(dev, boot, seq)`.

What it does not prove: that the MySQL backend runs. SQLite and SQL Server
running the identical statements is strong evidence, not execution evidence.

## 6. What this document does not claim

* No end-to-end latency number exists yet: every CPU stage is *[MEASURE]* and no
  wall-clock timing of a stage exists anywhere in the project.
* No transport has run from a board. The sequence diagrams describe the code
  paths, not observed traffic; the server half has run against a fake device.
* The ERDs describe the shipped DDL. They are not a normalised warehouse model;
  the reporting copy is deliberately a small, queryable projection.

Those gaps and their consequences are listed in [`results.md`](results.md) §7,
§10 and §11, and in [`README.md`](../README.md#known-limitations).
