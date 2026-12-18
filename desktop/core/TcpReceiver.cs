using System;
using System.Collections.Generic;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Threading;

namespace Drowsy
{
    /// <summary>
    /// TCP snapshot + backfill channel.  The device dials out and speaks
    /// newline-delimited lines: a bare JSON <c>hello</c>, <c>S</c>-prefixed
    /// snapshots, <c>E</c>-prefixed events and a bare <c>backfill_end</c>; the
    /// server answers <c>B &lt;seq&gt;</c> and <c>A &lt;seq&gt;</c>
    /// (docs/protocol.md §6).
    ///
    /// The framing/state machine lives in <see cref="TcpSession"/>; this class is
    /// the socket adapter and the aggregate counter.
    /// </summary>
    public sealed class TcpReceiver : IDisposable, ITcpCounterSink
    {
        public const int IdleTimeoutMs = 30000;

        /// <summary>Raised with the source IP of each connection, for device discovery.</summary>
        public event Action<string> SourceSeen;

        /// <summary>
        /// Raised for every TCP snapshot after it has been stored.  Without
        /// this the desktop's in-memory "latest" view (and the scripted test
        /// recorder) only saw UDP/MQTT rows, even though TCP was the channel a
        /// real board actually used.
        /// </summary>
        public event Action<Telemetry> TelemetryReceived;

        readonly int _port;
        readonly SessionRegistry _registry;
        TcpListener _listener;
        Thread _thread;
        volatile bool _running;

        // Accepted sockets are tracked so Stop can close them.  Without this a
        // worker stays blocked in Read, outlives the Store it writes to, and its
        // finally block runs against a closed SQLite handle.
        readonly object _clientsLock = new object();
        readonly List<TcpClient> _clients = new List<TcpClient>();
        int _active;
        readonly ManualResetEventSlim _drained = new ManualResetEventSlim(true);

        long _connections, _lines, _snapshots, _events, _bad, _orphans, _tooLong;

        public long Connections { get { return Interlocked.Read(ref _connections); } }
        public long Lines { get { return Interlocked.Read(ref _lines); } }
        public long Snapshots { get { return Interlocked.Read(ref _snapshots); } }
        public long Events { get { return Interlocked.Read(ref _events); } }
        public long Bad { get { return Interlocked.Read(ref _bad); } }
        public long Orphans { get { return Interlocked.Read(ref _orphans); } }
        public long TooLong { get { return Interlocked.Read(ref _tooLong); } }

        /// <summary>A device is currently connected (not merely has ever connected).</summary>
        public bool Active { get { return Volatile.Read(ref _active) > 0; } }

        public TcpReceiver(int port, SessionRegistry registry)
        {
            _port = port;
            _registry = registry;
        }

        public void OnTcpLine() { Interlocked.Increment(ref _lines); }
        public void OnTcpSnapshot() { Interlocked.Increment(ref _snapshots); }
        public void OnTcpEvent() { Interlocked.Increment(ref _events); }
        public void OnTcpBad() { Interlocked.Increment(ref _bad); }
        public void OnTcpOrphan() { Interlocked.Increment(ref _orphans); }
        public void OnTcpTooLong() { Interlocked.Increment(ref _tooLong); }
        public void OnTcpTelemetry(Telemetry t)
        {
            Action<Telemetry> h = TelemetryReceived;
            if (h != null)
            {
                try { h(t); } catch (Exception) { }
            }
        }

        public void Start()
        {
            if (_thread != null)
            {
                return;
            }
            _listener = new TcpListener(IPAddress.Any, _port);
            _listener.Start();
            _running = true;
            _thread = new Thread(AcceptLoop);
            _thread.IsBackground = true;
            _thread.Name = "tcp-accept";
            _thread.Start();
            AppLog.Line("tcp: listening on 0.0.0.0:" + _port);
        }

        public void Stop()
        {
            _running = false;
            if (_listener != null)
            {
                try { _listener.Stop(); } catch (Exception) { }
                _listener = null;
            }
            List<TcpClient> open;
            lock (_clientsLock)
            {
                open = new List<TcpClient>(_clients);
                _clients.Clear();
            }
            foreach (TcpClient c in open)
            {
                try { c.Close(); } catch (Exception) { }
            }
            // Let Serve unwind its finally (SetTcpConnected) while the Store is
            // still open; IngestService disposes the Store after this returns.
            _drained.Wait(3000);
            if (_thread != null)
            {
                _thread.Join(2000);
                _thread = null;
            }
        }

        public void Dispose() { Stop(); }

        void AcceptLoop()
        {
            while (_running)
            {
                TcpClient client;
                try
                {
                    client = _listener.AcceptTcpClient();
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
                Interlocked.Increment(ref _connections);
                string ip = "?";
                try { ip = ((IPEndPoint)client.Client.RemoteEndPoint).Address.ToString(); }
                catch (Exception) { }
                lock (_clientsLock) { _clients.Add(client); }
                if (Interlocked.Increment(ref _active) == 1) { _drained.Reset(); }
                string finalIp = ip;
                Action<string> seen = SourceSeen;
                if (seen != null)
                {
                    try { seen(finalIp); } catch (Exception) { }
                }
                ThreadPool.QueueUserWorkItem(delegate { Serve(client, finalIp); });
            }
        }

        void Serve(TcpClient client, string ip)
        {
            var session = new TcpSession(_registry, ip, this);
            AppLog.Line("tcp " + ip + ": connection");
            try
            {
                client.ReceiveTimeout = IdleTimeoutMs;
                client.NoDelay = true;
                NetworkStream ns = client.GetStream();
                var buf = new byte[4096];
                while (true)
                {
                    int n;
                    try
                    {
                        n = ns.Read(buf, 0, buf.Length);
                    }
                    catch (System.IO.IOException)
                    {
                        break; // idle timeout or reset
                    }
                    if (n <= 0)
                    {
                        break;
                    }
                    List<string> cmds = session.Feed(buf, n);
                    foreach (string cmd in cmds)
                    {
                        byte[] b = Encoding.ASCII.GetBytes(cmd + "\n");
                        ns.Write(b, 0, b.Length);
                    }
                }
            }
            catch (Exception e)
            {
                AppLog.Line("tcp " + ip + ": " + e.Message);
            }
            finally
            {
                try
                {
                    if (session.Dev != null && session.Boot.HasValue)
                    {
                        _registry.Store.SetTcpConnected(session.Dev, session.Boot.Value, false);
                    }
                }
                catch (Exception)
                {
                    // Stop() may have disposed the Store after the 3 s drain.
                }
                AppLog.Line(string.Format("tcp {0}: closed (lines={1} snapshots={2} events={3} bad={4} orphans={5} too_long={6})",
                    ip, session.Lines, session.Snapshots, session.Events, session.Bad, session.Orphans, session.TooLong));
                try { client.Close(); } catch (Exception) { }
                lock (_clientsLock) { _clients.Remove(client); }
                if (Interlocked.Decrement(ref _active) == 0) { _drained.Set(); }
            }
        }
    }
}
