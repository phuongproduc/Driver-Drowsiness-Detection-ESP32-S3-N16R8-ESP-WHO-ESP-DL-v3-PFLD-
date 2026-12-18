using System;
using System.Net;
using System.Net.Sockets;
using System.Threading;

namespace Drowsy
{
    /// <summary>
    /// UDP telemetry ingest. One flat JSON object per datagram, no reply, no
    /// retransmission -- the whole contract (docs/protocol.md §2). Loss here is
    /// expected and is what <c>TelemetryLoss</c> measures.
    /// </summary>
    public sealed class UdpReceiver : IDisposable
    {
        /// <summary>Raised with the source IP of each datagram, for device discovery.</summary>
        public event Action<string> SourceSeen;

        /// <summary>Raised after a valid datagram has been stored.</summary>
        public event Action<Telemetry> TelemetryReceived;

        readonly int _port;
        readonly SessionRegistry _registry;
        readonly object _lock = new object();
        UdpClient _udp;
        Thread _thread;
        volatile bool _running;

        long _received, _stored, _rejected;

        public long Received { get { return Interlocked.Read(ref _received); } }
        public long Stored { get { return Interlocked.Read(ref _stored); } }
        public long Rejected { get { return Interlocked.Read(ref _rejected); } }

        public UdpReceiver(int port, SessionRegistry registry)
        {
            _port = port;
            _registry = registry;
        }

        public void Start()
        {
            lock (_lock)
            {
                if (_thread != null)
                {
                    return;
                }
                _udp = new UdpClient(new IPEndPoint(IPAddress.Any, _port));
                try { _udp.Client.ReceiveBufferSize = 256 * 1024; }
                catch (SocketException) { }
                _running = true;
                _thread = new Thread(Loop);
                _thread.IsBackground = true;
                _thread.Name = "udp-ingest";
                _thread.Start();
            }
            AppLog.Line("udp: listening on 0.0.0.0:" + _port);
        }

        public void Stop()
        {
            _running = false;
            lock (_lock)
            {
                if (_udp != null)
                {
                    _udp.Close();
                    _udp = null;
                }
                if (_thread != null)
                {
                    _thread.Join(2000);
                    _thread = null;
                }
            }
        }

        public void Dispose() { Stop(); }

        void Loop()
        {
            var any = new IPEndPoint(IPAddress.Any, 0);
            while (_running)
            {
                byte[] data;
                try
                {
                    data = _udp.Receive(ref any);
                }
                catch (SocketException)
                {
                    if (!_running) break;
                    continue;
                }
                catch (ObjectDisposedException)
                {
                    break;
                }
                catch (InvalidOperationException)
                {
                    break;
                }
                Interlocked.Increment(ref _received);
                string ip = any.Address.ToString();
                Action<string> seen = SourceSeen;
                if (seen != null)
                {
                    try { seen(ip); } catch (Exception) { }
                }
                try
                {
                    Telemetry t = Wire.UdpDatagram(data);
                    _registry.OnTelemetry(t, "udp", _registry.Store.Clock());
                    Interlocked.Increment(ref _stored);
                    Action<Telemetry> received = TelemetryReceived;
                    if (received != null)
                    {
                        try { received(t); } catch (Exception) { }
                    }
                }
                catch (BadPayload e)
                {
                    Interlocked.Increment(ref _rejected);
                    _registry.Totals.BadPayloads++;
                    _registry.Store.Bump("bad_payload");
                    AppLog.Line("udp " + ip + ": " + e.Message);
                }
            }
        }
    }
}
