using System;
using System.Collections.Generic;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Threading;

namespace Drowsy.SelfTest
{
    /// <summary>
    /// End-to-end check of architecture B *without the board and without WiFi*:
    /// the app's own ingest binds UDP and TCP on loopback, a synthetic device
    /// sends the exact payloads the firmware produces, and the test reads the
    /// bytes the server writes back plus the rows in SQLite.
    ///
    /// MQTT is disabled here on purpose: this verifies the two channels that
    /// have no broker in the middle.  The MQTT codec has its own host tests
    /// (<c>desktop/tests</c>); a broker test is a separate, later step.
    ///
    /// Ports are deliberately 15000/15001, not 5000/5001, so this can run
    /// beside the real service without a collision.
    /// </summary>
    internal static class Program
    {
        const int UdpPort = 15000;
        const int TcpPort = 15001;
        const string Dev = "esp32-selftest";

        static int _checks;
        static int _failures;

        static void Check(string name, bool ok)
        {
            _checks++;
            if (!ok)
            {
                _failures++;
                Console.WriteLine("  FAIL " + name);
            }
            else
            {
                Console.WriteLine("  ok   " + name);
            }
        }

        static void Eq(string name, object actual, object expected)
        {
            Check(name + " (" + actual + " == " + expected + ")", Equals(Convert.ToString(actual), Convert.ToString(expected)));
        }

        static string TelemetryJson(long seq, double pcl)
        {
            return "{\"v\":1,\"dev\":\"" + Dev + "\",\"boot\":77,\"seq\":" + seq +
                   ",\"t\":" + (1000 + seq * 200) + ",\"st\":\"AWAKE\",\"obs\":\"OBSERVABLE\"" +
                   ",\"pcl\":" + pcl.ToString("0.###", System.Globalization.CultureInfo.InvariantCulture) +
                   ",\"cov\":1.0,\"iod\":52.0,\"pl\":0.02,\"pr\":0.03,\"mar\":0.18" +
                   ",\"yw\":0,\"yw60\":0,\"alm\":false,\"snd\":0,\"nod\":-4.2,\"yaw\":1.1}";
        }

        static string EventJson(long seq, string kind)
        {
            return "E{\"v\":1,\"dev\":\"" + Dev + "\",\"boot\":77,\"seq\":" + seq +
                   ",\"t\":" + (1000 + seq * 200) + ",\"kind\":\"" + kind +
                   "\",\"st\":\"AWAKE\",\"obs\":\"OBSERVABLE\",\"aux\":0}\n";
        }

        static int Main(string[] args)
        {
            if (args.Length > 0 && args[0] == "--mqtt")
            {
                string mqttHost = args.Length > 1 ? args[1] : "127.0.0.1";
                int mqttPort = args.Length > 2 ? int.Parse(args[2]) : 11883;
                return MqttBroker(mqttHost, mqttPort);
            }

            string db = Path.Combine(Path.GetTempPath(), "drowsy-selftest-" + Guid.NewGuid().ToString("N") + ".db");
            var cfg = new IngestConfig();
            cfg.UdpPort = UdpPort;
            cfg.TcpPort = TcpPort;
            cfg.UdpEnabled = true;
            cfg.TcpEnabled = true;
            cfg.MqttEnabled = false;
            cfg.DbPath = db;

            var svc = new IngestService(cfg);
            TcpClient tcp = null;
            try
            {
                svc.Start();
                Thread.Sleep(300); // let both sockets bind

                // ---- UDP ---------------------------------------------------
                Console.WriteLine("-- udp");
                using (var udp = new UdpClient())
                {
                    byte[] t0 = Encoding.UTF8.GetBytes(TelemetryJson(0, 0.05));
                    udp.Send(t0, t0.Length, new IPEndPoint(IPAddress.Loopback, UdpPort));
                    Check("device ip learned from UDP", WaitFor(delegate { return svc.DeviceIp == "127.0.0.1"; }, 2000));
                    Check("telemetry row stored", WaitFor(delegate { return svc.Store.Latest(Dev) != null; }, 2000));
                    var latest = svc.Store.Latest(Dev);
                    Eq("latest seq", latest["seq"], 0L);
                    Eq("latest source", latest["source"], "udp");
                }

                // ---- TCP: hello / B, event / A, rate limit, backfill ---------
                Console.WriteLine("-- tcp");
                tcp = new TcpClient();
                tcp.ReceiveTimeout = 4000;
                tcp.Connect(IPAddress.Loopback, TcpPort);
                NetworkStream ns = tcp.GetStream();

                WriteLine(ns, "{\"v\":1,\"type\":\"hello\",\"dev\":\"" + Dev +
                              "\",\"boot\":77,\"uptime_ms\":1000,\"dropped\":0}\n");
                Eq("hello answered B 0", ReadLine(ns), "B 0");

                WriteLine(ns, EventJson(0, "boot"));
                Eq("event 0 acked A 0", ReadLine(ns), "A 0");

                WriteLine(ns, EventJson(1, "alarm_on"));
                Check("event 1 stored", WaitFor(delegate { return svc.Store.EventCount(Dev, 77) == 2; }, 2000));

                // Inside the 1 s ack interval, event 1 is stored but not acked;
                // backfill_end must force the ack the rate limit held back.
                WriteLine(ns, "{\"v\":1,\"type\":\"backfill_end\",\"sent\":2}\n");
                Eq("backfill_end forces A 1", ReadLine(ns), "A 1");

                // Duplicate event is ignored, not double stored.
                WriteLine(ns, EventJson(1, "alarm_on"));
                Thread.Sleep(200);
                Eq("duplicate not stored twice", svc.Store.EventCount(Dev, 77), 2L);

                // ---- counters ----------------------------------------------
                Console.WriteLine("-- counters");
                var h = svc.Health();
                // Raw wire counter: event 0, event 1 and the duplicate event 1.
                Eq("tcp events seen", h["tcp_events"], 3L);
                Eq("events new", h["events_new"], 2L);
                Eq("events duplicate", h["events_duplicate"], 1L);
                Eq("tcp snapshots zero", h["tcp_snapshots"], 0L);
                Eq("udp stored >= 1", Convert.ToInt64(h["udp_stored"]) >= 1, true);
                Eq("device ip", h["device_ip"], "127.0.0.1");

                // ---- SQLite summary ----------------------------------------
                Console.WriteLine("-- sqlite");
                var loss = svc.Store.EventLoss(Dev, 77);
                Eq("event loss high water", loss["high_water"], 1L);
                Eq("event loss missing", loss["missing"], 0L);
                var sessions = svc.Store.Sessions(10);
                Eq("one session", sessions.Count, 1);
                Eq("session tcp_connected", sessions[0]["tcp_connected"], 1L);

                // ---- stop with a live connection ---------------------------
                // Regression: Stop used to dispose the Store while the TCP worker
                // was still in Serve(); SetTcpConnected then hit a closed SQLite
                // handle on a thread-pool thread and killed the process.
                Console.WriteLine("-- stop");
                svc.Dispose();
                tcp.ReceiveTimeout = 2000;
                bool closed = false;
                try
                {
                    closed = tcp.GetStream().Read(new byte[1], 0, 1) <= 0;
                }
                catch (IOException) { closed = true; }
                catch (Exception) { }
                Check("stop closes the live TCP client", closed);
                Check("stop with a live TCP client survived", true);
                tcp.Close();
                tcp = null;

                using (var svc2 = new IngestService(cfg))
                {
                    svc2.Start();
                    Check("restart binds the same UDP/TCP ports", true);
                }
            }
            catch (Exception e)
            {
                Console.WriteLine("ABORTED: " + e);
                _failures++;
            }
            finally
            {
                if (tcp != null) { try { tcp.Close(); } catch (Exception) { } }
                svc.Dispose();
                TryDelete(db);
                TryDelete(db + "-wal");
                TryDelete(db + "-shm");
            }

            Console.WriteLine();
            Console.WriteLine(_checks + " checks, " + _failures + " failures");
            return _failures == 0 ? 0 : 1;
        }

        // ------------------------------------------------------------------
        // real broker mode:  Drowsy.SelfTest.exe --mqtt <host> <port>
        // ------------------------------------------------------------------

        /// <summary>
        /// The app's MQTT subscriber against a real broker, with a publisher
        /// built from the same wire encoders (the device is not present). A
        /// broker is started by <c>desktop\broker-test.ps1</c>; this mode only
        /// speaks to an already-listening host:port.
        /// </summary>
        static int MqttBroker(string host, int port)
        {
            string db = Path.Combine(Path.GetTempPath(), "drowsy-mqtt-" + Guid.NewGuid().ToString("N") + ".db");
            var cfg = new IngestConfig();
            cfg.UdpEnabled = false;
            cfg.TcpEnabled = false;
            cfg.MqttEnabled = true;
            cfg.MqttHost = host;
            cfg.MqttPort = port;
            cfg.MqttClientId = "drowsy-selftest-sub";
            cfg.DbPath = db;

            var svc = new IngestService(cfg);
            MqttPublisher pub = null;
            try
            {
                svc.Start();
                Check("subscriber connected", WaitFor(delegate { return svc.MqttConnected; }, 5000));
                if (!svc.MqttConnected)
                {
                    return Done();
                }
                Thread.Sleep(300); // SUBSCRIBE is sent just before Connected

                pub = new MqttPublisher(host, port, "drowsy-selftest-pub");
                Check("publisher connected", pub.Connect());

                // Telemetry first, so the session exists for the will update.
                pub.Publish(Dev + "/telemetry", Encoding.UTF8.GetBytes(TelemetryJson(0, 0.05)), 0, 1);
                Check("telemetry stored from mqtt",
                      WaitFor(delegate { return svc.Store.Latest(Dev) != null; }, 3000));
                var latest = svc.Store.Latest(Dev);
                if (latest != null)
                {
                    Eq("latest source", latest["source"], "mqtt");
                }

                // QoS1 event, then the same event again: stored once.
                pub.Publish(Dev + "/event", Encoding.UTF8.GetBytes(EventBody(0, "boot")), 1, 2);
                Check("event stored from mqtt",
                      WaitFor(delegate { return svc.Store.EventCount(Dev, 77) == 1; }, 3000));
                pub.Publish(Dev + "/event", Encoding.UTF8.GetBytes(EventBody(0, "boot")), 1, 3);
                Check("duplicate counted",
                      WaitFor(delegate { return svc.Registry.Totals.EventsDuplicate == 1; }, 3000));
                Eq("duplicate not stored twice", svc.Store.EventCount(Dev, 77), 1L);

                // Last will on <dev>/status is an offline record, not an event.
                pub.Publish(Dev + "/status", Encoding.UTF8.GetBytes(
                    "{\"v\":1,\"dev\":\"" + Dev + "\",\"boot\":77,\"kind\":\"offline\",\"reason\":\"link_lost\"}"), 1, 4);
                Check("offline stored", WaitFor(delegate { return svc.MqttOffline == 1; }, 3000));
                var sessions = svc.Store.Sessions(10);
                Eq("one session", sessions.Count, 1);
                if (sessions.Count == 1)
                {
                    Eq("offline_reason", sessions[0]["offline_reason"], "link_lost");
                }

                // A bad payload on a valid topic is rejected, not stored.
                pub.Publish(Dev + "/telemetry", Encoding.UTF8.GetBytes("{bad"), 0, 5);
                Check("bad payload rejected", WaitFor(delegate { return svc.MqttRejected == 1; }, 3000));

                var h = svc.Health();
                Eq("mqtt received", h["mqtt_received"], 5L);
                Eq("mqtt connected", h["mqtt_connected"], true);
                if (_failures > 0)
                {
                    foreach (string line in AppLog.Recent(20))
                    {
                        Console.WriteLine("  log: " + line);
                    }
                }
            }
            catch (Exception e)
            {
                Console.WriteLine("ABORTED: " + e);
                _failures++;
            }
            finally
            {
                if (pub != null) { try { pub.Dispose(); } catch (Exception) { } }
                svc.Dispose();
                TryDelete(db);
                TryDelete(db + "-wal");
                TryDelete(db + "-shm");
            }

            return Done();
        }

        static int Done()
        {
            Console.WriteLine();
            Console.WriteLine(_checks + " checks, " + _failures + " failures");
            return _failures == 0 ? 0 : 1;
        }

        /// <summary>EventJson without the TCP <c>E</c> prefix and newline.</summary>
        static string EventBody(long seq, string kind)
        {
            return EventJson(seq, kind).TrimStart('E').TrimEnd('\n');
        }

        /// <summary>A test-only QoS0/1 publisher over MqttWire (the app never publishes).</summary>
        sealed class MqttPublisher : IDisposable
        {
            readonly System.Net.Sockets.TcpClient _client;
            readonly System.Net.Sockets.NetworkStream _ns;
            readonly string _clientId;

            public MqttPublisher(string host, int port, string clientId)
            {
                _client = new System.Net.Sockets.TcpClient();
                _client.ReceiveTimeout = 4000;
                _client.Connect(host, port);
                _ns = _client.GetStream();
                _clientId = clientId;
            }

            public bool Connect()
            {
                Write(MqttWire.EncodeConnect(_clientId, 30, true));
                byte[] ack = new byte[4];
                if (!ReadExact(ack, 4)) return false;
                return ack[0] == 0x20 && ack[1] == 0x02 && ack[3] == 0x00;
            }

            public void Publish(string topic, byte[] payload, int qos, ushort id)
            {
                Write(MqttWire.EncodePublish(topic, payload, qos, false, id));
                if (qos > 0)
                {
                    byte[] ack = new byte[4];
                    if (!ReadExact(ack, 4) || ack[0] != 0x40 || ack[1] != 0x02 ||
                        ack[2] != (byte)(id >> 8) || ack[3] != (byte)(id & 0xFF))
                    {
                        throw new IOException("publish " + topic + ": no PUBACK for id " + id);
                    }
                }
            }

            public void Dispose()
            {
                try { Write(MqttWire.EncodeDisconnect()); }
                catch (Exception) { }
                _client.Close();
            }

            void Write(byte[] b) { _ns.Write(b, 0, b.Length); }

            bool ReadExact(byte[] b, int n)
            {
                int off = 0;
                while (off < n)
                {
                    int r = _ns.Read(b, off, n - off);
                    if (r <= 0) return false;
                    off += r;
                }
                return true;
            }
        }

        static void WriteLine(NetworkStream ns, string line)
        {
            byte[] b = Encoding.UTF8.GetBytes(line);
            ns.Write(b, 0, b.Length);
        }

        static string ReadLine(NetworkStream ns)
        {
            var sb = new StringBuilder();
            var one = new byte[1];
            try
            {
                while (true)
                {
                    int n = ns.Read(one, 0, 1);
                    if (n <= 0) return null;
                    if (one[0] == (byte)'\n') break;
                    sb.Append((char)one[0]);
                }
            }
            catch (IOException)
            {
                return null;
            }
            return sb.ToString().TrimEnd('\r');
        }

        static bool WaitFor(Func<bool> cond, int timeoutMs)
        {
            int waited = 0;
            while (waited < timeoutMs)
            {
                if (cond()) return true;
                Thread.Sleep(50);
                waited += 50;
            }
            return cond();
        }

        static void TryDelete(string path)
        {
            try { if (File.Exists(path)) File.Delete(path); }
            catch (Exception) { }
        }
    }
}