using System;
using System.Collections.Generic;
using System.Text;

namespace Drowsy
{
    /// <summary>Where a TCP session reports the counters the health view shows.</summary>
    public interface ITcpCounterSink
    {
        void OnTcpLine();
        void OnTcpSnapshot();
        void OnTcpEvent();
        void OnTcpBad();
        void OnTcpOrphan();
        void OnTcpTooLong();
        void OnTcpTelemetry(Telemetry t);
    }

    /// <summary>
    /// One TCP connection's framing and protocol state, with no socket in sight
    /// so it can be driven byte-by-byte by a test.  A port of
    /// <c>server/drowsy/tcp_ingest.py</c>'s <c>TcpSession</c>, including the
    /// partial-read and oversized-garbage handling.
    /// </summary>
    public sealed class TcpSession
    {
        public const int MaxLine = 1024;
        public const int MaxBuffer = 8 * 1024;

        readonly SessionRegistry _registry;
        readonly string _peer;
        readonly ITcpCounterSink _sink;
        readonly List<byte> _buf = new List<byte>();
        bool _discarding;

        public string Dev;
        public long? Boot;
        public long Lines;
        public long Bad;
        public long Orphans;
        public long Snapshots;
        public long Events;
        public long TooLong;

        public TcpSession(SessionRegistry registry, string peer, ITcpCounterSink sink = null)
        {
            _registry = registry;
            _peer = peer;
            _sink = sink;
        }

        /// <summary>Consume raw bytes, return the command lines to write back.</summary>
        public List<string> Feed(byte[] data, int count)
        {
            var outp = new List<string>();
            for (int i = 0; i < count; i++)
            {
                _buf.Add(data[i]);
            }
            while (true)
            {
                int nl = _buf.IndexOf((byte)'\n');
                if (nl < 0)
                {
                    if (_buf.Count > MaxBuffer)
                    {
                        // Unrecoverable garbage: drop it and resynchronise on the
                        // next newline instead of killing a session that has a
                        // ring full of events to replay.
                        _buf.Clear();
                        _discarding = true;
                        TooLong++;
                        if (_sink != null) _sink.OnTcpTooLong();
                    }
                    return outp;
                }
                byte[] raw = _buf.GetRange(0, nl).ToArray();
                _buf.RemoveRange(0, nl + 1);
                if (_discarding)
                {
                    _discarding = false;
                    continue;
                }
                outp.AddRange(Line(raw));
            }
        }

        List<string> Line(byte[] raw)
        {
            var outp = new List<string>();
            string line = Encoding.UTF8.GetString(raw).TrimEnd('\r');
            if (line.Trim().Length == 0)
            {
                return outp;
            }
            Lines++;
            if (_sink != null) _sink.OnTcpLine();
            if (line.Length > MaxLine)
            {
                TooLong++;
                Bad++;
                if (_sink != null) { _sink.OnTcpTooLong(); _sink.OnTcpBad(); }
                return outp;
            }

            string kind;
            object obj;
            try
            {
                kind = Wire.ParseLine(line, out obj);
            }
            catch (BadPayload e)
            {
                Bad++;
                if (_sink != null) _sink.OnTcpBad();
                _registry.Totals.BadPayloads++;
                _registry.Store.Bump("bad_payload");
                AppLog.Line("tcp " + _peer + ": " + e.Message + " (" + line.Length + " B)");
                return outp;
            }

            long now = _registry.Store.Clock();
            if (kind == "hello")
            {
                Hello h;
                try { h = Wire.HelloOf(obj); }
                catch (BadPayload e) { return BadOf(e); }
                Dev = h.Dev;
                Boot = h.Boot;
                return _registry.OnHello(h, now);
            }
            if (kind == "telemetry")
            {
                Telemetry t;
                try { t = Wire.TelemetryOf(obj, line.Substring(1)); }
                catch (BadPayload e) { return BadOf(e); }
                _registry.OnTelemetry(t, "tcp", now);
                Snapshots++;
                if (_sink != null)
                {
                    _sink.OnTcpSnapshot();
                    _sink.OnTcpTelemetry(t);
                }
                return outp;
            }
            if (kind == "event")
            {
                EventMsg e2;
                try { e2 = Wire.EventOf(obj, line.Substring(1)); }
                catch (BadPayload exc) { return BadOf(exc); }
                List<string> cmds;
                _registry.OnEvent(e2, "tcp", now, out cmds);
                Events++;
                if (_sink != null) _sink.OnTcpEvent();
                return cmds;
            }

            // backfill_end carries no device id: only meaningful after a hello.
            BackfillEnd b;
            try { b = Wire.BackfillEndOf(obj); }
            catch (BadPayload exc) { return BadOf(exc); }
            if (Dev == null || !Boot.HasValue)
            {
                Orphans++;
                if (_sink != null) _sink.OnTcpOrphan();
                return outp;
            }
            return _registry.OnBackfillEnd(b, Dev, Boot.Value, now);
        }

        List<string> BadOf(BadPayload e)
        {
            Bad++;
            if (_sink != null) _sink.OnTcpBad();
            _registry.Totals.BadPayloads++;
            _registry.Store.Bump("bad_payload");
            AppLog.Line("tcp " + _peer + ": " + e.Message);
            return new List<string>();
        }
    }
}
