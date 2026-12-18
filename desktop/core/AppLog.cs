using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;

namespace Drowsy
{
    /// <summary>
    /// A process-wide, thread-safe log tail for the GUI, mirrored to a file.
    ///
    /// Every ingest source (UDP, TCP, MQTT, HTTP) writes here so the operator
    /// can see the four channels interleaved in arrival order -- which is the
    /// only way to tell "the board is silent" from "one transport is down".
    /// Bounded: the last <see cref="Capacity"/> lines are kept in memory.
    ///
    /// The file copy exists because the interesting failures (a crash, a
    /// port already in use, a device that never connected) happen when nobody
    /// is watching the window and the ring buffer dies with the process.
    /// One file per day under %LOCALAPPDATA%\Drowsy\logs, 14 days kept.
    /// </summary>
    public static class AppLog
    {
        public const int Capacity = 2000;

        /// <summary>
        /// A day that grows past this rolls into app-YYYY-MM-DD-HHmmss.log,
        /// so a stuck retry loop cannot fill the disk.
        /// </summary>
        public const long MaxFileBytes = 8L * 1024 * 1024;

        /// <summary>Log files older than this many days are deleted on open.</summary>
        public const int KeepDays = 14;

        static readonly object _lock = new object();
        static readonly Queue<string> _ring = new Queue<string>(Capacity);
        static long _seq;

        static string _dir;
        static StreamWriter _file;
        static long _bytes;
        static DateTime _day;
        static bool _fileBroken;

        /// <summary>Raised on the calling thread; the GUI marshals it.</summary>
        public static event Action<string> LineAdded;

        /// <summary>
        /// Start writing to <paramref name="dir"/>.  Safe to call once at
        /// startup; every failure is swallowed because logging must never be
        /// the reason the app stops.
        /// </summary>
        public static void Open(string dir)
        {
            lock (_lock)
            {
                _dir = dir;
                _fileBroken = false;
                _day = DateTime.Now.Date;
                try
                {
                    Directory.CreateDirectory(_dir);
                    TrimOldFiles();
                    OpenFile();
                }
                catch (Exception)
                {
                    _fileBroken = true;
                    _file = null;
                }
            }
        }

        public static void Close()
        {
            lock (_lock)
            {
                if (_file != null)
                {
                    try { _file.Dispose(); }
                    catch (Exception) { }
                    _file = null;
                }
            }
        }

        public static void Line(string message)
        {
            string stamped;
            DateTime now = DateTime.Now;
            lock (_lock)
            {
                _seq++;
                stamped = string.Format(CultureInfo.InvariantCulture, "[{0:HH:mm:ss.fff}] {1}", now, message);
                _ring.Enqueue(stamped);
                if (_ring.Count > Capacity)
                {
                    _ring.Dequeue();
                }
                WriteFile(now, stamped);
            }
            Action<string> h = LineAdded;
            if (h != null)
            {
                h(stamped);
            }
        }

        /// <summary>
        /// Log an exception with its stack, one line per frame so the log
        /// stays greppable and the GUI tail stays one row per event.
        /// </summary>
        public static void Exception(string context, Exception e)
        {
            if (e == null)
            {
                Line("exception (" + context + "): no exception object");
                return;
            }
            string text = e.ToString() ?? "";
            string[] parts = text.Replace("\r\n", "\n").Split('\n');
            Line("exception (" + context + "): " + parts[0]);
            int shown = 0;
            for (int i = 1; i < parts.Length && shown < 40; i++)
            {
                string part = parts[i].TrimEnd();
                if (part.Trim().Length == 0)
                {
                    continue;
                }
                shown++;
                Line("    " + part);
            }
            if (parts.Length - 1 > shown)
            {
                Line("    ... " + (parts.Length - 1 - shown) + " more stack lines");
            }
        }

        public static List<string> Recent(int max = Capacity)
        {
            lock (_lock)
            {
                var outp = new List<string>(_ring);
                if (outp.Count > max)
                {
                    outp.RemoveRange(0, outp.Count - max);
                }
                return outp;
            }
        }

        // --- file sink (callers hold _lock) ---------------------------------

        static void WriteFile(DateTime now, string stamped)
        {
            if (_fileBroken || _file == null)
            {
                return;
            }
            try
            {
                if (now.Date != _day)
                {
                    _day = now.Date;
                    OpenFile();
                }
                string line = now.ToString("yyyy-MM-dd ", CultureInfo.InvariantCulture) + stamped;
                _file.WriteLine(line);
                _bytes += line.Length + 2;
                if (_bytes >= MaxFileBytes)
                {
                    OpenFile();
                }
            }
            catch (Exception)
            {
                // Disk full, file locked, folder deleted mid-run: stop trying
                // to write rather than throwing from a receiver thread.
                _fileBroken = true;
                try { if (_file != null) _file.Dispose(); }
                catch (Exception) { }
                _file = null;
            }
        }

        static void OpenFile()
        {
            string day = DateTime.Now.ToString("yyyy-MM-dd", CultureInfo.InvariantCulture);
            string path = Path.Combine(_dir, "app-" + day + ".log");
            if (File.Exists(path) && new FileInfo(path).Length >= MaxFileBytes)
            {
                path = Path.Combine(_dir, "app-" + day + "-" +
                    DateTime.Now.ToString("HHmmss", CultureInfo.InvariantCulture) + ".log");
            }

            if (_file != null)
            {
                try { _file.Dispose(); }
                catch (Exception) { }
                _file = null;
            }

            var stream = new FileStream(path, FileMode.Append, FileAccess.Write, FileShare.ReadWrite);
            _file = new StreamWriter(stream, System.Text.Encoding.UTF8);
            _file.AutoFlush = true;   // a crash must not lose the last lines
            _bytes = stream.Length;
        }

        static void TrimOldFiles()
        {
            DateTime cutoff = DateTime.Now.AddDays(-KeepDays);
            string[] files;
            try { files = Directory.GetFiles(_dir, "app-*.log"); }
            catch (Exception) { return; }
            for (int i = 0; i < files.Length; i++)
            {
                try
                {
                    if (File.GetLastWriteTime(files[i]) < cutoff)
                    {
                        File.Delete(files[i]);
                    }
                }
                catch (Exception) { }
            }
        }
    }
}
