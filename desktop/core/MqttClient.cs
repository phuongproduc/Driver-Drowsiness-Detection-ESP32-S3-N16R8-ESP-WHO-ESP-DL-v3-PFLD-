using System;
using System.Collections.Generic;
using System.IO;
using System.Net.Sockets;
using System.Threading;

namespace Drowsy
{
    /// <summary>
    /// A minimal MQTT 3.1.1 *subscriber* on a background thread.
    ///
    /// It connects, subscribes, dispatches PUBLISH messages, acknowledges QoS1
    /// publishes, keeps the session alive with PINGREQ, and reconnects with a
    /// backoff.  It is deliberately not a general MQTT library: the device is
    /// the only publisher and this app never publishes.
    /// </summary>
    public sealed class MqttClient : IDisposable
    {
        public event Action<string, byte[], int> Message;   // topic, payload, qos
        public event Action<bool, string> StateChanged;     // connected, info

        readonly string _host;
        readonly int _port;
        readonly string _clientId;
        readonly string[] _filters;
        readonly int _qos;
        readonly ushort _keepalive;
        readonly string _user;
        readonly string _pass;

        Thread _thread;
        volatile bool _running;
        TcpClient _client;
        ushort _packetId;
        long _received;
        string _lastError;

        public bool Connected { get; private set; }
        public long Received { get { return Interlocked.Read(ref _received); } }
        public string LastError { get { return _lastError; } }

        public MqttClient(string host, int port, string clientId, string[] filters, int qos = 1,
                          ushort keepalive = 30, string user = null, string pass = null)
        {
            _host = host;
            _port = port;
            _clientId = clientId;
            _filters = filters;
            _qos = qos;
            _keepalive = keepalive;
            _user = user;
            _pass = pass;
        }

        public void Start()
        {
            if (_thread != null)
            {
                return;
            }
            _running = true;
            _thread = new Thread(Loop);
            _thread.IsBackground = true;
            _thread.Name = "mqtt-subscriber";
            _thread.Start();
        }

        public void Stop()
        {
            _running = false;
            try
            {
                if (_client != null)
                {
                    _client.Close();
                }
            }
            catch (Exception)
            {
            }
            if (_thread != null)
            {
                _thread.Join(3000);
                _thread = null;
            }
            SetConnected(false, "stopped");
        }

        public void Dispose() { Stop(); }

        void SetConnected(bool value, string info)
        {
            Connected = value;
            Action<bool, string> h = StateChanged;
            if (h != null)
            {
                try { h(value, info); }
                catch (Exception) { }
            }
        }

        void Loop()
        {
            int backoffMs = 2000;
            while (_running)
            {
                try
                {
                    if (RunOnce())
                    {
                        backoffMs = 2000;
                    }
                }
                catch (Exception e)
                {
                    _lastError = e.Message;
                    AppLog.Line("mqtt: " + e.Message);
                }
                finally
                {
                    SetConnected(false, "disconnected");
                    Close();
                }
                if (!_running)
                {
                    break;
                }
                // Backoff, but wake early when stopping.
                for (int slept = 0; slept < backoffMs && _running; slept += 200)
                {
                    Thread.Sleep(200);
                }
                backoffMs = Math.Min(backoffMs * 2, 30000);
            }
        }

        /// <summary>One connected session. Returns true when the session ran and ended normally.</summary>
        bool RunOnce()
        {
            var client = new TcpClient();
            client.NoDelay = true;
            if (!Connect(client, _host, _port, 5000))
            {
                throw new IOException("connect to " + _host + ":" + _port + " timed out");
            }
            _client = client;
            NetworkStream ns = client.GetStream();
            client.ReceiveTimeout = 1000;

            Send(ns, MqttWire.EncodeConnect(_clientId, _keepalive, true, _user, _pass));

            var rx = new byte[8192];
            int len = 0;

            // Wait for CONNACK.
            MqttPacket connack = ReadPacket(ns, rx, ref len, 5000);
            if (connack == null)
            {
                throw new IOException("no CONNACK");
            }
            bool sessionPresent;
            int rc;
            if (!MqttWire.ParseConnack(connack, out sessionPresent, out rc))
            {
                throw new IOException("unexpected packet " + connack.Type + " before CONNACK");
            }
            if (rc != 0)
            {
                throw new IOException("broker refused connection, return code " + rc);
            }

            _packetId = 1;
            Send(ns, MqttWire.EncodeSubscribe(_packetId, _filters, _qos));
            AppLog.Line("mqtt: connected to " + _host + ":" + _port + " as " + _clientId);
            SetConnected(true, "connected");
            long lastSend = Environment.TickCount;
            long pingInterval = Math.Max(5, _keepalive / 2) * 1000L;

            while (_running)
            {
                int n = ReadSome(ns, rx, ref len);
                if (n == 0)
                {
                    AppLog.Line("mqtt: broker closed the connection");
                    return true;
                }
                if (n < 0)
                {
                    // timeout: housekeeping only
                    if (Environment.TickCount - lastSend >= pingInterval)
                    {
                        Send(ns, MqttWire.EncodePingreq());
                        lastSend = Environment.TickCount;
                    }
                    continue;
                }
                MqttPacket p;
                while (TryExtract(rx, ref len, out p))
                {
                    Handle(ns, p);
                    lastSend = Environment.TickCount;
                }
            }
            try { Send(ns, MqttWire.EncodeDisconnect()); }
            catch (Exception) { }
            return true;
        }

        void Handle(NetworkStream ns, MqttPacket p)
        {
            if (p.Type == MqttWire.Publish)
            {
                string topic;
                int qos;
                ushort pid;
                byte[] data;
                if (!MqttWire.ParsePublish(p, out topic, out qos, out pid, out data))
                {
                    AppLog.Line("mqtt: malformed PUBLISH dropped");
                    return;
                }
                Interlocked.Increment(ref _received);
                if (qos > 0)
                {
                    Send(ns, MqttWire.EncodePuback(pid));
                }
                Action<string, byte[], int> h = Message;
                if (h != null)
                {
                    try { h(topic, data, qos); }
                    catch (Exception e) { AppLog.Line("mqtt handler: " + e.Message); }
                }
                return;
            }
            if (p.Type == MqttWire.Suback)
            {
                ushort pid;
                int[] granted;
                if (MqttWire.ParseSuback(p, out pid, out granted))
                {
                    string g = "";
                    foreach (int v in granted)
                    {
                        g += (g.Length == 0 ? "" : ",") + v;
                    }
                    AppLog.Line("mqtt: SUBACK id=" + pid + " granted=[" + g + "]");
                }
                return;
            }
            if (p.Type == MqttWire.Pingresp)
            {
                return;
            }
            // PINGREQ (from broker, unusual) -> answer.
            if (p.Type == MqttWire.Pingreq)
            {
                Send(ns, new byte[] { 0xD0, 0x00 });
            }
        }

        void Send(NetworkStream ns, byte[] packet)
        {
            ns.Write(packet, 0, packet.Length);
            ns.Flush();
        }

        void Close()
        {
            try
            {
                if (_client != null)
                {
                    _client.Close();
                }
            }
            catch (Exception)
            {
            }
            _client = null;
        }

        static bool Connect(TcpClient client, string host, int port, int timeoutMs)
        {
            IAsyncResult ar = client.BeginConnect(host, port, null, null);
            if (!ar.AsyncWaitHandle.WaitOne(timeoutMs))
            {
                return false;
            }
            client.EndConnect(ar);
            return true;
        }

        /// <summary>Reads what is available. -1 = timeout (no data), 0 = closed.</summary>
        int ReadSome(NetworkStream ns, byte[] buf, ref int len)
        {
            EnsureRoom(buf, ref len, 1);
            try
            {
                int n = ns.Read(buf, len, buf.Length - len);
                if (n == 0)
                {
                    return 0;
                }
                len += n;
                return n;
            }
            catch (IOException e)
            {
                if (e.InnerException is SocketException &&
                    ((SocketException)e.InnerException).SocketErrorCode == SocketError.TimedOut)
                {
                    return -1;
                }
                if (e.InnerException is SocketException)
                {
                    throw;
                }
                return -1;
            }
        }

        static void EnsureRoom(byte[] buf, ref int len, int need)
        {
            if (len + need > buf.Length)
            {
                throw new IOException("mqtt: receive buffer overflow (" + len + ")");
            }
        }

        MqttPacket ReadPacket(NetworkStream ns, byte[] buf, ref int len, int timeoutMs)
        {
            long deadline = Environment.TickCount + timeoutMs;
            while (Environment.TickCount < deadline)
            {
                MqttPacket p;
                if (TryExtract(buf, ref len, out p))
                {
                    return p;
                }
                int n = ReadSome(ns, buf, ref len);
                if (n == 0)
                {
                    return null;
                }
            }
            return null;
        }

        static bool TryExtract(byte[] buf, ref int len, out MqttPacket packet)
        {
            packet = null;
            if (len < 2)
            {
                return false;
            }
            int value;
            int used = MqttWire.DecodeRemainingLength(buf, 1, out value);
            if (used < 0)
            {
                return false;
            }
            int total = 1 + used + value;
            if (len < total)
            {
                return false;
            }
            packet = MqttWire.Decode(buf, total);
            Buffer.BlockCopy(buf, total, buf, 0, len - total);
            len -= total;
            return true;
        }
    }
}
