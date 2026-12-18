# Device ↔ server protocol

What the firmware actually puts on the wire, so the server side can be written
against a spec instead of against log lines. Every payload here is produced by
`firmware/main/reporter.cpp` (`json_writer.cpp` underneath) and is covered by
`firmware/test/reporter_test.cpp`.

Nothing on the device uses TLS. The link is a local/vehicle network; the
server is the only place a certificate could live, and an ESP32-S3 with a
60 KB heap margin behind WiFi should not be doing a handshake at boot.

## 1. Roles

| Transport | Direction | Rate | Carries | Guarantee |
|---|---|---|---|---|
| UDP | device → server | 5 Hz | telemetry | none, deliberately |
| MQTT | device → broker | event-driven | events + LWT | QoS1, per-publish ack |
| TCP | device → server | 1 Hz + on demand | snapshots, backfill | at-least-once, server-driven |
| HTTP | browser → device | on request | status page, remote ack | one request, no auth |

The device **connects out** on every channel. A vehicle has no inbound route,
so the server never dials the device. The server exposes its own read-only HTTP
API (§9) for an operator; that is a separate endpoint on a separate host and
does not reach the device either.

Default ports are Kconfig options: UDP 5000, MQTT 1883, TCP 5001, HTTP 80.

## 2. Identifiers

| field | meaning |
|---|---|
| `dev` | `esp32-` plus the last three MAC bytes, e.g. `esp32-a1b2c3` |
| `boot` | random 32-bit id of one power-on |
| `seq` | event sequence, monotonic within a boot, never reused |
| `t` | device uptime in ms; the device has no wall clock |

`(dev, boot, seq)` is the event's primary key. `(dev, boot, seq)` on telemetry
is not unique by design — telemetry is periodic and lossy.

## 3. Telemetry (UDP, and the TCP `S` line)

One flat JSON object per datagram, no nested objects, ~250 B.

```json
{"v":1,"dev":"esp32-a1b2c3","boot":2801847,"seq":42,"t":12345,
 "st":"DROWSY","obs":"OBSERVABLE","pcl":0.213,"cov":0.97,"iod":61.5,
 "pl":0.912,"pr":0.104,"mar":0.456,"yw":3,"yw60":2,"alm":true,
 "snd":1500,"nod":12.40,"yaw":-2.10}
```

| key | type | notes |
|---|---|---|
| `v` | int | schema version, currently 1 |
| `st` | string | `INIT`, `AWAKE`, `DROWSY`, `MICROSLEEP`, `UNRELIABLE` |
| `obs` | string | `WARMUP`, `OBSERVABLE`, `EYES_HIDDEN`, `FACE_LOST`, `TOO_SMALL`, `TOO_CLOSE` |
| `pcl` | float | PERCLOS over the 60 s window |
| `cov` | float | fraction of the window that was observable |
| `iod` | float | inter-ocular distance in px; 0 when there is no face |
| `pl`, `pr` | float | P(closed) per eye, −1 when not computed |
| `mar` | float \| null | mouth aspect ratio; `null` = landmarks unusable |
| `yw` / `yw60` | int | yawns total / in the 60 s window |
| `alm` / `snd` | bool / int | held alarm sounding, and for how long |
| `nod`, `yaw` | float \| null | head pose in degrees from a 6-point PnP on the PFLD landmarks (positive `nod` = chin towards the chest); `null` = the fit failed. Reported, not judged: the device also counts dip-and-recovery nods locally (`firmware/main/nod.cpp`), but that count is not carried on the wire (`results.md` §7.6) |

**`obs` is not optional.** A PERCLOS value computed under `EYES_HIDDEN` is not
comparable to one computed while looking at the eyes, so a server that averages
`pcl` must first drop the rows where `obs != "OBSERVABLE"`. That is the whole
reason the two FSMs are separate. `TOO_CLOSE` means the face is nearer than the
calibrated 50-60 cm working range (IOD above the upper bound); its crops are
also outside the geometry the classifier was validated on and must be excluded
from PERCLOS and microsleep evidence exactly like `EYES_HIDDEN`.

## 4. Events (MQTT, and the TCP `E` line)

```json
{"v":1,"dev":"esp32-a1b2c3","boot":2801847,"seq":41,"t":45000,
 "kind":"alarm_on","st":"MICROSLEEP","obs":"OBSERVABLE","aux":1500}
```

| `kind` | when | `aux` |
|---|---|---|
| `boot` | once at start, `seq` 0 | 0 |
| `alarm_on` | the held alarm starts sounding | `snd` at that moment |
| `alarm_off` | the alarm stops | `snd` at the end |
| `yawn` | a yawn was counted | running total |
| `obs_change` | observability changed | the *previous* `obs` as a number |

`obs_change` carries the previous state so the transition can be reconstructed
without reading the preceding row.

### Last will

```json
{"v":1,"dev":"esp32-a1b2c3","boot":2801847,"kind":"offline","reason":"link_lost"}
```

Registered at connect time on `<dev>/status` (QoS1, not retained), because the
broker will not accept one later. A server that sees `offline` knows the device
disappeared without a clean shutdown; a boot event with a new `boot` id closes
the previous session.

## 5. MQTT

| topic | QoS | payload |
|---|---|---|
| `<dev>/event` | 1 | event JSON (§4) |
| `<dev>/status` | 1 | LWT, and boot/online notices |
| `<dev>/telemetry` | 0 | snapshot, only while the alarm sounds, 1 Hz |

The device keeps an event in its 48-entry ring until the broker acknowledges
the *publish* that carried it (`PUBACK`), not until it was handed to the client
library. That is why `alarm_on` survives a broker that was down for 30 s.

If the ring overflows, the oldest event is dropped and counted. The count is
published in the TCP `hello` (`dropped`), so the server can tell a complete
history from one with a hole. Events are never renumbered.

## 6. TCP snapshot + backfill

Newline-delimited; each line starts with a type character except the raw JSON
control lines.

Device → server:

```
{"v":1,"type":"hello","dev":"esp32-a1b2c3","boot":2801847,"uptime_ms":12345,"dropped":0}
S {"v":1,...telemetry...}          <- 1 Hz
E {"v":1,...event...}              <- only during a backfill
{"v":1,"type":"backfill_end","sent":7}
```

Server → device:

```
B 41      "resend from seq 41"  -> replay every event with seq > 41
A 48      "I have everything through seq 48" -> the device may forget them
```

The sequence after a link outage:

```
device                                   server
  |-- connect --------------------------->|
  |-- hello (dropped=0) ----------------->|
  |<------------------------ B 41 --------|   "I stored up to 41"
  |-- E seq 42 -------------------------->|
  |-- E seq 43 -------------------------->|
  |-- ... (2 per frame, 4-deep queue) --->|
  |-- backfill_end sent=7 --------------->|
  |<------------------------ A 48 --------|   ack moves the ring watermark
  |-- S snapshot (1 Hz) ----------------->|
```

Why `B` is server-driven: only the server knows what it stored. Asking for
"everything after 41" also covers the case where the server lost its database
and the device has no idea.

Why only two `E` lines per processed frame: the queue is four deep and the
snapshot stream must not be starved. A 48-event ring therefore drains in ~24
frames, i.e. about 2 s at 10 fps.

## 7. HTTP (local only)

| Method | Path | Purpose |
|---|---|---|
| GET | `/` | status page, polls `/api/status` at 2 Hz |
| GET | `/api/status` | JSON: level, obs, perclos, coverage, iod, mar, nod, yawns, alarm, pending/dropped, fps, ip, server, rssi, heap |
| POST | `/api/ack` | silence the alarm, exactly like the physical button |
| POST | `/api/peer` | record the caller's source address as the telemetry destination, persist it in NVS |
| GET | `/snapshot` | the most recent processed frame as one JPEG (VGA, ~18-20 KB, 404 until the first frame) |
| GET | `/frame` | one JPEG preceded by its 360-byte `PreviewOverlay`: the geometry of that same frame (404 until the first frame) |
| GET | `/stream` | the same frames as `multipart/x-mixed-replace`, one client at a time (503 to a second) |

`/api/ack` is POST so a page prefetch or a bookmark cannot silence the alarm.

`/api/peer` is how the device learns where the server is. The address is the
request's source, not a body field, so only a client that actually reaches the
board over the LAN can redirect the stream; the status page never posts there.
The value is written to NVS and survives a reflash of the app partition, and the
device falls back to `CONFIG_DROWSY_SERVER_HOST` until the first announcement.
Until it has one, UDP telemetry goes to the subnet broadcast address, which the
desktop app listens on — some access points drop that broadcast, which is why
the app also announces to the board's last known address on start and every few
seconds until a packet comes back.

Both camera endpoints serve a *mirror* of the frame the detector just used
(`publish_frame` copies it into a double buffer under `g_frame_lock`), so a
viewer never takes a frame away from the detection loop.  The copy is skipped
rather than waited for when the lock is busy: the preview is a convenience, the
frame loop is the product.

`/frame` is the same JPEG with the frame's own geometry in front.  The pair is
published in two steps because the camera buffer is only alive at grab time:
`publish_frame` stages the JPEG, `commit_frame` attaches the overlay after
detection and only then makes the frame visible.  A staged frame is never
served, so a slow client gets an older *consistent* pair, never one frame's
boxes on another frame's pixels.  The cost is one inference period of preview
latency (~300 ms) compared with `/snapshot`.

The block is fixed-size little-endian and padding-free
(`firmware/main/preview_overlay.hpp`, mirrored by
`desktop/core/OverlayData.cs`); every pixel value is in the JPEG's own
coordinate space:

| offset | type | field |
|---|---|---|
| 0 | u16 | magic `0x0A7D` |
| 2 | u8 | version `1` |
| 3 | u8 | flags (below) |
| 4 | u32 | frame counter of this frame |
| 8 | u32 | `millis()` at commit |
| 12 | u16 x2 | image width, height |
| 16 | i16[4] | detector face box x0,y0,x1,y1 |
| 24 | i16[10] | MNP 5 keypoints, x,y |
| 44 | i16[4] | left eye crop the classifier read |
| 52 | i16[4] | right eye crop |
| 60 | i16[8] | PnP nose x,y then X,Y,Z tips x,y |
| 76 | i16[3] | pitch, yaw, roll in 0.1 deg |
| 82 | i16[2] | closed probability x1000, -1 when not classified |
| 86 | u8 | 68-point count (0 or 68) |
| 87 | u8 | landmark age in 20 ms units, 255 = none |
| 88 | i16[136] | 68 iBUG points, x,y |

Flags: bit 0 face + keypoints, bit 1 eye crops + probabilities, bit 2 the 68
points, bit 3 the pose tripod.  PFLD runs at **2 Hz** off the eye path, so bit 2
is usually 1-2 frames old and the age says how old; the 5 points, the boxes and
the eye verdicts are per frame.  The pose is held between landmark frames by
design, but bit 3 is only set when the *current* frame has a face and the solve
is at most `POSE_STALE_MS` (1.5 s) old - a stale tripod on an empty chair would
be a measurement drawn as if it described those pixels.  The tripod's focal
length is approximate, so its length is not a measurement; the angles are the
quantity `nod` uses.

The HTTP server runs **one request at a time**.  A short `/snapshot` (or
`/frame`) request therefore interleaves with `/api/status` without harm
(measured with the desktop app polling `/frame` every 280 ms: 25 status calls,
0 errors, 91-493 ms), but an open `/stream` holds the server: `/api/status`
timed out after 4 s while a stream was open and answered in 152 ms once it
closed.  The desktop app uses `/frame` for that reason (desktop/README.md,
"Camera").

Every handler must pass its own `httpd_req_t *` to `httpd_resp_send` and
friends: in ESP-IDF 5.3 `httpd_resp_send(NULL, …)` returns
`ESP_ERR_INVALID_ARG`, so a handler written with a `nullptr` placeholder
compiles, runs, answers nothing, and leaves no error in the log beyond a
return value nobody checked.

## 8. Delivery semantics, summarised

| property | UDP | MQTT | TCP |
|---|---|---|---|
| order guaranteed | no | yes, per topic | yes, per connection |
| loss possible | yes | only if the ring overflows | yes, on disconnect |
| duplicate possible | n/a | yes (QoS1) | yes (a replay) |
| dedupe key | — | `(dev, boot, seq)` | `(dev, boot, seq)` |
| gap detectable | `seq` skip | `seq` skip | `hello.dropped` + `seq` skip |

Nothing in this table affects the alarm: it is decided and sounded entirely on
the device, and a dead network cannot make it quieter.

## 9. Server-side ingestion

MySQL is the single source of truth; SQL Server reads a transformed copy. The
implementation is `server/` (Python 3.11, standard library plus `paho-mqtt`);
`server/README.md` has the run instructions and the self-test table.

| module | role |
|---|---|
| `drowsy/wire.py` | parse and validate every payload; no I/O |
| `drowsy/store.py` | one schema, three engines (SQLite for a zero-install run, SQL Server for this machine, MySQL for the deployment) |
| `drowsy/session.py` | per-boot high-water, gap counting, the `B`/`A` decisions |
| `drowsy/udp_ingest.py`, `tcp_ingest.py`, `mqtt_ingest.py` | the three channels |
| `drowsy/http_api.py` | read-only queries + operator acknowledgement |
| `drowsy/etl.py` | 5 s buckets and events → T-SQL for SQL Server |
| `drowsy/fake_device.py` | the device side of the wire, for testing without hardware |

### 9.1 What the server decides

The alarm is not one of them; that is decided on the device. Everything here is
about the event log staying honest.

* **`B` comes from the database.** After `hello` the server answers with its
  stored high-water, or with `B 0` when it has nothing. `None` is not a
  watermark it may claim. `B 0` costs exactly one row — the `boot` event
  (seq 0), which the `hello` that triggered the request already describes.
* **A gap is counted when a hole is first seen**, i.e. when an incoming `seq`
  jumps past the stored high-water. A replay that fills the hole later does not
  decrement the counter; the counter answers "did loss happen", while
  `high_water + 1 − rows` answers "how big is the hole now".
* **`A` is sent while events are stored, not only after a backfill**, at most
  once per second. A device whose broker is down but whose TCP link is up would
  otherwise keep its 48-entry ring full and start dropping events for no reason.
* **`A` means "this row is in my database"** — never "I called send()".

### 9.2 What only the server can know

* **Wall clock.** The device sends uptime. The first row for a boot fixes
  `t0 = received − t_ms`; queries return `wall_ms = t0 + t_ms`. A packet that
  arrives late never moves `t0`.
* **Loss, per channel.** UDP: distinct `seq` vs. the `seq` range. Events:
  `high_water + 1 − rows`. Neither is guessed from timestamps.
* **Observability.** PERCLOS aggregates and the 5 s export use only the rows
  with `obs = OBSERVABLE`. A bucket in which the eyes were never visible
  reports `NULL`, not `0.0` and not the frozen value.

### 9.3 Schema (MySQL, the source of truth)

The entity diagram, the indexing/retention rationale and the OLTP → reporting
flow are in [`architecture.md`](architecture.md) §4-5. The DDL below is the
source of truth for the columns.

```sql
CREATE TABLE telemetry (
  dev        VARCHAR(32)  NOT NULL,
  boot       INT UNSIGNED NOT NULL,
  seq        INT UNSIGNED NOT NULL,
  t_ms       INT UNSIGNED NOT NULL,
  st         VARCHAR(16)  NOT NULL,
  obs        VARCHAR(16)  NOT NULL,
  perclos    DOUBLE       NULL,
  coverage   DOUBLE       NULL,
  iod        DOUBLE       NULL,
  mar        DOUBLE       NULL,
  yawns      INT UNSIGNED NOT NULL,
  alarm      TINYINT(1)   NOT NULL,
  source     VARCHAR(8)   NOT NULL,   -- udp | tcp | mqtt
  received_ms BIGINT      NOT NULL,
  payload    JSON         NOT NULL,
  KEY telemetry_dev_boot_t (dev, boot, t_ms)
) ENGINE=InnoDB;

CREATE TABLE event (
  dev        VARCHAR(32)  NOT NULL,
  boot       INT UNSIGNED NOT NULL,
  seq        INT UNSIGNED NOT NULL,
  t_ms       INT UNSIGNED NOT NULL,
  kind       VARCHAR(16)  NOT NULL,
  st         VARCHAR(16)  NOT NULL,
  obs        VARCHAR(16)  NOT NULL,
  aux        INT UNSIGNED NOT NULL,
  source     VARCHAR(8)   NOT NULL,
  received_ms BIGINT      NOT NULL,
  payload    JSON         NOT NULL,
  PRIMARY KEY (dev, boot, seq)
) ENGINE=InnoDB;
```

The full DDL, including `session`, `ingest_stat` and `operator_ack`, is
`server/schema.mysql.sql`; `server/schema.sqlite.sql` is the same columns in the
same order for SQLite.

`event`'s primary key *is* the dedupe rule: a QoS1 redelivery or a TCP replay is
dropped by the key, not by application logic. `telemetry` deliberately has no
unique key on `(dev, boot, seq)` — the spec says telemetry is periodic and
lossy, so the schema must not pretend otherwise; `payload JSON` keeps the raw
object so a new derived column never needs a re-flash.

A gap in `seq` for one `(dev, boot)` is device-side loss if `hello.dropped > 0`,
and server-side loss otherwise.

SQL Server gets a 5 s downsample of `telemetry` and all `events` through
`drowsy.etl`, which emits `MERGE` statements keyed by `(dev, boot, bucket_ms)`
and `(dev, boot, seq)`. The bucket key is on the **device** timeline, not the
receive time, so network jitter cannot split one blink across two rows.

### 9.4 Running on SQL Server instead of MySQL

The validation machine has SQL Server Express 2008 (10.0.2531.0) and no MySQL,
so the source of truth there is a SQL Server database (`drowsy`) and the
reporting copy is a second one (`drowsy_dwh`) on the same engine. The two-layer
architecture is unchanged; only the OLTP engine is.

`sqlserver:` URLs and `SqlServerBackend` differ from the other two backends in
three mechanical ways, all because the engine is 2008:

| difference | why | where |
|---|---|---|
| duplicate insert caught as SQLSTATE 23000 | no `INSERT IGNORE` | `SqlServerBackend.insert_ignore` |
| trailing `LIMIT ?` rewritten to `SELECT TOP (?)`, limit parameter moved first | no `LIMIT` | `SqlServerBackend._prepare` |
| `IDENTITY(1,1)`, `NVARCHAR(MAX)` payload, guarded DDL | no `AUTO_INCREMENT`, no JSON type, file is re-run on every start | `server/schema.sqlserver.sql` |

Three more were found by executing the export, not by reading the docs, and are
recorded because each one is silent until it runs:

* `MAX(bit)` is invalid — the sticky-alarm column is aggregated as
  `MAX(alarm + 0)`;
* `GROUP BY` is strict about parameterised arithmetic: `t.t_ms / ?` in the
  SELECT list is a different expression from `t.t_ms / ?` in GROUP BY (error
  8120), so `BUCKET_MS` is inlined as an integer constant while `since_ms` stays
  parameterised;
* `MERGE` must end with a semicolon, and the generated script's header comment
  must not swallow the first `CREATE TABLE`.

Two environments that are *not* needed for the Python server: .NET Framework
3.5 and Visual Studio 2010/WinForms. The server's demo UI is `GET /` plus the
`/api/*` endpoints, and the SQL work is `sqlcmd`/`pyodbc`. There is a second,
optional operator front end — `desktop/` is a WinForms app on .NET Framework
4.6.2, built with MSBuild 18 — but it is not required to run the server, the
firmware or the export, and it replaces the server's ingest only while it is
running (SQLite only).

## 10. What hardware has verified, and what it has not

The payload layer is host-tested (814 checks), and the server is host-tested
against those same payload shapes — 335 checks where a local SQL Server answers,
233 where only SQLite exists — plus a loopback run and a live run against a fake
device over a real broker. The **hardware** transports were unverified until
2026-11-25; on that date the ESP32-S3 ran on a 2.4 GHz hotspot and the board's
own log showed:

* `net: online: ip=10.215.255.37`, `net=…` in the 5 s summary;
* `tcp: connected`: `hello` → `B`, snapshots and events acked, backfill resumed
  from the receiver's watermark (1 547 snapshots + 2 events stored);
* `mqtt: connected`: QoS1 events published and PUBACKed (1 133 events stored by
  the desktop app through Mosquitto);
* `udp>` lines, 5 056 telemetry rows, and `GET /api/status` → 200 /
  `POST /api/ack` → `{"ok":true}` from the PC.

Frame rate stayed at 3.4–3.5 fps in the dark condition of the run, the same
operating point as §7.3 of `results.md`, so the network did not cost detection
rate. That run was one hotspot session, not a soak: reconnect storms, motion
loss and a 24 h run are still unmeasured.

What the server half has executed, so it is no longer on this list:

* **SQL Server**: `drowsy.etl --dsn` applied the generated script to a real
  database twice (idempotent `MERGE`), and the whole store/session/TCP contract
  ran against real SQL Server databases — not only SQLite files.
* **MQTT ingest**: a real Mosquitto broker (2.x, port 1194 here) accepted 6 QoS1
  events with 6 PUBACKs and delivered the last will after the publisher was
  killed, leaving `offline_reason = link_lost` in the session row.

Still unexecuted:

* **MySQL** (`pymysql` not installed, no server here). SQLite and SQL Server run
  the same statements, which is what the self-test exercises.
* **MQTT over TLS or with credentials**, and any broker other than Mosquitto.
  The verified broker is anonymous on loopback/private LAN.
* **A second boot on the board** (the `boot`/`seq` restart check below) was not
  captured in the 2026-11-25 session.

A structural caveat rather than an environmental one: a **remote** receiver can
only *record* an operator acknowledgement. The device dials out and has no
inbound route from the Internet, so `POST /api/ack` on a remote server cannot
silence an alarm. On the same LAN the receiver *can* reach the device — the
desktop app did on 2026-11-25 (`{"ok":true}`, alarm cleared); the BOOT button and
the device's own page are the local ways.
