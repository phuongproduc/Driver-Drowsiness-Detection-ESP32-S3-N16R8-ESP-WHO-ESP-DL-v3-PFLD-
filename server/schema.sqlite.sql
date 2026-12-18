-- SQLite schema for the drowsiness server.
--
-- Same columns, in the same order, as schema.mysql.sql.  The SQLite file is
-- what the self-test and the demo run on: zero install, one file, and the same
-- statements that MySQL executes.
--
-- MySQL is the single source of truth in the report; this file exists so the
-- ingestion code can be exercised on a machine without MySQL.

CREATE TABLE IF NOT EXISTS session (
    dev             TEXT    NOT NULL,
    boot            INTEGER NOT NULL,
    t0_epoch_ms     INTEGER NOT NULL,   -- server estimate of device t=0
    first_seen_ms   INTEGER NOT NULL,
    last_seen_ms    INTEGER NOT NULL,
    last_t_ms       INTEGER NOT NULL,
    hello_dropped   INTEGER,            -- NULL until a hello arrives
    hello_uptime_ms INTEGER,
    tcp_connected   INTEGER NOT NULL DEFAULT 0,
    tcp_connects    INTEGER NOT NULL DEFAULT 0,
    offline_reason  TEXT,
    PRIMARY KEY (dev, boot)
);

CREATE TABLE IF NOT EXISTS telemetry (
    id           INTEGER PRIMARY KEY AUTOINCREMENT,
    dev          TEXT    NOT NULL,
    boot         INTEGER NOT NULL,
    seq          INTEGER NOT NULL,
    t_ms         INTEGER NOT NULL,
    st           TEXT    NOT NULL,
    obs          TEXT    NOT NULL,
    perclos      REAL,
    coverage     REAL,
    iod          REAL,
    p_left       REAL,
    p_right      REAL,
    mar          REAL,
    yawns        INTEGER NOT NULL DEFAULT 0,
    yawns_60     INTEGER NOT NULL DEFAULT 0,
    alarm        INTEGER NOT NULL DEFAULT 0,
    sounding_ms  INTEGER NOT NULL DEFAULT 0,
    nod          REAL,
    yaw          REAL,
    source       TEXT    NOT NULL,      -- udp | tcp | mqtt
    received_ms  INTEGER NOT NULL,      -- server epoch ms
    payload      TEXT    NOT NULL
);

CREATE INDEX IF NOT EXISTS telemetry_dev_boot_t  ON telemetry (dev, boot, t_ms);
CREATE INDEX IF NOT EXISTS telemetry_dev_recv    ON telemetry (dev, received_ms);

CREATE TABLE IF NOT EXISTS event (
    dev          TEXT    NOT NULL,
    boot         INTEGER NOT NULL,
    seq          INTEGER NOT NULL,
    t_ms         INTEGER NOT NULL,
    kind         TEXT    NOT NULL,
    st           TEXT    NOT NULL,
    obs          TEXT    NOT NULL,
    aux          INTEGER NOT NULL DEFAULT 0,
    source       TEXT    NOT NULL,      -- mqtt | tcp | lwt
    received_ms  INTEGER NOT NULL,
    payload      TEXT    NOT NULL,
    PRIMARY KEY (dev, boot, seq)
);

CREATE INDEX IF NOT EXISTS event_recv ON event (received_ms);

CREATE TABLE IF NOT EXISTS ingest_stat (
    name  TEXT PRIMARY KEY,
    value INTEGER NOT NULL DEFAULT 0
);

CREATE TABLE IF NOT EXISTS operator_ack (
    id        INTEGER PRIMARY KEY AUTOINCREMENT,
    dev       TEXT    NOT NULL,
    boot      INTEGER,
    utc_ms    INTEGER NOT NULL,
    note      TEXT
);
