using System;
using System.Collections.Generic;
using System.Globalization;
using System.Text;

namespace Drowsy
{
    /// <summary>A payload that must not be stored: wrong shape or impossible values.</summary>
    public class BadPayload : Exception
    {
        public BadPayload(string message) : base(message) { }
    }

    /// <summary>
    /// One periodic snapshot. <c>Seq</c> is not a key: telemetry is lossy.
    /// Field names and validation follow <c>server/drowsy/wire.py</c> and
    /// <c>docs/protocol.md</c> §3.
    /// </summary>
    public sealed class Telemetry
    {
        public string Dev;
        public long Boot;
        public long Seq;
        public long TMs;
        public string St;
        public string Obs;
        public double? Perclos;
        public double? Coverage;
        public double? Iod;
        public double? PLeft;
        public double? PRight;
        public double? Mar;
        public long Yawns;
        public long Yawns60;
        public bool Alarm;
        public long SoundingMs;
        public double? Nod;
        public double? Yaw;
        public string PayloadJson;

        public bool StateKnown { get { return Wire.Levels.Contains(St); } }
        public bool ObsKnown { get { return Wire.ObsStates.Contains(Obs); } }
        /// <summary>The only rows whose perclos is comparable with each other.</summary>
        public bool Observable { get { return Obs == "OBSERVABLE"; } }
    }

    /// <summary>One state change. <c>(Dev, Boot, Seq)</c> is the primary key.</summary>
    public sealed class EventMsg
    {
        public string Dev;
        public long Boot;
        public long Seq;
        public long TMs;
        public string Kind;
        public string St;
        public string Obs;
        public long Aux;
        public string PayloadJson;

        public bool KindKnown { get { return Wire.EventKinds.Contains(Kind); } }
    }

    public sealed class Hello
    {
        public string Dev;
        public long Boot;
        public long UptimeMs;
        /// <summary>Events the device dropped because its 48-entry ring overflowed.</summary>
        public long Dropped;
    }

    public sealed class BackfillEnd
    {
        public long Sent;
    }

    public sealed class Offline
    {
        public string Dev;
        public long Boot;
        public string Reason;
    }

    public static class Wire
    {
        public const int SchemaVersion = 1;
        /// <summary>The device never emits more than ~300 B; anything far larger is not ours.</summary>
        public const int MaxPayloadBytes = 1024;

        public static readonly HashSet<string> Levels = new HashSet<string>(StringComparer.Ordinal)
        { "INIT", "AWAKE", "DROWSY", "MICROSLEEP", "UNRELIABLE" };

        public static readonly HashSet<string> ObsStates = new HashSet<string>(StringComparer.Ordinal)
        { "WARMUP", "OBSERVABLE", "EYES_HIDDEN", "FACE_LOST", "TOO_SMALL", "TOO_CLOSE" };

        public static readonly HashSet<string> EventKinds = new HashSet<string>(StringComparer.Ordinal)
        { "boot", "alarm_on", "alarm_off", "yawn", "obs_change" };

        const long U32Max = 0xFFFFFFFFL;

        // --- primitive readers (mirror wire.py) ------------------------------

        static Dictionary<string, object> Obj(object raw, string what)
        {
            var o = Json.AsObject(raw);
            if (o == null)
            {
                throw new BadPayload(what + ": not a JSON object");
            }
            return o;
        }

        static string Str(Dictionary<string, object> o, string key, string what, int maxlen = 32)
        {
            object v;
            if (!o.TryGetValue(key, out v) || !(v is string) || ((string)v).Length == 0)
            {
                throw new BadPayload(what + ": '" + key + "' must be a non-empty string");
            }
            if (((string)v).Length > maxlen)
            {
                throw new BadPayload(what + ": '" + key + "' longer than " + maxlen);
            }
            return (string)v;
        }

        static readonly char[] DevOk = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-".ToCharArray();

        static bool IsDevId(string v)
        {
            if (v.Length < 1 || v.Length > 32)
            {
                return false;
            }
            char c0 = v[0];
            if (!(char.IsLetterOrDigit(c0) && c0 < 128))
            {
                return false;
            }
            for (int i = 0; i < v.Length; i++)
            {
                if (Array.IndexOf(DevOk, v[i]) < 0)
                {
                    return false;
                }
            }
            return true;
        }

        static string Dev(Dictionary<string, object> o, string what)
        {
            string v = Str(o, "dev", what);
            if (!IsDevId(v))
            {
                throw new BadPayload(what + ": dev '" + v + "' is not a device id");
            }
            return v;
        }

        static long IntF(Dictionary<string, object> o, string key, string what, bool hasDefault,
                         long def, long lo = 0, long hi = U32Max)
        {
            object v;
            if (!o.TryGetValue(key, out v))
            {
                if (!hasDefault)
                {
                    throw new BadPayload(what + ": '" + key + "' is required");
                }
                return def;
            }
            if (!(v is long))
            {
                throw new BadPayload(what + ": '" + key + "' must be an integer");
            }
            long n = (long)v;
            if (n < lo || n > hi)
            {
                throw new BadPayload(what + ": '" + key + "' out of range (" + n + ")");
            }
            return n;
        }

        static double? NumF(Dictionary<string, object> o, string key, string what, bool hasDefault, double? def)
        {
            object v;
            if (!o.TryGetValue(key, out v))
            {
                if (!hasDefault)
                {
                    throw new BadPayload(what + ": '" + key + "' is required");
                }
                return def;
            }
            if (v == null)
            {
                return null;
            }
            if (!Json.IsNumber(v))
            {
                throw new BadPayload(what + ": '" + key + "' must be a number or null");
            }
            double f = Json.ToDouble(v);
            if (double.IsNaN(f) || double.IsInfinity(f))
            {
                throw new BadPayload(what + ": '" + key + "' is not finite");
            }
            return f;
        }

        static double? Frac(Dictionary<string, object> o, string key, string what)
        {
            double? v = NumF(o, key, what, false, null);
            if (!v.HasValue)
            {
                return null;
            }
            return Math.Min(1.0, Math.Max(0.0, v.Value));
        }

        static bool BoolF(Dictionary<string, object> o, string key, string what, bool def)
        {
            object v;
            if (!o.TryGetValue(key, out v))
            {
                return def;
            }
            if (!(v is bool))
            {
                throw new BadPayload(what + ": '" + key + "' must be a boolean");
            }
            return (bool)v;
        }

        static int Version(Dictionary<string, object> o, string what)
        {
            long v = IntF(o, "v", what, true, SchemaVersion, 0, 255);
            if (v < 1)
            {
                throw new BadPayload(what + ": v must be >= 1");
            }
            return (int)v;
        }

        // --- public parsers --------------------------------------------------

        public static Telemetry TelemetryOf(object raw, string payloadJson)
        {
            var o = Obj(raw, "telemetry");
            Version(o, "telemetry");
            var t = new Telemetry();
            t.Dev = Dev(o, "telemetry");
            t.Boot = IntF(o, "boot", "telemetry", false, 0);
            t.Seq = IntF(o, "seq", "telemetry", false, 0);
            t.TMs = IntF(o, "t", "telemetry", false, 0);
            t.St = Str(o, "st", "telemetry", 16);
            t.Obs = Str(o, "obs", "telemetry", 16);
            t.Perclos = Frac(o, "pcl", "telemetry");
            t.Coverage = Frac(o, "cov", "telemetry");
            t.Iod = NumF(o, "iod", "telemetry", true, null);
            t.PLeft = NumF(o, "pl", "telemetry", true, null);
            t.PRight = NumF(o, "pr", "telemetry", true, null);
            t.Mar = NumF(o, "mar", "telemetry", true, null);
            t.Yawns = IntF(o, "yw", "telemetry", true, 0);
            t.Yawns60 = IntF(o, "yw60", "telemetry", true, 0);
            t.Alarm = BoolF(o, "alm", "telemetry", false);
            t.SoundingMs = IntF(o, "snd", "telemetry", true, 0);
            t.Nod = NumF(o, "nod", "telemetry", true, null);
            t.Yaw = NumF(o, "yaw", "telemetry", true, null);
            t.PayloadJson = payloadJson;
            return t;
        }

        public static EventMsg EventOf(object raw, string payloadJson)
        {
            var o = Obj(raw, "event");
            Version(o, "event");
            string kind = Str(o, "kind", "event", 16);
            if (kind == "offline")
            {
                throw new BadPayload("event: 'offline' is a last will, not an event");
            }
            var e = new EventMsg();
            e.Dev = Dev(o, "event");
            e.Boot = IntF(o, "boot", "event", false, 0);
            e.Seq = IntF(o, "seq", "event", false, 0);
            e.TMs = IntF(o, "t", "event", false, 0);
            e.Kind = kind;
            e.St = Str(o, "st", "event", 16);
            e.Obs = Str(o, "obs", "event", 16);
            e.Aux = IntF(o, "aux", "event", true, 0);
            e.PayloadJson = payloadJson;
            return e;
        }

        public static Hello HelloOf(object raw)
        {
            var o = Obj(raw, "hello");
            Version(o, "hello");
            object type;
            if (!o.TryGetValue("type", out type) || !(type is string) || (string)type != "hello")
            {
                throw new BadPayload("hello: type != 'hello'");
            }
            var h = new Hello();
            h.Dev = Dev(o, "hello");
            h.Boot = IntF(o, "boot", "hello", false, 0);
            h.UptimeMs = IntF(o, "uptime_ms", "hello", false, 0);
            h.Dropped = IntF(o, "dropped", "hello", true, 0);
            return h;
        }

        public static BackfillEnd BackfillEndOf(object raw)
        {
            var o = Obj(raw, "backfill_end");
            Version(o, "backfill_end");
            object type;
            if (!o.TryGetValue("type", out type) || !(type is string) || (string)type != "backfill_end")
            {
                throw new BadPayload("backfill_end: type mismatch");
            }
            var b = new BackfillEnd();
            b.Sent = IntF(o, "sent", "backfill_end", true, 0);
            return b;
        }

        public static Offline OfflineOf(object raw)
        {
            var o = Obj(raw, "offline");
            Version(o, "offline");
            object kind;
            if (!o.TryGetValue("kind", out kind) || !(kind is string) || (string)kind != "offline")
            {
                throw new BadPayload("offline: kind != 'offline'");
            }
            var off = new Offline();
            off.Dev = Dev(o, "offline");
            off.Boot = IntF(o, "boot", "offline", false, 0);
            off.Reason = Str(o, "reason", "offline", 32);
            return off;
        }

        // --- framing ---------------------------------------------------------

        public static Dictionary<string, object> JsonOf(byte[] payload, string what)
        {
            string text;
            if (payload == null)
            {
                throw new BadPayload(what + ": no payload");
            }
            if (payload.Length > MaxPayloadBytes)
            {
                throw new BadPayload(what + ": " + payload.Length + " B is larger than any device payload");
            }
            try
            {
                text = new UTF8Encoding(false, true).GetString(payload);
            }
            catch (DecoderFallbackException)
            {
                throw new BadPayload(what + ": not UTF-8");
            }
            object v;
            if (!Json.TryParse(text, out v))
            {
                throw new BadPayload(what + ": invalid JSON");
            }
            return Json.AsObject(v);
        }

        /// <summary>Result of <see cref="ParseLine"/>: the kind tag and the payload.</summary>
        public static string ParseLine(string line, out object payload)
        {
            string s = line.Trim();
            if (s.Length == 0)
            {
                throw new BadPayload("line: empty");
            }
            char head = s[0];
            if (head == 'S' || head == 'E')
            {
                payload = JsonOf(Encoding.UTF8.GetBytes(s.Substring(1)), "line");
                return head == 'S' ? "telemetry" : "event";
            }
            if (head == '{')
            {
                payload = JsonOf(Encoding.UTF8.GetBytes(s), "line");
                var o = Json.AsObject(payload);
                string t = (o != null && o.ContainsKey("type") && o["type"] is string) ? (string)o["type"] : null;
                if (t == "hello")
                {
                    return "hello";
                }
                if (t == "backfill_end")
                {
                    return "backfill_end";
                }
                throw new BadPayload("line: bare JSON without a known 'type'");
            }
            throw new BadPayload("line: unknown prefix '" + head + "'");
        }

        public static Telemetry UdpDatagram(byte[] payload)
        {
            var o = JsonOf(payload, "udp");
            return TelemetryOf(o, Encoding.UTF8.GetString(payload));
        }

        /// <summary>Split <c>&lt;dev&gt;/&lt;leaf&gt;</c> and validate both halves.</summary>
        public static void MqttTopic(string topic, out string dev, out string leaf)
        {
            string[] parts = topic.Split('/');
            if (parts.Length != 2)
            {
                throw new BadPayload("topic: '" + topic + "' is not <dev>/<leaf>");
            }
            dev = parts[0];
            leaf = parts[1];
            if (!IsDevId(dev))
            {
                throw new BadPayload("topic: '" + dev + "' is not a device id");
            }
            if (leaf != "event" && leaf != "status" && leaf != "telemetry")
            {
                throw new BadPayload("topic: unknown leaf '" + leaf + "'");
            }
        }
    }
}
