"""Export MySQL/SQLite rows to SQL Server: the reporting copy.

The design says MySQL is the source of truth and SQL Server is for reporting
(``docs/protocol.md`` §9).  SQL Server therefore never receives the 5 Hz stream:
telemetry is aggregated into **5 s buckets** (average and max PERCLOS over the
observable rows only, the observable fraction, and the last cumulative
counters), and events are copied whole.

There is no SQL Server and no ``pyodbc`` on this machine, so the tested path is
``--dry-run``: it writes the exact T-SQL that would be executed.  ``--apply``
uses ``pyodbc`` and is unverified.

    python -m drowsy.etl --db sqlite:data/server.db --out data/sqlserver.sql
    python -m drowsy.etl --db sqlite:data/server.db --dsn "DRIVER={ODBC Driver 18 ...}"
"""

from __future__ import annotations

import argparse
import logging
import os

from .store import Store, utc_iso

LOG = logging.getLogger("drowsy.etl")

#: One reporting row per 5 s.  5 Hz is a control-loop rate, not a reporting
#: rate: 5 s keeps the shape of a microsleep and is 10x less data.
BUCKET_MS = 5000

#: Rows per MERGE statement.  SQL Server's parameter/statement limit is far
#: above this; the size is chosen so one statement stays readable in a log.
BATCH = 200

DDL = """\
IF OBJECT_ID('dbo.telemetry_5s', 'U') IS NULL
CREATE TABLE dbo.telemetry_5s (
    dev           VARCHAR(32)  NOT NULL,
    boot          INT          NOT NULL,
    bucket_ms     BIGINT       NOT NULL,   -- server epoch ms of the bucket
    wall_utc      VARCHAR(24)  NOT NULL,
    samples       INT          NOT NULL,
    perclos_avg   FLOAT        NULL,       -- NULL when no sample was observable
    perclos_max   FLOAT        NULL,
    coverage_avg  FLOAT        NULL,
    observable_f  FLOAT        NOT NULL,
    yawns         INT          NOT NULL,
    alarm         BIT          NOT NULL,
    CONSTRAINT pk_telemetry_5s PRIMARY KEY (dev, boot, bucket_ms)
);

IF OBJECT_ID('dbo.events', 'U') IS NULL
CREATE TABLE dbo.events (
    dev       VARCHAR(32) NOT NULL,
    boot      INT         NOT NULL,
    seq       INT         NOT NULL,
    t_ms      INT         NOT NULL,
    wall_utc  VARCHAR(24) NOT NULL,
    kind      VARCHAR(16) NOT NULL,
    st        VARCHAR(16) NOT NULL,
    obs       VARCHAR(16) NOT NULL,
    aux       INT         NOT NULL,
    CONSTRAINT pk_events PRIMARY KEY (dev, boot, seq)
);

IF OBJECT_ID('dbo.sessions', 'U') IS NULL
CREATE TABLE dbo.sessions (
    dev            VARCHAR(32) NOT NULL,
    boot           INT         NOT NULL,
    started_utc    VARCHAR(24) NOT NULL,
    last_seen_utc  VARCHAR(24) NOT NULL,
    hello_dropped  INT         NULL,
    offline_reason VARCHAR(32) NULL,
    CONSTRAINT pk_sessions PRIMARY KEY (dev, boot)
);
"""


def q(v) -> str:
    """SQL literal.  Device ids and states are ASCII, but a note is not."""
    if v is None:
        return "NULL"
    if isinstance(v, bool):
        return "1" if v else "0"
    if isinstance(v, (int, float)):
        return repr(v)
    return "'" + str(v).replace("'", "''") + "'"


def _batches(rows: list, n: int = BATCH):
    for i in range(0, len(rows), n):
        yield rows[i : i + n]


def telemetry_buckets(store: Store, since_ms: int) -> list[dict]:
    """5 s aggregate rows, computed in SQL so the volume never reaches Python.

    The bucket key is on the **device** timeline (``t_ms``), not on the receive
    time: the network adds jitter to every packet, and a bucket boundary that
    moves with jitter would split one blink across two rows.  ``t0_epoch_ms``
    from the session row turns the device bucket into an absolute timestamp.
    """
    with store._lock:  # noqa: SLF001 - one consistent snapshot for the export
        # BUCKET_MS is inlined on purpose: SQL Server compares LOWER()/arithmetic
        # expressions syntactically for GROUP BY, and `t.t_ms / ?` in the SELECT
        # list is *not* the same expression as `t.t_ms / ?` in GROUP BY when a
        # parameter marker is involved -- it refuses the query (error 8120)
        # while SQLite and MySQL silently pick a row.  The only value that ever
        # goes into this string is the module constant.
        bucket = int(BUCKET_MS)
        rows = store._b.query(  # noqa: SLF001
            "SELECT t.dev AS dev, t.boot AS boot, "
            f"t.t_ms / {bucket} AS bucket, "
            f"s.t0_epoch_ms + (t.t_ms / {bucket}) * {bucket} AS bucket_ms, "
            "COUNT(*) AS samples, "
            "AVG(CASE WHEN t.obs = 'OBSERVABLE' THEN t.perclos END) AS perclos_avg, "
            "MAX(CASE WHEN t.obs = 'OBSERVABLE' THEN t.perclos END) AS perclos_max, "
            "AVG(t.coverage) AS coverage_avg, "
            "AVG(CASE WHEN t.obs = 'OBSERVABLE' THEN 1.0 ELSE 0.0 END) AS observable_f, "
            # `+ 0` because SQL Server cannot MAX() a BIT ("operand data type bit
            # is invalid for max"); it coerces silently in all three engines.
            "MAX(t.yawns) AS yawns, MAX(t.alarm + 0) AS alarm "
            "FROM telemetry t JOIN session s ON s.dev = t.dev AND s.boot = t.boot "
            "WHERE t.received_ms >= ? "
            f"GROUP BY t.dev, t.boot, t.t_ms / {bucket}, s.t0_epoch_ms "
            "ORDER BY t.dev, t.boot, bucket",
            (since_ms,),
        )
    for r in rows:
        r["wall_utc"] = utc_iso(int(r["bucket_ms"]))
        r["alarm"] = bool(r["alarm"])
    return rows


def merge_statements(table: str, key: list[str], cols: list[str], rows: list[dict]) -> list[str]:
    out: list[str] = []
    for batch in _batches(rows):
        values = ",\n  ".join("(" + ", ".join(q(r[c]) for c in cols) + ")" for r in batch)
        on = " AND ".join(f"t.{k} = s.{k}" for k in key)
        out.append(
            f"MERGE dbo.{table} AS t\nUSING (VALUES\n  {values}\n) AS s({', '.join(cols)})\n"
            f"ON {on}\nWHEN NOT MATCHED THEN INSERT ({', '.join(cols)}) "
            f"VALUES ({', '.join('s.' + c for c in cols)});"
        )
    return out


def build_script(store: Store, since_ms: int) -> tuple[str, dict]:
    buckets = telemetry_buckets(store, since_ms)
    with store._lock:  # noqa: SLF001
        ev_rows = store._b.query(  # noqa: SLF001
            "SELECT dev, boot, seq, t_ms, kind, st, obs, aux, received_ms "
            "FROM event WHERE received_ms >= ? ORDER BY dev, boot, seq",
            (since_ms,),
        )
    for e in ev_rows:
        e["wall_utc"] = utc_iso(int(e["received_ms"]))
    sessions = [s for s in store.sessions(10000) if s["last_seen_ms"] >= since_ms]

    tc = ["dev", "boot", "bucket_ms", "wall_utc", "samples", "perclos_avg", "perclos_max",
          "coverage_avg", "observable_f", "yawns", "alarm"]
    ec = ["dev", "boot", "seq", "t_ms", "wall_utc", "kind", "st", "obs", "aux"]
    sc = ["dev", "boot", "started_utc", "last_seen_utc", "hello_dropped", "offline_reason"]

    parts = [
        f"-- generated by drowsy.etl; window since {utc_iso(since_ms)}",
        "-- mysql/sqlite -> sql server reporting copy",
        DDL,
    ]
    parts += merge_statements("telemetry_5s", ["dev", "boot", "bucket_ms"], tc, buckets)
    parts += merge_statements("events", ["dev", "boot", "seq"], ec, ev_rows)
    parts += merge_statements("sessions", ["dev", "boot"], sc, sessions)
    script = "\n\n".join(parts) + "\n"
    return script, {
        "telemetry_5s": len(buckets),
        "events": len(ev_rows),
        "sessions": len(sessions),
    }


def statements(script: str):
    """Split the generated script into executable statements.

    Three details, each of which broke this once:

      * the terminator is put back.  ``MERGE`` must end with a semicolon
        (SQL Server error 10713 otherwise), and a trailing one on DDL is fine;
      * leading ``--`` comment lines are dropped *per chunk* rather than
        dropping the chunk.  The header comment is glued to the first
        ``CREATE TABLE``, and filtering whole chunks silently loses that table;
      * blank chunks (the ``\\n\\n`` between statements) are skipped.
    """
    for chunk in script.split(";\n"):
        body = "\n".join(l for l in chunk.splitlines() if not l.strip().startswith("--"))
        body = body.strip()
        if body:
            yield body + ";"


def apply(script: str, dsn: str) -> int:
    """Execute the generated script against SQL Server."""
    import pyodbc  # imported lazily: the dry-run path does not need it

    stmts = list(statements(script))
    with pyodbc.connect(dsn, autocommit=False) as conn:
        with conn.cursor() as cur:
            for i, stmt in enumerate(stmts):
                try:
                    cur.execute(stmt)
                except Exception:
                    LOG.error("statement %d failed:\n%s", i, stmt[:400])
                    raise
        conn.commit()
    return len(stmts)


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description="export ingest rows for SQL Server")
    p.add_argument("--db", default="sqlite:data/server.db")
    p.add_argument("--since-minutes", type=int, default=24 * 60)
    p.add_argument("--out", default="data/sqlserver.sql")
    p.add_argument("--dsn", default=None, help="ODBC connection string (enables --apply)")
    p.add_argument("--log-level", default="INFO")
    args = p.parse_args(argv)
    logging.basicConfig(level=getattr(logging, args.log_level.upper(), logging.INFO),
                        format="%(levelname)-7s %(name)-12s %(message)s")

    store = Store.for_url(args.db)
    try:
        since = store.clock() - args.since_minutes * 60_000
        script, counts = build_script(store, since)
    finally:
        store.close()

    d = os.path.dirname(os.path.abspath(args.out))
    os.makedirs(d, exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as f:
        f.write(script)
    LOG.info("wrote %s: %d telemetry buckets, %d events, %d sessions (%d statements)",
             args.out, counts["telemetry_5s"], counts["events"], counts["sessions"],
             script.count("MERGE") + 3)

    if args.dsn:
        try:
            n = apply(script, args.dsn)
            LOG.info("applied %d statements to SQL Server", n)
        except Exception as e:
            LOG.error("apply failed: %s", e)
            return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
