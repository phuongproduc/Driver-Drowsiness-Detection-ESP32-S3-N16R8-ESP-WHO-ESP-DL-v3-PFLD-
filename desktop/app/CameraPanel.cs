using System;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Threading;
using System.Windows.Forms;

namespace Drowsy.App
{
    /// <summary>
    /// The Camera tab: a periodic <c>GET /frame</c> painted into a PictureBox,
    /// with the frame's own geometry drawn on top.
    ///
    /// Polling (not the device's <c>/stream</c>) because the firmware's HTTP
    /// server handles one request at a time: with an MJPEG stream open,
    /// <c>/api/status</c> timed out and recovered only after the stream closed.
    /// A frame request is short, so the 1 s status poll and the operator ack
    /// keep working.  The camera itself runs at ~3.4 fps and one 640x480 JPEG
    /// measures ~18 KB, so a 280 ms poll costs ~60 KB/s and loses no frame.
    ///
    /// <c>/frame</c> is <c>/snapshot</c> with a 360-byte <see cref="OverlayData"/>
    /// block in front: the face box, the 5 keypoints, the two eye crops, the
    /// 68-point landmarks, and the PnP axis tripod of <em>that same frame</em>.
    /// One response carries both, so the points cannot describe a later frame
    /// than the pixels.  Firmware without the endpoint answers 404 and the
    /// panel falls back to <c>/snapshot</c> with no overlay.
    ///
    /// Threading: a background thread only fetches and stores the newest JPEG
    /// plus its overlay and counters.  The UI thread (MainForm's 500 ms tick)
    /// decides whether to poll, decodes the newest frame and paints it.  No
    /// control is touched from the worker, and a slow UI drops frames instead of
    /// queueing them -- the same discipline that keeps this off the crash path
    /// in docs/results.md §11.4.
    /// </summary>
    public sealed class CameraPanel : UserControl
    {
        /// <summary>Frames arrive at ~3.4 fps; polling faster only adds requests.</summary>
        const int PollMs = 280;
        /// <summary>Back off when the device is unreachable instead of hammering it.</summary>
        const int RetryMs = 1000;
        const int RequestTimeoutMs = 2500;

        readonly PictureBox _pic;
        readonly CheckBox _chkLive;
        readonly CheckBox _chkOverlay;
        readonly Label _lblUrl;
        readonly Label _lblInfo;
        /// <summary>Repaints at ~8 Hz while live: the source is ~3.4 fps, so a
        /// 500 ms parent tick would halve the preview's smoothness.</summary>
        readonly System.Windows.Forms.Timer _pump;

        CameraClient _client;
        string _source;

        bool _wanted;              // ingest is running
        volatile bool _live;       // worker should keep polling
        Thread _run;               // null when no worker should exist

        /// <summary>
        /// One polling run.  <c>Stop</c> is per-run rather than a panel field:
        /// a worker whose request is still in flight must not be revived by the
        /// next <c>StartWorker</c> clearing a shared flag.
        /// </summary>
        sealed class Preview
        {
            public volatile bool Stop;
        }
        Preview _current;

        // Shared with the worker; everything under _lock.
        readonly object _lock = new object();
        byte[] _pending;           // newest JPEG not yet shown
        OverlayData _pendingOverlay; // geometry of that JPEG
        long _frames, _bytes, _errors;
        string _lastError;
        long _pendingGen, _shownGen;

        // UI-thread only.
        DateTime _rateAt = DateTime.MinValue;
        long _rateFrames, _rateBytes;
        double _fps, _kbPerSec;
        string _lastInfo = "";
        string _lastLoggedError;

        /// <summary>Overlay of the image currently shown (UI thread only).</summary>
        OverlayData _overlay;
        /// <summary>False once /frame answered 404 while /snapshot still had
        /// a frame: this device predates the endpoint, so stop asking.</summary>
        volatile bool _frameEndpointOk = true;

        // GDI objects for the overlay. Created once: the paint pump runs at
        // ~8 Hz and per-paint Pens/Fonts would churn GDI handles.
        readonly Pen _penFace = new Pen(Color.FromArgb(210, 96, 165, 250), 1.2f);
        readonly Pen _penEyeOpen = new Pen(Color.FromArgb(220, 74, 222, 128), 1.2f);
        readonly Pen _penEyeClosed = new Pen(Color.FromArgb(235, 251, 146, 60), 1.6f);
        readonly Pen _penAxisX = new Pen(Color.FromArgb(240, 248, 113, 113), 2.0f);
        readonly Pen _penAxisY = new Pen(Color.FromArgb(240, 74, 222, 128), 2.0f);
        readonly Pen _penAxisZ = new Pen(Color.FromArgb(240, 96, 165, 250), 2.0f);
        readonly SolidBrush _brushKeypoint = new SolidBrush(Color.FromArgb(240, 34, 211, 238));
        readonly SolidBrush _brushLandmark = new SolidBrush(Color.FromArgb(160, 226, 232, 240));
        readonly SolidBrush _brushAxisOrigin = new SolidBrush(Color.FromArgb(240, 250, 250, 250));
        readonly SolidBrush _brushLabel = new SolidBrush(Color.FromArgb(235, 241, 245, 249));
        readonly SolidBrush _brushLabelBack = new SolidBrush(Color.FromArgb(160, 15, 23, 42));
        readonly SolidBrush _brushMuted = new SolidBrush(Color.FromArgb(210, 148, 163, 184));
        readonly Font _ovFont = Ui.F(8.5f, FontStyle.Regular);

        public CameraPanel()
        {
            BackColor = Ui.Surface;
            Padding = new Padding(0);

            var top = new FlowLayoutPanel();
            top.Dock = DockStyle.Top;
            top.Height = 40;
            top.Padding = new Padding(2, 6, 4, 4);
            top.BackColor = Ui.Surface;
            top.WrapContents = false;

            _chkLive = new CheckBox();
            _chkLive.Text = "Live preview";
            _chkLive.Checked = true;
            _chkLive.Width = 108;
            _chkLive.Margin = new Padding(2, 4, 6, 2);

            _chkOverlay = new CheckBox();
            _chkOverlay.Text = "Overlay";
            _chkOverlay.Checked = true;
            _chkOverlay.Width = 78;
            _chkOverlay.Margin = new Padding(2, 4, 6, 2);
            _chkOverlay.CheckedChanged += delegate { _pic.Invalidate(); };

            _lblUrl = new Label();
            _lblUrl.AutoSize = true;
            _lblUrl.ForeColor = Ui.Muted;
            _lblUrl.Margin = new Padding(10, 7, 4, 2);
            _lblUrl.Font = Ui.F(8.5f, FontStyle.Regular);

            _lblInfo = new Label();
            _lblInfo.AutoSize = true;
            _lblInfo.ForeColor = Ui.Muted;
            _lblInfo.Margin = new Padding(14, 7, 4, 2);
            _lblInfo.Font = Ui.F(8.5f, FontStyle.Regular);

            top.Controls.Add(_chkLive);
            top.Controls.Add(_chkOverlay);
            top.Controls.Add(_lblUrl);
            top.Controls.Add(_lblInfo);

            _pic = new PictureBox();
            _pic.Dock = DockStyle.Fill;
            _pic.BackColor = Ui.Dark;
            _pic.SizeMode = PictureBoxSizeMode.Zoom;
            // One font for the lifetime of the tab: creating it per paint would
            // churn GDI handles at 8 Hz.
            var hintFont = Ui.F(9.5f, FontStyle.Regular);
            _pic.Paint += delegate(object s, PaintEventArgs e)
            {
                if (_pic.Image == null)
                {
                    string hint = HintText();
                    TextRenderer.DrawText(e.Graphics, hint, hintFont,
                        _pic.ClientRectangle, Color.FromArgb(148, 163, 184),
                        TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter |
                        TextFormatFlags.WordBreak);
                    return;
                }
                // The PictureBox has already painted the image by the time the
                // Paint subscribers run, so this draws on top of it.
                if (_chkOverlay.Checked) DrawOverlay(e.Graphics);
            };

            Controls.Add(_pic);
            Controls.Add(top);
            _lblUrl.Text = "no device yet";

            _pump = new System.Windows.Forms.Timer();
            _pump.Interval = 120;
            _pump.Tick += delegate
            {
                if (!_live) return;
                ShowPending();
                UpdateInfo();
            };
            UpdateInfo();
        }

        /// <summary>Ingest running?  Called from the UI thread every tick.</summary>
        public void SetEngineRunning(bool on)
        {
            _wanted = on;
        }

        /// <summary>
        /// The Camera tab is the selected one.  Asked of the TabControl each
        /// tick instead of listening for SelectedIndexChanged: WinForms raises
        /// that event while pages create their handles, so a cached flag can
        /// stick on a page nobody is looking at.
        /// </summary>
        bool PageSelected
        {
            get
            {
                var page = Parent as TabPage;
                if (page == null) return false;
                var tabs = page.Parent as TabControl;
                return tabs != null && tabs.SelectedTab == page;
            }
        }

        /// <summary>The device to read from, or null when none has been seen.</summary>
        public void SetSource(string baseUrl)
        {
            if (string.Equals(baseUrl ?? "", _source ?? "", StringComparison.Ordinal)) return;
            StopWorker();
            _source = baseUrl;
            _client = null;
            _frameEndpointOk = true;
            if (!string.IsNullOrEmpty(baseUrl))
            {
                try { _client = new CameraClient(baseUrl); }
                catch (Exception e) { AppLog.Line("camera: bad url '" + baseUrl + "': " + e.Message); }
            }
            lock (_lock)
            {
                _pending = null;
                _pendingOverlay = null;
                _pendingGen++;
                _frames = _bytes = _errors = 0;
                _lastError = null;
            }
            _rateAt = DateTime.MinValue;
            _fps = _kbPerSec = 0;
            _lastLoggedError = null;
            DropImage();
            _lblUrl.Text = string.IsNullOrEmpty(baseUrl)
                ? "no device yet"
                : baseUrl + "/frame";
            _pic.Invalidate();
            UpdateInfo();
        }

        /// <summary>Stop the worker early (window closing).</summary>
        public void StopNow()
        {
            StopWorker();
            DropImage();
        }

        /// <summary>
        /// UI-thread pump: start/stop polling, show the newest frame, refresh the
        /// one-line status.  Cheap when idle.
        /// </summary>
        public void Tick()
        {
            bool live = _wanted && _chkLive.Checked && PageSelected && _client != null;
            if (live != _live)
            {
                _live = live;
                if (live)
                {
                    StartWorker();
                    AppLog.Line("camera: preview started " + _source + "/frame");
                }
                else
                {
                    StopWorker();
                    AppLog.Line("camera: preview paused (" +
                        (!_wanted ? "monitoring stopped" : !_chkLive.Checked ? "live preview off" : "tab hidden") + ")");
                }
            }
            ShowPending();
            UpdateInfo();
        }

        // ---- worker ------------------------------------------------------

        void StartWorker()
        {
            if (_run != null) return;
            var preview = new Preview();
            _current = preview;
            // No Join anywhere: stopping only raises a flag, so a tab switch or
            // a stop never blocks the UI thread inside a window notification.
            _run = new Thread(delegate() { Work(preview); });
            _run.IsBackground = true;
            _run.Name = "camera-preview";
            _run.Start();
            _pump.Start();
            _rateAt = DateTime.MinValue;
            _rateFrames = 0;
            _rateBytes = 0;
        }

        void StopWorker()
        {
            Preview p = _current;
            _current = null;
            if (p != null) p.Stop = true;
            _run = null;
            _live = false;
            _pump.Stop();
        }

        void Work(Preview preview)
        {
            while (!preview.Stop)
            {
                CameraClient c = _client;
                if (c == null) break;

                string error, type;
                byte[] jpeg;
                OverlayData overlay = null;
                if (_frameEndpointOk)
                {
                    jpeg = c.Frame(RequestTimeoutMs, out overlay, out error, out type,
                                   out bool endpointMissing);
                    if (endpointMissing)
                    {
                        // /frame answers 404 before the first frame too, so the
                        // 404 only proves "no endpoint" when /snapshot has a
                        // frame right now. Otherwise keep asking /frame.
                        string snapError, snapType;
                        byte[] plain = c.Snapshot(RequestTimeoutMs, out snapError, out snapType);
                        if (plain != null)
                        {
                            if (ReferenceEquals(_current, preview)) _frameEndpointOk = false;
                            AppLog.Line("camera: device has no /frame endpoint; " +
                                        "preview without landmarks");
                            jpeg = plain;
                            overlay = null;
                            error = null;
                        }
                        else
                        {
                            jpeg = null;
                            error = snapError ?? error;
                        }
                    }
                }
                else
                {
                    jpeg = c.Snapshot(RequestTimeoutMs, out error, out type);
                }
                if (preview.Stop || !ReferenceEquals(_current, preview)) break;

                if (jpeg == null)
                {
                    lock (_lock)
                    {
                        _errors++;
                        _lastError = error ?? "no frame";
                    }
                    Thread.Sleep(RetryMs);
                    continue;
                }

                lock (_lock)
                {
                    if (!ReferenceEquals(_current, preview)) break;
                    _pending = jpeg;      // an unshown frame is simply dropped
                    _pendingOverlay = overlay;
                    _pendingGen++;
                    _frames++;
                    _bytes += jpeg.Length;
                    _lastError = null;
                }
                Thread.Sleep(PollMs);
            }
        }

        // ---- UI ----------------------------------------------------------

        void ShowPending()
        {
            byte[] jpeg = null;
            OverlayData ov = null;
            lock (_lock)
            {
                if (_pending != null && _pendingGen != _shownGen)
                {
                    jpeg = _pending;
                    ov = _pendingOverlay;
                    _pending = null;
                    _pendingOverlay = null;
                    _shownGen = _pendingGen;
                }
            }
            if (jpeg == null) return;

            try
            {
                using (var ms = new MemoryStream(jpeg))
                using (Image img = Image.FromStream(ms))
                {
                    // Copy off the stream: Image.FromStream keeps a reference to
                    // it, and a disposed stream would break the next paint.
                    var bmp = new Bitmap(img);
                    Image old = _pic.Image;
                    _pic.Image = bmp;
                    if (old != null) old.Dispose();
                }
                // The overlay belongs to this JPEG (one /frame response), so it
                // is swapped together with the image. A plain frame clears it.
                _overlay = ov;
                _pic.Invalidate();
            }
            catch (Exception e)
            {
                lock (_lock) { _lastError = "decode: " + e.Message; }
            }
        }

        // ---- overlay -----------------------------------------------------

        /// <summary>
        /// Draw the frame's own geometry over the already-painted image.
        /// Coordinates are in JPEG pixels; PreviewGeometry maps them the same
        /// way PictureBox.Zoom letterboxes the image.
        /// </summary>
        void DrawOverlay(Graphics g)
        {
            OverlayData ov = _overlay;
            Image img = _pic.Image;
            if (ov == null || img == null) return;
            // A packet/image mismatch would put the boxes on the wrong pixels;
            // it cannot happen (both come from one response) but is cheap to
            // refuse rather than to explain.
            if (ov.Width != img.Width || ov.Height != img.Height) return;

            float scale, ox, oy;
            PreviewGeometry.Fit(img.Width, img.Height, _pic.ClientSize.Width,
                                _pic.ClientSize.Height, out scale, out ox, out oy);
            if (scale <= 0.0f) return;

            var smooth = g.SmoothingMode;
            g.SmoothingMode = System.Drawing.Drawing2D.SmoothingMode.AntiAlias;

            if (ov.HasEyes)
            {
                // The crop colour is the classifier's verdict, not a guess: the
                // same probability the alarm logic reads.
                DrawBox(g, ov.EyeLeft, scale, ox, oy,
                        ov.ClosedLeft >= 0.5f ? _penEyeClosed : _penEyeOpen);
                DrawBox(g, ov.EyeRight, scale, ox, oy,
                        ov.ClosedRight >= 0.5f ? _penEyeClosed : _penEyeOpen);
            }
            if (ov.HasFace)
            {
                DrawBox(g, ov.Face, scale, ox, oy, _penFace);
            }
            if (ov.HasLandmarks)
            {
                int[] lm = ov.Landmarks;
                for (int i = 0; i + 1 < lm.Length; i += 2)
                {
                    Dot(g, _brushLandmark, lm[i], lm[i + 1], 1.2f, scale, ox, oy);
                }
                if (ov.Face != null)
                {
                    string age = ov.LandmarkAgeMs < 0
                        ? "68pt"
                        : "68pt " + (ov.LandmarkAgeMs / 1000.0)
                            .ToString("0.0", CultureInfo.InvariantCulture) + "s";
                    Label(g, age, ox + ov.Face[0] * scale,
                          oy + ov.Face[3] * scale + 2.0f, _brushMuted);
                }
            }
            if (ov.HasFace && ov.Keypoints != null)
            {
                int[] kp = ov.Keypoints;
                for (int i = 0; i + 1 < kp.Length; i += 2)
                {
                    Dot(g, _brushKeypoint, kp[i], kp[i + 1], 2.4f, scale, ox, oy);
                }
            }
            if (ov.HasPose && ov.Axis != null)
            {
                PointF origin = Map(ov.Axis[0], ov.Axis[1], scale, ox, oy);
                g.DrawLine(_penAxisX, origin, Map(ov.Axis[2], ov.Axis[3], scale, ox, oy));
                g.DrawLine(_penAxisY, origin, Map(ov.Axis[4], ov.Axis[5], scale, ox, oy));
                g.DrawLine(_penAxisZ, origin, Map(ov.Axis[6], ov.Axis[7], scale, ox, oy));
                g.FillEllipse(_brushAxisOrigin, origin.X - 2.2f, origin.Y - 2.2f, 4.4f, 4.4f);

                // The tripod's length is not a measurement (the focal length is
                // approximate); the angles are the quantity the nod rule reads.
                string ang = "p " + Signed(ov.PitchDeg) + "\u00B0  y " + Signed(ov.YawDeg) +
                             "\u00B0  r " + Signed(ov.RollDeg) + "\u00B0";
                Label(g, ang, ox + (ov.Axis[0] + 14) * scale,
                      oy + (ov.Axis[1] - 30) * scale, _brushLabel);
            }

            g.SmoothingMode = smooth;
        }

        /// <summary>Point in image pixels to the PictureBox's client pixels.</summary>
        static PointF Map(int x, int y, float scale, float ox, float oy)
        {
            return new PointF(ox + x * scale, oy + y * scale);
        }

        /// <summary>Dot with a constant on-screen radius: readable at 1x and 2x.</summary>
        static void Dot(Graphics g, Brush brush, int x, int y, float radius,
                        float scale, float ox, float oy)
        {
            PointF p = Map(x, y, scale, ox, oy);
            g.FillEllipse(brush, p.X - radius, p.Y - radius, radius * 2.0f, radius * 2.0f);
        }

        static void DrawBox(Graphics g, int[] box, float scale, float ox, float oy, Pen pen)
        {
            if (box == null || box.Length < 4) return;
            if (box[2] <= box[0] || box[3] <= box[1]) return;
            PointF a = Map(box[0], box[1], scale, ox, oy);
            PointF b = Map(box[2], box[3], scale, ox, oy);
            g.DrawRectangle(pen, a.X, a.Y, b.X - a.X, b.Y - a.Y);
        }

        /// <summary>Small text with a dark backing so it stays legible over skin.</summary>
        void Label(Graphics g, string text, float x, float y, Brush brush)
        {
            SizeF size = g.MeasureString(text, _ovFont);
            g.FillRectangle(_brushLabelBack, x - 2.0f, y - 1.0f,
                            size.Width + 4.0f, size.Height + 2.0f);
            g.DrawString(text, _ovFont, brush, x, y);
        }

        static string Signed(float v)
        {
            return v.ToString("+0;-0;0", CultureInfo.InvariantCulture);
        }

        void UpdateInfo()
        {
            long frames, bytes, errors;
            string lastError;
            lock (_lock)
            {
                frames = _frames;
                bytes = _bytes;
                errors = _errors;
                lastError = _lastError;
            }

            DateTime now = DateTime.UtcNow;
            if (_rateAt == DateTime.MinValue)
            {
                _rateAt = now;
                _rateFrames = frames;
                _rateBytes = bytes;
            }
            else
            {
                double dt = (now - _rateAt).TotalSeconds;
                if (dt >= 1.5)
                {
                    _fps = (frames - _rateFrames) / dt;
                    _kbPerSec = (bytes - _rateBytes) / 1024.0 / dt;
                    _rateAt = now;
                    _rateFrames = frames;
                    _rateBytes = bytes;
                }
            }

            string text;
            if (!_wanted)
            {
                text = "press Start monitoring";
            }
            else if (_client == null)
            {
                text = "waiting for a device (UDP/TCP telemetry gives its IP)";
            }
            else if (!_chkLive.Checked)
            {
                text = "live preview off";
            }
            else if (!PageSelected)
            {
                text = "open this tab to preview";
            }
            else if (lastError != null)
            {
                text = "no frame: " + lastError + " (retrying)";
                if (lastError != _lastLoggedError)
                {
                    _lastLoggedError = lastError;
                    AppLog.Line("camera: " + lastError);
                }
            }
            else if (frames == 0)
            {
                text = "waiting for the first frame";
            }
            else
            {
                string dims = "?";
                if (_pic.Image != null)
                {
                    dims = _pic.Image.Width.ToString(CultureInfo.InvariantCulture) + "x" +
                           _pic.Image.Height.ToString(CultureInfo.InvariantCulture);
                }
                double kb = frames > 0 ? bytes / 1024.0 / frames : 0;
                text = dims + "  ·  " + kb.ToString("0.0", CultureInfo.InvariantCulture) + " KB/frame" +
                       "  ·  " + _fps.ToString("0.0", CultureInfo.InvariantCulture) + " fps" +
                       "  ·  " + _kbPerSec.ToString("0", CultureInfo.InvariantCulture) + " KB/s" +
                       "  ·  " + frames.ToString(CultureInfo.InvariantCulture) + " frames" +
                       (errors > 0 ? "  ·  " + errors.ToString(CultureInfo.InvariantCulture) + " failed" : "") +
                       (_frameEndpointOk ? "" : "  ·  no overlay (old firmware)");
                if (_lastLoggedError != null)
                {
                    _lastLoggedError = null;
                    AppLog.Line("camera: preview recovered after a failed request");
                }
            }

            if (text != _lastInfo)
            {
                _lastInfo = text;
                _lblInfo.Text = text;
            }
        }

        string HintText()
        {
            if (!_wanted) return "Camera preview\r\npress Start monitoring";
            if (_client == null) return "Waiting for a device\r\nUDP or TCP telemetry tells the app its IP";
            if (!_chkLive.Checked) return "Live preview is off\r\ntick the box above";
            if (!PageSelected) return "";
            return "Waiting for the first frame…";
        }

        void DropImage()
        {
            Image old = _pic.Image;
            _pic.Image = null;
            _overlay = null;
            if (old != null) old.Dispose();
        }

        protected override void Dispose(bool disposing)
        {
            if (disposing)
            {
                StopWorker();
                if (_pic != null) DropImage();
                if (_pump != null) _pump.Dispose();
                _penFace.Dispose();
                _penEyeOpen.Dispose();
                _penEyeClosed.Dispose();
                _penAxisX.Dispose();
                _penAxisY.Dispose();
                _penAxisZ.Dispose();
                _brushKeypoint.Dispose();
                _brushLandmark.Dispose();
                _brushAxisOrigin.Dispose();
                _brushLabel.Dispose();
                _brushLabelBack.Dispose();
                _brushMuted.Dispose();
                _ovFont.Dispose();
            }
            base.Dispose(disposing);
        }
    }
}
