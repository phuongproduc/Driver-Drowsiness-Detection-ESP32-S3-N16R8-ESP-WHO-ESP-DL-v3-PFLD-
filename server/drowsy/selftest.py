"""Self-test for the ingest server: ``python -m drowsy.selftest``.

No broker, no MySQL, no device.  Everything runs against a temporary SQLite
file and loopback sockets, which is exactly the situation on the development
machine: UDP, TCP and HTTP are real syscalls, MQTT is the message callback.

The payload builders below reproduce the byte-for-byte shape that
``firmware/main/reporter.cpp`` produces (same keys, same types, ``mar`` null
when PFLD had nothing, ``pl``/``pr`` = -1 when no eye probability was computed),
so a field rename on one side fails here before it fails in the field.
"""

from __future__ import annotations

import json
import os
import re
import shutil
import socket
import sys
import tempfile
import threading
import time
import traceback
import urllib.error
import urllib.request

from . import etl, wire
from .fake_device import FakeDevice
from .http_api import Context, HttpServer, ack_post, events, health, latest, series, summary
from .mqtt_ingest import MqttIngest
from .session import ACK_MIN_INTERVAL_MS, SessionRegistry
from .store import Store, utc_iso
from .tcp_ingest import TcpServer, TcpSession
from .udp_ingest import UdpServer

DEV = "esp32-a1b2c3"
OTHER = "esp32-ffffff"
BOOT = 2801847


# --- harness ----------------------------------------------------------------


class Checker:
    def __init__(self) -> None:
        self.checks = 0
        self.failures: list[str] = []
        self.group = "?"

    def start(self, name: str) -> None:
        self.group = name
        print(f"-- {name}")

    def ok(self, cond: bool, msg: str) -> bool:
        self.checks += 1
        if not cond:
            self.failures.append(f"[{self.group}] {msg}")
            print(f"   FAIL {msg}")
        return bool(cond)

    def eq(self, got, want, msg: str) -> bool:
        return self.ok(got == want, f"{msg}: got {got!r}, want {want!r}")

    def near(self, got, want, tol: float, msg: str) -> bool:
        if got is None:
            return self.ok(False, f"{msg}: got None, want ~{want}")
        return self.ok(abs(got - want) <= tol, f"{msg}: got {got!r}, want {want}±{tol}")

    def raises(self, fn, exc, msg: str) -> bool:
        try:
            fn()
        except exc:
            return self.ok(True, msg)
        except Exception as e:  # wrong exception type is a failure too
            return self.ok(False, f"{msg}: raised {type(e).__name__} not {exc.__name__}")
        return self.ok(False, f"{msg}: nothing raised")

    def done(self) -> int:
        print()
        if self.failures:
            print(f"{self.checks} checks, {len(self.failures)} FAILURES")
            for f in self.failures:
                print("  " + f)
            return 1
        print(f"{self.checks} checks, 0 failures")
        return 0


# --- device payload builders ------------------------------------------------


def telemetry_json(**kw):
    o = {
        "v": 1, "dev": DEV, "boot": BOOT, "seq": 1, "t": 1200,
        "st": "AWAKE", "obs": "OBSERVABLE", "pcl": 0.05, "cov": 0.97,
        "iod": 61.5, "pl": 0.912, "pr": 0.104, "mar": 0.03,
        "yw": 0, "yw60": 0, "alm": False, "snd": 0, "nod": 7.5, "yaw": -1.5,
    }
    o.update(kw)
    return o


def event_json(seq: int, kind: str = "yawn", **kw):
    o = {"v": 1, "dev": DEV, "boot": BOOT, "seq": seq, "t": 4500,
         "kind": kind, "st": "AWAKE", "obs": "OBSERVABLE", "aux": 0}
    o.update(kw)
    return o


def hello_json(**kw):
    o = {"v": 1, "type": "hello", "dev": DEV, "boot": BOOT, "uptime_ms": 1234, "dropped": 0}
    o.update(kw)
    return o


def backfill_end_json(sent: int = 7):
    return {"v": 1, "type": "backfill_end", "sent": sent}


def lwt_json(reason: str = "link_lost"):
    return {"v": 1, "dev": DEV, "boot": BOOT, "kind": "offline", "reason": reason}


def jb(o) -> bytes:
    return json.dumps(o).encode("utf-8")


class FakeClock:
    def __init__(self, start: int = 1_700_000_000_000):
        self.now = start

    def __call__(self) -> int:
        return self.now

    def advance(self, ms: int) -> int:
        self.now += ms
        return self.now


class TempDb:
    """SQLite: one file per database name, under a temporary directory."""

    label = "SQLite"

    def __init__(self):
        self.dir = tempfile.mkdtemp(prefix="drowsy-test-")
        self.path = os.path.join(self.dir, "server.db")

    def open(self, name: str = "server", clk=None) -> Store:
        path = self.path if name == "server" else os.path.join(self.dir, name + ".db")
        return Store.open_sqlite(path, clock=clk) if clk else Store.open_sqlite(path)

    def cleanup(self) -> None:
        shutil.rmtree(self.dir, ignore_errors=True)


class TempSqlServer:
    """SQL Server: one real database per name, dropped afterwards.

    The store tests are engine-agnostic, so they are simply re-run here when a
    server answers: that is what turns "the SQL Server backend exists" into
    "the SQL Server backend has executed every statement the other two
    execute".  Skipped silently when ``pyodbc`` or the instance is missing, so
    the self-test still runs on a machine with neither.

    Database names carry the pid, so a leftover database from a crashed run is
    recognisable and two self-tests do not collide.
    """

    label = "SQL Server"
    NAME_RE = re.compile(r"[^a-z0-9_]")

    def __init__(self):
        self.server = os.environ.get("DROWSY_SQLSERVER") or ".\\SQLEXPRESS"
        self.driver: str | None = os.environ.get("DROWSY_SQLSERVER_DRIVER")
        self.prefix = f"drowsy_selftest_{os.getpid()}_"
        self.created: list[str] = []
        self.stores: list[Store] = []
        self.error: str | None = None

    def _conn(self, database: str):
        import pyodbc

        drivers = [self.driver] if self.driver else [
            "ODBC Driver 17 for SQL Server",
            "ODBC Driver 18 for SQL Server",
            "SQL Server Native Client 11.0",
            "SQL Server",
        ]
        last: Exception | None = None
        for driver in drivers:
            try:
                cn = pyodbc.connect(
                    f"DRIVER={{{driver}}};SERVER={self.server};DATABASE={database};"
                    "Trusted_Connection=yes;",
                    autocommit=True,
                    timeout=5,
                )
                self.driver = driver
                return cn
            except Exception as e:  # try the next driver, keep the last reason
                last = e
        raise last if last else RuntimeError("no ODBC driver for SQL Server")

    def available(self) -> bool:
        if os.environ.get("DROWSY_SKIP_SQLSERVER"):
            self.error = "DROWSY_SKIP_SQLSERVER is set"
            return False
        try:
            self._conn("master").close()
            return True
        except Exception as e:
            self.error = f"{type(e).__name__}: {str(e).splitlines()[0][:140]}"
            return False

    def _ensure(self, name: str) -> str:
        """Create the database if this run has not created it yet."""
        db = self.prefix + self.NAME_RE.sub("_", name.lower())
        if db not in self.created:
            admin = self._conn("master")
            try:
                admin.execute(f"IF DB_ID('{db}') IS NULL CREATE DATABASE [{db}]")
            finally:
                admin.close()
            self.created.append(db)
        return db

    def dsn(self, name: str) -> str:
        """An ODBC connection string, for code that takes a DSN (``etl.apply``)."""
        db = self._ensure(name)
        return (f"DRIVER={{{self.driver}}};SERVER={self.server};DATABASE={db};"
                "Trusted_Connection=yes;")

    def connect(self, name: str):
        return self._conn(self._ensure(name))

    def open(self, name: str = "server", clk=None) -> Store:
        db = self._ensure(name)
        kw = {"server": self.server, "database": db, "driver": self.driver}
        store = Store.open_sqlserver(clock=clk, **kw) if clk else Store.open_sqlserver(**kw)
        self.stores.append(store)
        return store

    def cleanup(self) -> None:
        for s in self.stores:
            try:
                s.close()
            except Exception:
                pass
        if not self.created:
            return
        try:
            admin = self._conn("master")
        except Exception:
            return
        try:
            for db in self.created:
                admin.execute(
                    f"IF DB_ID('{db}') IS NOT NULL BEGIN "
                    f"ALTER DATABASE [{db}] SET SINGLE_USER WITH ROLLBACK IMMEDIATE; "
                    f"DROP DATABASE [{db}]; END"
                )
        except Exception as e:  # a leftover database is not a test failure
            print(f"   (could not drop {self.created}: {str(e).splitlines()[0][:120]})")
        finally:
            admin.close()
        self.created = []


# --- wire -------------------------------------------------------------------


def test_wire(c: Checker) -> None:
    c.start("wire: telemetry")
    raw = telemetry_json()
    t = wire.telemetry(raw)
    c.eq(t.dev, DEV, "dev")
    c.eq(t.boot, BOOT, "boot")
    c.eq(t.seq, 1, "seq")
    c.eq(t.t_ms, 1200, "t")
    c.eq(t.st, "AWAKE", "st")
    c.eq(t.obs, "OBSERVABLE", "obs")
    c.near(t.perclos, 0.05, 1e-9, "pcl")
    c.near(t.coverage, 0.97, 1e-9, "cov")
    c.near(t.iod, 61.5, 1e-9, "iod")
    c.near(t.mar, 0.03, 1e-9, "mar")
    c.eq(t.alarm, False, "alm")
    c.ok(t.state_known and t.obs_known and t.observable, "known state/obs/observable")
    c.eq(json.loads(t.payload_json)["dev"], DEV, "payload_json round-trips")

    c.eq(wire.telemetry(telemetry_json(mar=None)).mar, None,
         "mar null stays None, not 0.0 (no landmarks != mouth closed)")
    c.eq(wire.telemetry(telemetry_json(pl=-1.0, pr=-1.0)).p_left, -1.0,
         "pl = -1 (not computed) is preserved")
    c.near(wire.telemetry(telemetry_json(pcl=1.4)).perclos, 1.0, 1e-9, "pcl clamps at 1")
    c.near(wire.telemetry(telemetry_json(pcl=-0.2)).perclos, 0.0, 1e-9, "pcl clamps at 0")
    c.eq(wire.telemetry(telemetry_json(st="SLEEPY")).state_known, False,
         "unknown state is stored, flagged")
    c.eq(wire.telemetry(telemetry_json(v=99)).st, "AWAKE", "newer schema version accepted")

    c.raises(lambda: wire.telemetry({}), wire.BadPayload, "empty object rejected")
    c.raises(lambda: wire.telemetry(telemetry_json(dev="")), wire.BadPayload, "empty dev rejected")
    c.raises(lambda: wire.telemetry(telemetry_json(dev="has space")), wire.BadPayload,
             "dev with a space rejected")
    c.raises(lambda: wire.telemetry(telemetry_json(boot=-1)), wire.BadPayload, "negative boot rejected")
    c.raises(lambda: wire.telemetry(telemetry_json(seq=1.5)), wire.BadPayload, "float seq rejected")
    c.raises(lambda: wire.telemetry(telemetry_json(seq=2**32)), wire.BadPayload, "seq > uint32 rejected")
    c.raises(lambda: wire.telemetry(telemetry_json(alm=1)), wire.BadPayload, "alm must be a bool")
    c.raises(lambda: wire.telemetry(telemetry_json(v=0)), wire.BadPayload, "v = 0 rejected")
    c.raises(lambda: wire.telemetry(telemetry_json(pcl="0.2")), wire.BadPayload,
             "string number rejected")
    nan_payload = json.dumps(telemetry_json()).replace('"pcl": 0.05', '"pcl": NaN')
    c.raises(lambda: wire.telemetry(json.loads(nan_payload)), wire.BadPayload, "NaN rejected")
    c.raises(lambda: wire.telemetry([1, 2, 3]), wire.BadPayload, "array rejected")

    c.start("wire: events and control payloads")
    e = wire.event(event_json(7, "alarm_on", aux=1500))
    c.eq((e.seq, e.kind, e.aux), (7, "alarm_on", 1500), "event fields")
    c.ok(e.kind_known, "known kind")
    c.eq(wire.event(event_json(8, "blind_spot")).kind_known, False, "unknown kind flagged")
    c.raises(lambda: wire.event(lwt_json()), wire.BadPayload, "LWT is not an event")
    c.raises(lambda: wire.event(event_json(9, kind="")), wire.BadPayload, "empty kind rejected")

    h = wire.hello(hello_json(dropped=3))
    c.eq((h.dev, h.boot, h.uptime_ms, h.dropped), (DEV, BOOT, 1234, 3), "hello fields")
    c.raises(lambda: wire.hello(event_json(1)), wire.BadPayload, "hello needs type=hello")
    c.eq(wire.backfill_end(backfill_end_json(11)).sent, 11, "backfill_end.sent")
    c.eq(wire.offline(lwt_json("broker_down")).reason, "broker_down", "lwt reason")

    c.start("wire: framing")
    c.eq(wire.parse_line("S" + json.dumps(telemetry_json()))[0], "telemetry", "S prefix")
    c.eq(wire.parse_line("E" + json.dumps(event_json(3)))[0], "event", "E prefix")
    c.eq(wire.parse_line(json.dumps(hello_json()))[0], "hello", "bare hello")
    c.eq(wire.parse_line(json.dumps(backfill_end_json()))[0], "backfill_end", "bare backfill_end")
    c.eq(wire.parse_line("S" + json.dumps(telemetry_json()) + "\r")[0], "telemetry",
         "trailing CR tolerated")
    c.raises(lambda: wire.parse_line(json.dumps(telemetry_json())), wire.BadPayload,
             "unprefixed snapshot is a framing bug, not a guess")
    c.raises(lambda: wire.parse_line("X{}"), wire.BadPayload, "unknown prefix")
    c.raises(lambda: wire.parse_line("S"), wire.BadPayload, "prefix with no body")
    c.raises(lambda: wire.parse_line(""), wire.BadPayload, "empty line")
    c.raises(lambda: wire.udp_datagram(b"x" * (wire.MAX_PAYLOAD_BYTES + 1)), wire.BadPayload,
             "oversized datagram rejected")
    c.raises(lambda: wire.udp_datagram(b"\xff\xfe"), wire.BadPayload, "non-UTF-8 rejected")
    c.eq(wire.mqtt_topic(f"{DEV}/event"), (DEV, "event"), "topic split")
    c.raises(lambda: wire.mqtt_topic(f"{DEV}/log"), wire.BadPayload, "unknown leaf")
    c.raises(lambda: wire.mqtt_topic("a/b/c"), wire.BadPayload, "topic depth")
    c.raises(lambda: wire.mqtt_topic("/event"), wire.BadPayload, "empty dev in topic")


# --- store ------------------------------------------------------------------


def test_store(c: Checker, db: TempDb | TempSqlServer, clk: FakeClock) -> None:
    c.start("store: schema, dedupe, high-water")
    s = db.open("server", clk)
    c.eq(s.high_water(DEV, BOOT), None, "empty store has no high-water")
    e0 = wire.event(event_json(0, "boot"))
    c.eq(s.add_event(e0, "mqtt", clk.now), True, "first boot event inserted")
    c.eq(s.add_event(e0, "mqtt", clk.now), False, "QoS1 redelivery deduped by PK")
    c.eq(s.event_count(DEV, BOOT), 1, "one row after a duplicate")
    c.eq(s.high_water(DEV, BOOT), 0, "high-water is the boot event")
    s.add_event(wire.event(event_json(2, "alarm_on")), "tcp", clk.now)
    c.eq(s.high_water(DEV, BOOT), 2, "high-water advances")
    c.eq(s.event_loss(DEV, BOOT)["missing"], 1, "seq 1 is a hole")

    c.start("store: telemetry")
    st = db.open("telemetry", clk)
    clk.advance(500)
    t1 = wire.telemetry(telemetry_json(seq=1, t=1000, pcl=0.10))
    t2 = wire.telemetry(telemetry_json(seq=2, t=1200, pcl=0.20, st="DROWSY"))
    hidden = wire.telemetry(telemetry_json(seq=3, t=1400, pcl=0.90, obs="EYES_HIDDEN"))
    dup = wire.telemetry(telemetry_json(seq=1, t=1000, pcl=0.10))
    st.add_telemetry(t1, "udp", clk.now)
    t0 = clk.now - 1000
    for t in (t2, hidden, dup):
        clk.advance(200)
        st.add_telemetry(t, "udp", clk.now)
    sess = st.sessions()[0]
    c.eq(sess["dev"], DEV, "session row exists")
    c.eq(sess["t0_epoch_ms"], t0, "t0 = first receive time - t, and later rows do not move it")
    c.eq(sess["hello_dropped"], None, "no hello yet: dropped is unknown, not 0")
    c.eq(len(st.series(DEV, BOOT)), 4, "telemetry seq is not a key: 4 rows, incl. the repeat")

    ps = st.perclos_summary(DEV, BOOT)
    c.eq(ps["rows"], 4, "summary counts every row")
    c.eq(ps["observable_rows"], 3, "summary counts observable rows")
    c.near(ps["avg_perclos"], (0.10 + 0.20 + 0.10) / 3, 1e-9,
           "avg_perclos excludes EYES_HIDDEN (0.9 must not enter)")
    c.near(ps["observable_fraction"], 0.75, 1e-9, "observable fraction")

    loss = st.telemetry_loss(DEV, BOOT)
    c.eq((loss["distinct"], loss["expected"], loss["lost"]), (3, 3, 0),
         "udp loss over the distinct seq range")

    c.start("store: timeline and queries")
    rows = st.series(DEV, BOOT)
    c.ok(all(r["wall_ms"] == sess["t0_epoch_ms"] + r["t_ms"] for r in rows),
         "wall_ms = t0 + t_ms")
    c.eq([r["t_ms"] for r in rows], [1000, 1200, 1400, 1000], "series ordered by receive time")
    c.eq(len(st.series(DEV, BOOT, observable_only=True)), 3, "observable filter")
    c.eq(st.latest(DEV)["seq"], 1, "latest is the last received row")
    c.eq(st.latest(OTHER), None, "unknown device has no latest")
    c.eq(len(st.events(DEV, BOOT)), 0, "no events in this database")
    c.ok(s.events(DEV, BOOT)[0]["received_utc"].endswith("Z"), "received_utc is ISO-8601 UTC")

    st.bump("udp_ok", 3)
    st.bump("udp_ok", 2)
    c.eq(st.stats()["udp_ok"], 5, "counters accumulate")
    ack_id = st.record_operator_ack(DEV, "shift change", BOOT)
    c.ok(ack_id >= 1, "operator ack inserted")
    c.eq(st.operator_acks(DEV)[0]["note"], "shift change", "operator ack note")
    c.ok(st.prune(clk.now + 1) == 4, "prune deletes telemetry")
    c.eq(st.event_count(DEV, BOOT), 0, "prune does not touch events")
    st.close()

    c.start("store: hello and offline bookkeeping")
    st = db.open("telemetry", clk)
    st.note_hello(wire.hello(hello_json(dropped=2)), clk.now)
    sess = st.sessions()[0]
    c.eq(sess["hello_dropped"], 2, "hello.dropped stored")
    c.eq(sess["tcp_connected"], 1, "tcp marked up")
    c.eq(sess["tcp_connects"], 1, "connect counted")
    st.note_hello(wire.hello(hello_json(dropped=2)), clk.now)
    c.eq(st.sessions()[0]["tcp_connects"], 2, "reconnect counted")
    st.note_offline(wire.offline(lwt_json("link_lost")), clk.now)
    sess = st.sessions()[0]
    c.eq(sess["offline_reason"], "link_lost", "LWT stored")
    c.eq(sess["tcp_connected"], 0, "tcp marked down on LWT")
    c.eq(utc_iso(1_700_000_000_123), "2023-11-14T22:13:20.123Z", "utc_iso format")
    st.close()


# --- session ----------------------------------------------------------------


def test_session(c: Checker, db: TempDb | TempSqlServer, clk: FakeClock) -> None:
    c.start("session: backfill decision")
    s = db.open("session", clk)
    r = SessionRegistry(s)
    c.eq(r.on_hello(wire.hello(hello_json()), clk.now), ["B 0"],
         "nothing stored -> ask from seq 0")
    for seq in (0, 1, 2):
        _, cmds = r.on_event(wire.event(event_json(seq, "boot" if seq == 0 else "yawn")),
                             "mqtt", clk.now)
    c.eq(r.on_hello(wire.hello(hello_json()), clk.now), ["B 2"],
         "reconnect asks from the stored high-water")

    c.start("session: gap accounting")
    st = r.boot_state(DEV, BOOT)
    c.eq(st.high_water, 2, "high-water after 0,1,2")
    accepted, _ = r.on_event(wire.event(event_json(5, "alarm_on")), "tcp", clk.now)
    c.eq(accepted, True, "jump forward accepted")
    c.eq(r.boot_state(DEV, BOOT).gaps_observed, 2, "seq 3 and 4 counted as a gap")
    c.eq(r.totals.events_gap, 2, "totals.events_gap")
    accepted, _ = r.on_event(wire.event(event_json(4, "yawn")), "tcp", clk.now)
    c.eq(accepted, True, "late fill of the hole is stored")
    c.eq(r.boot_state(DEV, BOOT).gaps_observed, 2,
         "filling a hole does not decrement the observed-gap counter")
    c.eq(r.boot_state(DEV, BOOT).high_water, 5, "high-water is a maximum, not a cursor")
    accepted, _ = r.on_event(wire.event(event_json(5, "alarm_on")), "tcp", clk.now)
    c.eq(accepted, False, "replay is a duplicate")
    c.eq(r.boot_state(DEV, BOOT).duplicates, 1, "duplicate counted")
    c.eq(s.event_loss(DEV, BOOT)["missing"], 1,
         "seq 3 is still missing after 4 was refilled: the hole is measured, not assumed")

    c.start("session: first event with no watermark")
    s2 = db.open("session2", clk)
    r2 = SessionRegistry(s2)
    r2.on_hello(wire.hello(hello_json()), clk.now)
    r2.on_event(wire.event(event_json(7, "yawn")), "tcp", clk.now)
    c.eq(r2.boot_state(DEV, BOOT).gaps_observed, 7,
         "a first sighting at seq 7 leaves 0..6 unknown")

    c.start("session: A is rate-limited, force wins")
    s3 = db.open("session3", clk)
    r3 = SessionRegistry(s3)
    r3.on_hello(wire.hello(hello_json()), clk.now)
    _, cmds = r3.on_event(wire.event(event_json(0, "boot")), "tcp", clk.now)
    c.eq(cmds, ["A 0"], "first stored event acks immediately")
    _, cmds = r3.on_event(wire.event(event_json(1, "yawn")), "tcp", clk.now + 100)
    c.eq(cmds, [], "second ack inside the 1 s window is suppressed")
    _, cmds = r3.on_event(wire.event(event_json(2, "yawn")), "tcp",
                          clk.now + ACK_MIN_INTERVAL_MS)
    c.eq(cmds, ["A 2"], "ack resumes after the window")
    cmds = r3.on_backfill_end(wire.backfill_end(backfill_end_json(3)), DEV, BOOT, clk.now + 200)
    c.eq(cmds, [], "already acknowledged through the high-water: nothing to send")
    r3.on_event(wire.event(event_json(9, "alarm_on")), "mqtt", clk.now + 300)
    cmds = r3.on_backfill_end(wire.backfill_end(backfill_end_json(1)), DEV, BOOT, clk.now + 400)
    c.eq(cmds, ["A 9"], "backfill_end forces an ack even inside the window")
    c.eq(r3.totals.acks, 3, "three A lines total")
    c.eq(r3.totals.backfills, 2, "backfill_end counted")


# --- tcp framing ------------------------------------------------------------


def test_tcp_framing(c: Checker, db: TempDb | TempSqlServer, clk: FakeClock) -> None:
    c.start("tcp: framing and partial reads")
    s = db.open("tcp", clk)
    r = SessionRegistry(s)
    sess = TcpSession(r, "test")
    line = (json.dumps(hello_json()) + "\n").encode()
    cmds = []
    for b in line:  # one byte per call, the worst case for a line reader
        cmds.extend(sess.feed(bytes([b])))
    c.eq(cmds, ["B 0"], "a hello split across 70 reads still parses once")
    c.eq(sess.dev, DEV, "session remembers the device")
    c.eq(sess.lines, 1, "one line consumed")

    c.eq(sess.feed(b"") == [], True, "empty read is harmless")

    ev = ("E" + json.dumps(event_json(1, "boot")) + "\n").encode()
    tm = ("S" + json.dumps(telemetry_json())).encode()
    half = len(tm) // 2
    c.eq(sess.feed(ev + tm[:half]), ["A 1"], "event acked; half a snapshot buffered")
    c.eq(sess.feed(tm[half:] + b"\n"), [], "the snapshot completes on the next read")
    c.eq(sess.snapshots, 1, "snapshot counted")
    c.eq(s.event_count(DEV, BOOT), 1, "event stored over TCP")

    c.start("tcp: bad input does not kill the session")
    c.eq(sess.feed(b"garbage\n"), [], "garbage line ignored")
    c.eq(sess.bad, 1, "bad line counted")
    c.eq(sess.feed(b"\n"), [], "blank line ignored")
    c.eq(sess.feed(b"S{}\n"), [], "empty JSON object rejected")
    c.eq(sess.bad, 2, "second bad line counted")
    clk.advance(2000)
    c.eq(sess.feed(("E" + json.dumps(event_json(2, "yawn")) + "\r\n").encode()), ["A 2"],
         "CRLF line accepted after the bad ones")
    c.eq(s.event_count(DEV, BOOT), 2, "the session kept storing")

    c.start("tcp: oversized line is dropped, not buffered forever")
    before = sess.too_long
    c.eq(sess.feed(b"E" + b"x" * 2000 + b"\n"), [], "2000-byte line dropped")
    c.eq(sess.too_long, before + 1, "too-long line counted")
    buffered = sess.feed(b"E" + b"y" * 9000)  # no newline, past MAX_BUFFER
    c.eq(buffered, [], "runaway line with no newline: nothing emitted")
    c.eq(sess.too_long, before + 2, "runaway buffer counted")
    clk.advance(2000)
    c.eq(sess.feed(b"\n" + ("E" + json.dumps(event_json(3, "yawn")) + "\n").encode()), ["A 3"],
         "resynchronised on the next newline")

    c.start("tcp: backfill_end needs a hello on the same connection")
    s2 = db.open("tcp2", clk)
    r2 = SessionRegistry(s2)
    for seq in (0, 1):
        r2.on_event(wire.event(event_json(seq, "boot" if seq == 0 else "yawn")), "mqtt", clk.now)
    sess2 = TcpSession(r2, "test2")
    c.eq(sess2.feed((json.dumps(backfill_end_json(4)) + "\n").encode()), [],
         "orphan backfill_end ignored")
    c.eq(sess2.orphans, 1, "orphan counted")
    c.eq(sess2.feed((json.dumps(hello_json()) + "\n").encode()), ["B 1"],
         "hello answers with the stored high-water")
    c.eq(sess2.feed((json.dumps(backfill_end_json(4)) + "\n").encode()), ["A 1"],
         "backfill_end after hello acks the high-water")


# --- mqtt -------------------------------------------------------------------


def test_mqtt(c: Checker, db: TempDb, clk: FakeClock) -> None:
    c.start("mqtt: message path")

    class Msg:
        def __init__(self, topic: str, payload: bytes):
            self.topic = topic
            self.payload = payload

    s = Store.open_sqlite(os.path.join(db.dir, "mqtt.db"), clock=clk)
    r = SessionRegistry(s)
    m = MqttIngest(r)
    c.eq(m.handle_message(f"{DEV}/event", jb(event_json(0, "boot"))), "event", "boot event stored")
    c.eq(m.handle_message(f"{DEV}/event", jb(event_json(0, "boot"))), "duplicate",
         "QoS1 redelivery recognised")
    c.eq(m.handle_message(f"{DEV}/event", jb(event_json(1, "alarm_on", aux=1500))), "event",
         "alarm_on stored")
    c.eq(m.handle_message(f"{DEV}/telemetry", jb(telemetry_json(alm=True))), "telemetry",
         "1 Hz snapshot during an alarm stored")
    c.eq(m.handle_message(f"{DEV}/status", jb(lwt_json("link_lost"))), "offline", "LWT stored")
    c.eq(s.sessions()[0]["offline_reason"], "link_lost", "LWT landed in the session row")
    c.eq(m.handle_message(f"{OTHER}/event", jb(event_json(2, "yawn"))), "rejected",
         "payload dev must match the topic")
    c.eq(m.handle_message(f"{DEV}/log", jb(event_json(2, "yawn"))), "rejected",
         "unknown topic leaf")
    c.eq(m.handle_message(f"{DEV}/event", b"{not json"), "rejected", "broken JSON")
    c.eq(m.rejected, 3, "three rejects counted")
    c.eq(m.received, 8, "every message counted")
    c.eq(len(s.events(DEV, BOOT)), 2, "two distinct events stored")
    c.eq(r.totals.per_source.get("mqtt"), 3, "events + snapshot attributed to mqtt")

    # The callback wrapper is what paho actually calls; exercise it once so a
    # signature mismatch cannot hide until the broker is up.
    m._on_message(None, None, Msg(f"{DEV}/event", jb(event_json(3, "yawn"))))  # noqa: SLF001
    c.eq(s.event_count(DEV, BOOT), 3, "paho callback wrapper reaches the store")


# --- http -------------------------------------------------------------------


def test_http(c: Checker, db: TempDb, clk: FakeClock) -> None:
    c.start("http: handlers")
    s = Store.open_sqlite(os.path.join(db.dir, "http.db"), clock=clk)
    r = SessionRegistry(s)
    r.on_telemetry(wire.telemetry(telemetry_json(seq=1, t=1000, pcl=0.2)), "udp", clk.now)
    r.on_event(wire.event(event_json(0, "boot")), "mqtt", clk.now)
    r.on_hello(wire.hello(hello_json()), clk.now)
    ctx = Context(s, r)

    code, body = health(ctx)
    h = json.loads(body)
    c.eq(code, 200, "health 200")
    c.eq(h["totals"]["telemetry"], 1, "health telemetry count")
    c.eq(h["totals"]["events_new"], 1, "health event count")
    c.eq(h["boots"][0]["high_water"], 0, "health reports per-boot high-water")

    c.eq(latest(ctx, {})[0], 400, "latest without dev")
    c.eq(latest(ctx, {"dev": [OTHER]})[0], 404, "latest for an unknown device")
    code, body = latest(ctx, {"dev": [DEV]})
    c.eq((code, json.loads(body)["dev"]), (200, DEV), "latest row")
    c.ok("payload" not in json.loads(body), "raw payload is not sent to the browser")

    code, body = series(ctx, {"dev": [DEV], "minutes": ["10"]})
    c.eq(code, 200, "series 200")
    c.eq(len(json.loads(body)["rows"]), 1, "series rows")
    c.eq(json.loads(body)["observable_only"], True, "observable by default")

    code, body = summary(ctx, {"dev": [DEV], "boot": [str(BOOT)]})
    sm = json.loads(body)
    c.eq(code, 200, "summary 200")
    c.near(sm["perclos"]["avg_perclos"], 0.2, 1e-9, "summary avg")
    c.eq(sm["event_loss"]["high_water"], 0, "summary event loss")
    c.eq(summary(ctx, {"dev": [DEV]})[0], 400, "summary needs boot")

    code, body = ack_post(ctx, {}, {"dev": DEV, "boot": BOOT, "note": "operator"})
    c.eq(code, 200, "ack recorded")
    c.eq(json.loads(body)["ok"], True, "ack ok")
    c.eq(ack_post(ctx, {}, {})[0], 400, "ack without dev")
    c.eq(ack_post(ctx, {}, {"dev": DEV, "boot": "1"})[0], 400, "ack with a string boot")

    code, body = events(ctx, {"dev": [DEV], "boot": [str(BOOT)]})
    c.eq(len(json.loads(body)["events"]), 1, "events handler")
    s.close()


def test_fake_device(c: Checker) -> None:
    """The fake device must produce payloads the real parser accepts.

    If the two drift apart, every "works end to end" demo is measuring the
    fake against itself.
    """
    c.start("fake device: payloads match the wire format")
    d = FakeDevice("esp32-fake01", boot=42)
    t = wire.telemetry(d.telemetry(1.0))
    c.eq((t.dev, t.boot, t.obs, t.state_known), ("esp32-fake01", 42, "OBSERVABLE", True),
         "telemetry parses")
    c.eq(t.mar is not None, True, "mar present while the face is visible")
    d.t0 -= 21.0  # jump into the FACE_LOST window
    t2 = wire.telemetry(d.telemetry(21.0))
    c.eq(t2.obs, "FACE_LOST", "scenario reaches FACE_LOST")
    c.eq(t2.mar, None, "no landmarks while the face is lost")
    c.eq(t2.p_left, -1.0, "no eye probability while the face is lost")
    d.t0 += 21.0

    fired = []
    for at in (0.0, 6.8, 14.0, 18.0, 20.0, 24.0):
        fired += [(kind, wire.event(d.push_event(kind, at, obs, st, aux)))
                  for kind, st, obs, aux in d.scripted(at)]
    c.eq([k for k, _ in fired], ["boot", "yawn", "alarm_on", "alarm_off",
                                 "obs_change", "obs_change"], "the scenario fires each event once")
    c.eq([e.seq for _, e in fired], list(range(len(fired))), "event seq is monotonic from 0")
    c.ok(all(e.kind_known for _, e in fired), "every kind is a known event kind")
    c.eq(fired[-1][1].aux, 3, "obs_change carries the previous obs index")
    h = wire.hello(d.hello())
    c.eq((h.dev, h.boot, h.dropped), ("esp32-fake01", 42, 0), "hello parses")

    d.ring.clear()
    d.dropped = 0
    start = d.next_event_seq
    for i in range(60):
        d.push_event("yawn", 0.0, "OBSERVABLE", "AWAKE", i)
    c.eq(len(d.ring), 48, "ring is capped at 48")
    c.eq(d.dropped, 12, "overflow is counted, like the firmware")
    c.eq([e["seq"] for e in d.ring][:2], [start + 12, start + 13],
         "the oldest events are the ones dropped")

    # The publisher and the subscriber are written by different halves of the
    # project: this is the check that their topic strings still meet.
    c.start("fake device: MQTT topics meet the server's wildcards")
    from .fake_device import MqttPublisher

    mp = MqttPublisher("127.0.0.1", 1883, "esp32-fake01", 42)
    c.eq(wire.mqtt_topic("esp32-fake01/event"), ("esp32-fake01", "event"),
         "publisher topic parses as an event")
    c.eq(wire.mqtt_topic("esp32-fake01/telemetry"), ("esp32-fake01", "telemetry"),
         "publisher topic parses as telemetry")
    off = wire.offline(mp.offline_payload("link_lost"))
    c.eq((off.dev, off.reason), ("esp32-fake01", "link_lost"), "will payload parses as offline")
    c.raises(lambda: wire.event(mp.offline_payload("link_lost")), wire.BadPayload,
             "the will is not an event: `kind: offline` is rejected on /event")


# --- etl --------------------------------------------------------------------
def test_etl(c: Checker, db: TempDb, clk: FakeClock) -> None:
    c.start("etl: 5 s buckets and T-SQL generation")
    s = Store.open_sqlite(os.path.join(db.dir, "etl.db"), clock=clk)
    r = SessionRegistry(s)
    # 24 samples at 5 Hz = 12 s of device time = 3 buckets of 5 s.
    for i in range(24):
        obs = "EYES_HIDDEN" if i % 6 == 5 else "OBSERVABLE"
        pcl = 0.9 if obs == "EYES_HIDDEN" else 0.2
        r.on_telemetry(
            wire.telemetry(telemetry_json(seq=i + 1, t=i * 500, pcl=pcl, obs=obs,
                                          yw=i // 10, alm=(i > 20))),
            "udp", clk.now,
        )
    r.on_event(wire.event(event_json(0, "boot")), "mqtt", clk.now)
    r.on_event(wire.event(event_json(1, "alarm_on", aux=1500)), "mqtt", clk.now)

    buckets = etl.telemetry_buckets(s, 0)
    c.eq(len(buckets), 3, "12 s of device time is 3 buckets")
    c.eq(sum(b["samples"] for b in buckets), 24, "every sample is in exactly one bucket")
    c.eq(buckets[0]["samples"], 10, "bucket 0 holds 10 samples of 5 Hz")
    c.near(buckets[0]["perclos_avg"], 0.2, 1e-9,
           "bucket average excludes the EYES_HIDDEN sample inside it")
    c.near(buckets[0]["perclos_max"], 0.2, 1e-9, "bucket max excludes it too")
    c.near(buckets[0]["observable_f"], 0.9, 1e-9, "observable fraction is kept as its own column")
    c.eq(buckets[2]["yawns"], 2, "cumulative counters take the bucket maximum")
    c.eq(buckets[2]["alarm"], True, "alarm is sticky within the bucket")
    c.ok(buckets[1]["bucket_ms"] - buckets[0]["bucket_ms"] == etl.BUCKET_MS,
         "buckets are exactly 5 s apart on the server clock")
    c.eq(len({b["bucket_ms"] for b in buckets}), 3, "bucket keys are distinct")

    # A bucket in which the eyes were never visible has no PERCLOS at all --
    # NULL, not 0.0 and not the frozen value.
    s2 = Store.open_sqlite(os.path.join(db.dir, "etl_hidden.db"), clock=clk)
    r2 = SessionRegistry(s2)
    for i in range(3):
        r2.on_telemetry(
            wire.telemetry(telemetry_json(seq=i + 1, t=i * 500, obs="EYES_HIDDEN", pcl=0.75)),
            "udp", clk.now,
        )
    b2 = etl.telemetry_buckets(s2, 0)
    c.eq(len(b2), 1, "one bucket")
    c.eq(b2[0]["perclos_avg"], None, "no observable sample: perclos_avg is NULL")
    c.near(b2[0]["observable_f"], 0.0, 1e-9, "observable fraction 0")
    s2.close()

    script, counts = etl.build_script(s, 0)
    c.eq(counts, {"telemetry_5s": 3, "events": 2, "sessions": 1}, "row counts")
    c.ok("CREATE TABLE dbo.telemetry_5s" in script, "DDL emitted")
    c.ok("MERGE dbo.telemetry_5s" in script, "telemetry MERGE emitted")
    c.ok("MERGE dbo.events" in script, "events MERGE emitted")
    c.ok("MERGE dbo.sessions" in script, "sessions MERGE emitted")
    c.ok("ON t.dev = s.dev AND t.boot = s.boot AND t.seq = s.seq" in script,
         "events dedupe on the same key as MySQL")
    c.ok("'alarm_on'" in script, "event kind in the script")
    c.ok("0.9" in script, "observable fraction in the script")
    c.eq(etl.q("a'b"), "'a''b'", "single quotes escaped")
    c.eq(etl.q(None), "NULL", "None is NULL")
    c.eq(etl.q(True), "1", "bool is a BIT literal")
    c.eq(len(etl.merge_statements("events", ["dev", "boot", "seq"],
                                  ["dev", "boot", "seq", "t_ms", "wall_utc", "kind",
                                   "st", "obs", "aux"], [])), 0,
         "no rows, no statement")
    big = [{"dev": DEV, "boot": BOOT, "seq": i, "t_ms": i, "wall_utc": "x",
            "kind": "yawn", "st": "AWAKE", "obs": "OBSERVABLE", "aux": 0}
           for i in range(etl.BATCH + 1)]
    c.eq(len(etl.merge_statements("events", ["dev", "boot", "seq"], list(big[0]),
                                  [r for r in big])), 2,
         "more than one batch is split into more than one statement")

    # The statement splitter is where a "dry run looks right, apply creates
    # half the tables" bug lives, so it is tested on the real generated script.
    c.start("etl: the script splits into runnable statements")
    stmts = list(etl.statements(script))
    c.ok(all(s.endswith(";") for s in stmts), "every statement keeps its terminator (MERGE needs it)")
    c.ok(any("CREATE TABLE dbo.telemetry_5s" in s for s in stmts),
         "the header comment does not swallow the first CREATE TABLE")
    c.ok(not any(s.lstrip().startswith("--") for s in stmts), "no statement is only a comment")
    c.eq(sum(s.count("MERGE") for s in stmts), 3, "one MERGE each for telemetry, events, sessions")
    s.close()


def test_etl_apply(c: Checker, dwh: TempSqlServer) -> None:
    """The generated T-SQL, executed: parsing, MERGE syntax, idempotency.

    ``--dry-run`` only proves the script *looks* right.  This closes the loop
    that used to be open: the same bytes ``etl.build_script`` writes are applied
    twice to a real SQL Server, so a syntax error, a missing semicolon after
    ``MERGE``, or a missing ``CREATE TABLE`` (swallowed by a header comment)
    fails here.  The second apply is the interesting one: a ``MERGE`` must
    update, not duplicate.

    The *source* is SQL Server too, on purpose: the bucket query is the one
    piece of SQL that is not the same shape on every engine (SQL Server refuses
    ``t.t_ms / ?`` in a SELECT that groups by ``t.t_ms / ?``, while SQLite and
    MySQL accept it), so running the export from SQLite would not test it.
    """
    c.start("etl: SQL Server -> script -> SQL Server, applied twice")
    clk = FakeClock()
    src = dwh.open("etl_src", clk)
    r = SessionRegistry(src)
    for i in range(12):
        r.on_telemetry(wire.telemetry(telemetry_json(seq=i + 1, t=i * 500, pcl=0.2)), "udp", clk.now)
        clk.advance(200)
    r.on_event(wire.event(event_json(0, "boot")), "mqtt", clk.now)
    script, counts = etl.build_script(src, 0)
    src.close()

    dsn = dwh.dsn("etl_dwh")
    n1 = etl.apply(script, dsn)
    n2 = etl.apply(script, dsn)
    conn = dwh.connect("etl_dwh")
    try:
        cur = conn.cursor()
        cur.execute("SELECT COUNT(*) FROM dbo.telemetry_5s")
        t_rows = cur.fetchone()[0]
        cur.execute("SELECT COUNT(*) FROM dbo.events")
        e_rows = cur.fetchone()[0]
        cur.execute("SELECT COUNT(*) FROM dbo.sessions")
        s_rows = cur.fetchone()[0]
        cur.execute("SELECT perclos_avg FROM dbo.telemetry_5s ORDER BY bucket_ms")
        pcls = [row[0] for row in cur.fetchall()]
    finally:
        conn.close()

    c.eq(n1, n2, "the second apply runs the same statement count (every DDL is guarded)")
    c.eq((t_rows, e_rows, s_rows),
         (counts["telemetry_5s"], counts["events"], counts["sessions"]),
         "the second apply created no duplicates")
    c.ok(pcls and pcls[0] is not None, "perclos_avg survived the round trip")
    if pcls and pcls[0] is not None:
        c.near(float(pcls[0]), 0.2, 1e-9, "perclos_avg value")


# --- end to end on loopback -------------------------------------------------


def _pump(sock: socket.socket, seconds: float = 0.4) -> list[str]:
    """Collect every complete line that arrives within ``seconds``."""
    sock.settimeout(seconds)
    data = b""
    deadline = time.time() + seconds
    while time.time() < deadline:
        try:
            chunk = sock.recv(4096)
        except socket.timeout:
            break
        if not chunk:
            break
        data += chunk
        if data.endswith(b"\n"):
            break
    return [l for l in data.decode("ascii", "replace").splitlines() if l.strip()]


def test_loopback(c: Checker, db: TempDb | TempSqlServer) -> None:
    """Real UDP datagrams, a real TCP connection, a real HTTP GET."""
    c.start(f"e2e: UDP -> {db.label}")
    s = db.open("e2e")
    r = SessionRegistry(s)
    udp = UdpServer(("127.0.0.1", 0), r)
    tcp = TcpServer(("127.0.0.1", 0), r)
    ctx = Context(s, r, udp=udp, tcp=tcp)
    http = HttpServer(("127.0.0.1", 0), ctx)
    for srv in (udp, tcp, http):
        srv.daemon_threads = True

    threads = [threading.Thread(target=srv.serve_forever, daemon=True) for srv in (udp, tcp, http)]
    for t in threads:
        t.start()
    try:
        udp_addr = udp.server_address
        tcp_addr = tcp.server_address
        http_addr = http.server_address
        u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        for seq, obs, pcl in ((1, "OBSERVABLE", 0.10), (2, "OBSERVABLE", 0.30),
                              (4, "OBSERVABLE", 0.50), (5, "EYES_HIDDEN", 0.90)):
            u.sendto(jb(telemetry_json(seq=seq, t=seq * 200, obs=obs, pcl=pcl)), udp_addr)
        u.sendto(b"not json", udp_addr)
        u.close()
        deadline = time.time() + 5
        while s.stats().get("bad_payload", 0) < 1 and time.time() < deadline:
            time.sleep(0.02)
        c.eq(s.perclos_summary(DEV, BOOT)["rows"], 4, "4 datagrams stored, the 5th rejected")
        c.eq(udp.ingest.rejected, 1, "bad datagram counted")
        c.eq(s.perclos_summary(DEV, BOOT)["observable_rows"], 3, "EYES_HIDDEN row present but excluded")
        loss = s.telemetry_loss(DEV, BOOT)
        c.eq((loss["distinct"], loss["expected"], loss["lost"]), (4, 5, 1),
             "seq 3 never arrived: UDP loss is visible, not silently averaged away")

        c.start("e2e: TCP hello -> B, events -> A, backfill_end")
        t = socket.create_connection(tcp_addr, timeout=5)
        t.sendall((json.dumps(hello_json(dropped=0)) + "\n").encode())
        c.eq(_pump(t), ["B 0"], "server asks for everything it does not have")
        c.eq(s.sessions()[0]["tcp_connected"], 1, "session marked connected")
        t.sendall(b"".join((f"E{json.dumps(event_json(i, 'yawn'))}\n").encode() for i in (1, 2)))
        c.eq(_pump(t), ["A 1"], "a burst of events yields one A: the 1 s cap holds")
        t.sendall((json.dumps(backfill_end_json(0)) + "\n").encode())
        c.eq(_pump(t), ["A 2"], "backfill_end forces the ack up to the stored high-water")
        c.eq(s.event_count(DEV, BOOT), 2, "two events stored over TCP")
        t.close()

        c.start("e2e: reconnect resumes from the stored high-water")
        t = socket.create_connection(tcp_addr, timeout=5)
        t.sendall((json.dumps(hello_json(dropped=0)) + "\n").encode())
        c.eq(_pump(t), ["B 2"], "B carries the stored high-water, not a memory guess")
        t.sendall((f"E{json.dumps(event_json(2, 'yawn'))}\n").encode())
        c.eq(_pump(t), [], "replayed event is a duplicate: no A")
        c.eq(r.boot_state(DEV, BOOT).duplicates, 1, "duplicate counted across connections")
        t.close()

        c.start("e2e: HTTP")
        base = f"http://127.0.0.1:{http_addr[1]}"
        with urllib.request.urlopen(base + "/", timeout=5) as resp:
            page = resp.read().decode()
        c.eq(resp.status, 200, "status page 200")
        c.ok("Drowsiness server" in page, "status page content")
        with urllib.request.urlopen(base + "/api/health", timeout=5) as resp:
            h = json.loads(resp.read())
        c.eq(h["ok"], True, "health ok")
        c.eq(h["totals"]["telemetry"], 4, "health sees the UDP rows")
        with urllib.request.urlopen(base + f"/api/summary?dev={DEV}&boot={BOOT}", timeout=5) as resp:
            sm = json.loads(resp.read())
        c.eq(sm["event_loss"]["high_water"], 2, "summary high-water over HTTP")
        req = urllib.request.Request(
            base + "/api/ack", data=jb({"dev": DEV, "boot": BOOT, "note": "nm"}),
            headers={"Content-Type": "application/json"}, method="POST",
        )
        with urllib.request.urlopen(req, timeout=5) as resp:
            c.eq(json.loads(resp.read())["ok"], True, "POST /api/ack over HTTP")
        try:
            urllib.request.urlopen(base + "/api/nope", timeout=5)
            c.ok(False, "unknown route should be 404")
        except urllib.error.HTTPError as e:
            c.eq(e.code, 404, "unknown route is 404")
    finally:
        for srv in (udp, tcp, http):
            srv.shutdown()
            srv.server_close()
        s.close()


# --- main -------------------------------------------------------------------


def main() -> int:
    c = Checker()
    db = TempDb()
    sql = TempSqlServer()
    try:
        test_wire(c)
        # The store contract is engine-agnostic: run it on SQLite always, and
        # on a real SQL Server when one answers.  Same checks, same statements.
        for stores in (db, sql):
            if stores is sql:
                if not sql.available():
                    print(f"-- {sql.label}: SKIPPED ({sql.error})")
                    continue
                print(f"-- {sql.label}: {sql.server} via {sql.driver}, real databases")
            test_store(c, stores, FakeClock())
            test_session(c, stores, FakeClock())
            test_tcp_framing(c, stores, FakeClock())
            test_loopback(c, stores)

        clk = FakeClock()
        test_mqtt(c, db, clk)
        test_http(c, db, clk)
        test_fake_device(c)
        test_etl(c, db, clk)
        if sql.available():
            test_etl_apply(c, sql)
        else:
            print(f"-- etl: apply SKIPPED ({sql.error})")
    except Exception:
        traceback.print_exc()
        print("ABORTED: an exception escaped a test group")
        return 2
    finally:
        db.cleanup()
        sql.cleanup()
    return c.done()


if __name__ == "__main__":
    sys.exit(main())
