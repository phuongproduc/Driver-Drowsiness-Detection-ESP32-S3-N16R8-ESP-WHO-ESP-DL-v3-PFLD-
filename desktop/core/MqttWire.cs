using System;
using System.Collections.Generic;
using System.Text;

namespace Drowsy
{
    /// <summary>A decoded MQTT control packet.</summary>
    public sealed class MqttPacket
    {
        public int Type;      // 1..14
        public int Flags;     // low nibble of the fixed header
        public byte[] Payload; // after the remaining-length field

        public override string ToString()
        {
            return "MQTT type=" + Type + " flags=" + Flags + " len=" + (Payload == null ? 0 : Payload.Length);
        }
    }

    /// <summary>
    /// The MQTT 3.1.1 bytes the app needs and nothing more.
    ///
    /// There is no MQTTnet on this machine and no NuGet feed to restore it from
    /// offline, so the subscriber speaks the wire format directly: CONNECT,
    /// SUBSCRIBE, and the read side of PUBLISH / PUBACK plus PINGREQ/PINGRESP.
    /// The device is the publisher; this app is only a subscriber, so the
    /// encoders that matter are CONNECT, SUBSCRIBE, PUBACK, PINGREQ and
    /// DISCONNECT.  All of it is pure functions, unit-tested without a broker.
    /// </summary>
    public static class MqttWire
    {
        public const int Connect = 1;
        public const int Connack = 2;
        public const int Publish = 3;
        public const int Puback = 4;
        public const int Subscribe = 8;
        public const int Suback = 9;
        public const int Pingreq = 12;
        public const int Pingresp = 13;
        public const int Disconnect = 14;

        // --- variable-length integer (remaining length) ---------------------

        public static byte[] EncodeRemainingLength(int len)
        {
            if (len < 0 || len > 268435455)
            {
                throw new ArgumentOutOfRangeException("len");
            }
            var outp = new List<byte>(4);
            do
            {
                int digit = len % 128;
                len /= 128;
                if (len > 0)
                {
                    digit |= 0x80;
                }
                outp.Add((byte)digit);
            }
            while (len > 0);
            return outp.ToArray();
        }

        /// <summary>Decode a remaining-length field. Returns bytes consumed, or -1 if incomplete.</summary>
        public static int DecodeRemainingLength(byte[] buf, int off, out int value)
        {
            value = 0;
            int multiplier = 1;
            int used = 0;
            while (true)
            {
                if (off + used >= buf.Length || used > 3)
                {
                    return -1;
                }
                byte b = buf[off + used];
                value += (b & 0x7F) * multiplier;
                used++;
                if ((b & 0x80) == 0)
                {
                    return used;
                }
                multiplier *= 128;
            }
        }

        // --- helpers --------------------------------------------------------

        static byte[] Utf8String(string s)
        {
            byte[] b = Encoding.UTF8.GetBytes(s);
            if (b.Length > 65535)
            {
                throw new ArgumentException("string too long for MQTT");
            }
            var outp = new byte[2 + b.Length];
            outp[0] = (byte)(b.Length >> 8);
            outp[1] = (byte)(b.Length & 0xFF);
            Buffer.BlockCopy(b, 0, outp, 2, b.Length);
            return outp;
        }

        static byte[] Frame(int header, byte[] body)
        {
            byte[] rl = EncodeRemainingLength(body.Length);
            var outp = new byte[1 + rl.Length + body.Length];
            outp[0] = (byte)header;
            Buffer.BlockCopy(rl, 0, outp, 1, rl.Length);
            Buffer.BlockCopy(body, 0, outp, 1 + rl.Length, body.Length);
            return outp;
        }

        // --- encoders -------------------------------------------------------

        public static byte[] EncodeConnect(string clientId, ushort keepalive, bool cleanSession,
                                           string user = null, string pass = null)
        {
            var body = new List<byte>();
            body.AddRange(Utf8String("MQTT"));
            body.Add(0x04); // protocol level 4 = 3.1.1
            byte flags = 0;
            if (cleanSession) flags |= 0x02;
            if (user != null) flags |= 0x80;
            if (pass != null) flags |= 0x40;
            body.Add(flags);
            body.Add((byte)(keepalive >> 8));
            body.Add((byte)(keepalive & 0xFF));
            body.AddRange(Utf8String(clientId));
            if (user != null) body.AddRange(Utf8String(user));
            if (pass != null) body.AddRange(Utf8String(pass));
            return Frame(0x10, body.ToArray());
        }

        public static byte[] EncodeSubscribe(ushort packetId, string[] filters, int qos)
        {
            var body = new List<byte>();
            body.Add((byte)(packetId >> 8));
            body.Add((byte)(packetId & 0xFF));
            foreach (string f in filters)
            {
                body.AddRange(Utf8String(f));
                body.Add((byte)(qos & 0x03));
            }
            return Frame(0x82, body.ToArray()); // 0x80 | 0x02 (required flags)
        }

        public static byte[] EncodePublish(string topic, byte[] payload, int qos, bool retain, ushort packetId)
        {
            var body = new List<byte>();
            body.AddRange(Utf8String(topic));
            if (qos > 0)
            {
                body.Add((byte)(packetId >> 8));
                body.Add((byte)(packetId & 0xFF));
            }
            if (payload != null)
            {
                body.AddRange(payload);
            }
            int header = 0x30 | ((qos & 0x03) << 1) | (retain ? 1 : 0);
            return Frame(header, body.ToArray());
        }

        public static byte[] EncodePuback(ushort packetId)
        {
            return Frame(0x40, new byte[] { (byte)(packetId >> 8), (byte)(packetId & 0xFF) });
        }

        public static byte[] EncodePingreq() { return new byte[] { 0xC0, 0x00 }; }
        public static byte[] EncodeDisconnect() { return new byte[] { 0xE0, 0x00 }; }

        // --- decoders -------------------------------------------------------

        public static MqttPacket Decode(byte[] buf, int len)
        {
            if (len < 2)
            {
                throw new FormatException("mqtt: packet too short");
            }
            int value;
            int used = DecodeRemainingLength(buf, 1, out value);
            if (used < 0)
            {
                throw new FormatException("mqtt: bad remaining length");
            }
            int start = 1 + used;
            int avail = len - start;
            if (avail < value)
            {
                throw new FormatException("mqtt: truncated packet");
            }
            var p = new MqttPacket();
            p.Type = (buf[0] >> 4) & 0x0F;
            p.Flags = buf[0] & 0x0F;
            p.Payload = new byte[value];
            Buffer.BlockCopy(buf, start, p.Payload, 0, value);
            return p;
        }

        public static string ReadUtf8(byte[] b, ref int off)
        {
            if (off + 2 > b.Length)
            {
                throw new FormatException("mqtt: string length out of range");
            }
            int n = (b[off] << 8) | b[off + 1];
            off += 2;
            if (off + n > b.Length)
            {
                throw new FormatException("mqtt: string body out of range");
            }
            string s = Encoding.UTF8.GetString(b, off, n);
            off += n;
            return s;
        }

        public static bool ParseConnack(MqttPacket p, out bool sessionPresent, out int returnCode)
        {
            sessionPresent = false;
            returnCode = -1;
            if (p.Type != Connack || p.Payload.Length < 2)
            {
                return false;
            }
            sessionPresent = (p.Payload[0] & 0x01) != 0;
            returnCode = p.Payload[1];
            return true;
        }

        public static bool ParseSuback(MqttPacket p, out ushort packetId, out int[] granted)
        {
            packetId = 0;
            granted = null;
            if (p.Type != Suback || p.Payload.Length < 2)
            {
                return false;
            }
            packetId = (ushort)((p.Payload[0] << 8) | p.Payload[1]);
            granted = new int[p.Payload.Length - 2];
            for (int i = 0; i < granted.Length; i++)
            {
                granted[i] = p.Payload[2 + i];
            }
            return true;
        }

        /// <summary>Parse a PUBLISH: topic, optional packet id, and the payload bytes.</summary>
        public static bool ParsePublish(MqttPacket p, out string topic, out int qos, out ushort packetId, out byte[] data)
        {
            topic = null;
            qos = 0;
            packetId = 0;
            data = null;
            if (p.Type != Publish)
            {
                return false;
            }
            qos = (p.Flags >> 1) & 0x03;
            int off = 0;
            try
            {
                topic = ReadUtf8(p.Payload, ref off);
            }
            catch (FormatException)
            {
                return false;
            }
            if (qos > 0)
            {
                if (off + 2 > p.Payload.Length)
                {
                    return false;
                }
                packetId = (ushort)((p.Payload[off] << 8) | p.Payload[off + 1]);
                off += 2;
            }
            int n = p.Payload.Length - off;
            data = new byte[n];
            Buffer.BlockCopy(p.Payload, off, data, 0, n);
            return true;
        }

        public static ushort ParsePacketId(MqttPacket p)
        {
            if (p.Payload.Length < 2)
            {
                return 0;
            }
            return (ushort)((p.Payload[0] << 8) | p.Payload[1]);
        }
    }
}
