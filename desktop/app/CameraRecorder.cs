using System;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Text;
using System.Threading;

namespace Drowsy.App
{
    /// <summary>
    /// Bản 2's video recorder: polls the device's <c>GET /snapshot</c> while a
    /// scripted test is running, saves every JPEG under <c>frames\</c> and
    /// writes the same frames into <c>video.avi</c> as MJPEG.  The camera's
    /// preview endpoint runs at ~3 fps, so 320 ms polling loses nothing and
    /// leaves the device's single-request HTTP server room for telemetry.
    /// </summary>
    internal sealed class CameraRecorder
    {
        const int PollMs = 320;
        const int RequestTimeoutMs = 2200;
        const int StopJoinMs = 5000;

        readonly string _baseUrl;
        readonly string _dir;
        readonly string _framesDir;
        readonly string _videoPath;
        readonly object _lock = new object();

        Thread _thread;
        volatile bool _stop;
        Stopwatch _clock = new Stopwatch();
        MjpegAviWriter _avi;
        StreamWriter _csv;

        int _frames;
        int _width;
        int _height;
        long _bytes;
        string _error;
        bool _closed;
        DateTime _startedUtc;

        public CameraRecorder(string baseUrl, string runDir)
        {
            _baseUrl = baseUrl;
            _dir = runDir;
            _framesDir = Path.Combine(runDir, "frames");
            _videoPath = Path.Combine(runDir, "video.avi");
        }

        public bool Requested { get { return !string.IsNullOrEmpty(_baseUrl); } }
        public string BaseUrl { get { return _baseUrl; } }
        public string VideoPath { get { return _videoPath; } }
        public string FramesDir { get { return _framesDir; } }
        public int Frames { get { lock (_lock) { return _frames; } } }
        public int Width { get { lock (_lock) { return _width; } } }
        public int Height { get { lock (_lock) { return _height; } } }
        public long Bytes { get { lock (_lock) { return _bytes; } } }
        public string Error { get { lock (_lock) { return _error; } } }
        public DateTime StartedUtc { get { return _startedUtc; } }

        public void Start()
        {
            if (!Requested || _thread != null) return;
            try
            {
                Directory.CreateDirectory(_framesDir);
                _startedUtc = DateTime.UtcNow;
                _csv = new StreamWriter(Path.Combine(_dir, "frames.csv"), false,
                                        new UTF8Encoding(false));
                _csv.WriteLine("wall_utc,elapsed_ms,file,bytes,width,height");
                _csv.Flush();
                _avi = new MjpegAviWriter(_videoPath);
                _clock.Restart();
                _stop = false;
                _thread = new Thread(Work);
                _thread.IsBackground = true;
                _thread.Name = "test-video";
                _thread.Start();
                AppLog.Line("test video: start " + _baseUrl + "/snapshot dir=" + _framesDir);
            }
            catch (Exception e)
            {
                _error = e.Message;
                AppLog.Exception("test video: start", e);
            }
        }

        void Work()
        {
            CameraClient client;
            try { client = new CameraClient(_baseUrl); }
            catch (Exception e)
            {
                lock (_lock) { _error = e.Message; }
                return;
            }

            while (!_stop)
            {
                string error, type;
                byte[] jpeg = client.Snapshot(RequestTimeoutMs, out error, out type);
                if (_stop) break;

                if (jpeg == null)
                {
                    lock (_lock)
                    {
                        if (!string.IsNullOrEmpty(error)) _error = error;
                    }
                    SleepInterruptible(700);
                    continue;
                }

                int w, h;
                if (!JpegInfo.TrySize(jpeg, out w, out h))
                {
                    lock (_lock) { _error = "snapshot is not a JPEG"; }
                    SleepInterruptible(PollMs);
                    continue;
                }

                int n;
                lock (_lock)
                {
                    if (_frames == 0)
                    {
                        _width = w;
                        _height = h;
                    }
                    _frames++;
                    n = _frames;
                    _bytes += jpeg.Length;
                }

                string file = n.ToString("D6", CultureInfo.InvariantCulture) + ".jpg";
                string path = Path.Combine(_framesDir, file);
                try
                {
                    File.WriteAllBytes(path, jpeg);
                    lock (_lock)
                    {
                        if (_csv != null)
                        {
                            _csv.WriteLine(
                                DateTime.UtcNow.ToString("o", CultureInfo.InvariantCulture) + "," +
                                _clock.ElapsedMilliseconds.ToString(CultureInfo.InvariantCulture) + "," +
                                file + "," +
                                jpeg.Length.ToString(CultureInfo.InvariantCulture) + "," +
                                w.ToString(CultureInfo.InvariantCulture) + "," +
                                h.ToString(CultureInfo.InvariantCulture));
                            _csv.Flush();
                        }
                        if (_avi != null && !_avi.AddFrame(jpeg, _clock.ElapsedMilliseconds))
                        {
                            _error = _avi.Error ?? "AVI writer rejected a frame";
                        }
                    }
                }
                catch (Exception e)
                {
                    lock (_lock) { _error = e.Message; }
                }

                SleepInterruptible(PollMs);
            }
        }

        void SleepInterruptible(int ms)
        {
            int waited = 0;
            while (!_stop && waited < ms)
            {
                Thread.Sleep(40);
                waited += 40;
            }
        }

        /// <summary>Stop the worker and finalise the AVI.  Called from the UI thread.</summary>
        public void Stop()
        {
            if (_thread == null && _closed) return;
            _stop = true;
            Thread t = _thread;
            if (t != null)
            {
                try { t.Join(StopJoinMs); } catch (Exception) { }
            }
            lock (_lock)
            {
                if (_closed) return;
                _closed = true;
                _clock.Stop();
                if (_avi != null)
                {
                    _avi.Close();
                    if (_avi.Frames == 0)
                    {
                        try { File.Delete(_videoPath); } catch (Exception) { }
                    }
                    if (!string.IsNullOrEmpty(_avi.Error)) _error = _avi.Error;
                    _avi = null;
                }
                if (_csv != null)
                {
                    try { _csv.Flush(); _csv.Dispose(); } catch (Exception) { }
                    _csv = null;
                }
            }
            AppLog.Line("test video: stop frames=" + Frames + " error=" + (Error ?? "none"));
        }
    }
}
