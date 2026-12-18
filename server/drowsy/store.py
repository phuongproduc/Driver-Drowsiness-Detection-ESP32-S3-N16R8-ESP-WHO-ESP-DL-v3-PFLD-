"""Storage: one API, three engines.

MySQL is the single source of truth in the design.  SQLite is the engine the
tests and the demo run on -- zero install, one file.  SQL Server is the engine
the *validation machine* has, so it is the one that proves the code runs
against a real server and not only against a file.

All three schemas keep the same columns in the same order, so a single set of
statement strings works on all of them.  What differs is mechanical, and is
confined to the backend classes:

  engine     duplicate insert     row limit        auto id
  sqlite     INSERT OR IGNORE     LIMIT ?          AUTOINCREMENT
  mysql      INSERT IGNORE        LIMIT ?          AUTO_INCREMENT
  sqlserver  catch SQLSTATE 23000 TOP (?)          IDENTITY(1,1)

Every write goes through a lock.  SQLite is opened with ``check_same_thread=
False`` because the UDP, TCP, MQTT and HTTP threads all reach the same file, and
serialising here is cheaper than a connection per thread.  The client/server
engines get the same lock for the same reason: one writer is simpler than a
connection pool, and the ingest rates here (5 Hz telemetry, bursty events) are
nowhere near a single connection's limit.
"""

from __future__ import annotations

import os
import re
import sqlite3
import threading
import time
from datetime import datetime, timezone
from typing import Any, Iterable

from . import wire

HERE = os.path.dirname(os.path.abspath(__file__))
SCHEMA_DIR = os.path.dirname(HERE)


def now_ms() -> int:
    return int(time.time() * 1000)


def utc_iso(ms: int | None) -> str | None:
    """Server epoch ms -> ISO-8601 UTC, the format the reports print."""
    if ms is None:
        return None
    dt = datetime.fromtimestamp(ms / 1000.0, tz=timezone.utc)
    return dt.strftime("%Y-%m-%dT%H:%M:%S.") + f"{ms % 1000:03d}Z"


def _split_sql(text: str) -> list[str]:
    """Split a DDL file into statements, dropping ``--`` comment lines.

    ``sqlite3.executescript`` does this itself; this is for MySQL, which has no
    equivalent in the driver.
    """
    body = "\n".join(l for l in text.splitlines() if not l.strip().startswith("--"))
    return [s.strip() for s in body.split(";") if s.strip()]


class SqliteBackend:
    dialect = "sqlite"

    def __init__(self, path: str):
        self.path = path
        d = os.path.dirname(os.path.abspath(path))
        if d:
            os.makedirs(d, exist_ok=True)
        self._db = sqlite3.connect(path, check_same_thread=False, isolation_level=None)
        self._db.row_factory = sqlite3.Row
        self._db.execute("PRAGMA journal_mode=WAL")
        self._db.execute("PRAGMA synchronous=NORMAL")
        self._db.execute("PRAGMA busy_timeout=5000")

    def script(self, text: str) -> None:
        self._db.executescript(text)

    def execute(self, sql: str, params: Iterable[Any] = ()) -> int:
        cur = self._db.execute(sql, tuple(params))
        n = cur.rowcount
        cur.close()
        return n

    def insert_ignore(self, tail: str, params: Iterable[Any] = ()) -> int:
        """``INSERT`` the row unless it already exists; return rows written."""
        return self.execute("INSERT OR IGNORE INTO " + tail, params)

    def query(self, sql: str, params: Iterable[Any] = ()) -> list[dict]:
        cur = self._db.execute(sql, tuple(params))
        rows = [dict(r) for r in cur.fetchall()]
        cur.close()
        return rows

    def close(self) -> None:
        self._db.close()


class MysqlBackend:
    """MySQL 8 via ``pymysql``.

    Not executed on the validation machine (no MySQL there); the schema and the
    statements are the ones the SQLite and SQL Server backends execute, so the
    only untested surface is the driver call itself.  Marked unverified in
    docs/protocol.md A9.
    """

    dialect = "mysql"

    def __init__(self, **kw: Any):
        import pymysql  # imported here so SQLite users do not need it
        import pymysql.cursors

        # `Store.for_url()` shares one key mapping across engines and spells the
        # endpoint `server`; PyMySQL calls it `host`. Translate here so both the
        # documented `mysql:host=...` URL and a direct `server=...` call work.
        if "server" in kw:
            server = kw.pop("server")
            kw.setdefault("host", server)

        self._db = pymysql.connect(
            autocommit=True, cursorclass=pymysql.cursors.DictCursor, charset="utf8mb4", **kw
        )

    @staticmethod
    def _p(sql: str) -> str:
        # The statements are written with SQLite placeholders; no literal '?'
        # appears in any of them, so this is a safe mechanical translation.
        return sql.replace("?", "%s")

    def script(self, text: str) -> None:
        with self._db.cursor() as cur:
            for stmt in _split_sql(text):
                cur.execute(stmt)

    def execute(self, sql: str, params: Iterable[Any] = ()) -> int:
        with self._db.cursor() as cur:
            n = cur.execute(self._p(sql), tuple(params))
        return n

    def insert_ignore(self, tail: str, params: Iterable[Any] = ()) -> int:
        return self.execute("INSERT IGNORE INTO " + tail, params)

    def query(self, sql: str, params: Iterable[Any] = ()) -> list[dict]:
        with self._db.cursor() as cur:
            cur.execute(self._p(sql), tuple(params))
            return list(cur.fetchall())

    def close(self) -> None:
        self._db.close()


#: ``... LIMIT ?`` / ``... LIMIT 20`` at the very end of a statement.  The
#: statements keep the limit last on purpose, so this rewrite is unambiguous.
_LIMIT_TAIL = re.compile(r"\bLIMIT\s+(\?|\d+)\s*$", re.IGNORECASE)

#: The instance SQL Server Express installs by default: local host, named
#: instance, Windows authentication, shared memory or named pipes -- no TCP
#: listener and no password, which is exactly what the driver finds here.
_LOCAL_EXPRESS = ".\\SQLEXPRESS"


class SqlServerBackend:
    """SQL Server 2008+ via ``pyodbc``.

    Verified against SQL Server 2008 SP1 Express (10.0.2531.0) over ODBC Driver
    17 and Windows authentication.  Three mechanical differences, all confined
    here:

      * no ``INSERT ... IGNORE``: the primary key raises SQLSTATE 23000, caught
        and reported as "0 rows".  Autocommit is on, so the failed statement is
        rolled back on its own and the connection stays usable;
      * no ``LIMIT``: SQL Server wants ``SELECT TOP (n)`` at the front, so the
        tail is moved.  A parameter inside ``TOP (?)`` is accepted by 2008;
      * no ``AUTO_INCREMENT``: ``IDENTITY(1,1)`` in ``schema.sqlserver.sql``.
    """

    dialect = "sqlserver"

    def __init__(self, **kw: Any):
        import pyodbc

        self._pyodbc = pyodbc
        self._db = pyodbc.connect(self._cs(kw), autocommit=True, timeout=kw.get("timeout", 10))

    @staticmethod
    def _cs(kw: dict[str, Any]) -> str:
        driver = kw.get("driver") or "ODBC Driver 17 for SQL Server"
        parts = [
            f"DRIVER={{{driver}}}",
            f"SERVER={kw.get('server') or _LOCAL_EXPRESS}",
            f"DATABASE={kw.get('database') or 'drowsy'}",
        ]
        if kw.get("uid") or kw.get("user"):
            parts += [f"UID={kw.get('uid') or kw.get('user')}", f"PWD={kw.get('pwd') or kw.get('password') or ''}"]
        else:
            parts.append("Trusted_Connection=yes")
        return ";".join(parts) + ";"

    @staticmethod
    def _t(sql: str) -> str:
        m = _LIMIT_TAIL.search(sql)
        if not m:
            return sql
        head = sql[: m.start()].rstrip()
        return re.sub(
            r"^\s*SELECT\s+", f"SELECT TOP ({m.group(1)}) ", head, count=1, flags=re.IGNORECASE
        )

    def _prepare(self, sql: str, params: Iterable[Any]) -> tuple[str, tuple]:
        """Move a trailing ``LIMIT ?`` parameter to the front, where TOP sits.

        The limit is always the last placeholder in the statement, so moving it
        to index 0 keeps every other parameter at its original position.  The
        bug this avoids is silent: a misplaced parameter makes the string
        ``dev`` land in ``TOP`` and the server rejects the whole query.
        """
        m = _LIMIT_TAIL.search(sql)
        values = tuple(params)
        if not m:
            return sql, values
        if m.group(1) == "?" and values:
            values = values[-1:] + values[:-1]
        return self._t(sql), values

    def script(self, text: str) -> None:
        cur = self._db.cursor()
        try:
            for stmt in _split_sql(text):
                cur.execute(stmt)
        finally:
            cur.close()

    def execute(self, sql: str, params: Iterable[Any] = ()) -> int:
        query, values = self._prepare(sql, params)
        cur = self._db.cursor()
        try:
            cur.execute(query, values)
            return cur.rowcount
        finally:
            cur.close()

    def insert_ignore(self, tail: str, params: Iterable[Any] = ()) -> int:
        cur = self._db.cursor()
        try:
            cur.execute("INSERT INTO " + tail, tuple(params))
            return cur.rowcount
        except self._pyodbc.IntegrityError:
            return 0
        finally:
            cur.close()

    def query(self, sql: str, params: Iterable[Any] = ()) -> list[dict]:
        query, values = self._prepare(sql, params)
        cur = self._db.cursor()
        try:
            cur.execute(query, values)
            cols = [c[0] for c in cur.description]
            return [dict(zip(cols, row)) for row in cur.fetchall()]
        finally:
            cur.close()

    def close(self) -> None:
        self._db.close()


class Store:
    """All reads and writes the ingest threads need."""

    def __init__(self, backend: SqliteBackend | MysqlBackend | SqlServerBackend, clock=now_ms):
        self._b = backend
        self._clock = clock
        self._lock = threading.RLock()
        self._apply_schema()

    # --- construction -------------------------------------------------------

    @classmethod
    def open_sqlite(cls, path: str, clock=now_ms) -> "Store":
        return cls(SqliteBackend(path), clock=clock)

    @classmethod
    def open_mysql(cls, **kw: Any) -> "Store":
        return cls(MysqlBackend(**kw))

    @classmethod
    def open_sqlserver(cls, clock=now_ms, **kw: Any) -> "Store":
        return cls(SqlServerBackend(**kw), clock=clock)

    @classmethod
    def for_url(cls, url: str) -> "Store":
        """``sqlite:PATH``, ``mysql:host=..;user=..;passwd=..;db=..`` or
        ``sqlserver:[server=..;database=..;driver=..|uid=..;pwd=..]``."""
        kind, _, rest = url.partition(":")
        if kind == "sqlite":
            return cls.open_sqlite(rest or "server.db")
        if kind not in ("mysql", "sqlserver", "mssql"):
            raise ValueError(
                f"unsupported db url {url!r} (use sqlite:..., mysql:... or sqlserver:...)"
            )
        opts: dict[str, Any] = {}
        for part in rest.split(";"):
            if not part.strip():
                continue
            k, _, v = part.partition("=")
            k = k.strip().lower()
            k = {
                "db": "database",
                "host": "server",
                "pass": "password",
                "passwd": "password",
                "user": "user",
            }.get(k, k)
            opts[k] = int(v) if k == "port" else v
        if kind == "mysql":
            return cls.open_mysql(**opts)
        return cls.open_sqlserver(**opts)

    _SCHEMAS = {
        "sqlite": "schema.sqlite.sql",
        "mysql": "schema.mysql.sql",
        "sqlserver": "schema.sqlserver.sql",
    }

    def _apply_schema(self) -> None:
        name = self._SCHEMAS[self._b.dialect]
        with open(os.path.join(SCHEMA_DIR, name), "r", encoding="utf-8") as f:
            self._b.script(f.read())

    def close(self) -> None:
        self._b.close()

    def clock(self) -> int:
        """Server epoch ms.  Injectable so tests get a deterministic timeline."""
        return self._clock()

    # --- session bookkeeping -----------------------------------------------

    def observe_session(self, dev: str, boot: int, t_ms: int, received_ms: int) -> None:
        """Make sure ``(dev, boot)`` has a row, and estimate device t=0.

        The device has no wall clock, so the server's own receive time is the
        only absolute anchor: ``t0 = received - t``.  It is written once (first
        sighting) and only ``last_seen`` moves afterwards, so a late packet
        cannot shift the whole session's timeline.
        """
        t0 = received_ms - t_ms
        with self._lock:
            self._b.insert_ignore(
                "session (dev, boot, t0_epoch_ms, first_seen_ms, last_seen_ms, last_t_ms) "
                "VALUES (?, ?, ?, ?, ?, ?)",
                (dev, boot, t0, received_ms, received_ms, t_ms),
            )
            self._b.execute(
                "UPDATE session SET last_seen_ms = ?, last_t_ms = ? WHERE dev = ? AND boot = ?",
                (received_ms, t_ms, dev, boot),
            )

    def note_hello(self, h: wire.Hello, received_ms: int) -> None:
        self.observe_session(h.dev, h.boot, h.uptime_ms, received_ms)
        with self._lock:
            self._b.execute(
                "UPDATE session SET hello_dropped = ?, hello_uptime_ms = ?, "
                "tcp_connected = 1, tcp_connects = tcp_connects + 1 "
                "WHERE dev = ? AND boot = ?",
                (h.dropped, h.uptime_ms, h.dev, h.boot),
            )

    def set_tcp_connected(self, dev: str, boot: int, connected: bool) -> None:
        with self._lock:
            self._b.execute(
                "UPDATE session SET tcp_connected = ? WHERE dev = ? AND boot = ?",
                (1 if connected else 0, dev, boot),
            )

    def note_offline(self, o: wire.Offline, received_ms: int) -> None:
        with self._lock:
            self._b.insert_ignore(
                "session (dev, boot, t0_epoch_ms, first_seen_ms, last_seen_ms, last_t_ms, offline_reason) "
                "VALUES (?, ?, ?, ?, ?, 0, ?)",
                (o.dev, o.boot, received_ms, received_ms, received_ms, o.reason),
            )
            self._b.execute(
                "UPDATE session SET offline_reason = ?, last_seen_ms = ?, tcp_connected = 0 "
                "WHERE dev = ? AND boot = ?",
                (o.reason, received_ms, o.dev, o.boot),
            )

    # --- rows ---------------------------------------------------------------

    def add_telemetry(self, t: wire.Telemetry, source: str, received_ms: int) -> None:
        self.observe_session(t.dev, t.boot, t.t_ms, received_ms)
        with self._lock:
            self._b.execute(
                "INSERT INTO telemetry (dev, boot, seq, t_ms, st, obs, perclos, coverage, "
                "iod, p_left, p_right, mar, yawns, yawns_60, alarm, sounding_ms, nod, yaw, "
                "source, received_ms, payload) "
                "VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                (
                    t.dev, t.boot, t.seq, t.t_ms, t.st, t.obs, t.perclos, t.coverage,
                    t.iod, t.p_left, t.p_right, t.mar, t.yawns, t.yawns_60,
                    1 if t.alarm else 0, t.sounding_ms, t.nod, t.yaw,
                    source, received_ms, t.payload_json,
                ),
            )

    def add_event(self, e: wire.Event, source: str, received_ms: int) -> bool:
        """Insert; ``False`` means the row already existed (QoS1 / backfill replay)."""
        self.observe_session(e.dev, e.boot, e.t_ms, received_ms)
        with self._lock:
            n = self._b.insert_ignore(
                "event (dev, boot, seq, t_ms, kind, st, obs, aux, source, received_ms, payload) "
                "VALUES (?,?,?,?,?,?,?,?,?,?,?)",
                (
                    e.dev, e.boot, e.seq, e.t_ms, e.kind, e.st, e.obs, e.aux,
                    source, received_ms, e.payload_json,
                ),
            )
        return n > 0

    def high_water(self, dev: str, boot: int) -> int | None:
        """Highest event ``seq`` stored for this boot, or ``None``.

        ``None`` is the "I have nothing" case: the server must not claim a
        watermark it does not have.
        """
        with self._lock:
            rows = self._b.query(
                "SELECT MAX(seq) AS s FROM event WHERE dev = ? AND boot = ?", (dev, boot)
            )
        s = rows[0]["s"] if rows else None
        return None if s is None else int(s)

    def event_count(self, dev: str, boot: int) -> int:
        with self._lock:
            rows = self._b.query(
                "SELECT COUNT(*) AS n FROM event WHERE dev = ? AND boot = ?", (dev, boot)
            )
        return int(rows[0]["n"]) if rows else 0

    # --- counters -----------------------------------------------------------

    def bump(self, name: str, n: int = 1) -> None:
        with self._lock:
            self._b.insert_ignore("ingest_stat (name, value) VALUES (?, 0)", (name,))
            self._b.execute(
                "UPDATE ingest_stat SET value = value + ? WHERE name = ?", (n, name)
            )

    def stats(self) -> dict[str, int]:
        with self._lock:
            rows = self._b.query("SELECT name, value FROM ingest_stat")
        return {r["name"]: int(r["value"]) for r in rows}

    # --- queries used by the HTTP API and the ETL ---------------------------

    def sessions(self, limit: int = 20) -> list[dict]:
        with self._lock:
            rows = self._b.query(
                "SELECT * FROM session ORDER BY last_seen_ms DESC LIMIT ?", (limit,)
            )
        for r in rows:
            r["started_utc"] = utc_iso(r["t0_epoch_ms"])
            r["last_seen_utc"] = utc_iso(r["last_seen_ms"])
        return rows

    def latest(self, dev: str) -> dict | None:
        with self._lock:
            rows = self._b.query(
                "SELECT * FROM telemetry WHERE dev = ? ORDER BY received_ms DESC LIMIT 1",
                (dev,),
            )
        if not rows:
            return None
        r = rows[0]
        r["received_utc"] = utc_iso(r["received_ms"])
        return r

    def series(
        self,
        dev: str,
        boot: int | None = None,
        since_ms: int | None = None,
        observable_only: bool = False,
        limit: int = 2000,
    ) -> list[dict]:
        """Telemetry rows on the server's wall clock, oldest first.

        ``observable_only`` is what a PERCLOS chart must pass: a row taken
        under ``EYES_HIDDEN`` is not a measurement (protocol §3).
        """
        sql = ["SELECT t_ms, st, obs, perclos, coverage, iod, mar, yawns, alarm, received_ms",
               "FROM telemetry WHERE dev = ?"]
        params: list[Any] = [dev]
        if boot is not None:
            sql.append("AND boot = ?")
            params.append(boot)
        if since_ms is not None:
            sql.append("AND received_ms >= ?")
            params.append(since_ms)
        if observable_only:
            sql.append("AND obs = 'OBSERVABLE'")
        sql.append("ORDER BY received_ms DESC LIMIT ?")
        params.append(limit)
        with self._lock:
            rows = self._b.query(" ".join(sql), params)
            srows = self._b.query(
                "SELECT t0_epoch_ms FROM session WHERE dev = ?"
                + (" AND boot = ?" if boot is not None else "")
                + " ORDER BY last_seen_ms DESC LIMIT 1",
                (dev, boot) if boot is not None else (dev,),
            )
        t0 = int(srows[0]["t0_epoch_ms"]) if srows else None
        rows.reverse()
        for r in rows:
            r["wall_ms"] = None if t0 is None else t0 + int(r["t_ms"])
            r["wall_utc"] = utc_iso(r["wall_ms"])
        return rows

    def events(self, dev: str, boot: int | None = None, since_seq: int = 0, limit: int = 500) -> list[dict]:
        sql = ["SELECT * FROM event WHERE dev = ?"]
        params: list[Any] = [dev]
        if boot is not None:
            sql.append("AND boot = ?")
            params.append(boot)
        sql.append("AND seq >= ? ORDER BY boot DESC, seq ASC LIMIT ?")
        params.extend([since_seq, limit])
        with self._lock:
            rows = self._b.query(" ".join(sql), params)
        for r in rows:
            r["received_utc"] = utc_iso(r["received_ms"])
        return rows

    def perclos_summary(self, dev: str, boot: int) -> dict:
        """Aggregates over observable rows only, plus the observability split.

        ``avg_perclos`` on the whole table would be dragged down by the rows
        where the eyes were not visible, which is the one mistake the two-FSM
        design exists to prevent.
        """
        with self._lock:
            rows = self._b.query(
                "SELECT COUNT(*) AS n, COUNT(perclos) AS n_pcl, AVG(perclos) AS avg_pcl, "
                "MAX(perclos) AS max_pcl, AVG(coverage) AS avg_cov "
                "FROM telemetry WHERE dev = ? AND boot = ? AND obs = 'OBSERVABLE'",
                (dev, boot),
            )
            total = self._b.query(
                "SELECT COUNT(*) AS n FROM telemetry WHERE dev = ? AND boot = ?", (dev, boot)
            )
        r = rows[0]
        n_total = int(total[0]["n"]) if total else 0
        n_obs = int(r["n"] or 0)
        return {
            "dev": dev,
            "boot": boot,
            "rows": n_total,
            "observable_rows": n_obs,
            "observable_fraction": (n_obs / n_total) if n_total else None,
            "avg_perclos": r["avg_pcl"],
            "max_perclos": r["max_pcl"],
            "avg_coverage": r["avg_cov"],
        }

    def event_loss(self, dev: str, boot: int) -> dict:
        """The *current* hole in the event log.

        ``missing`` counts from seq 0, because the device numbers events from 0
        in every boot: ``high_water + 1 - rows``.  A gap that a replay filled
        disappears from this number while staying in the gap counter.
        """
        with self._lock:
            rows = self._b.query(
                "SELECT COUNT(*) AS n, MAX(seq) AS hi, MIN(seq) AS lo "
                "FROM event WHERE dev = ? AND boot = ?",
                (dev, boot),
            )
        r = rows[0]
        n = int(r["n"] or 0)
        hi = int(r["hi"]) if r["hi"] is not None else None
        lo = int(r["lo"]) if r["lo"] is not None else None
        return {
            "stored": n,
            "high_water": hi,
            "first_seq": lo,
            "missing": 0 if hi is None else max(0, hi + 1 - n),
        }

    def telemetry_loss(self, dev: str, boot: int) -> dict:
        """UDP loss estimate: distinct ``seq`` seen vs. the highest ``seq``.

        Only meaningful for a channel that is expected to deliver every packet
        (``source='udp'``); the 1 Hz MQTT snapshot is deliberately sparse.
        """
        with self._lock:
            rows = self._b.query(
                "SELECT COUNT(*) AS n, COUNT(DISTINCT seq) AS d, MAX(seq) AS hi, MIN(seq) AS lo "
                "FROM telemetry WHERE dev = ? AND boot = ? AND source = 'udp'",
                (dev, boot),
            )
        r = rows[0]
        hi = int(r["hi"]) if r["hi"] is not None else None
        lo = int(r["lo"]) if r["lo"] is not None else None
        expected = 0 if hi is None else hi - lo + 1
        d = int(r["d"] or 0)
        return {
            "datagrams": int(r["n"] or 0),
            "distinct": d,
            "expected": expected,
            "lost": max(0, expected - d),
            "loss_fraction": (max(0, expected - d) / expected) if expected else None,
        }

    def record_operator_ack(self, dev: str, note: str | None, boot: int | None = None) -> int:
        ms = self._clock()
        with self._lock:
            self._b.execute(
                "INSERT INTO operator_ack (dev, boot, utc_ms, note) VALUES (?,?,?,?)",
                (dev, boot, ms, note),
            )
            rows = self._b.query("SELECT MAX(id) AS id FROM operator_ack")
        return int(rows[0]["id"])

    def operator_acks(self, dev: str, limit: int = 50) -> list[dict]:
        with self._lock:
            rows = self._b.query(
                "SELECT * FROM operator_ack WHERE dev = ? ORDER BY utc_ms DESC LIMIT ?",
                (dev, limit),
            )
        for r in rows:
            r["utc"] = utc_iso(r["utc_ms"])
        return rows

    def prune(self, older_than_ms: int) -> int:
        """Delete telemetry older than a cutoff.  Retention is a policy the
        deployment sets, not something ingestion decides."""
        with self._lock:
            return self._b.execute(
                "DELETE FROM telemetry WHERE received_ms < ?", (older_than_ms,)
            )
