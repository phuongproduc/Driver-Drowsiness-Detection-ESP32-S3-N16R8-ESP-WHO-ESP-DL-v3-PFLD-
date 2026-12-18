namespace Drowsy
{
    /// <summary>
    /// The SQLite schema, kept column-for-column with
    /// <c>server/schema.sqlite.sql</c> so the app's database is the same shape
    /// as the one the Python server's self-test exercises.  The one addition is
    /// <c>nod</c>/<c>yaw</c>, which the device has carried since the PnP head
    /// pose landed (docs/protocol.md §3).
    /// </summary>
    public static class Schema
    {
        public const string Ddl =
            "PRAGMA journal_mode=WAL;" +
            "PRAGMA synchronous=NORMAL;" +
            "CREATE TABLE IF NOT EXISTS session (" +
            "  dev TEXT NOT NULL, boot INTEGER NOT NULL, t0_epoch_ms INTEGER NOT NULL," +
            "  first_seen_ms INTEGER NOT NULL, last_seen_ms INTEGER NOT NULL, last_t_ms INTEGER NOT NULL," +
            "  hello_dropped INTEGER, hello_uptime_ms INTEGER, tcp_connected INTEGER NOT NULL DEFAULT 0," +
            "  tcp_connects INTEGER NOT NULL DEFAULT 0, offline_reason TEXT," +
            "  PRIMARY KEY (dev, boot));" +
            "CREATE TABLE IF NOT EXISTS telemetry (" +
            "  id INTEGER PRIMARY KEY AUTOINCREMENT, dev TEXT NOT NULL, boot INTEGER NOT NULL," +
            "  seq INTEGER NOT NULL, t_ms INTEGER NOT NULL, st TEXT NOT NULL, obs TEXT NOT NULL," +
            "  perclos REAL, coverage REAL, iod REAL, p_left REAL, p_right REAL, mar REAL," +
            "  yawns INTEGER NOT NULL DEFAULT 0, yawns_60 INTEGER NOT NULL DEFAULT 0," +
            "  alarm INTEGER NOT NULL DEFAULT 0, sounding_ms INTEGER NOT NULL DEFAULT 0," +
            "  nod REAL, yaw REAL, source TEXT NOT NULL, received_ms INTEGER NOT NULL, payload TEXT NOT NULL);" +
            "CREATE INDEX IF NOT EXISTS telemetry_dev_boot_t ON telemetry (dev, boot, t_ms);" +
            "CREATE INDEX IF NOT EXISTS telemetry_dev_recv ON telemetry (dev, received_ms);" +
            "CREATE TABLE IF NOT EXISTS event (" +
            "  dev TEXT NOT NULL, boot INTEGER NOT NULL, seq INTEGER NOT NULL, t_ms INTEGER NOT NULL," +
            "  kind TEXT NOT NULL, st TEXT NOT NULL, obs TEXT NOT NULL, aux INTEGER NOT NULL DEFAULT 0," +
            "  source TEXT NOT NULL, received_ms INTEGER NOT NULL, payload TEXT NOT NULL," +
            "  PRIMARY KEY (dev, boot, seq));" +
            "CREATE INDEX IF NOT EXISTS event_recv ON event (received_ms);" +
            "CREATE TABLE IF NOT EXISTS ingest_stat (" +
            "  name TEXT PRIMARY KEY, value INTEGER NOT NULL DEFAULT 0);" +
            "CREATE TABLE IF NOT EXISTS operator_ack (" +
            "  id INTEGER PRIMARY KEY AUTOINCREMENT, dev TEXT NOT NULL, boot INTEGER," +
            "  utc_ms INTEGER NOT NULL, note TEXT);";
    }
}
