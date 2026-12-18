-- SQL Server schema for the drowsiness server.
--
-- Third engine, same columns in the same order as schema.mysql.sql and
-- schema.sqlite.sql, so the statement strings in store.py are reused unchanged.
-- Written for SQL Server 2008 (the edition that exists on the validation
-- machine), so it avoids anything newer:
--
--   * no OFFSET/FETCH (2012+)          -> Store never pages, only TOP
--   * no IIF/CONCAT/TRY_CONVERT (2012+)-> plain column definition only
--   * no JSON type (2016+)             -> payload is NVARCHAR(MAX)
--   * MERGE is 2008+, used by etl.py
--
-- Every object is guarded, because Store._apply_schema runs this file on every
-- start: an existing database must be a no-op, not an error.
--
--   sqlcmd -S .\SQLEXPRESS -E -Q "IF DB_ID('drowsy') IS NULL CREATE DATABASE drowsy"
--   sqlcmd -S .\SQLEXPRESS -E -d drowsy -i schema.sqlserver.sql

IF OBJECT_ID('dbo.session', 'U') IS NULL
CREATE TABLE dbo.session (
    dev             VARCHAR(32) NOT NULL,
    boot            INT         NOT NULL,
    t0_epoch_ms     BIGINT      NOT NULL,   -- server estimate of device t=0
    first_seen_ms   BIGINT      NOT NULL,
    last_seen_ms    BIGINT      NOT NULL,
    last_t_ms       INT         NOT NULL,
    hello_dropped   INT         NULL,       -- NULL until a hello arrives
    hello_uptime_ms INT         NULL,
    tcp_connected   BIT         NOT NULL DEFAULT 0,
    tcp_connects    INT         NOT NULL DEFAULT 0,
    offline_reason  VARCHAR(32) NULL,
    CONSTRAINT pk_session PRIMARY KEY (dev, boot)
);

IF OBJECT_ID('dbo.telemetry', 'U') IS NULL
CREATE TABLE dbo.telemetry (
    id           BIGINT IDENTITY(1,1) NOT NULL,
    dev          VARCHAR(32)  NOT NULL,
    boot         INT          NOT NULL,
    seq          INT          NOT NULL,
    t_ms         INT          NOT NULL,
    st           VARCHAR(16)  NOT NULL,
    obs          VARCHAR(16)  NOT NULL,
    perclos      FLOAT        NULL,
    coverage     FLOAT        NULL,
    iod          FLOAT        NULL,
    p_left       FLOAT        NULL,
    p_right      FLOAT        NULL,
    mar          FLOAT        NULL,
    yawns        INT          NOT NULL DEFAULT 0,
    yawns_60     INT          NOT NULL DEFAULT 0,
    alarm        BIT          NOT NULL DEFAULT 0,
    sounding_ms  INT          NOT NULL DEFAULT 0,
    nod          FLOAT        NULL,
    yaw          FLOAT        NULL,
    source       VARCHAR(8)   NOT NULL,     -- udp | tcp | mqtt
    received_ms  BIGINT       NOT NULL,     -- server epoch ms
    payload      NVARCHAR(MAX) NOT NULL,
    CONSTRAINT pk_telemetry PRIMARY KEY (id)
);

IF NOT EXISTS (SELECT 1 FROM sys.indexes
               WHERE name = 'telemetry_dev_boot_t'
                 AND object_id = OBJECT_ID('dbo.telemetry'))
CREATE INDEX telemetry_dev_boot_t ON dbo.telemetry (dev, boot, t_ms);

IF NOT EXISTS (SELECT 1 FROM sys.indexes
               WHERE name = 'telemetry_dev_recv'
                 AND object_id = OBJECT_ID('dbo.telemetry'))
CREATE INDEX telemetry_dev_recv ON dbo.telemetry (dev, received_ms);

-- (dev, boot, seq) is the dedupe key: a QoS1 redelivery or a TCP replay is
-- dropped by the primary key, not by application logic.
IF OBJECT_ID('dbo.event', 'U') IS NULL
CREATE TABLE dbo.event (
    dev         VARCHAR(32)  NOT NULL,
    boot        INT          NOT NULL,
    seq         INT          NOT NULL,
    t_ms        INT          NOT NULL,
    kind        VARCHAR(16)  NOT NULL,
    st          VARCHAR(16)  NOT NULL,
    obs         VARCHAR(16)  NOT NULL,
    aux         INT          NOT NULL DEFAULT 0,
    source      VARCHAR(8)   NOT NULL,      -- mqtt | tcp | lwt
    received_ms BIGINT       NOT NULL,
    payload     NVARCHAR(MAX) NOT NULL,
    CONSTRAINT pk_event PRIMARY KEY (dev, boot, seq)
);

IF NOT EXISTS (SELECT 1 FROM sys.indexes
               WHERE name = 'event_recv'
                 AND object_id = OBJECT_ID('dbo.event'))
CREATE INDEX event_recv ON dbo.event (received_ms);

IF OBJECT_ID('dbo.ingest_stat', 'U') IS NULL
CREATE TABLE dbo.ingest_stat (
    name  VARCHAR(48) NOT NULL,
    value BIGINT      NOT NULL DEFAULT 0,
    CONSTRAINT pk_ingest_stat PRIMARY KEY (name)
);

IF OBJECT_ID('dbo.operator_ack', 'U') IS NULL
CREATE TABLE dbo.operator_ack (
    id     BIGINT IDENTITY(1,1) NOT NULL,
    dev    VARCHAR(32)  NOT NULL,
    boot   INT          NULL,
    utc_ms BIGINT       NOT NULL,
    note   NVARCHAR(255) NULL,
    CONSTRAINT pk_operator_ack PRIMARY KEY (id)
);

IF NOT EXISTS (SELECT 1 FROM sys.indexes
               WHERE name = 'operator_ack_dev'
                 AND object_id = OBJECT_ID('dbo.operator_ack'))
CREATE INDEX operator_ack_dev ON dbo.operator_ack (dev, utc_ms);
