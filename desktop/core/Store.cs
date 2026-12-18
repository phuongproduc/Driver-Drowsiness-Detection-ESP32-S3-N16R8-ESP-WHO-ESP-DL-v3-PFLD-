using System;
using System.Collections.Generic;

namespace Drowsy
{
    /// <summary>
    /// All reads and writes the ingest needs, over one SQLite connection.
    ///
    /// The behaviour is a port of <c>server/drowsy/store.py</c>: same tables,
    /// same statements, same meanings, so a row written here is the row the
    /// Python self-test expects.  One connection guarded by a lock is enough at
    /// 5 Hz telemetry plus bursty events, and it is simpler than a pool.
    /// </summary>
    public sealed class Store : IDisposable
    {
        readonly IntPtr _db;
        readonly object _lock = new object();
        readonly Func<long> _clock;

        public Store(string path, Func<long> clock = null)
        {
            _clock = clock ?? Now;
            string error;
            _db = Native.Open(path, out error);
            if (_db == IntPtr.Zero)
            {
                throw new InvalidOperationException("sqlite open '" + path + "': " + error);
            }
            Native.Exec(_db, Schema.Ddl);
        }

        public Store(Func<long> clock = null) : this(":memory:", clock) { }

        public static long Now()
        {
            return DateTimeOffset.UtcNow.ToUnixTimeMilliseconds();
        }

        public long Clock() { return _clock(); }

        public void Dispose()
        {
            lock (_lock)
            {
                Native.Close(_db);
            }
        }

        // --- low-level helpers ----------------------------------------------

        static void Bind(IntPtr stmt, object[] args)
        {
            for (int i = 0; i < args.Length; i++)
            {
                object a = args[i];
                int idx = i + 1;
                if (a == null)
                {
                    Native.BindNull(stmt, idx);
                }
                else if (a is string)
                {
                    Native.BindText(stmt, idx, (string)a);
                }
                else if (a is bool)
                {
                    Native.BindInt64(stmt, idx, ((bool)a) ? 1 : 0);
                }
                else if (a is long)
                {
                    Native.BindInt64(stmt, idx, (long)a);
                }
                else if (a is int)
                {
                    Native.BindInt64(stmt, idx, (int)a);
                }
                else if (a is double)
                {
                    Native.BindDouble(stmt, idx, (double)a);
                }
                else if (a is float)
                {
                    Native.BindDouble(stmt, idx, (float)a);
                }
                else
                {
                    throw new ArgumentException("unsupported bind type " + a.GetType());
                }
            }
        }

        /// <summary>Run a statement, return the number of rows changed.</summary>
        public int Execute(string sql, params object[] args)
        {
            lock (_lock)
            {
                IntPtr stmt = Native.Prepare(_db, sql);
                try
                {
                    Bind(stmt, args);
                    Native.Step(stmt);
                    return 0; // rowcount is not exposed by this binding
                }
                finally
                {
                    Native.Finalize(stmt);
                }
            }
        }

        /// <summary>Run an <c>INSERT OR IGNORE</c>, returning 1 when a row was written.</summary>
        public bool InsertIgnore(string tail, params object[] args)
        {
            lock (_lock)
            {
                IntPtr before = IntPtr.Zero;
                IntPtr stmt = Native.Prepare(_db, "INSERT OR IGNORE INTO " + tail);
                try
                {
                    Bind(stmt, args);
                    Native.Step(stmt);
                }
                finally
                {
                    Native.Finalize(stmt);
                }
                // changes() needs its own read; the value is stable because the
                // lock is held.
                IntPtr ch = Native.Prepare(_db, "SELECT changes()");
                try
                {
                    if (Native.Step(ch))
                    {
                        return Native.GetInt64(ch, 0) > 0;
                    }
                    return false;
                }
                finally
                {
                    Native.Finalize(ch);
                }
            }
        }

        public List<Dictionary<string, object>> Query(string sql, params object[] args)
        {
            lock (_lock)
            {
                var rows = new List<Dictionary<string, object>>();
                IntPtr stmt = Native.Prepare(_db, sql);
                try
                {
                    Bind(stmt, args);
                    int ncols = Native.ColumnCount(stmt);
                    var names = new string[ncols];
                    for (int c = 0; c < ncols; c++)
                    {
                        names[c] = Native.ColumnName(stmt, c);
                    }
                    while (Native.Step(stmt))
                    {
                        var row = new Dictionary<string, object>(StringComparer.Ordinal);
                        for (int c = 0; c < ncols; c++)
                        {
                            switch (Native.ColumnType(stmt, c))
                            {
                                case Native.ColInteger:
                                    row[names[c]] = Native.GetInt64(stmt, c);
                                    break;
                                case Native.ColFloat:
                                    row[names[c]] = Native.GetDouble(stmt, c);
                                    break;
                                case Native.ColNull:
                                    row[names[c]] = null;
                                    break;
                                default:
                                    row[names[c]] = Native.GetText(stmt, c);
                                    break;
                            }
                        }
                        rows.Add(row);
                    }
                    return rows;
                }
                finally
                {
                    Native.Finalize(stmt);
                }
            }
        }

        static long? AsLong(Dictionary<string, object> row, string key)
        {
            object v;
            if (row == null || !row.TryGetValue(key, out v) || v == null)
            {
                return null;
            }
            return Convert.ToInt64(v);
        }

        static double? AsDouble(Dictionary<string, object> row, string key)
        {
            object v;
            if (row == null || !row.TryGetValue(key, out v) || v == null)
            {
                return null;
            }
            return Convert.ToDouble(v);
        }

        // --- session bookkeeping --------------------------------------------

        public void ObserveSession(string dev, long boot, long tMs, long receivedMs)
        {
            long t0 = receivedMs - tMs;
            InsertIgnore("session (dev, boot, t0_epoch_ms, first_seen_ms, last_seen_ms, last_t_ms) VALUES (?,?,?,?,?,?)",
                dev, boot, t0, receivedMs, receivedMs, tMs);
            Execute("UPDATE session SET last_seen_ms = ?, last_t_ms = ? WHERE dev = ? AND boot = ?",
                receivedMs, tMs, dev, boot);
        }

        public void NoteHello(Hello h, long receivedMs)
        {
            ObserveSession(h.Dev, h.Boot, h.UptimeMs, receivedMs);
            Execute("UPDATE session SET hello_dropped = ?, hello_uptime_ms = ?, " +
                    "tcp_connected = 1, tcp_connects = tcp_connects + 1 WHERE dev = ? AND boot = ?",
                h.Dropped, h.UptimeMs, h.Dev, h.Boot);
        }

        public void SetTcpConnected(string dev, long boot, bool connected)
        {
            Execute("UPDATE session SET tcp_connected = ? WHERE dev = ? AND boot = ?",
                connected ? 1 : 0, dev, boot);
        }

        public void NoteOffline(Offline o, long receivedMs)
        {
            InsertIgnore("session (dev, boot, t0_epoch_ms, first_seen_ms, last_seen_ms, last_t_ms, offline_reason) " +
                         "VALUES (?,?,?,?,?,0,?)",
                o.Dev, o.Boot, receivedMs, receivedMs, receivedMs, o.Reason);
            Execute("UPDATE session SET offline_reason = ?, last_seen_ms = ?, tcp_connected = 0 WHERE dev = ? AND boot = ?",
                o.Reason, receivedMs, o.Dev, o.Boot);
        }

        // --- rows -----------------------------------------------------------

        public void AddTelemetry(Telemetry t, string source, long receivedMs)
        {
            ObserveSession(t.Dev, t.Boot, t.TMs, receivedMs);
            Execute("INSERT INTO telemetry (dev, boot, seq, t_ms, st, obs, perclos, coverage, iod, " +
                    "p_left, p_right, mar, yawns, yawns_60, alarm, sounding_ms, nod, yaw, source, received_ms, payload) " +
                    "VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                t.Dev, t.Boot, t.Seq, t.TMs, t.St, t.Obs, t.Perclos, t.Coverage, t.Iod,
                t.PLeft, t.PRight, t.Mar, t.Yawns, t.Yawns60, t.Alarm ? 1 : 0, t.SoundingMs,
                t.Nod, t.Yaw, source, receivedMs, t.PayloadJson);
        }

        /// <summary>Insert; false means the row already existed (QoS1 / backfill replay).</summary>
        public bool AddEvent(EventMsg e, string source, long receivedMs)
        {
            ObserveSession(e.Dev, e.Boot, e.TMs, receivedMs);
            return InsertIgnore("event (dev, boot, seq, t_ms, kind, st, obs, aux, source, received_ms, payload) " +
                                "VALUES (?,?,?,?,?,?,?,?,?,?,?)",
                e.Dev, e.Boot, e.Seq, e.TMs, e.Kind, e.St, e.Obs, e.Aux, source, receivedMs, e.PayloadJson);
        }

        public long? HighWater(string dev, long boot)
        {
            var rows = Query("SELECT MAX(seq) AS s FROM event WHERE dev = ? AND boot = ?", dev, boot);
            return WithNone(rows, "s");
        }

        public long EventCount(string dev, long boot)
        {
            var rows = Query("SELECT COUNT(*) AS n FROM event WHERE dev = ? AND boot = ?", dev, boot);
            long? n = WithNone(rows, "n");
            return n ?? 0;
        }

        static long? WithNone(List<Dictionary<string, object>> rows, string key)
        {
            if (rows.Count == 0)
            {
                return null;
            }
            return AsLong(rows[0], key);
        }

        // --- counters -------------------------------------------------------

        public void Bump(string name, int n = 1)
        {
            InsertIgnore("ingest_stat (name, value) VALUES (?, 0)", name);
            Execute("UPDATE ingest_stat SET value = value + ? WHERE name = ?", n, name);
        }

        public Dictionary<string, long> Stats()
        {
            var outp = new Dictionary<string, long>(StringComparer.Ordinal);
            foreach (var r in Query("SELECT name, value FROM ingest_stat"))
            {
                outp[(string)r["name"]] = AsLong(r, "value") ?? 0;
            }
            return outp;
        }

        // --- queries used by the UI -----------------------------------------

        public List<Dictionary<string, object>> Sessions(int limit = 20)
        {
            return Query("SELECT * FROM session ORDER BY last_seen_ms DESC LIMIT ?", limit);
        }

        public List<string> Devices()
        {
            var outp = new List<string>();
            foreach (var r in Query("SELECT dev, MAX(last_seen_ms) AS last FROM session GROUP BY dev ORDER BY last DESC"))
            {
                outp.Add((string)r["dev"]);
            }
            return outp;
        }

        public Dictionary<string, object> Latest(string dev)
        {
            var rows = Query("SELECT * FROM telemetry WHERE dev = ? ORDER BY received_ms DESC LIMIT 1", dev);
            return rows.Count > 0 ? rows[0] : null;
        }

        public List<Dictionary<string, object>> RecentTelemetry(string dev, int limit = 200)
        {
            // Newest first: the Live grid shows the current row at the top, the
            // same row the banner is built from.
            return Query("SELECT * FROM telemetry WHERE dev = ? ORDER BY received_ms DESC LIMIT ?", dev, limit);
        }

        /// <summary>
        /// One point per telemetry seq in the window, oldest first, for the
        /// PERCLOS chart.  Duplicates from UDP/TCP/MQTT collapse to one row.
        /// </summary>
        public List<Dictionary<string, object>> PerclosSeries(string dev, long boot, long sinceMs, int limit)
        {
            return Query(
                "SELECT * FROM (" +
                "SELECT seq, MAX(received_ms) AS received_ms, perclos, st " +
                "FROM telemetry WHERE dev = ? AND boot = ? AND received_ms >= ? AND perclos IS NOT NULL " +
                "GROUP BY seq ORDER BY received_ms DESC LIMIT ?" +
                ") ORDER BY received_ms ASC",
                dev, boot, sinceMs, limit);
        }

        public List<Dictionary<string, object>> Events(string dev, long? boot, long sinceSeq, int limit)
        {
            if (boot.HasValue)
            {
                return Query("SELECT * FROM event WHERE dev = ? AND boot = ? AND seq >= ? " +
                             "ORDER BY seq DESC LIMIT ?", dev, boot.Value, sinceSeq, limit);
            }
            return Query("SELECT * FROM event WHERE dev = ? AND seq >= ? ORDER BY boot DESC, seq DESC LIMIT ?",
                dev, sinceSeq, limit);
        }

        public Dictionary<string, object> PerclosSummary(string dev, long boot)
        {
            var rows = Query("SELECT COUNT(*) AS n, COUNT(perclos) AS n_pcl, AVG(perclos) AS avg_pcl, " +
                             "MAX(perclos) AS max_pcl, AVG(coverage) AS avg_cov FROM telemetry " +
                             "WHERE dev = ? AND boot = ? AND obs = 'OBSERVABLE'", dev, boot);
            long total = AsLong(Query("SELECT COUNT(*) AS n FROM telemetry WHERE dev = ? AND boot = ?", dev, boot)[0], "n") ?? 0;
            long nObs = AsLong(rows[0], "n") ?? 0;
            var outp = new Dictionary<string, object>(StringComparer.Ordinal);
            outp["dev"] = dev;
            outp["boot"] = boot;
            outp["rows"] = (long)total;
            outp["observable_rows"] = nObs;
            outp["observable_fraction"] = total > 0 ? (double?)((double)nObs / total) : null;
            outp["avg_perclos"] = AsDouble(rows[0], "avg_pcl");
            outp["max_perclos"] = AsDouble(rows[0], "max_pcl");
            outp["avg_coverage"] = AsDouble(rows[0], "avg_cov");
            return outp;
        }

        public Dictionary<string, object> EventLoss(string dev, long boot)
        {
            var rows = Query("SELECT COUNT(*) AS n, MAX(seq) AS hi, MIN(seq) AS lo FROM event WHERE dev = ? AND boot = ?", dev, boot);
            long stored = AsLong(rows[0], "n") ?? 0;
            long? hi = WithNone(rows, "hi");
            long? lo = WithNone(rows, "lo");
            var outp = new Dictionary<string, object>(StringComparer.Ordinal);
            outp["stored"] = stored;
            outp["high_water"] = hi;
            outp["first_seq"] = lo;
            outp["missing"] = hi.HasValue ? Math.Max(0, hi.Value + 1 - stored) : 0;
            return outp;
        }

        public Dictionary<string, object> TelemetryLoss(string dev, long boot)
        {
            var rows = Query("SELECT COUNT(*) AS n, COUNT(DISTINCT seq) AS d, MAX(seq) AS hi, MIN(seq) AS lo " +
                             "FROM telemetry WHERE dev = ? AND boot = ? AND source = 'udp'", dev, boot);
            long datagrams = AsLong(rows[0], "n") ?? 0;
            long distinct = AsLong(rows[0], "d") ?? 0;
            long? hi = WithNone(rows, "hi");
            long? lo = WithNone(rows, "lo");
            long expected = (hi.HasValue && lo.HasValue) ? hi.Value - lo.Value + 1 : 0;
            long lost = Math.Max(0, expected - distinct);
            var outp = new Dictionary<string, object>(StringComparer.Ordinal);
            outp["datagrams"] = datagrams;
            outp["distinct"] = distinct;
            outp["expected"] = expected;
            outp["lost"] = lost;
            outp["loss_fraction"] = expected > 0 ? (double?)((double)lost / expected) : null;
            return outp;
        }

        public long RecordOperatorAck(string dev, string note, long? boot = null)
        {
            long ms = _clock();
            Execute("INSERT INTO operator_ack (dev, boot, utc_ms, note) VALUES (?,?,?,?)", dev, boot, ms, note);
            var rows = Query("SELECT MAX(id) AS id FROM operator_ack");
            return AsLong(rows[0], "id") ?? 0;
        }

        public List<Dictionary<string, object>> OperatorAcks(string dev, int limit = 50)
        {
            return Query("SELECT * FROM operator_ack WHERE dev = ? ORDER BY utc_ms DESC LIMIT ?", dev, limit);
        }

        /// <summary>
        /// Delete telemetry and events older than <paramref name="olderThanMs"/>,
        /// returning the number of telemetry rows removed by this call.
        ///
        /// Bounded by <paramref name="batch"/> so the first cleanup of a table
        /// that has been collecting for weeks cannot hold the write lock for
        /// minutes: the caller loops while the result equals the batch size.
        /// Old rows have low ids, so the sub-select walks the primary key from
        /// the start and stops as soon as it has enough.
        /// </summary>
        public int Prune(long olderThanMs, int batch = 20000)
        {
            if (batch < 1)
            {
                throw new ArgumentOutOfRangeException("batch");
            }
            lock (_lock)
            {
                int removed;
                IntPtr stmt = Native.Prepare(_db,
                    "DELETE FROM telemetry WHERE id IN (" +
                    "SELECT id FROM telemetry WHERE received_ms < ? ORDER BY id LIMIT ?)");
                try
                {
                    Native.BindInt64(stmt, 1, olderThanMs);
                    Native.BindInt64(stmt, 2, batch);
                    Native.Step(stmt);
                    removed = Changes();
                }
                finally
                {
                    Native.Finalize(stmt);
                }
                // Events are rare, so one statement is enough for them.
                Execute("DELETE FROM event WHERE received_ms < ?", olderThanMs);
                return removed;
            }
        }

        /// <summary>
        /// Fold the write-ahead log back into the main file.  TRUNCATE also
        /// gives the -wal file back to the file system, which is what keeps a
        /// week of telemetry from leaving a multi-megabyte -wal behind.
        /// </summary>
        public void Checkpoint()
        {
            lock (_lock)
            {
                Native.Exec(_db, "PRAGMA wal_checkpoint(TRUNCATE)");
            }
        }

        /// <summary>Row count of the statement just run (caller holds the lock).</summary>
        int Changes()
        {
            IntPtr stmt = Native.Prepare(_db, "SELECT changes()");
            try
            {
                return Native.Step(stmt) ? (int)Native.GetInt64(stmt, 0) : 0;
            }
            finally
            {
                Native.Finalize(stmt);
            }
        }
    }
}
