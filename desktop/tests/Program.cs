using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Threading;

namespace Drowsy.Tests
{
    /// <summary>
    /// Host-side tests for the desktop app's protocol layer, in the same spirit
    /// as <c>firmware/test/run_tests.ps1</c>: no socket is opened, no broker is
    /// needed, no board is needed.  Every function here is the same code the
    /// running app uses.
    /// </summary>
    internal static class Program
    {
        static int _checks;
        static int _failures;
        static string _suite = "";

        static void Suite(string name)
        {
            _suite = name;
            Console.WriteLine("-- " + name);
        }

        static void Check(string name, bool ok)
        {
            _checks++;
            if (!ok)
            {
                _failures++;
                Console.WriteLine("  FAIL [" + _suite + "] " + name);
            }
        }

        static string S(object v)
        {
            if (v == null) return "null";
            if (v is double) return ((double)v).ToString("R", CultureInfo.InvariantCulture);
            return Convert.ToString(v, CultureInfo.InvariantCulture);
        }

        static void Eq(string name, object actual, object expected)
        {
            Check(name + " (" + S(actual) + " == " + S(expected) + ")", S(actual) == S(expected));
        }

        static void Near(string name, double actual, double expected, double eps = 1e-9)
        {
            Check(name + " (" + S(actual) + " ~= " + S(expected) + ")",
                  Math.Abs(actual - expected) <= eps);
        }

        static void ThrowsBad(string name, Action a)
        {
            bool threw = false;
            try { a(); }
            catch (BadPayload) { threw = true; }
            catch (Exception e) { Check(name + " (wrong exception " + e.GetType().Name + ")", false); return; }
            Check(name, threw);
        }

        static void ThrowsFormat(string name, Action a)
        {
            bool threw = false;
            try { a(); }
            catch (FormatException) { threw = true; }
            catch (Exception) { }
            Check(name, threw);
        }

        static bool Bytes(byte[] a, params int[] b)
        {
            if (a == null || a.Length != b.Length) return false;
            for (int i = 0; i < a.Length; i++) if (a[i] != (byte)b[i]) return false;
            return true;
        }

        static Dictionary<string, object> J(string s)
        {
            return (Dictionary<string, object>)Json.Parse(s);
        }

        static int Main()
        {
            TestJson();
            TestWire();
            TestStore();
            TestMaintenance();
            TestConfig();
            TestCamera();
            TestOverlay();
            TestAvi();
            TestScan();
            TestSession();
            TestMqttWire();
            TestTcpFraming();

            Console.WriteLine();
            Console.WriteLine(_checks + " checks, " + _failures + " failures");
            return _failures == 0 ? 0 : 1;
        }

        // ------------------------------------------------------------------

        static void TestJson()
        {
            Suite("json");

            var o = J("{\"a\":1,\"b\":2.5,\"c\":\"x\",\"d\":true,\"e\":null,\"f\":[1,2,3]}");
            Check("object has 6 keys", o.Count == 6);
            Check("integer is long", o["a"] is long && (long)o["a"] == 1);
            Check("real is double", o["b"] is double && Math.Abs((double)o["b"] - 2.5) < 1e-12);
            Eq("string", o["c"], "x");
            Check("true is bool", o["d"] is bool && (bool)o["d"]);
            Check("null is null", o["e"] == null);
            var arr = (List<object>)o["f"];
            Check("array of 3", arr.Count == 3 && (long)arr[2] == 3);

            Check("empty object", J("{}").Count == 0);
            Check("empty array", ((List<object>)Json.Parse("[]")).Count == 0);
            Eq("escapes", Json.Parse("\"a\\\"b\\\\c\\nd\""), "a\"b\\c\nd");
            Eq("unicode escape", Json.Parse("\"\\u0041\\u00e9\""), "A\u00e9");
            Eq("negative int", Json.Parse("-42"), -42L);
            Check("-42 is long", Json.Parse("-42") is long);
            Check("1.0 is double", Json.Parse("1.0") is double);
            Check("1e3 is double", Json.Parse("1e3") is double);
            Near("1e3 value", (double)Json.Parse("1e3"), 1000.0);
            Check("nested", ((Dictionary<string, object>)Json.Parse("{\"a\":{\"b\":2}}"))["a"] is Dictionary<string, object>);

            ThrowsFormat("trailing data rejected", delegate { Json.Parse("{} x"); });
            ThrowsFormat("unterminated object rejected", delegate { Json.Parse("{\"a\":1"); });
            ThrowsFormat("missing colon rejected", delegate { Json.Parse("{\"a\" 1}"); });
            ThrowsFormat("empty input rejected", delegate { Json.Parse(""); });

            Eq("quote escapes", Json.Quote("a\"b"), "\"a\\\"b\"");
            Eq("quote null", Json.Quote(null), "null");
        }

        // ------------------------------------------------------------------

        const string TelemJson =
            "{\"v\":1,\"dev\":\"esp32-abc123\",\"boot\":123,\"seq\":7,\"t\":1000," +
            "\"st\":\"AWAKE\",\"obs\":\"OBSERVABLE\",\"pcl\":0.1,\"cov\":1.0,\"iod\":50.0," +
            "\"pl\":0.05,\"pr\":0.06,\"mar\":0.3,\"yw\":1,\"yw60\":0,\"alm\":false,\"snd\":0," +
            "\"nod\":-3.5,\"yaw\":2.0}";

        static void TestWire()
        {
            Suite("wire");

            Telemetry t = Wire.TelemetryOf(J(TelemJson), TelemJson);
            Eq("dev", t.Dev, "esp32-abc123");
            Eq("boot", t.Boot, 123L);
            Eq("seq", t.Seq, 7L);
            Eq("t", t.TMs, 1000L);
            Eq("st", t.St, "AWAKE");
            Eq("obs", t.Obs, "OBSERVABLE");
            Near("pcl", t.Perclos.Value, 0.1);
            Near("iod", t.Iod.Value, 50.0);
            Near("nod", t.Nod.Value, -3.5);
            Check("state known", t.StateKnown);
            Check("obs known", t.ObsKnown);
            Check("observable", t.Observable);
            Check("alarm false", !t.Alarm);

            Telemetry close = Wire.TelemetryOf(J(TelemJson.Replace("\"OBSERVABLE\"", "\"TOO_CLOSE\"")), "x");
            Eq("too close stored", close.Obs, "TOO_CLOSE");
            Check("too close known", close.ObsKnown);
            Check("too close not observable", !close.Observable);

            // Fractions are clamped, not trusted.
            Telemetry hi = Wire.TelemetryOf(J(TelemJson.Replace("\"pcl\":0.1", "\"pcl\":1.4")), "x");
            Near("pcl clamped to 1.0", hi.Perclos.Value, 1.0);
            Telemetry lo = Wire.TelemetryOf(J(TelemJson.Replace("\"cov\":1.0", "\"cov\":-0.3")), "x");
            Near("cov clamped to 0.0", lo.Coverage.Value, 0.0);

            // mar / nod null mean "not computed", preserved as null.
            Telemetry nn = Wire.TelemetryOf(J(TelemJson.Replace("\"mar\":0.3", "\"mar\":null").Replace("\"nod\":-3.5", "\"nod\":null")), "x");
            Check("mar null preserved", !nn.Mar.HasValue);
            Check("nod null preserved", !nn.Nod.HasValue);

            // Unknown vocabulary is stored, not dropped.
            Telemetry unk = Wire.TelemetryOf(J(TelemJson.Replace("\"st\":\"AWAKE\"", "\"st\":\"SLEEPY_NEW\"")), "x");
            Eq("unknown st stored", unk.St, "SLEEPY_NEW");
            Check("unknown st flagged", !unk.StateKnown);

            ThrowsBad("missing dev rejected", delegate { Wire.TelemetryOf(J(TelemJson.Replace("\"esp32-abc123\"", "\"\"")), "x"); });
            ThrowsBad("bad dev id rejected", delegate { Wire.TelemetryOf(J(TelemJson.Replace("esp32-abc123", "bad id")), "x"); });
            ThrowsBad("negative seq rejected", delegate { Wire.TelemetryOf(J(TelemJson.Replace("\"seq\":7", "\"seq\":-1")), "x"); });
            ThrowsBad("string for number rejected", delegate { Wire.TelemetryOf(J(TelemJson.Replace("\"pcl\":0.1", "\"pcl\":\"0.1\"")), "x"); });
            ThrowsBad("bool for int rejected", delegate { Wire.TelemetryOf(J(TelemJson.Replace("\"seq\":7", "\"seq\":true")), "x"); });
            // JSON has no literal for Infinity; feed the parser-level guard the
            // one value a hostile payload could not otherwise reach it with.
            var nonFinite = J(TelemJson);
            nonFinite["pcl"] = double.PositiveInfinity;
            ThrowsBad("non-finite rejected", delegate { Wire.TelemetryOf(nonFinite, "x"); });
            ThrowsBad("not an object rejected", delegate { Wire.TelemetryOf(Json.Parse("[1,2]"), "x"); });

            // Event
            string evJson = "{\"v\":1,\"dev\":\"esp32-abc123\",\"boot\":123,\"seq\":0,\"t\":5," +
                            "\"kind\":\"boot\",\"st\":\"INIT\",\"obs\":\"WARMUP\",\"aux\":0}";
            EventMsg e = Wire.EventOf(J(evJson), evJson);
            Eq("event kind", e.Kind, "boot");
            Eq("event aux", e.Aux, 0L);
            Check("event kind known", e.KindKnown);
            ThrowsBad("offline is not an event",
                      delegate { Wire.EventOf(J(evJson.Replace("boot", "offline")), "x"); });

            // Hello / backfill_end
            Hello h = Wire.HelloOf(J("{\"v\":1,\"type\":\"hello\",\"dev\":\"esp32-abc123\",\"boot\":9,\"uptime_ms\":42,\"dropped\":3}"));
            Eq("hello boot", h.Boot, 9L);
            Eq("hello dropped", h.Dropped, 3L);
            ThrowsBad("hello type must match",
                      delegate { Wire.HelloOf(J("{\"v\":1,\"type\":\"nope\",\"dev\":\"a1\",\"boot\":9,\"uptime_ms\":42}")); });
            BackfillEnd b = Wire.BackfillEndOf(J("{\"v\":1,\"type\":\"backfill_end\",\"sent\":12}"));
            Eq("backfill sent", b.Sent, 12L);

            // Offline
            Offline off = Wire.OfflineOf(J("{\"v\":1,\"dev\":\"esp32-abc123\",\"boot\":9,\"kind\":\"offline\",\"reason\":\"link_lost\"}"));
            Eq("offline reason", off.Reason, "link_lost");

            // Framing
            object payload;
            Eq("S prefix is telemetry", Wire.ParseLine("S" + TelemJson, out payload), "telemetry");
            Eq("E prefix is event", Wire.ParseLine("E" + evJson, out payload), "event");
            Eq("bare hello", Wire.ParseLine("{\"v\":1,\"type\":\"hello\",\"dev\":\"a1\",\"boot\":1,\"uptime_ms\":0}", out payload), "hello");
            Eq("bare backfill_end", Wire.ParseLine("{\"type\":\"backfill_end\",\"sent\":1}", out payload), "backfill_end");
            ThrowsBad("unknown prefix", delegate { Wire.ParseLine("X{}", out payload); });
            ThrowsBad("bare object without type", delegate { Wire.ParseLine("{\"a\":1}", out payload); });

            // UDP datagram
            Telemetry u = Wire.UdpDatagram(Encoding.UTF8.GetBytes(TelemJson));
            Eq("udp telemetry seq", u.Seq, 7L);
            ThrowsBad("udp oversize rejected",
                      delegate { Wire.UdpDatagram(new byte[Wire.MaxPayloadBytes + 1]); });

            // MQTT topic
            string dev, leaf;
            Wire.MqttTopic("esp32-abc123/event", out dev, out leaf);
            Eq("topic dev", dev, "esp32-abc123");
            Eq("topic leaf", leaf, "event");
            ThrowsBad("topic requires two parts", delegate { string d, l; Wire.MqttTopic("a/b/c", out d, out l); });
            ThrowsBad("topic leaf unknown", delegate { string d, l; Wire.MqttTopic("esp32-abc123/bogus", out d, out l); });
        }

        // ------------------------------------------------------------------

        static void TestStore()
        {
            Suite("store");

            long clock = 1_000_000;
            using (var store = new Store(delegate { return clock; }))
            {
                Telemetry t = Wire.TelemetryOf(J(TelemJson), TelemJson);
                store.AddTelemetry(t, "udp", clock);
                var latest = store.Latest("esp32-abc123");
                Eq("latest seq", (long)latest["seq"], 7L);
                Eq("latest source", (string)latest["source"], "udp");

                // t0 is estimated from the first sighting only.
                var sess = store.Sessions(5);
                Eq("session count", sess.Count, 1);
                Eq("t0 = received - t", (long)sess[0]["t0_epoch_ms"], clock - 1000);

                // Events: primary key dedupes.
                EventMsg e0 = Wire.EventOf(J("{\"v\":1,\"dev\":\"esp32-abc123\",\"boot\":123,\"seq\":0,\"t\":5,\"kind\":\"boot\",\"st\":\"INIT\",\"obs\":\"WARMUP\"}"), "{}");
                EventMsg e2 = Wire.EventOf(J("{\"v\":1,\"dev\":\"esp32-abc123\",\"boot\":123,\"seq\":2,\"t\":50,\"kind\":\"alarm_on\",\"st\":\"DROWSY\",\"obs\":\"OBSERVABLE\"}"), "{}");
                EventMsg e5 = Wire.EventOf(J("{\"v\":1,\"dev\":\"esp32-abc123\",\"boot\":123,\"seq\":5,\"t\":90,\"kind\":\"alarm_off\",\"st\":\"AWAKE\",\"obs\":\"OBSERVABLE\"}"), "{}");
                Check("event 0 new", store.AddEvent(e0, "tcp", clock));
                Check("event 0 duplicate", !store.AddEvent(e0, "mqtt", clock + 1));
                Check("event 2 new", store.AddEvent(e2, "tcp", clock));
                Check("event 5 new", store.AddEvent(e5, "tcp", clock));
                Eq("event count", store.EventCount("esp32-abc123", 123), 3L);
                Eq("high water", store.HighWater("esp32-abc123", 123).Value, 5L);
                Check("high water none for unknown", !store.HighWater("nope", 1).HasValue);

                var loss = store.EventLoss("esp32-abc123", 123);
                Eq("event loss stored", (long)loss["stored"], 3L);
                Eq("event loss missing", loss["missing"], 3L); // hi=5 -> 6 slots, 3 stored

                var tl = store.TelemetryLoss("esp32-abc123", 123);
                Eq("udp datagrams", (long)tl["datagrams"], 1L);
                Eq("udp distinct", (long)tl["distinct"], 1L);

                var sum = store.PerclosSummary("esp32-abc123", 123);
                Eq("observable rows", (long)sum["observable_rows"], 1L);
                Near("avg perclos", (double)sum["avg_perclos"], 0.1);

                // The chart collapses the MQTT/TCP replay of the same seq.
                store.AddTelemetry(t, "mqtt", clock + 1);
                var series = store.PerclosSeries("esp32-abc123", 123, clock - 500, 10);
                Eq("perclos series dedupes", series.Count, 1);
                Eq("perclos series seq", (long)series[0]["seq"], 7L);

                store.Bump("event_gap", 4);
                store.Bump("event_gap");
                Eq("stat event_gap", store.Stats()["event_gap"], 5L);

                long id1 = store.RecordOperatorAck("esp32-abc123", "manual", 123);
                long id2 = store.RecordOperatorAck("esp32-abc123", "manual", 123);
                Check("ack ids increase", id2 > id1);
                Eq("operator acks", store.OperatorAcks("esp32-abc123").Count, 2);
            }
        }

        // ------------------------------------------------------------------

        /// <summary>One telemetry row with a given seq; the device is fixed.</summary>
        static Telemetry Row(long seq)
        {
            string json = "{\"v\":1,\"dev\":\"esp32-mnt\",\"boot\":7,\"seq\":" + seq +
                ",\"t\":" + (seq * 1000) + ",\"st\":\"AWAKE\",\"obs\":\"OBSERVABLE\"," +
                "\"pcl\":0.1,\"cov\":0.9}";
            return Wire.TelemetryOf(J(json), json);
        }

        static long Count(Store store, string table)
        {
            return (long)store.Query("SELECT COUNT(*) AS n FROM " + table)[0]["n"];
        }

        static void TestMaintenance()
        {
            Suite("maintenance");

            // --- file log ---------------------------------------------------
            string today = DateTime.Now.ToString("yyyy-MM-dd", CultureInfo.InvariantCulture);
            string logDir = Path.Combine(Path.GetTempPath(), "drowsy-log-" + Guid.NewGuid().ToString("N"));
            try
            {
                AppLog.Open(logDir);
                AppLog.Line("maintenance test line");
                AppLog.Exception("test", new InvalidOperationException("boom"));
                AppLog.Close();

                string[] logs = Directory.GetFiles(logDir, "app-*.log");
                Eq("one log file", logs.Length, 1);
                Check("log file is named for today", logs.Length == 1 && logs[0].Contains(today));
                string text = logs.Length == 1 ? File.ReadAllText(logs[0]) : "";
                Check("log line reached the file", text.Contains("maintenance test line"));
                Check("log line carries the date", text.Contains(today + " ["));
                Check("exception text in the file",
                      text.Contains("InvalidOperationException") && text.Contains("boom"));
                Check("ring tail still works", AppLog.Recent(10).Count >= 2);
            }
            finally
            {
                try { Directory.Delete(logDir, true); } catch (Exception) { }
            }

            // --- paths ------------------------------------------------------
            string localAppData = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
            Check("default db is absolute", Path.IsPathRooted(AppPaths.DefaultDbFile));
            Check("default db sits in Drowsy",
                  AppPaths.DefaultDbFile.EndsWith(Path.Combine("Drowsy", "drowsy.db"), StringComparison.OrdinalIgnoreCase));
            Check("data dir is under LOCALAPPDATA",
                  AppPaths.DataDir.StartsWith(localAppData, StringComparison.OrdinalIgnoreCase));
            Check("logs live beside the db", AppPaths.LogDir.StartsWith(AppPaths.DataDir, StringComparison.Ordinal));
            Check("dumps live beside the db", AppPaths.DumpDir.StartsWith(AppPaths.DataDir, StringComparison.Ordinal));
            Check("dump path for WER is relative", !Path.IsPathRooted(AppPaths.DumpDirRelative));

            Eq("empty config -> default db", AppPaths.ResolveDb("  "), AppPaths.DefaultDbFile);
            Eq("null config -> default db", AppPaths.ResolveDb(null), AppPaths.DefaultDbFile);
            string abs = Path.Combine(Path.GetTempPath(), "custom-" + Guid.NewGuid().ToString("N") + ".db");
            Eq("absolute path kept", AppPaths.ResolveDb(abs), abs);
            Eq("memory db passes through", AppPaths.ResolveDb(":memory:"), ":memory:");

            string oldEnv = Environment.GetEnvironmentVariable(AppPaths.EnvDb);
            try
            {
                Environment.SetEnvironmentVariable(AppPaths.EnvDb, abs);
                Eq("DROWSY_DB wins",
                   AppPaths.ResolveDb(Path.Combine(Path.GetTempPath(), "other.db")), abs);
            }
            finally
            {
                Environment.SetEnvironmentVariable(AppPaths.EnvDb, oldEnv);
            }

            // --- legacy database migration ---------------------------------
            string root = Path.Combine(Path.GetTempPath(), "drowsy-mig-" + Guid.NewGuid().ToString("N"));
            try
            {
                Directory.CreateDirectory(root);
                string older = Path.Combine(root, "older.db");
                string newer = Path.Combine(root, "newer.db");
                string target = Path.Combine(root, "profile", "drowsy.db");

                using (var store = new Store(older))
                {
                    store.AddTelemetry(Row(1), "udp", 5000);
                }
                using (var store = new Store(newer))
                {
                    store.AddTelemetry(Row(2), "udp", 6000);
                }
                File.SetLastWriteTimeUtc(older, DateTime.UtcNow.AddHours(-2));
                File.SetLastWriteTimeUtc(newer, DateTime.UtcNow.AddHours(-1));

                string missing = Path.Combine(root, "missing.db");
                string moved = AppPaths.MigrateLegacyDb(target, new[] { target, older, missing, newer });
                Eq("migration picked the newest file", moved, Path.GetFullPath(newer));
                Check("migration created the folder and file", File.Exists(target));
                Check("migration left the original alone", File.Exists(newer));

                using (var store = new Store(target))
                {
                    Eq("migrated rows are readable", Count(store, "telemetry"), 1L);
                    Eq("migrated row is the newest one", (long)store.Latest("esp32-mnt")["seq"], 2L);
                }
                Check("second migration is a no-op",
                      AppPaths.MigrateLegacyDb(target, new[] { older }) == null);
            }
            finally
            {
                try { Directory.Delete(root, true); } catch (Exception) { }
            }

            // --- prune ------------------------------------------------------
            long clock = 10_000_000;
            using (var store = new Store(delegate { return clock; }))
            {
                for (int i = 0; i < 5; i++)
                {
                    store.AddTelemetry(Row(i + 1), "udp", clock + i * 1000);
                }
                Eq("rows before prune", Count(store, "telemetry"), 5L);

                Eq("prune removes the two oldest", store.Prune(clock + 2000), 2);
                Eq("rows after prune", Count(store, "telemetry"), 3L);
                Eq("prune with nothing to do", store.Prune(clock), 0);
                Eq("prune honours the batch limit", store.Prune(clock + 5000, 1), 1);
                Eq("batch leaves the rest for the next pass", Count(store, "telemetry"), 2L);
                Eq("prune past everything", store.Prune(clock + 1_000_000, 100), 2);
                Eq("table is empty", Count(store, "telemetry"), 0L);
            }

            // --- checkpoint on a real file ----------------------------------
            string walRoot = Path.Combine(Path.GetTempPath(), "drowsy-wal-" + Guid.NewGuid().ToString("N"));
            try
            {
                Directory.CreateDirectory(walRoot);
                string dbFile = Path.Combine(walRoot, "wal.db");
                using (var store = new Store(dbFile))
                {
                    store.AddTelemetry(Row(1), "udp", 1);
                    store.Checkpoint();
                }
                string wal = dbFile + "-wal";
                Check("checkpoint truncated the -wal",
                      !File.Exists(wal) || new FileInfo(wal).Length <= 32);
                using (var store = new Store(dbFile))
                {
                    Eq("rows survive the checkpoint", Count(store, "telemetry"), 1L);
                }
            }
            finally
            {
                try { Directory.Delete(walRoot, true); } catch (Exception) { }
            }
        }

        // ------------------------------------------------------------------

        static void TestConfig()
        {
            Suite("config");

            string dir = Path.Combine(Path.GetTempPath(), "drowsy-cfg-" + Guid.NewGuid().ToString("N"));
            string file = Path.Combine(dir, "config.json");
            try
            {
                Check("config file is absolute", Path.IsPathRooted(AppPaths.ConfigFile));
                Check("config file sits in Drowsy",
                      AppPaths.ConfigFile.EndsWith(Path.Combine("Drowsy", "config.json"),
                                                   StringComparison.OrdinalIgnoreCase));

                AppConfig missing = AppConfig.Load(file);
                Eq("missing file -> default udp port", missing.UdpPort, 5000);
                Eq("missing file -> default host", missing.MqttHost, "127.0.0.1");
                Check("missing file -> not autostart", !missing.AutoStart);

                var c = new AppConfig();
                c.UdpEnabled = false;
                c.UdpPort = 15000;
                c.TcpPort = 15001;
                c.MqttEnabled = false;
                c.MqttHost = "192.168.1.5";
                c.MqttPort = 1883;
                c.DeviceHttpPort = 8080;
                c.DbPath = "C:\\data\\a \"quoted\" name.db";
                c.AutoStart = true;
                c.Save(file);
                Check("save created the file", File.Exists(file));
                Check("save leaves no temp file behind", !File.Exists(file + ".tmp"));

                AppConfig back = AppConfig.Load(file);
                Check("udp flag round trip", !back.UdpEnabled);
                Eq("udp port round trip", back.UdpPort, 15000);
                Eq("tcp port round trip", back.TcpPort, 15001);
                Check("mqtt flag round trip", !back.MqttEnabled);
                Eq("mqtt host round trip", back.MqttHost, "192.168.1.5");
                Eq("mqtt port round trip", back.MqttPort, 1883);
                Eq("http port round trip", back.DeviceHttpPort, 8080);
                Eq("db path round trip", back.DbPath, "C:\\data\\a \"quoted\" name.db");
                Check("autostart round trip", back.AutoStart);
                Check("file is valid json", Json.AsObject(Json.Parse(File.ReadAllText(file))) != null);

                c.AutoStart = false;
                c.Save(file);
                Check("second save replaces the file", !AppConfig.Load(file).AutoStart);

                // Wrong types and out-of-range values fall back, never throw.
                File.WriteAllText(file,
                    "{\"udp_port\": 0, \"tcp_port\": \"abc\", \"mqtt_host\": 5, " +
                    "\"mqtt_port\": 70000, \"udp_enabled\": 0, \"autostart\": \"yes\", " +
                    "\"db_path\": null}");
                AppConfig bad = AppConfig.Load(file);
                Eq("port 0 -> default", bad.UdpPort, 5000);
                Eq("non-numeric port -> default", bad.TcpPort, 5001);
                Eq("non-string host -> default", bad.MqttHost, "127.0.0.1");
                Eq("port above 65535 -> default", bad.MqttPort, 1194);
                Check("numeric 0 reads as false", !bad.UdpEnabled);
                Check("non-bool autostart -> default", !bad.AutoStart);
                Eq("null db path -> default", bad.DbPath, "");

                File.WriteAllText(file, "{\"udp_port\": ");
                Eq("truncated json -> defaults", AppConfig.Load(file).UdpPort, 5000);
            }
            finally
            {
                try { Directory.Delete(dir, true); } catch (Exception) { }
            }
        }

        // ------------------------------------------------------------------

        static void TestSession()
        {
            Suite("session");

            long clock = 0;
            using (var store = new Store(delegate { return clock; }))
            {
                var reg = new SessionRegistry(store, delegate { return clock; });

                Hello h = Wire.HelloOf(J("{\"v\":1,\"type\":\"hello\",\"dev\":\"esp32-x\",\"boot\":1,\"uptime_ms\":0,\"dropped\":0}"));
                List<string> cmds = reg.OnHello(h, clock);
                Check("first hello asks for B 0", cmds.Count == 1 && cmds[0] == "B 0");

                EventMsg e0 = Wire.EventOf(J("{\"v\":1,\"dev\":\"esp32-x\",\"boot\":1,\"seq\":0,\"t\":0,\"kind\":\"boot\",\"st\":\"INIT\",\"obs\":\"WARMUP\"}"), "{}");
                cmds = new List<string>();
                bool accepted = reg.OnEvent(e0, "tcp", clock, out cmds);
                Check("event 0 accepted", accepted);
                Check("event 0 acked", cmds.Count == 1 && cmds[0] == "A 0");

                // Within one second: no second A.
                clock += 200;
                EventMsg e1 = Wire.EventOf(J("{\"v\":1,\"dev\":\"esp32-x\",\"boot\":1,\"seq\":1,\"t\":200,\"kind\":\"yawn\",\"st\":\"AWAKE\",\"obs\":\"OBSERVABLE\"}"), "{}");
                reg.OnEvent(e1, "tcp", clock, out cmds);
                Check("A rate-limited inside 1 s", cmds.Count == 0);

                // Past one second: ack the new high-water.
                clock += 1200;
                EventMsg e2 = Wire.EventOf(J("{\"v\":1,\"dev\":\"esp32-x\",\"boot\":1,\"seq\":2,\"t\":1400,\"kind\":\"alarm_on\",\"st\":\"DROWSY\",\"obs\":\"OBSERVABLE\"}"), "{}");
                reg.OnEvent(e2, "tcp", clock, out cmds);
                Check("A after 1 s", cmds.Count == 1 && cmds[0] == "A 2");

                // Duplicate: not accepted, no ack.
                reg.OnEvent(e2, "mqtt", clock, out cmds);
                Check("duplicate not accepted", cmds.Count == 0);
                Check("duplicate counted", reg.State("esp32-x", 1).Duplicates == 1);

                // Gap: seq jumps to 5, so 3 and 4 are missing.
                clock += 1200;
                EventMsg e5 = Wire.EventOf(J("{\"v\":1,\"dev\":\"esp32-x\",\"boot\":1,\"seq\":5,\"t\":2600,\"kind\":\"alarm_off\",\"st\":\"AWAKE\",\"obs\":\"OBSERVABLE\"}"), "{}");
                reg.OnEvent(e5, "tcp", clock, out cmds);
                Check("gap observed", reg.State("esp32-x", 1).GapsObserved == 2);
                Check("gap acked through 5", cmds.Count == 1 && cmds[0] == "A 5");

                // A reconnect asks again from the stored high-water.
                cmds = reg.OnHello(h, clock);
                Check("reconnect asks B 5", cmds.Count == 1 && cmds[0] == "B 5");

                // A new event inside the rate limit is stored but not acked...
                clock += 100;
                EventMsg e6 = Wire.EventOf(J("{\"v\":1,\"dev\":\"esp32-x\",\"boot\":1,\"seq\":6,\"t\":2700,\"kind\":\"yawn\",\"st\":\"AWAKE\",\"obs\":\"OBSERVABLE\"}"), "{}");
                reg.OnEvent(e6, "tcp", clock, out cmds);
                Check("A rate-limited inside 1 s (seq 6)", cmds.Count == 0);

                // ...and backfill_end forces the ack that the rate limit held back.
                clock += 100;
                BackfillEnd be = Wire.BackfillEndOf(J("{\"type\":\"backfill_end\",\"sent\":7}"));
                cmds = reg.OnBackfillEnd(be, "esp32-x", 1, clock);
                Check("backfill_end forces A", cmds.Count == 1 && cmds[0] == "A 6");

                // Offline LWT.
                Offline off = Wire.OfflineOf(J("{\"v\":1,\"dev\":\"esp32-x\",\"boot\":1,\"kind\":\"offline\",\"reason\":\"link_lost\"}"));
                reg.OnOffline(off, clock);
                var sess = store.Sessions(5);
                Eq("offline reason stored", (string)sess[0]["offline_reason"], "link_lost");
            }
        }

        // ------------------------------------------------------------------

        static void TestMqttWire()
        {
            Suite("mqtt");

            Check("remlen 0", Bytes(MqttWire.EncodeRemainingLength(0), 0x00));
            Check("remlen 127", Bytes(MqttWire.EncodeRemainingLength(127), 0x7F));
            Check("remlen 128", Bytes(MqttWire.EncodeRemainingLength(128), 0x80, 0x01));
            Check("remlen 16383", Bytes(MqttWire.EncodeRemainingLength(16383), 0xFF, 0x7F));
            Check("remlen 16384", Bytes(MqttWire.EncodeRemainingLength(16384), 0x80, 0x80, 0x01));

            int value;
            byte[] rl = MqttWire.EncodeRemainingLength(268435455);
            Eq("remlen decode max consumes 4", MqttWire.DecodeRemainingLength(rl, 0, out value), 4);
            Eq("remlen decode max value", value, 268435455);
            Eq("remlen incomplete returns -1", MqttWire.DecodeRemainingLength(new byte[] { 0x80 }, 0, out value), -1);

            // CONNECT
            byte[] connect = MqttWire.EncodeConnect("drowsy-desktop", 30, true);
            Check("connect header 0x10", connect[0] == 0x10);
            Eq("connect protocol name", Encoding.ASCII.GetString(connect, 4, 4), "MQTT");
            Check("connect level 4", connect[8] == 0x04);
            Check("connect clean-session flag", connect[9] == 0x02);
            Check("connect keepalive 30", connect[10] == 0 && connect[11] == 30);

            // CONNECT with credentials
            byte[] auth = MqttWire.EncodeConnect("c", 10, true, "u", "p");
            Check("connect flags user+pass", auth[9] == 0xC2);

            // SUBSCRIBE
            byte[] sub = MqttWire.EncodeSubscribe(1, new[] { "+/event", "+/status" }, 1);
            Check("subscribe header 0x82", sub[0] == 0x82);

            // PUBACK
            Check("puback bytes", Bytes(MqttWire.EncodePuback(5), 0x40, 0x02, 0x00, 0x05));
            Check("pingreq bytes", Bytes(MqttWire.EncodePingreq(), 0xC0, 0x00));
            Check("disconnect bytes", Bytes(MqttWire.EncodeDisconnect(), 0xE0, 0x00));

            // Decode a CONNACK built by hand.
            var connack = MqttWire.Decode(new byte[] { 0x20, 0x02, 0x00, 0x00 }, 4);
            Eq("connack type", connack.Type, 2);
            bool sp;
            int rc;
            Check("connack parses", MqttWire.ParseConnack(connack, out sp, out rc));
            Check("connack rc 0", rc == 0 && !sp);

            // Decode a QoS0 PUBLISH built by hand.
            byte[] pub0 = MqttWire.EncodePublish("esp32-abc/event", Encoding.UTF8.GetBytes("{\"a\":1}"), 0, false, 0);
            var d0 = MqttWire.Decode(pub0, pub0.Length);
            Eq("publish type", d0.Type, 3);
            string topic; int qos; ushort pid; byte[] data;
            Check("publish parses", MqttWire.ParsePublish(d0, out topic, out qos, out pid, out data));
            Eq("publish topic", topic, "esp32-abc/event");
            Eq("publish qos0", qos, 0);
            Eq("publish payload", Encoding.UTF8.GetString(data), "{\"a\":1}");

            // QoS1 PUBLISH carries a packet id.
            byte[] pub1 = MqttWire.EncodePublish("d/e", Encoding.UTF8.GetBytes("x"), 1, false, 7);
            var d1 = MqttWire.Decode(pub1, pub1.Length);
            MqttWire.ParsePublish(d1, out topic, out qos, out pid, out data);
            Eq("publish qos1 pid", pid, (ushort)7);
            Eq("publish qos1 payload", Encoding.UTF8.GetString(data), "x");

            // SUBACK.
            var suback = MqttWire.Decode(new byte[] { 0x90, 0x03, 0x00, 0x01, 0x01 }, 5);
            ushort sid; int[] granted;
            Check("suback parses", MqttWire.ParseSuback(suback, out sid, out granted));
            Eq("suback id", sid, (ushort)1);
            Eq("suback granted", granted.Length, 1);
            Eq("suback granted[0]", granted[0], 1);
        }

        // ------------------------------------------------------------------

        static void TestTcpFraming()
        {
            Suite("tcp");

            long clock = 5000;
            using (var store = new Store(delegate { return clock; }))
            {
                var reg = new SessionRegistry(store, delegate { return clock; });
                var s = new TcpSession(reg, "test");

                // A hello split across two reads.
                string hello = "{\"v\":1,\"type\":\"hello\",\"dev\":\"esp32-t\",\"boot\":2,\"uptime_ms\":1,\"dropped\":0}\n";
                byte[] hb = Encoding.ASCII.GetBytes(hello);
                byte[] first = new byte[20];
                Array.Copy(hb, first, 20);
                List<string> cmds = s.Feed(first, first.Length);
                Check("partial line yields no command", cmds.Count == 0);
                byte[] rest = new byte[hb.Length - 20];
                Array.Copy(hb, 20, rest, 0, rest.Length);
                cmds = s.Feed(rest, rest.Length);
                Check("completed hello yields B", cmds.Count == 1 && cmds[0] == "B 0");

                // An event yields an A.
                string ev = "E{\"v\":1,\"dev\":\"esp32-t\",\"boot\":2,\"seq\":0,\"t\":10,\"kind\":\"boot\",\"st\":\"INIT\",\"obs\":\"WARMUP\"}\n";
                cmds = s.Feed(Encoding.ASCII.GetBytes(ev), ev.Length);
                Check("event yields A 0", cmds.Count == 1 && cmds[0] == "A 0");

                // Duplicate event: no command.
                cmds = s.Feed(Encoding.ASCII.GetBytes(ev), ev.Length);
                Check("duplicate event yields nothing", cmds.Count == 0);

                // Snapshot on S prefix.
                string snap = "S" + TelemJson + "\n";
                cmds = s.Feed(Encoding.ASCII.GetBytes(snap), snap.Length);
                Check("snapshot accepted", s.Snapshots == 1 && cmds.Count == 0);

                // backfill_end after a hello is accepted.
                string bf = "{\"type\":\"backfill_end\",\"sent\":1}\n";
                cmds = s.Feed(Encoding.ASCII.GetBytes(bf), bf.Length);
                Check("backfill_end not orphaned after hello", s.Orphans == 0);

                // A fresh session without a hello: backfill_end is an orphan.
                var s2 = new TcpSession(reg, "test2");
                cmds = s2.Feed(Encoding.ASCII.GetBytes(bf), bf.Length);
                Check("backfill_end without hello is orphan", s2.Orphans == 1);

                // Garbage longer than the buffer is dropped, then resynced.  The
                // first newline after the overflow ends the junk line, exactly as
                // the Python server does; the next line is processed normally.
                var s3 = new TcpSession(reg, "test3");
                byte[] junk = new byte[TcpSession.MaxBuffer + 10];
                for (int i = 0; i < junk.Length; i++) junk[i] = (byte)'x';
                s3.Feed(junk, junk.Length);
                Check("oversized junk counted", s3.TooLong >= 1);
                byte[] newline = { (byte)'\n' };
                s3.Feed(newline, 1);
                string good = "{\"v\":1,\"type\":\"hello\",\"dev\":\"esp32-t\",\"boot\":3,\"uptime_ms\":1,\"dropped\":0}\n";
                cmds = s3.Feed(Encoding.ASCII.GetBytes(good), good.Length);
                Check("resynced after junk", cmds.Count == 1 && cmds[0] == "B 0");

                // A single over-long line is bad, not buffered forever.
                var s4 = new TcpSession(reg, "test4");
                string longLine = new string('y', TcpSession.MaxLine + 10) + "\n";
                s4.Feed(Encoding.ASCII.GetBytes(longLine), longLine.Length);
                Check("over-long line is bad", s4.Bad == 1 && s4.TooLong == 1);
            }
        }

        // ------------------------------------------------------------------
        // camera: GET /snapshot (one JPEG per request; see CameraClient)
        // ------------------------------------------------------------------

        static void TestCamera()
        {
            Suite("camera");

            Eq("bare host + port", CameraClient.BuildBaseUrl("192.168.1.236", 80),
               "http://192.168.1.236:80");
            Eq("scheme stripped", CameraClient.BuildBaseUrl("http://esp32.local", 8080),
               "http://esp32.local:8080");
            Eq("full url loses its path",
               CameraClient.BuildBaseUrl("http://192.168.1.5:8080/whatever", 80),
               "http://192.168.1.5:8080");
            Eq("host:port kept", CameraClient.BuildBaseUrl("192.168.1.5:81", 80),
               "http://192.168.1.5:81");
            Eq("surrounding spaces trimmed", CameraClient.BuildBaseUrl("  10.0.0.2  ", 80),
               "http://10.0.0.2:80");
            Check("null host", CameraClient.BuildBaseUrl(null, 80) == null);
            Check("blank host", CameraClient.BuildBaseUrl("   ", 80) == null);
            Check("scheme only", CameraClient.BuildBaseUrl("http://", 80) == null);

            // The first two bytes are what makes a payload a JPEG; the rest is
            // enough header for Image.FromStream to recognise it, which the app
            // does (Core does not reference System.Drawing).
            byte[] jpeg = { 0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x4A, 0x46, 0x49, 0x46, 0xFF, 0xD9 };
            string err, type;

            using (var srv = new OneShotHttp("200 OK", "image/jpeg", jpeg, 0))
            {
                var c = new CameraClient(CameraClient.BuildBaseUrl("127.0.0.1", srv.Port));
                byte[] got = c.Snapshot(3000, out err, out type);
                Check("snapshot returns the body", got != null && got.Length == jpeg.Length);
                Check("snapshot keeps the magic", got != null &&
                      got[0] == 0xFF && got[1] == 0xD8 && got[got.Length - 1] == 0xD9);
                Eq("snapshot content type", type, "image/jpeg");
                Check("snapshot has no error", err == null);
            }

            // An error page must not be shown as a frame.
            using (var srv = new OneShotHttp("200 OK", "text/html",
                       Encoding.ASCII.GetBytes("<html>nope</html>"), 0))
            {
                var c = new CameraClient(CameraClient.BuildBaseUrl("127.0.0.1", srv.Port));
                byte[] got = c.Snapshot(3000, out err, out type);
                Check("html is rejected", got == null);
                Check("html error names the type (" + err + ")",
                      err != null && err.Contains("text/html"));
                Eq("html content type kept", type, "text/html");
            }

            // 404 is the device's "no frame yet"; report the status, not a timeout.
            using (var srv = new OneShotHttp("404 Not Found", "text/plain",
                       Encoding.ASCII.GetBytes("no frame yet"), 0))
            {
                var c = new CameraClient(CameraClient.BuildBaseUrl("127.0.0.1", srv.Port));
                byte[] got = c.Snapshot(3000, out err, out type);
                Check("404 is rejected", got == null);
                Check("404 names the status (" + err + ")", err != null && err.Contains("404"));
            }

            // A server that accepts but never answers must time out, not hang.
            using (var srv = new OneShotHttp("200 OK", "image/jpeg", jpeg, 1500))
            {
                var c = new CameraClient(CameraClient.BuildBaseUrl("127.0.0.1", srv.Port));
                var sw = System.Diagnostics.Stopwatch.StartNew();
                byte[] got = c.Snapshot(150, out err, out type);
                sw.Stop();
                Check("slow server is rejected", got == null);
                Check("slow server names the timeout (" + err + ")",
                      err != null && err.Contains("timeout"));
                Check("timeout returns promptly (" + sw.ElapsedMilliseconds + " ms)",
                      sw.ElapsedMilliseconds < 1500);
            }

            // Nothing listening: an ordinary connect failure.
            int dead = FreePort();
            {
                var c = new CameraClient(CameraClient.BuildBaseUrl("127.0.0.1", dead));
                byte[] got = c.Snapshot(500, out err, out type);
                Check("closed port is rejected", got == null);
                Check("closed port has an error (" + err + ")", !string.IsNullOrEmpty(err));
            }
        }

        static void TestOverlay()
        {
            Suite("overlay");

            // One /frame response: a 360-byte block, then the JPEG, exactly as
            // http_api's frame_get() concatenates them.
            byte[] jpeg = { 0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x4A, 0x46, 0x49, 0x46, 0xFF, 0xD9 };
            byte[] header = OverlayHeader();
            var packet = new byte[header.Length + jpeg.Length];
            Buffer.BlockCopy(header, 0, packet, 0, header.Length);
            Buffer.BlockCopy(jpeg, 0, packet, header.Length, jpeg.Length);

            string err, type;
            OverlayData ov;
            bool missing;
            byte[] got;

            using (var srv = new OneShotHttp("200 OK", "application/octet-stream", packet, 0))
            {
                var c = new CameraClient(CameraClient.BuildBaseUrl("127.0.0.1", srv.Port));
                got = c.Frame(3000, out ov, out err, out type, out missing);
                Check("frame returns the JPEG", got != null && got.Length == jpeg.Length);
                Check("frame keeps the JPEG magic", got != null &&
                      got[0] == 0xFF && got[1] == 0xD8 && got[got.Length - 1] == 0xD9);
                Check("frame has no error", err == null);
                Check("frame is not an endpoint miss", !missing);
                Check("overlay parsed", ov != null);
                if (ov != null)
                {
                    Eq("overlay frame", ov.Frame, 12345);
                    Eq("overlay uptime", ov.UpMs, 67890);
                    Eq("overlay size", ov.Width + "x" + ov.Height, "640x480");
                    Check("all four flags", ov.HasFace && ov.HasEyes && ov.HasLandmarks && ov.HasPose);
                    Eq("face box", string.Join(",", ov.Face), "100,120,300,360");
                    Eq("keypoint 0", ov.Keypoints[0] + "," + ov.Keypoints[1], "160,200");
                    Eq("eye left box", string.Join(",", ov.EyeLeft), "150,220,190,250");
                    Eq("closed left", ov.ClosedLeft, 0.125);
                    Eq("closed right unknown", ov.ClosedRight, -1.0);
                    Eq("pitch", ov.PitchDeg, 4.2);
                    Eq("yaw", ov.YawDeg, -1.7);
                    Eq("landmark count", ov.Landmarks.Length, 136);
                    Eq("landmark age", ov.LandmarkAgeMs, 340);
                    Eq("axis origin", ov.Axis[0] + "," + ov.Axis[1], "320,240");
                }
            }

            // A block that is not ours must be refused rather than drawn.
            byte[] bad = OverlayHeader();
            bad[0] = 0;
            bad[1] = 0;
            Check("bad magic rejected", OverlayData.Parse(bad, 0, OverlayData.BytesOnWire) == null);
            bad = OverlayHeader();
            bad[2] = 99;
            Check("bad version rejected", OverlayData.Parse(bad, 0, OverlayData.BytesOnWire) == null);
            Check("short header rejected", OverlayData.Parse(new byte[10], 0, 10) == null);
            bad = OverlayHeader();
            bad[12] = 0;
            bad[13] = 0;
            Check("zero width rejected", OverlayData.Parse(bad, 0, OverlayData.BytesOnWire) == null);

            // No face: the frame is still valid, there is just nothing to draw.
            byte[] blank = OverlayHeader();
            for (int i = 16; i < OverlayData.BytesOnWire; i++) blank[i] = 0;
            blank[3] = 0;
            blank[82] = 0xFF;
            blank[83] = 0xFF;
            blank[86] = 0;
            blank[87] = 255;
            OverlayData empty = OverlayData.Parse(blank, 0, OverlayData.BytesOnWire);
            Check("empty overlay parses", empty != null);
            if (empty != null)
            {
                Check("empty overlay has no face or pose",
                      !empty.HasFace && !empty.HasEyes && !empty.HasLandmarks && !empty.HasPose);
                Eq("empty landmark age", empty.LandmarkAgeMs, -1);
            }

            // 404 is how old firmware (and "no frame yet") answers; the caller
            // must be able to tell that from a timeout.
            using (var srv = new OneShotHttp("404 Not Found", "text/plain",
                       Encoding.ASCII.GetBytes("no frame yet"), 0))
            {
                var c = new CameraClient(CameraClient.BuildBaseUrl("127.0.0.1", srv.Port));
                got = c.Frame(3000, out ov, out err, out type, out missing);
                Check("404 frame is rejected", got == null);
                Check("404 frame is an endpoint miss", missing);
                Check("404 frame names the status (" + err + ")", err != null && err.Contains("404"));
            }

            // The picture box letterboxes; the overlay has to land in the same
            // rectangle the image does.
            float s, x, y;
            PreviewGeometry.Fit(640, 480, 1000, 1000, out s, out x, out y);
            Eq("wide box scale", s, 1.5625);
            Eq("wide box x", x, 0.0);
            Eq("wide box y", y, 125.0);
            PreviewGeometry.Fit(640, 480, 320, 480, out s, out x, out y);
            Eq("narrow box scale", s, 0.5);
            Eq("narrow box x", x, 0.0);
            Eq("narrow box y", y, 120.0);
            PreviewGeometry.Fit(0, 480, 320, 480, out s, out x, out y);
            Eq("degenerate fit scale", s, 0.0);
        }

        static void TestAvi()
        {
            Suite("jpeg/avi");

            byte[] jpeg = FakeJpeg(640, 480);
            int w, h;
            Check("jpeg SOF parsed", JpegInfo.TrySize(jpeg, out w, out h));
            Eq("jpeg width", w, 640);
            Eq("jpeg height", h, 480);
            Check("not a jpeg rejected", !JpegInfo.TrySize(new byte[] { 0, 1, 2 }, out w, out h));
            Check("truncated jpeg rejected", !JpegInfo.TrySize(
                new byte[] { 0xFF, 0xD8, 0xFF, 0xC0, 0, 0x0B, 8 }, out w, out h));

            string path = Path.Combine(Path.GetTempPath(),
                "drowsy-avi-" + Guid.NewGuid().ToString("N") + ".avi");
            try
            {
                using (var avi = new MjpegAviWriter(path))
                {
                    Check("first frame accepted", avi.AddFrame(jpeg, 0));
                    Check("second frame accepted", avi.AddFrame(jpeg, 300));
                    Eq("writer frame count", avi.Frames, 2);
                    Eq("writer width", avi.Width, 640);
                    Eq("writer height", avi.Height, 480);
                    Check("odd-sized frame rejected", !avi.AddFrame(
                        new byte[] { 0xFF, 0xD8, 0xFF, 0xD9 }, 600));
                }

                byte[] data = File.ReadAllBytes(path);
                Check("avi has RIFF header", data.Length > 12 &&
                      Encoding.ASCII.GetString(data, 0, 4) == "RIFF" &&
                      Encoding.ASCII.GetString(data, 8, 4) == "AVI ");
                Check("avi RIFF size matches file",
                      BitConverter.ToUInt32(data, 4) + 8 == data.Length);
                Check("avi has MJPG stream", IndexOf(data, "MJPG") >= 0);
                Check("avi has two data chunks", CountOf(data, "00dc") >= 2);
                Check("avi has an index", IndexOf(data, "idx1") >= 0);
                Eq("avi total frame count", BitConverter.ToUInt32(data, 48), 2u);
            }
            finally
            {
                try { File.Delete(path); } catch (Exception) { }
            }
        }

        /// <summary>
        /// The subnet sweep that replaces "type the board's address". Only the
        /// pure parts are checked here: the address range and the document test.
        /// </summary>
        static void TestScan()
        {
            Suite("scan");

            List<string> c24 = DeviceScan.Candidates("192.168.1.31", 24);
            Eq("scan /24 host count", c24.Count, 254);
            Eq("scan /24 first host", c24[0], "192.168.1.1");
            Eq("scan /24 last host", c24[253], "192.168.1.254");
            Check("scan /24 skips network address", !c24.Contains("192.168.1.0"));
            Check("scan /24 skips broadcast address", !c24.Contains("192.168.1.255"));

            Eq("scan refuses a /16 sweep", DeviceScan.Candidates("10.0.0.5", 16).Count, 0);
            Eq("scan /30 host count", DeviceScan.Candidates("192.168.1.5", 30).Count, 2);
            Eq("scan /31 has no hosts", DeviceScan.Candidates("192.168.1.5", 31).Count, 0);
            Eq("scan rejects a bad address", DeviceScan.Candidates("not-an-ip", 24).Count, 0);

            Eq("prefix of /24 mask", DeviceScan.PrefixOf(IPAddress.Parse("255.255.255.0")), 24);
            Eq("prefix of /22 mask", DeviceScan.PrefixOf(IPAddress.Parse("255.255.252.0")), 22);
            Eq("prefix of a null mask", DeviceScan.PrefixOf(null), 24);

            Check("status document accepted", DeviceScan.LooksLikeStatus(
                "{\"level\":\"AWAKE\",\"obs\":\"OBSERVABLE\",\"perclos\":0.010,\"fps\":6.31}"));
            Check("router login page rejected",
                  !DeviceScan.LooksLikeStatus("<html><body>Sign in</body></html>"));
            Check("event document rejected",
                  !DeviceScan.LooksLikeStatus("{\"v\":1,\"type\":\"backfill_end\",\"sent\":3}"));
            Check("empty body rejected", !DeviceScan.LooksLikeStatus(""));
            Check("null body rejected", !DeviceScan.LooksLikeStatus(null));
        }

        static byte[] FakeJpeg(int width, int height)
        {
            return new byte[]
            {
                0xFF, 0xD8, 0xFF, 0xC0, 0x00, 0x0B, 0x08,
                (byte)(height >> 8), (byte)height,
                (byte)(width >> 8), (byte)width,
                0x01, 0x01, 0x11, 0x00,
                0xFF, 0xD9
            };
        }

        static int IndexOf(byte[] data, string text)
        {
            byte[] needle = Encoding.ASCII.GetBytes(text);
            for (int i = 0; i + needle.Length <= data.Length; i++)
            {
                bool match = true;
                for (int j = 0; j < needle.Length; j++)
                {
                    if (data[i + j] != needle[j]) { match = false; break; }
                }
                if (match) return i;
            }
            return -1;
        }

        static int CountOf(byte[] data, string text)
        {
            int count = 0;
            int at = 0;
            byte[] needle = Encoding.ASCII.GetBytes(text);
            while (at + needle.Length <= data.Length)
            {
                bool match = true;
                for (int j = 0; j < needle.Length; j++)
                {
                    if (data[at + j] != needle[j]) { match = false; break; }
                }
                if (match) { count++; at += needle.Length; }
                else at++;
            }
            return count;
        }

        /// <summary>Hand-packed block with the same offsets as the firmware header.</summary>
        static byte[] OverlayHeader()
        {
            var b = new byte[OverlayData.BytesOnWire];
            W16(b, 0, OverlayData.Magic);
            b[2] = OverlayData.Version;
            b[3] = (byte)(OverlayData.FlagFace | OverlayData.FlagEyes |
                          OverlayData.FlagLm68 | OverlayData.FlagPose);
            W32(b, 4, 12345);
            W32(b, 8, 67890);
            W16(b, 12, 640);
            W16(b, 14, 480);
            W16(b, 16, 100); W16(b, 18, 120); W16(b, 20, 300); W16(b, 22, 360);
            W16(b, 24, 160); W16(b, 26, 200);
            W16(b, 44, 150); W16(b, 46, 220); W16(b, 48, 190); W16(b, 50, 250);
            W16(b, 52, 350); W16(b, 54, 220); W16(b, 56, 390); W16(b, 58, 250);
            W16(b, 60, 320); W16(b, 62, 240);
            W16(b, 64, 360); W16(b, 66, 240);
            W16(b, 68, 320); W16(b, 70, 280);
            W16(b, 72, 330); W16(b, 74, 235);
            W16(b, 76, 42);
            W16(b, 78, -17);
            W16(b, 80, 3);
            W16(b, 82, 125);
            W16(b, 84, -1);
            b[86] = 68;
            b[87] = 17;
            for (int i = 0; i < 136; i++) W16(b, 88 + 2 * i, 100 + i);
            return b;
        }

        static void W16(byte[] b, int o, int v)
        {
            b[o] = (byte)v;
            b[o + 1] = (byte)(v >> 8);
        }

        static void W32(byte[] b, int o, uint v)
        {
            b[o] = (byte)v;
            b[o + 1] = (byte)(v >> 8);
            b[o + 2] = (byte)(v >> 16);
            b[o + 3] = (byte)(v >> 24);
        }

        /// <summary>Port that was free a moment ago, for a connect-refused test.</summary>
        static int FreePort()
        {
            var l = new TcpListener(IPAddress.Loopback, 0);
            l.Start();
            int p = ((IPEndPoint)l.LocalEndpoint).Port;
            l.Stop();
            return p;
        }

        /// <summary>
        /// Minimal one-request HTTP/1.1 server on a loopback port.  Used instead
        /// of HttpListener, which needs a URL reservation (admin) on Windows.
        /// </summary>
        sealed class OneShotHttp : IDisposable
        {
            readonly TcpListener _listener;
            readonly Thread _thread;
            public int Port { get; private set; }

            public OneShotHttp(string statusLine, string contentType, byte[] body, int delayMs)
            {
                _listener = new TcpListener(IPAddress.Loopback, 0);
                _listener.Start();
                Port = ((IPEndPoint)_listener.LocalEndpoint).Port;
                _thread = new Thread(delegate()
                {
                    try
                    {
                        using (TcpClient c = _listener.AcceptTcpClient())
                        using (NetworkStream s = c.GetStream())
                        {
                            var buf = new byte[4096];
                            var sb = new StringBuilder();
                            while (sb.ToString().IndexOf("\r\n\r\n", StringComparison.Ordinal) < 0)
                            {
                                int n = s.Read(buf, 0, buf.Length);
                                if (n <= 0) break;
                                sb.Append(Encoding.ASCII.GetString(buf, 0, n));
                            }
                            if (delayMs > 0) Thread.Sleep(delayMs);
                            string head = "HTTP/1.1 " + statusLine + "\r\n" +
                                          "Content-Type: " + contentType + "\r\n" +
                                          "Content-Length: " + body.Length + "\r\n" +
                                          "Connection: close\r\n\r\n";
                            byte[] hb = Encoding.ASCII.GetBytes(head);
                            s.Write(hb, 0, hb.Length);
                            if (body.Length > 0) s.Write(body, 0, body.Length);
                            s.Flush();
                        }
                    }
                    catch (Exception)
                    {
                        // the client timed out or closed; nothing to assert here
                    }
                    finally
                    {
                        try { _listener.Stop(); } catch (Exception) { }
                    }
                });
                _thread.IsBackground = true;
                _thread.Start();
            }

            public void Dispose()
            {
                try { _listener.Stop(); } catch (Exception) { }
                _thread.Join(3000);
            }
        }
    }
}
