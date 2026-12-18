# Ingest server

The receiving half of `docs/protocol.md`. Python 3.11, standard library plus
`paho-mqtt` for the broker client and one driver per database engine
(`pyodbc` for SQL Server; `pymysql` only if you have MySQL).

```
cd server
python -m drowsy.selftest                      # 335 checks; 233 without a local SQL Server
python -m drowsy.main                          # UDP 5000, TCP 5001, HTTP 8080
python -m drowsy.fake_device --seconds 30      # in another shell
python -m drowsy.etl                           # 5 s buckets -> SQL Server T-SQL
```

`--db` picks the engine:

| `--db` | engine | status |
|---|---|---|
| `sqlite:data/server.db` (default) | SQLite | exercised by every test and the demo |
| `sqlserver:database=drowsy` | SQL Server 2008 Express+ | exercised end to end on the machine that has it |
| `mysql:host=localhost;user=drowsy;pass=drowsy;db=drowsy` | MySQL 8 | implemented, unverified here (no MySQL installed) |

`sqlserver:` accepts `server=`, `database=`, `driver=`, `uid=`, `pwd=`; with no
credentials it uses Windows authentication, which is what a default
`.\SQLEXPRESS` installation accepts.

## Why three engines

The design says MySQL is the single source of truth and SQL Server is the
reporting copy. The validation machine has SQL Server Express and no MySQL, so
the same code runs on three engines and all three schemas keep the columns in
the same order:

```
engine     duplicate insert     row limit    auto id
sqlite     INSERT OR IGNORE     LIMIT ?      AUTOINCREMENT
mysql      INSERT IGNORE        LIMIT ?      AUTO_INCREMENT
sqlserver  catch SQLSTATE 23000 TOP (?)      IDENTITY(1,1)
```

Only the backend classes know that difference (`drowsy/store.py`), which is
what makes "run it on what you have" a configuration choice rather than a fork.
`docs/protocol.md` §9 records what each engine was actually exercised against;
the ERDs and the OLTP-substitution note are in `docs/architecture.md` §4-5.

## SQL Server 2008 notes

The engine here is 2008 SP1 (10.0.2531.0). It is old enough that the portable
SQL, not the schema, had to change. Everything below is handled inside
`SqlServerBackend` or `etl.py`, and every one of them was found by running it:

* no `INSERT ... IGNORE`: a duplicate key raises SQLSTATE 23000, caught and
  reported as "0 rows". Autocommit keeps the connection usable afterwards;
* no `LIMIT`: a trailing `LIMIT ?` becomes `SELECT TOP (?)`, and the limit
  parameter moves to the front of the parameter list -- it is always written
  last, so moving it is unambiguous. Getting this wrong is silent: the string
  `dev` lands in `TOP` and the server rejects the query;
* no `MAX(bit)`: the bucket query uses `MAX(alarm + 0)` for the sticky alarm;
* `GROUP BY` is strict: `t.t_ms / ?` in the SELECT list is not the same
  expression as `t.t_ms / ?` in GROUP BY when a parameter marker is involved
  (error 8120), so `BUCKET_MS` is inlined as an integer constant;
* `MERGE` must be terminated by a semicolon, and the generated script's header
  comment must not swallow the first `CREATE TABLE` -- both are covered by a
  test that applies the real script to a real database twice.

Older features than 2008 are still avoided: no JSON type (payload is
`NVARCHAR(MAX)`), no `OFFSET/FETCH`, no `IIF`/`CONCAT`/`TRY_CONVERT`.

## What the server decides

Almost nothing, deliberately. The alarm is decided and sounded on the device;
this process is a recorder. The three things it does decide are all about the
event log being *honest*:

| decision | rule | why |
|---|---|---|
| `B <seq>` after `hello` | `seq` = the stored high-water, `0` when nothing is stored | only the server knows what it stored; `None` is not a watermark it may claim |
| gap counting | a hole is counted when an incoming `seq` skips ahead | a replay that fills the hole later must not erase the fact that loss happened |
| `A <seq>` | sent as events are stored, at most once per second | a device whose broker is down but whose TCP link is up would otherwise keep its 48-entry ring full forever |

`A` is *not* sent on `publish()` or on `send()`; it means "this row is in my
database", which is the only thing that lets the device forget it.

## What it stores that the device cannot know

* **Wall clock.** The device sends uptime only. The first row seen for a boot
  fixes `t0 = received - t`, and `wall_ms = t0 + t_ms` is what the queries
  return. A late packet never moves `t0`.
* **Loss, per channel.** UDP loss = distinct `seq` seen vs. the `seq` range;
  event loss = `high_water + 1 - stored rows`, which is the *current* hole,
  next to the monotone gap counter.
* **Observability.** `perclos_summary()` and the 5 s export aggregate only the
  rows with `obs = OBSERVABLE`. Averaging over `EYES_HIDDEN` rows is the exact
  mistake the two-FSM firmware design exists to prevent, and the server would
  reintroduce it in one `AVG()` if it were careless. A bucket with no observable
  sample reports `NULL`, not `0.0`.

## HTTP API

Read-only, no auth, local network. `POST /api/ack` records an *operator
acknowledgement* in the database -- the device has no inbound route, so nothing
here can silence it. The device's own `POST /api/ack` and the physical button
remain the ways to stop the alarm.

| path | purpose |
|---|---|
| `GET /` | status page (polls `/api/health` and `/api/sessions`) |
| `GET /api/health` | ingest counters, per-channel rejects, per-boot high-water |
| `GET /api/sessions?limit=20` | boots with `t0`, last seen, `hello.dropped` |
| `GET /api/latest?dev=` | last telemetry row |
| `GET /api/series?dev=&minutes=5&observable=1` | PERCLOS on the wall clock |
| `GET /api/events?dev=&boot=` | the event log |
| `GET /api/summary?dev=&boot=` | PERCLOS aggregates + event/UDP loss + operator acks; `dev` and `boot` are both required |
| `POST /api/ack` | `{"dev":"...","note":"..."}` |

## The fake device

`drowsy/fake_device.py` is the other end of the wire: the same payload shapes as
`reporter.cpp`, 5 Hz telemetry over UDP, hello/`B`/`E`/`backfill_end` over TCP, a
48-entry ring that drops the oldest and counts `dropped`, and -- with
`--mqtt-host` -- the device's MQTT side: QoS1 events (waits for PUBACK), a 1 Hz
snapshot, and a last will on `<dev>/status`. Its scripted scenario moves every
field (a yawn, a PERCLOS climb, alarm on/off, a `FACE_LOST` window) so a
dashboard has something to plot.

It exists so the server can be tested without hardware, and the self-test
asserts that its payloads still pass the real parser -- otherwise a "works end
to end" demo would only be the fake agreeing with itself.

## Mosquitto

This machine runs Mosquitto as a Windows service with
`C:\Program Files\mosquitto\mosquitto.conf` containing `listener 1194 0.0.0.0`.
The firmware and the server both default to the standard **1883**, so either

* start the server with `--mqtt-port 1194` (and set the same port in the
  firmware's Kconfig), or
* add `listener 1883 127.0.0.1` to that file (it needs an elevated editor) and
  restart the service.

Two brokers can run side by side: the service keeps 1194 while a second
`mosquitto -c <conf>` serves 1883 for a demo.

## Self-test coverage

`python -m drowsy.selftest` -- 335 checks where a local SQL Server answers, 233
where only SQLite exists:

| group | what it pins down |
|---|---|
| `wire` | types, `uint32` bounds, NaN rejection, `mar: null` != 0.0, unknown enum accepted-but-flagged, `S`/`E` prefixes mandatory |
| `store` | dedupe by `(dev, boot, seq)`, telemetry not deduped, `t0` stability, observable-only aggregates, loss counters, prune -- **run twice, on SQLite and on SQL Server** |
| `session` | `B` from the database, first-sighting gap, duplicate vs. replay, `A` rate limit and forced ack (both engines) |
| `tcp` | one-byte-at-a-time framing, CRLF, garbage, oversized line, runaway buffer, orphan `backfill_end` (both engines) |
| `mqtt` | event/duplicate/telemetry/LWT, topic-device mismatch, paho callback wrapper |
| `http` | every handler, including the 404 and the bad-input paths |
| `fake device` | payloads still parse as the firmware's, ring overflow, publisher topics meet the subscriber wildcards |
| `etl` | 5 s buckets on the device timeline, NULL PERCLOS for a blind bucket, statement splitting, and **MERGE applied twice to a real SQL Server** |
| `e2e` | real UDP datagrams, a real TCP connection (`B` -> `A`), real HTTP GET/POST, on either engine |

Set `DROWSY_SKIP_SQLSERVER=1` to skip the SQL Server half on a machine that has
one but should not be touched; `DROWSY_SQLSERVER=host\instance` points it
somewhere else. The databases it creates are named
`drowsy_selftest_<pid>_<name>` and are dropped at the end.

## Live run on this machine

SQL Server 2008 Express for both layers + Mosquitto on 1194, 28 s of
`fake_device`, then `drowsy.etl` into a second database:

```
telemetry rows      165  (137 udp + 28 mqtt snapshots)
events                6  all via MQTT QoS1 (6 PUBACKs; 6 duplicates from the TCP replay)
acks / backfills      6 / 1
observable share   0.867  (143/165)
avg / max PERCLOS  0.107 / 0.22
ETL -> dwh            8 buckets, 8 events, 2 sessions, 6 statements
```

Killing the fake with `Stop-Process -Force` made the broker publish the will;
the session row came back `offline_reason = link_lost`, `tcp_connected = 0`
without the device doing anything.

## What is not verified

* MySQL: the driver is not installed and no server exists. The statements are
  the same ones SQLite and SQL Server execute.
* MQTT from the firmware: `mqtt_sink.cpp` has never spoken to a broker; only
  `mqtt_ingest.py` and `fake_device.py` have (against the real Mosquitto here).
* Anything involving a real device: no camera, so no real frame, no real IOD,
  no measured fps.
* TLS: there is none, by design (`docs/protocol.md` §1).
