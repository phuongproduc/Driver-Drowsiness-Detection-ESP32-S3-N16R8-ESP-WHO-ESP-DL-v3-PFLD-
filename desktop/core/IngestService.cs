using System;
using System.Collections.Generic;
using System.Globalization;
using System.Text;

namespace Drowsy
{
    /// <summary>Everything the operator can set before starting the listeners.</summary>
    public sealed class IngestConfig
    {
        public int UdpPort = 5000;
        public int TcpPort = 5001;
        public bool UdpEnabled = true;
        public bool TcpEnabled = true;

        public bool MqttEnabled = true;
        public string MqttHost = "127.0.0.1";
        public int MqttPort = 1883;
        public string MqttClientId = "drowsy-desktop";
        public string MqttUser;
        public string MqttPass;
        public string[] MqttFilters = { "+/event", "+/status", "+/telemetry" };
        public int MqttQos = 1;

        public int DeviceHttpPort = 80;
        public int HttpTimeoutMs = 1500;

        /// <summary>
        /// Absolute by default; the UI resolves whatever the operator typed
        /// through <see cref="AppPaths.ResolveDb"/> before it gets here.
        /// </summary>
        public string DbPath = AppPaths.DefaultDbFile;

        /// <summary>
        /// Telemetry older than this many days is deleted; 0 keeps everything.
        /// Override without a rebuild with DROWSY_RETENTION_DAYS.  At the
        /// board's ~3.4 rows/s this is roughly 150 MB per day on disk.
        /// </summary>
        public int RetentionDays = EnvDays("DROWSY_RETENTION_DAYS", 7);

        static int EnvDays(string name, int fallback)
        {
            int v;
            string s = Environment.GetEnvironmentVariable(name);
            return int.TryParse(s, out v) && v >= 0 ? v : fallback;
        }
    }

    /// <summary>
    /// The app's own ingest server: it owns the four channels the device uses
    /// and writes everything to SQLite.  Architecture B -- this replaces the
    /// Python server, so the Python server must not be running at the same time
    /// (UDP 5000 / TCP 5001 would collide).
    ///
    ///   UDP 5000     5 Hz telemetry
    ///   TCP 5001     hello / B / S / E / backfill_end / A
    ///   MQTT         subscribe &lt;dev&gt;/event, &lt;dev&gt;/status (LWT), &lt;dev&gt;/telemetry
    ///   HTTP client  GET /api/status, POST /api/ack on the device
    /// </summary>
    public sealed class IngestService : IDisposable
    {
        public readonly IngestConfig Config;
        public Store Store { get; private set; }
        public SessionRegistry Registry { get; private set; }

        UdpReceiver _udp;
        TcpReceiver _tcp;
        MqttClient _mqtt;

        readonly object _lock = new object();
        readonly Dictionary<string, Telemetry> _latest = new Dictionary<string, Telemetry>(StringComparer.Ordinal);

        /// <summary>
        /// Serialises database maintenance against <see cref="Stop"/>: a
        /// callback that is already running finishes (or is waited for) before
        /// the connection is closed, so the timer can never touch a disposed
        /// handle -- the same class of race that killed the old TCP path.
        /// </summary>
        readonly object _dbGate = new object();

        System.Threading.Timer _maintenance;
        long _lastPruneMs;

        /// <summary>How often the retention pass looks at the database.</summary>
        const long MaintenancePeriodMs = 10L * 60 * 1000;

        /// <summary>First pass runs a minute after Start, so startup stays fast.</summary>
        const long MaintenanceFirstDelayMs = 60L * 1000;

        /// <summary>Prune at most this often; the timer wakes up more frequently.</summary>
        const long PruneIntervalMs = 60L * 60 * 1000;

        /// <summary>Telemetry rows deleted per transaction while pruning.</summary>
        const int PruneBatch = 20000;

        /// <summary>Checkpoint when the -wal has grown past this.</summary>
        const long WalCheckpointBytes = 32L * 1024 * 1024;

        string _deviceIp;
        DateTime _deviceSeenUtc;
        long _mqttReceived, _mqttRejected, _mqttOffline;

        public event Action<Telemetry> TelemetryReceived;
        public event Action<EventMsg, string> EventReceived;   // event, source
        public event Action<Offline> OfflineReceived;
        public event Action<Dictionary<string, object>> StatusPolled;
        public event Action<string> DeviceSeen;                // source IP

        public string DeviceIp { get { lock (_lock) { return _deviceIp; } } }
        public DateTime DeviceSeenUtc { get { lock (_lock) { return _deviceSeenUtc; } } }
        public long MqttReceived { get { lock (_lock) { return _mqttReceived; } } }
        public long MqttRejected { get { lock (_lock) { return _mqttRejected; } } }
        public long MqttOffline { get { lock (_lock) { return _mqttOffline; } } }
        public bool MqttConnected { get { return _mqtt != null && _mqtt.Connected; } }

        public IngestService(IngestConfig config)
        {
            Config = config;
        }

        public void Start()
        {
            Store = new Store(Config.DbPath);
            Registry = new SessionRegistry(Store);
            AppLog.Line("db: " + Config.DbPath + " (sqlite " + Native.Version() + ")");
            _lastPruneMs = 0;

            lock (_dbGate)
            {
                _maintenance = new System.Threading.Timer(OnMaintenance, null,
                    MaintenanceFirstDelayMs, MaintenancePeriodMs);
            }

            if (Config.UdpEnabled)
            {
                _udp = new UdpReceiver(Config.UdpPort, Registry);
                _udp.SourceSeen += OnSourceSeen;
                _udp.TelemetryReceived += Publish;
                _udp.Start();
            }
            if (Config.TcpEnabled)
            {
                _tcp = new TcpReceiver(Config.TcpPort, Registry);
                _tcp.SourceSeen += OnSourceSeen;
                _tcp.TelemetryReceived += Publish;
                _tcp.Start();
            }
            if (Config.MqttEnabled)
            {
                _mqtt = new MqttClient(Config.MqttHost, Config.MqttPort, Config.MqttClientId,
                                       Config.MqttFilters, Config.MqttQos, 30, Config.MqttUser, Config.MqttPass);
                _mqtt.Message += OnMqttMessage;
                _mqtt.StateChanged += OnMqttState;
                _mqtt.Start();
            }
        }

        public void Stop()
        {
            if (_udp != null) { _udp.TelemetryReceived -= Publish; _udp.Dispose(); _udp = null; }
            if (_tcp != null) { _tcp.TelemetryReceived -= Publish; _tcp.Dispose(); _tcp = null; }
            if (_mqtt != null) { _mqtt.Dispose(); _mqtt = null; }

            System.Threading.Timer timer;
            lock (_dbGate)
            {
                timer = _maintenance;
                _maintenance = null;
            }
            if (timer != null)
            {
                // Disposing does not wait for a callback that is already
                // running; _dbGate below does.
                timer.Dispose();
            }

            lock (_dbGate)
            {
                if (Store != null)
                {
                    if (Config.RetentionDays > 0)
                    {
                        try { Prune(Store, Store.Clock()); }
                        catch (Exception e) { AppLog.Line("db: final prune failed: " + e.Message); }
                    }
                    Store.Dispose();
                    Store = null;
                }
            }
        }

        public void Dispose() { Stop(); }

        // --- retention ------------------------------------------------------

        void OnMaintenance(object state)
        {
            lock (_dbGate)
            {
                Store store = Store;
                if (store == null)
                {
                    return;   // Stop() won the race
                }
                try
                {
                    long now = store.Clock();
                    if (Config.RetentionDays > 0 && now - _lastPruneMs >= PruneIntervalMs)
                    {
                        bool first = _lastPruneMs == 0;
                        _lastPruneMs = now;
                        Prune(store, now, first);
                    }
                    long wal = FileBytes(Config.DbPath + "-wal");
                    if (wal >= WalCheckpointBytes)
                    {
                        store.Checkpoint();
                        AppLog.Line("db: checkpoint, -wal had reached " + Mb(wal) + " MB");
                    }
                }
                catch (Exception e)
                {
                    AppLog.Line("db: maintenance failed: " + e.Message);
                }
            }
        }

        /// <summary>
        /// Delete history past the retention window in bounded batches, then
        /// fold the WAL in.  Returns the number of telemetry rows removed.
        /// <paramref name="reportEmpty"/> logs even a pass that deleted
        /// nothing, so the log shows the timer is alive.
        /// </summary>
        int Prune(Store store, long now, bool reportEmpty = false)
        {
            long cutoff = now - Config.RetentionDays * 24L * 60 * 60 * 1000;
            long sizeBefore = FileBytes(Config.DbPath);
            int total = 0;
            // 50 batches = 1,000,000 rows per pass; the next pass continues.
            for (int pass = 0; pass < 50; pass++)
            {
                int removed = store.Prune(cutoff, PruneBatch);
                total += removed;
                if (removed < PruneBatch)
                {
                    break;
                }
            }
            store.Checkpoint();
            if (total > 0)
            {
                AppLog.Line("db: pruned " + total + " telemetry rows older than " +
                            Config.RetentionDays + " days (" + Mb(sizeBefore) + " MB -> " +
                            Mb(FileBytes(Config.DbPath)) + " MB)");
            }
            else if (reportEmpty)
            {
                AppLog.Line("db: retention " + Config.RetentionDays +
                            " days, nothing older to prune (" + Mb(sizeBefore) + " MB)");
            }
            return total;
        }

        static long FileBytes(string path)
        {
            try
            {
                var info = new System.IO.FileInfo(path);
                return info.Exists ? info.Length : 0;
            }
            catch (Exception)
            {
                return 0;
            }
        }

        static string Mb(long bytes)
        {
            return (bytes / (1024.0 * 1024.0)).ToString("0.0", CultureInfo.InvariantCulture);
        }

        void OnSourceSeen(string ip)
        {
            bool changed;
            lock (_lock)
            {
                changed = _deviceIp != ip;
                _deviceIp = ip;
                _deviceSeenUtc = DateTime.UtcNow;
            }
            if (changed)
            {
                AppLog.Line("device seen from " + ip);
                Action<string> h = DeviceSeen;
                if (h != null) { try { h(ip); } catch (Exception) { } }
            }
        }

        void OnMqttState(bool connected, string info)
        {
            AppLog.Line("mqtt: " + info);
        }

        void OnMqttMessage(string topic, byte[] payload, int qos)
        {
            lock (_lock) { _mqttReceived++; }
            string dev, leaf;
            Dictionary<string, object> obj;
            try
            {
                Wire.MqttTopic(topic, out dev, out leaf);
                obj = Wire.JsonOf(payload, "mqtt " + topic);
            }
            catch (BadPayload e)
            {
                Reject(e);
                return;
            }
            long now = Store.Clock();
            string text = Encoding.UTF8.GetString(payload);
            try
            {
                if (leaf == "event")
                {
                    EventMsg ev = Wire.EventOf(obj, text);
                    if (ev.Dev != dev)
                    {
                        throw new BadPayload("topic dev '" + dev + "' != payload dev '" + ev.Dev + "'");
                    }
                    List<string> cmds;
                    bool accepted = Registry.OnEvent(ev, "mqtt", now, out cmds);
                    AppLog.Line("mqtt event " + dev + " seq=" + ev.Seq + " kind=" + ev.Kind +
                                (accepted ? "" : " (duplicate)"));
                    Action<EventMsg, string> h = EventReceived;
                    if (accepted && h != null) { try { h(ev, "mqtt"); } catch (Exception) { } }
                    return;
                }
                if (leaf == "status")
                {
                    Offline off = Wire.OfflineOf(obj);
                    if (off.Dev != dev)
                    {
                        throw new BadPayload("topic dev '" + dev + "' != payload dev '" + off.Dev + "'");
                    }
                    Registry.OnOffline(off, now);
                    lock (_lock) { _mqttOffline++; }
                    Action<Offline> h = OfflineReceived;
                    if (h != null) { try { h(off); } catch (Exception) { } }
                    return;
                }
                Telemetry tm = Wire.TelemetryOf(obj, text);
                if (tm.Dev != dev)
                {
                    throw new BadPayload("topic dev '" + dev + "' != payload dev '" + tm.Dev + "'");
                }
                Registry.OnTelemetry(tm, "mqtt", now);
                Publish(tm);
            }
            catch (BadPayload e)
            {
                Reject(e);
            }
        }

        void Reject(BadPayload e)
        {
            lock (_lock) { _mqttRejected++; }
            Registry.Totals.BadPayloads++;
            Store.Bump("bad_payload");
            AppLog.Line("mqtt: " + e.Message);
        }

        void Publish(Telemetry t)
        {
            lock (_lock) { _latest[t.Dev] = t; }
            Action<Telemetry> h = TelemetryReceived;
            if (h != null)
            {
                // Invoke each subscriber independently.  One UI/test consumer
                // throwing must not hide telemetry from the others.
                foreach (Action<Telemetry> d in h.GetInvocationList())
                {
                    try { d(t); } catch (Exception) { }
                }
            }
        }

        /// <summary>Test seam: a datagram handled without a socket.</summary>
        public bool HandleUdp(byte[] data, string ip)
        {
            if (ip != null) { OnSourceSeen(ip); }
            return HandleDatagram(data, ip);
        }

        bool HandleDatagram(byte[] data, string ip)
        {
            try
            {
                Telemetry t = Wire.UdpDatagram(data);
                Registry.OnTelemetry(t, "udp", Store.Clock());
                Publish(t);
                return true;
            }
            catch (BadPayload e)
            {
                Registry.Totals.BadPayloads++;
                Store.Bump("bad_payload");
                AppLog.Line("udp " + ip + ": " + e.Message);
                return false;
            }
        }

        public Telemetry Latest(string dev)
        {
            lock (_lock)
            {
                Telemetry t;
                return _latest.TryGetValue(dev, out t) ? t : null;
            }
        }

        public List<string> LiveDevices()
        {
            lock (_lock)
            {
                return new List<string>(_latest.Keys);
            }
        }

        // --- device HTTP ----------------------------------------------------

        public Dictionary<string, object> PollStatus(out string error)
        {
            error = null;
            string ip = DeviceIp;
            if (ip == null)
            {
                error = "no device seen yet";
                return null;
            }
            string url = "http://" + ip + ":" + Config.DeviceHttpPort + "/api/status";
            string body = Http.Get(url, Config.HttpTimeoutMs, out error);
            if (body == null)
            {
                return null;
            }
            object v;
            if (!Json.TryParse(body, out v))
            {
                error = "bad status JSON";
                return null;
            }
            var o = Json.AsObject(v);
            if (o == null)
            {
                error = "status is not an object";
                return null;
            }
            Action<Dictionary<string, object>> h = StatusPolled;
            if (h != null) { try { h(o); } catch (Exception) { } }
            return o;
        }

        public bool AckDevice(out string error)
        {
            string ip = DeviceIp;
            if (ip == null)
            {
                error = "no device seen yet";
                return false;
            }
            string url = "http://" + ip + ":" + Config.DeviceHttpPort + "/api/ack";
            string body = Http.Post(url, "{}", Config.HttpTimeoutMs, out error);
            if (body == null)
            {
                return false;
            }
            if (Store != null)
            {
                Store.RecordOperatorAck(ip, "desktop-ack", null);
            }
            AppLog.Line("http: POST /api/ack -> " + body);
            return true;
        }

        /// <summary>
        /// Tell the device where this client is, so it can aim its outbound
        /// telemetry here. The device takes the request's source address, so the
        /// body carries nothing; the reply only proves the endpoint exists.
        ///
        /// This is what replaces the old compile-time server address. It is
        /// called when a device is first seen and whenever its IP changes.
        /// </summary>
        public bool AnnouncePeer(out string error)
        {
            return AnnouncePeer(DeviceIp, out error);
        }

        /// <summary>
        /// Announce to an explicit address, for the start-up recovery path and
        /// the manual "Connect" box: the device takes the request's source
        /// address, so this is what re-establishes the stream after either end's
        /// DHCP lease changed.
        /// </summary>
        public bool AnnouncePeer(string ip, out string error)
        {
            if (string.IsNullOrEmpty(ip))
            {
                error = "no device address";
                return false;
            }
            string url = "http://" + ip + ":" + Config.DeviceHttpPort + "/api/peer";
            string body = Http.Post(url, "{\"v\":1}", Config.HttpTimeoutMs, out error);
            if (body == null)
            {
                return false;
            }
            AppLog.Line("http: POST /api/peer -> " + body);
            return true;
        }

        // --- health ---------------------------------------------------------

        public Dictionary<string, object> Health()
        {
            var h = new Dictionary<string, object>(StringComparer.Ordinal);
            h["device_ip"] = DeviceIp;
            h["udp_received"] = _udp != null ? _udp.Received : 0;
            h["udp_stored"] = _udp != null ? _udp.Stored : 0;
            h["udp_rejected"] = _udp != null ? _udp.Rejected : 0;
            h["tcp_connections"] = _tcp != null ? _tcp.Connections : 0;
            h["tcp_connected"] = _tcp != null && _tcp.Active;
            h["tcp_lines"] = _tcp != null ? _tcp.Lines : 0;
            h["tcp_snapshots"] = _tcp != null ? _tcp.Snapshots : 0;
            h["tcp_events"] = _tcp != null ? _tcp.Events : 0;
            h["tcp_bad"] = _tcp != null ? _tcp.Bad : 0;
            h["tcp_orphans"] = _tcp != null ? _tcp.Orphans : 0;
            h["tcp_too_long"] = _tcp != null ? _tcp.TooLong : 0;
            h["mqtt_connected"] = MqttConnected;
            h["mqtt_received"] = MqttReceived;
            h["mqtt_rejected"] = MqttRejected;
            h["mqtt_offline"] = MqttOffline;
            h["events_new"] = Registry.Totals.EventsNew;
            h["events_duplicate"] = Registry.Totals.EventsDuplicate;
            h["events_gap"] = Registry.Totals.EventsGap;
            h["telemetry_rows"] = Registry.Totals.Telemetry;
            h["acks_sent"] = Registry.Totals.Acks;
            h["backfills"] = Registry.Totals.Backfills;
            return h;
        }

        public string HealthJson()
        {
            var sb = new StringBuilder();
            sb.Append('{');
            bool first = true;
            foreach (var kv in Health())
            {
                if (!first) sb.Append(',');
                first = false;
                sb.Append(Json.Quote(kv.Key)).Append(':');
                object v = kv.Value;
                if (v == null) sb.Append("null");
                else if (v is bool) sb.Append(((bool)v) ? "true" : "false");
                else if (v is long) sb.Append(((long)v).ToString(CultureInfo.InvariantCulture));
                else sb.Append(Json.Quote(Convert.ToString(v, CultureInfo.InvariantCulture)));
            }
            sb.Append('}');
            return sb.ToString();
        }
    }
}
