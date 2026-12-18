-- MySQL 8 schema for the drowsiness server: the single source of truth.
--
-- Column order matches schema.sqlite.sql, so one set of INSERT statements runs
-- on both engines.  Differences are types only: TEXT -> VARCHAR, INTEGER ->
-- BIGINT/INT UNSIGNED, REAL -> DOUBLE, and payload -> JSON.
--
--   mysql -u drowsy -p drowsy < schema.mysql.sql

CREATE TABLE IF NOT EXISTS session (
    dev             VARCHAR(32)  NOT NULL,
    boot            INT UNSIGNED NOT NULL,
    t0_epoch_ms     BIGINT       NOT NULL,
    first_seen_ms   BIGINT       NOT NULL,
    last_seen_ms    BIGINT       NOT NULL,
    last_t_ms       INT UNSIGNED NOT NULL,
    hello_dropped   INT UNSIGNED NULL,
    hello_uptime_ms INT UNSIGNED NULL,
    tcp_connected   TINYINT(1)   NOT NULL DEFAULT 0,
    tcp_connects    INT UNSIGNED NOT NULL DEFAULT 0,
    offline_reason  VARCHAR(32)  NULL,
    PRIMARY KEY (dev, boot)
) ENGINE=InnoDB;

-- 5 Hz per device: ~432k rows/day.  `payload` keeps the raw object so a new
-- derived column never requires a re-flash; retention is a server policy
-- (`Store.prune()`) and not a schema decision.
CREATE TABLE IF NOT EXISTS telemetry (
    id           BIGINT       NOT NULL AUTO_INCREMENT,
    dev          VARCHAR(32)  NOT NULL,
    boot         INT UNSIGNED NOT NULL,
    seq          INT UNSIGNED NOT NULL,
    t_ms         INT UNSIGNED NOT NULL,
    st           VARCHAR(16)  NOT NULL,
    obs          VARCHAR(16)  NOT NULL,
    perclos      DOUBLE       NULL,
    coverage     DOUBLE       NULL,
    iod          DOUBLE       NULL,
    p_left       DOUBLE       NULL,
    p_right      DOUBLE       NULL,
    mar          DOUBLE       NULL,
    yawns        INT UNSIGNED NOT NULL DEFAULT 0,
    yawns_60     INT UNSIGNED NOT NULL DEFAULT 0,
    alarm        TINYINT(1)   NOT NULL DEFAULT 0,
    sounding_ms  INT UNSIGNED NOT NULL DEFAULT 0,
    nod          DOUBLE       NULL,
    yaw          DOUBLE       NULL,
    source       VARCHAR(8)   NOT NULL,
    received_ms  BIGINT       NOT NULL,
    payload      JSON         NOT NULL,
    PRIMARY KEY (id),
    KEY telemetry_dev_boot_t (dev, boot, t_ms),
    KEY telemetry_dev_recv (dev, received_ms)
) ENGINE=InnoDB;

-- (dev, boot, seq) is the dedupe key: a QoS1 redelivery or a TCP replay is
-- dropped by the primary key, not by application logic.
CREATE TABLE IF NOT EXISTS event (
    dev         VARCHAR(32)  NOT NULL,
    boot        INT UNSIGNED NOT NULL,
    seq         INT UNSIGNED NOT NULL,
    t_ms        INT UNSIGNED NOT NULL,
    kind        VARCHAR(16)  NOT NULL,
    st          VARCHAR(16)  NOT NULL,
    obs         VARCHAR(16)  NOT NULL,
    aux         INT UNSIGNED NOT NULL DEFAULT 0,
    source      VARCHAR(8)   NOT NULL,
    received_ms BIGINT       NOT NULL,
    payload     JSON         NOT NULL,
    PRIMARY KEY (dev, boot, seq),
    KEY event_recv (received_ms)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS ingest_stat (
    name  VARCHAR(48) NOT NULL,
    value BIGINT      NOT NULL DEFAULT 0,
    PRIMARY KEY (name)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS operator_ack (
    id     BIGINT       NOT NULL AUTO_INCREMENT,
    dev    VARCHAR(32)  NOT NULL,
    boot   INT UNSIGNED NULL,
    utc_ms BIGINT       NOT NULL,
    note   VARCHAR(255) NULL,
    PRIMARY KEY (id),
    KEY operator_ack_dev (dev, utc_ms)
) ENGINE=InnoDB;
