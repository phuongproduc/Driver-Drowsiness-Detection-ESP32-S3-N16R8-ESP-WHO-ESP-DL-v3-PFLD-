using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text;

namespace Drowsy
{
    /// <summary>
    /// The handful of settings worth keeping between runs, as JSON under
    /// %APPDATA%\Drowsy\config.json.
    ///
    /// Everything is optional: a missing file, a truncated file, a value out of
    /// range or a key of the wrong type falls back to the default, so a bad
    /// hand edit can never stop the window from opening.
    /// </summary>
    public sealed class AppConfig
    {
        public bool UdpEnabled = true;
        public int UdpPort = 5000;
        public bool TcpEnabled = true;
        public int TcpPort = 5001;

        public bool MqttEnabled = true;
        public string MqttHost = "127.0.0.1";
        public int MqttPort = 1194;

        public int DeviceHttpPort = 80;

        /// <summary>
        /// The board's last known address. The device is not discoverable by
        /// broadcast on every access point, so on start the app announces itself
        /// to this address first; the reply hands it the whole stream. Empty
        /// means nothing has been paired yet.
        /// </summary>
        public string DeviceIp = "";

        /// <summary>Empty means <see cref="AppPaths.DefaultDbFile"/>.</summary>
        public string DbPath = "";

        /// <summary>The ingest was running when the window last closed.</summary>
        public bool AutoStart;

        public static AppConfig Load(string path)
        {
            var c = new AppConfig();
            try
            {
                if (string.IsNullOrEmpty(path) || !File.Exists(path))
                {
                    return c;
                }
                Dictionary<string, object> o = Json.AsObject(Json.Parse(File.ReadAllText(path)));
                if (o == null)
                {
                    return c;
                }
                c.UdpEnabled = Bool(o, "udp_enabled", c.UdpEnabled);
                c.UdpPort = Port(o, "udp_port", c.UdpPort);
                c.TcpEnabled = Bool(o, "tcp_enabled", c.TcpEnabled);
                c.TcpPort = Port(o, "tcp_port", c.TcpPort);
                c.MqttEnabled = Bool(o, "mqtt_enabled", c.MqttEnabled);
                c.MqttHost = Str(o, "mqtt_host", c.MqttHost);
                c.MqttPort = Port(o, "mqtt_port", c.MqttPort);
                c.DeviceHttpPort = Port(o, "http_port", c.DeviceHttpPort);
                c.DeviceIp = Str(o, "device_ip", c.DeviceIp).Trim();
                c.DbPath = Str(o, "db_path", c.DbPath).Trim();
                c.AutoStart = Bool(o, "autostart", c.AutoStart);
                if (c.MqttHost.Length == 0)
                {
                    c.MqttHost = "127.0.0.1";
                }
            }
            catch (Exception e)
            {
                AppLog.Line("config: " + path + " ignored (" + e.GetType().Name + ": " + e.Message + ")");
            }
            return c;
        }

        /// <summary>
        /// Write via a temporary file and a rename, so a crash mid-write cannot
        /// leave a half file behind for the next start.
        /// </summary>
        public void Save(string path)
        {
            var sb = new StringBuilder();
            sb.Append("{\r\n");
            Field(sb, "udp_enabled", UdpEnabled ? "true" : "false");
            Field(sb, "udp_port", Num(UdpPort));
            Field(sb, "tcp_enabled", TcpEnabled ? "true" : "false");
            Field(sb, "tcp_port", Num(TcpPort));
            Field(sb, "mqtt_enabled", MqttEnabled ? "true" : "false");
            Field(sb, "mqtt_host", Json.Quote(MqttHost));
            Field(sb, "mqtt_port", Num(MqttPort));
            Field(sb, "http_port", Num(DeviceHttpPort));
            Field(sb, "device_ip", Json.Quote(DeviceIp == null ? "" : DeviceIp));
            Field(sb, "db_path", Json.Quote(DbPath == null ? "" : DbPath));
            Field(sb, "autostart", AutoStart ? "true" : "false", true);
            sb.Append("}\r\n");

            string full = Path.GetFullPath(path);
            string dir = Path.GetDirectoryName(full);
            if (!string.IsNullOrEmpty(dir))
            {
                Directory.CreateDirectory(dir);
            }
            string tmp = full + ".tmp";
            File.WriteAllText(tmp, sb.ToString(), new UTF8Encoding(false));
            try
            {
                if (File.Exists(full))
                {
                    File.Replace(tmp, full, null);
                }
                else
                {
                    File.Move(tmp, full);
                }
            }
            catch (Exception)
            {
                File.Copy(tmp, full, true);
                File.Delete(tmp);
            }
        }

        static void Field(StringBuilder sb, string key, string value, bool last = false)
        {
            sb.Append("  ").Append(Json.Quote(key)).Append(": ").Append(value);
            sb.Append(last ? "\r\n" : ",\r\n");
        }

        static string Num(int v)
        {
            return v.ToString(CultureInfo.InvariantCulture);
        }

        static int Port(Dictionary<string, object> o, string key, int fallback)
        {
            object v;
            if (!o.TryGetValue(key, out v))
            {
                return fallback;
            }
            if (Json.IsInt(v))
            {
                long n = (long)v;
                return (n >= 1 && n <= 65535) ? (int)n : fallback;
            }
            int parsed;
            if (v is string
                && int.TryParse((string)v, NumberStyles.Integer, CultureInfo.InvariantCulture, out parsed)
                && parsed >= 1 && parsed <= 65535)
            {
                return parsed;
            }
            return fallback;
        }

        static bool Bool(Dictionary<string, object> o, string key, bool fallback)
        {
            object v;
            if (!o.TryGetValue(key, out v))
            {
                return fallback;
            }
            if (v is bool)
            {
                return (bool)v;
            }
            if (Json.IsInt(v))
            {
                return (long)v != 0;
            }
            return fallback;
        }

        static string Str(Dictionary<string, object> o, string key, string fallback)
        {
            object v;
            if (!o.TryGetValue(key, out v))
            {
                return fallback;
            }
            string s = v as string;
            return s == null ? fallback : s;
        }
    }
}
