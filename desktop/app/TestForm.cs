using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Text;
using System.Windows.Forms;

namespace Drowsy.App
{
    /// <summary>
    /// Scripted test mode.  Bản 1 records telemetry and writes the result
    /// folder; Bản 2 records JPEG frames + MJPEG AVI + report.html; Bản 3 can
    /// run every scenario in sequence and writes a comparison report.  The
    /// window is opt-in and shares the running <see cref="IngestService"/>;
    /// it never opens its own UDP/TCP listeners.
    /// </summary>
    internal sealed class TestForm : Form
    {
        readonly IngestService _service;
        readonly VoiceCues _voice;
        readonly string _cameraUrl;
        readonly List<TestScenario> _scenarios = new List<TestScenario>();
        string _device;
        System.Windows.Forms.Timer _timer;
        TestRunner _runner;
        string _lastOutDir;
        bool _precheckOk;
        string _precheckCue = "vi_tri_bad";

        bool _batchRunning;
        bool _batchAbort;
        string _batchDir;
        readonly List<TestScenario> _batchQueue = new List<TestScenario>();
        readonly List<BatchOutcome> _batchOutcomes = new List<BatchOutcome>();
        int _batchIndex;
        DateTime _batchStartedUtc;
        DateTime _batchCooldownUntil = DateTime.MinValue;
        DateTime _batchCueAt = DateTime.MinValue;

        Panel _topBar;
        Pill _pillState;
        SplitContainer _split;
        ListBox _list;
        TextBox _details, _log;
        ComboBox _cboDev;
        bool _fillingDevices;
        Label _lblDevice, _lblIod, _lblObs, _lblPcl, _lblCov, _lblAlarm;
        Label _lblPrecheck, _lblStep, _lblCountdown, _lblResult, _lblPath;
        ProgressBar _progress;
        Button _btnCheck, _btnRun, _btnBatch, _btnStop, _btnOpen, _btnClose;
        NumericUpDown _numRepeat;

        public TestForm(IngestService service, string device, string cameraUrl)
        {
            _service = service;
            _device = device;
            _cameraUrl = cameraUrl;
            Text = "Test mode - Kịch bản đo";
            AutoScaleMode = AutoScaleMode.Dpi;
            MinimumSize = new Size(980, 700);
            Width = 1180;
            Height = 780;
            StartPosition = FormStartPosition.CenterParent;
            BackColor = Ui.Bg;
            Font = Ui.F(9f, FontStyle.Regular);
            DoubleBuffered = true;

            _voice = new VoiceCues(AppDomain.CurrentDomain.BaseDirectory);
            try
            {
                _scenarios.AddRange(TestScenario.LoadDir(Path.Combine(
                    AppDomain.CurrentDomain.BaseDirectory, "scenarios")));
            }
            catch (Exception e)
            {
                AppLog.Exception("test: load scenarios", e);
                MessageBox.Show(this, e.Message, "Không tải được kịch bản",
                                MessageBoxButtons.OK, MessageBoxIcon.Error);
            }

            BuildUi();
            LoadScenarioList();
            FillDevices();
            string forced = Environment.GetEnvironmentVariable("DROWSY_TEST_DEVICE");
            if (!string.IsNullOrEmpty(forced))
            {
                _device = forced.Trim();
                if (!_cboDev.Items.Contains(_device)) _cboDev.Items.Add(_device);
                _cboDev.SelectedItem = _device;
            }
            AppLog.Line("test: window device=" + _device + " forced=" + (forced ?? ""));

            // Same rule as MainForm: pin the design DPI after the layout so a
            // 125% monitor does not turn the 1180x780 design into a 944x624
            // window whose bottom controls fall off-screen.
            AutoScaleDimensions = new SizeF(96f, 96f);

            _timer = new System.Windows.Forms.Timer();
            _timer.Interval = 250;
            _timer.Tick += OnTick;
            _timer.Start();
        }

        protected override void OnShown(EventArgs e)
        {
            base.OnShown(e);
            // SplitterDistance cannot be set before the SplitContainer has a
            // real width: WinForms validates it against Panel1/Panel2 min
            // sizes and throws during the constructor at the default 150 px.
            if (_split != null && _split.Width > 600)
            {
                int d = 300;
                if (d < _split.Panel1MinSize) d = _split.Panel1MinSize;
                if (d > _split.Width - _split.Panel2MinSize) d = _split.Width - _split.Panel2MinSize;
                if (d > 0) _split.SplitterDistance = d;
            }

            // Developer seam used by the host-side end-to-end run: start the
            // Bản 3 queue without a mouse click.  It still waits for precheck,
            // so it can never start a test from a bad position.
            string auto = Environment.GetEnvironmentVariable("DROWSY_TEST_AUTO");
            if (string.Equals(auto, "batch", StringComparison.OrdinalIgnoreCase) ||
                string.Equals(auto, "all", StringComparison.OrdinalIgnoreCase))
            {
                BeginInvoke((MethodInvoker)delegate { if (!_batchRunning && _runner == null) StartBatch(); });
            }
        }

        // ------------------------------------------------------------------
        // layout
        // ------------------------------------------------------------------

        void BuildUi()
        {
            _topBar = new Panel();
            _topBar.Dock = DockStyle.Top;
            _topBar.Height = 66;
            _topBar.BackColor = Ui.Dark;

            var title = new Label();
            title.Text = "Test mode";
            title.ForeColor = Color.White;
            title.Font = Ui.F(16f, FontStyle.Bold);
            title.AutoSize = true;
            title.Location = new Point(24, 9);

            var sub = new Label();
            sub.Text = "Kịch bản đo + giọng Việt  ·  Bản 2: video.avi + report.html  ·  Bản 3: chạy hàng loạt + so sánh";
            sub.ForeColor = Color.FromArgb(148, 163, 184);
            sub.Font = Ui.F(8.5f, FontStyle.Regular);
            sub.AutoSize = true;
            sub.Location = new Point(26, 39);

            _pillState = new Pill();
            _pillState.BackColor = Ui.Dark;
            _pillState.Set("CHỜ", Ui.Muted);
            _pillState.Anchor = AnchorStyles.Top | AnchorStyles.Right;

            _topBar.Controls.Add(title);
            _topBar.Controls.Add(sub);
            _topBar.Controls.Add(_pillState);
            _topBar.Resize += delegate { LayoutHeader(); };

            var bottom = new Panel();
            bottom.Dock = DockStyle.Bottom;
            bottom.Height = 262;
            bottom.BackColor = Ui.Surface;
            bottom.Padding = new Padding(16, 8, 16, 8);

            var bottomGrid = new TableLayoutPanel();
            bottomGrid.Dock = DockStyle.Fill;
            bottomGrid.ColumnCount = 1;
            bottomGrid.RowCount = 5;
            bottomGrid.BackColor = Ui.Surface;
            bottomGrid.RowStyles.Add(new RowStyle(SizeType.Absolute, 38f));
            bottomGrid.RowStyles.Add(new RowStyle(SizeType.Absolute, 58f));
            bottomGrid.RowStyles.Add(new RowStyle(SizeType.Absolute, 48f));
            bottomGrid.RowStyles.Add(new RowStyle(SizeType.Absolute, 30f));
            bottomGrid.RowStyles.Add(new RowStyle(SizeType.Percent, 100f));

            var metrics = new FlowLayoutPanel();
            metrics.Dock = DockStyle.Fill;
            metrics.WrapContents = true;
            metrics.BackColor = Ui.Surface;
            _lblDevice = Metric("Thiết bị:");
            _cboDev = new ComboBox();
            _cboDev.Width = 150;
            _cboDev.DropDownStyle = ComboBoxStyle.DropDownList;
            _cboDev.Font = Ui.F(9f, FontStyle.Regular);
            _cboDev.Margin = new Padding(0, 3, 26, 2);
            _cboDev.SelectedIndexChanged += delegate { DeviceChanged(); };
            _lblIod = Metric("IOD: -");
            _lblObs = Metric("OBS: -");
            _lblPcl = Metric("PERCLOS: -");
            _lblCov = Metric("COVER: -");
            _lblAlarm = Metric("CÒI: -");
            metrics.Controls.Add(_lblDevice);
            metrics.Controls.Add(_cboDev);
            metrics.Controls.Add(_lblIod);
            metrics.Controls.Add(_lblObs);
            metrics.Controls.Add(_lblPcl);
            metrics.Controls.Add(_lblCov);
            metrics.Controls.Add(_lblAlarm);

            _lblPrecheck = new Label();
            _lblPrecheck.Dock = DockStyle.Fill;
            _lblPrecheck.AutoSize = false;
            _lblPrecheck.TextAlign = ContentAlignment.MiddleLeft;
            _lblPrecheck.Font = Ui.F(9.5f, FontStyle.Bold);
            _lblPrecheck.ForeColor = Ui.Muted;
            _lblPrecheck.Padding = new Padding(4, 0, 4, 0);
            _lblPrecheck.Text = "Chọn kịch bản để kiểm tra vị trí.";

            var buttons = new FlowLayoutPanel();
            buttons.Dock = DockStyle.Fill;
            buttons.WrapContents = false;
            buttons.BackColor = Ui.Surface;
            _btnCheck = Btn("Kiểm tra vị trí", Ui.Blue, 138);
            _btnRun = Btn("Bắt đầu đo", Ui.Green, 120);
            _btnBatch = Btn("Chạy tất cả", Ui.Blue, 118);
            _btnStop = Btn("Dừng", Ui.Red, 92);
            _btnOpen = Btn("Mở thư mục", Ui.Gray, 120);
            _btnClose = Btn("Đóng", Ui.Gray, 84);
            _btnRun.Enabled = false;
            _btnBatch.Enabled = false;
            _btnStop.Enabled = false;
            _btnOpen.Enabled = false;

            var repeatLabel = new Label();
            repeatLabel.Text = "Lặp:";
            repeatLabel.AutoSize = true;
            repeatLabel.Font = Ui.F(8.5f, FontStyle.Regular);
            repeatLabel.ForeColor = Ui.Muted;
            repeatLabel.Margin = new Padding(4, 12, 2, 2);
            _numRepeat = new NumericUpDown();
            _numRepeat.Minimum = 1;
            _numRepeat.Maximum = 5;
            _numRepeat.Value = 1;
            _numRepeat.Width = 44;
            _numRepeat.Height = 28;
            _numRepeat.Margin = new Padding(0, 8, 0, 2);
            _numRepeat.Font = Ui.F(9f, FontStyle.Regular);

            _btnCheck.Click += delegate { CheckClicked(); };
            _btnRun.Click += delegate { StartRun(); };
            _btnBatch.Click += delegate { StartBatch(); };
            _btnStop.Click += delegate { StopRun(); };
            _btnOpen.Click += delegate { OpenOutDir(); };
            _btnClose.Click += delegate { Close(); };
            buttons.Controls.Add(_btnCheck);
            buttons.Controls.Add(_btnRun);
            buttons.Controls.Add(_btnBatch);
            buttons.Controls.Add(_btnStop);
            buttons.Controls.Add(_btnOpen);
            buttons.Controls.Add(_btnClose);
            buttons.Controls.Add(repeatLabel);
            buttons.Controls.Add(_numRepeat);

            _lblResult = new Label();
            _lblResult.Dock = DockStyle.Fill;
            _lblResult.AutoSize = false;
            _lblResult.TextAlign = ContentAlignment.MiddleLeft;
            _lblResult.Font = Ui.F(9.5f, FontStyle.Bold);
            _lblResult.ForeColor = Ui.Muted;
            _lblResult.Padding = new Padding(4, 0, 4, 0);

            _lblPath = new Label();
            _lblPath.Dock = DockStyle.Fill;
            _lblPath.AutoSize = false;
            _lblPath.TextAlign = ContentAlignment.MiddleLeft;
            _lblPath.Font = Ui.F(8.5f, FontStyle.Regular);
            _lblPath.ForeColor = Ui.Muted;
            _lblPath.Padding = new Padding(4, 0, 4, 0);
            _lblPath.Text = "Thư mục kết quả sẽ nằm trong output\\ của project.";

            bottomGrid.Controls.Add(metrics, 0, 0);
            bottomGrid.Controls.Add(_lblPrecheck, 0, 1);
            bottomGrid.Controls.Add(buttons, 0, 2);
            bottomGrid.Controls.Add(_lblResult, 0, 3);
            bottomGrid.Controls.Add(_lblPath, 0, 4);
            bottom.Controls.Add(bottomGrid);

            _split = new SplitContainer();
            SplitContainer split = _split;
            split.Dock = DockStyle.Fill;
            split.Orientation = Orientation.Vertical;
            split.SplitterWidth = 8;
            split.BorderStyle = BorderStyle.None;

            var left = new Panel();
            left.Dock = DockStyle.Fill;
            left.BackColor = Ui.Bg;
            left.Padding = new Padding(16, 12, 8, 12);

            var leftTitle = new Label();
            leftTitle.Text = "KỊCH BẢN";
            leftTitle.Dock = DockStyle.Top;
            leftTitle.Height = 24;
            leftTitle.Font = Ui.F(8f, FontStyle.Bold);
            leftTitle.ForeColor = Ui.Muted;

            _list = new ListBox();
            _list.Dock = DockStyle.Fill;
            _list.BorderStyle = BorderStyle.None;
            _list.Font = Ui.F(10f, FontStyle.Regular);
            _list.ItemHeight = 30;
            _list.BackColor = Ui.Bg;
            _list.ForeColor = Ui.Ink;
            _list.IntegralHeight = false;
            _list.SelectedIndexChanged += delegate { ScenarioChanged(); };
            left.Controls.Add(_list);
            left.Controls.Add(leftTitle);
            split.Panel1.Controls.Add(left);

            var right = new TableLayoutPanel();
            right.Dock = DockStyle.Fill;
            right.ColumnCount = 1;
            right.RowCount = 3;
            right.BackColor = Ui.Bg;
            right.Padding = new Padding(8, 12, 16, 12);
            right.RowStyles.Add(new RowStyle(SizeType.Percent, 46f));
            right.RowStyles.Add(new RowStyle(SizeType.Percent, 30f));
            right.RowStyles.Add(new RowStyle(SizeType.Percent, 24f));

            var detPanel = SurfacePanel();
            var detTitle = PanelTitle("NỘI DUNG KỊCH BẢN");
            _details = new TextBox();
            _details.Dock = DockStyle.Fill;
            _details.Multiline = true;
            _details.ReadOnly = true;
            _details.BorderStyle = BorderStyle.None;
            _details.ScrollBars = ScrollBars.Vertical;
            _details.BackColor = Ui.Surface;
            _details.ForeColor = Ui.Ink;
            _details.Font = Ui.F(9f, FontStyle.Regular);
            detPanel.Controls.Add(_details);
            detPanel.Controls.Add(detTitle);

            var stepPanel = SurfacePanel();
            var stepTitle = PanelTitle("TIẾN TRÌNH");
            var stepGrid = new TableLayoutPanel();
            stepGrid.Dock = DockStyle.Fill;
            stepGrid.ColumnCount = 1;
            stepGrid.RowCount = 3;
            stepGrid.RowStyles.Add(new RowStyle(SizeType.Percent, 58f));
            stepGrid.RowStyles.Add(new RowStyle(SizeType.Percent, 22f));
            stepGrid.RowStyles.Add(new RowStyle(SizeType.Percent, 20f));
            _lblStep = new Label();
            _lblStep.Dock = DockStyle.Fill;
            _lblStep.AutoSize = false;
            _lblStep.TextAlign = ContentAlignment.MiddleLeft;
            _lblStep.Font = Ui.F(11.5f, FontStyle.Bold);
            _lblStep.ForeColor = Ui.Ink;
            _lblStep.Text = "Chọn kịch bản rồi bấm Bắt đầu đo.";
            _lblCountdown = new Label();
            _lblCountdown.Dock = DockStyle.Fill;
            _lblCountdown.AutoSize = false;
            _lblCountdown.TextAlign = ContentAlignment.MiddleLeft;
            _lblCountdown.Font = Ui.F(9f, FontStyle.Regular);
            _lblCountdown.ForeColor = Ui.Muted;
            _lblCountdown.Text = "Chưa chạy";
            _progress = new ProgressBar();
            _progress.Dock = DockStyle.Fill;
            _progress.Minimum = 0;
            _progress.Maximum = 100;
            _progress.Value = 0;
            stepGrid.Controls.Add(_lblStep, 0, 0);
            stepGrid.Controls.Add(_lblCountdown, 0, 1);
            stepGrid.Controls.Add(_progress, 0, 2);
            stepPanel.Controls.Add(stepGrid);
            stepPanel.Controls.Add(stepTitle);

            var logPanel = SurfacePanel();
            var logTitle = PanelTitle("NHẬT KÝ");
            _log = new TextBox();
            _log.Dock = DockStyle.Fill;
            _log.Multiline = true;
            _log.ReadOnly = true;
            _log.BorderStyle = BorderStyle.None;
            _log.ScrollBars = ScrollBars.Vertical;
            _log.BackColor = Ui.Surface;
            _log.ForeColor = Ui.Muted;
            _log.Font = Ui.F(8.5f, FontStyle.Regular);
            logPanel.Controls.Add(_log);
            logPanel.Controls.Add(logTitle);

            right.Controls.Add(detPanel, 0, 0);
            right.Controls.Add(stepPanel, 0, 1);
            right.Controls.Add(logPanel, 0, 2);
            split.Panel2.Controls.Add(right);

            Controls.Add(split);
            Controls.Add(bottom);
            Controls.Add(_topBar);
            LayoutHeader();
        }

        static Label Metric(string text)
        {
            var l = new Label();
            l.Text = text;
            l.AutoSize = true;
            l.Font = Ui.F(9f, FontStyle.Bold);
            l.ForeColor = Ui.Ink;
            l.Margin = new Padding(0, 6, 28, 2);
            return l;
        }

        static Button Btn(string text, Color color, int width)
        {
            var b = new Button();
            b.Text = text;
            b.Width = width;
            b.Height = 38;
            b.FlatStyle = FlatStyle.Flat;
            b.FlatAppearance.BorderSize = 0;
            b.BackColor = color;
            b.ForeColor = Color.White;
            b.Font = Ui.F(9f, FontStyle.Bold);
            b.Cursor = Cursors.Hand;
            b.Margin = new Padding(0, 4, 8, 4);
            return b;
        }

        static Panel SurfacePanel()
        {
            var p = new Panel();
            p.Dock = DockStyle.Fill;
            p.BackColor = Ui.Surface;
            p.Padding = new Padding(12, 8, 12, 10);
            p.Margin = new Padding(0, 0, 0, 8);
            return p;
        }

        static Label PanelTitle(string text)
        {
            var l = new Label();
            l.Text = text;
            l.Dock = DockStyle.Top;
            l.Height = 22;
            l.Font = Ui.F(8f, FontStyle.Bold);
            l.ForeColor = Ui.Muted;
            return l;
        }

        void LayoutHeader()
        {
            if (_topBar == null || _pillState == null) return;
            _pillState.Left = _topBar.ClientSize.Width - _pillState.Width - 24;
            _pillState.Top = (_topBar.Height - _pillState.Height) / 2;
        }

        // ------------------------------------------------------------------
        // scenario selection
        // ------------------------------------------------------------------

        void LoadScenarioList()
        {
            _list.Items.Clear();
            foreach (TestScenario s in _scenarios) _list.Items.Add(s.Title);
            if (_scenarios.Count > 0)
            {
                _list.SelectedIndex = 0;
                _btnBatch.Enabled = true;
            }
            else
            {
                _details.Text = "Không có kịch bản. Kiểm tra thư mục scenarios cạnh Drowsy.exe.";
                _btnCheck.Enabled = false;
                _btnRun.Enabled = false;
                _btnBatch.Enabled = false;
            }
        }

        void FillDevices()
        {
            if (_service == null) return;
            var list = new List<string>();
            foreach (string d in _service.LiveDevices())
            {
                if (!list.Contains(d)) list.Add(d);
            }
            foreach (string d in _service.Store.Devices())
            {
                if (!list.Contains(d)) list.Add(d);
            }
            if (!string.IsNullOrEmpty(_device) && !list.Contains(_device))
            {
                list.Insert(0, _device);
            }
            bool changed = list.Count != _cboDev.Items.Count;
            if (!changed)
            {
                for (int i = 0; i < list.Count; i++)
                {
                    if (!Equals(list[i], _cboDev.Items[i])) { changed = true; break; }
                }
            }
            if (!changed) return;

            _fillingDevices = true;
            try
            {
                string keep = _device;
                _cboDev.Items.Clear();
                foreach (string d in list) _cboDev.Items.Add(d);
                if (!string.IsNullOrEmpty(keep) && _cboDev.Items.Contains(keep))
                {
                    _cboDev.SelectedItem = keep;
                }
                else if (_cboDev.Items.Count > 0)
                {
                    _cboDev.SelectedIndex = 0;
                    _device = _cboDev.SelectedItem.ToString();
                }
            }
            finally
            {
                _fillingDevices = false;
            }
        }

        void DeviceChanged()
        {
            if (_fillingDevices || _runner != null || _batchRunning) return;
            if (_cboDev.SelectedItem != null)
            {
                _device = _cboDev.SelectedItem.ToString();
                UpdatePrecheck();
            }
        }

        TestScenario Selected
        {
            get
            {
                int i = _list.SelectedIndex;
                if (i < 0 || i >= _scenarios.Count) return null;
                return _scenarios[i];
            }
        }

        void ScenarioChanged()
        {
            if (_runner != null || _batchRunning) return;
            TestScenario s = Selected;
            if (s == null)
            {
                _details.Text = "";
                return;
            }
            _details.Text = Describe(s);
            _lblStep.Text = "Sẵn sàng: " + s.Title;
            _lblCountdown.Text = "Chưa chạy";
            _progress.Value = 0;
            _lblResult.Text = "";
            _lblResult.ForeColor = Ui.Muted;
            _btnOpen.Enabled = _lastOutDir != null;
            UpdatePrecheck();
        }

        static string Describe(TestScenario s)
        {
            var sb = new StringBuilder();
            sb.AppendLine(s.Description);
            sb.AppendLine();
            sb.AppendLine("ĐIỀU KIỆN TRƯỚC KHI ĐO");
            if (s.Precheck.Obs.Count > 0)
            {
                sb.AppendLine("  OBS: " + string.Join(", ", s.Precheck.Obs.ToArray()));
            }
            if (s.Precheck.MaxPerclos.HasValue)
            {
                sb.AppendLine("  PERCLOS tối đa: " + F(s.Precheck.MaxPerclos));
            }
            if (s.Precheck.MinCoverage.HasValue)
            {
                sb.AppendLine("  Coverage tối thiểu: " + F(s.Precheck.MinCoverage));
            }
            sb.AppendLine("  Còi phải đang tắt.");
            sb.AppendLine();
            sb.AppendLine("CÁC BƯỚC");
            foreach (TestStep step in s.Steps)
            {
                sb.AppendLine("  " + (step.AtMs / 1000.0).ToString("0.0", CultureInfo.InvariantCulture) +
                              "s  " + step.Text);
            }
            sb.AppendLine();
            sb.AppendLine("KỲ VỌNG");
            if (s.Expect.States.Count > 0)
            {
                sb.AppendLine("  Trạng thái: " + string.Join(", ", s.Expect.States.ToArray()));
            }
            if (s.Expect.Obs.Count > 0)
            {
                sb.AppendLine("  Quan sát: " + string.Join(", ", s.Expect.Obs.ToArray()));
            }
            if (s.Expect.Alarm.HasValue)
            {
                sb.AppendLine("  Còi: " + (s.Expect.Alarm.Value ? "phải bật" : "không được bật"));
            }
            if (s.Expect.MaxPerclos.HasValue)
            {
                sb.AppendLine("  PERCLOS tối đa: " + F(s.Expect.MaxPerclos));
            }
            if (s.Expect.ReleaseMs > 0)
            {
                sb.AppendLine("  Còi phải tắt trong " + s.Expect.ReleaseMs + " ms sau khi bật.");
            }
            return sb.ToString();
        }

        // ------------------------------------------------------------------
        // live precheck
        // ------------------------------------------------------------------

        void OnTick(object sender, EventArgs e)
        {
            if (_runner != null)
            {
                bool stillRunning = _runner.Tick();
                UpdateProgress();
                if (!stillRunning) FinishUi();
                return;
            }

            FillDevices();
            UpdatePrecheck();
            if (_batchRunning) MaybeStartBatch();
        }

        void CheckClicked()
        {
            UpdatePrecheck();
            if (!string.IsNullOrEmpty(_precheckCue)) _voice.Play(_precheckCue);
        }

        void UpdatePrecheck()
        {
            if (_runner != null) return;
            TestScenario s = Selected;
            if (_service == null)
            {
                SetPrecheck(false, "Chưa chạy monitoring. Hãy bấm Start monitoring ở cửa sổ chính.", "vi_tri_bad");
                return;
            }
            if (_device == null)
            {
                var live = _service.LiveDevices();
                if (live.Count > 0) _device = live[0];
            }

            Telemetry t = _device == null ? null : _service.Latest(_device);
            if (t == null && _device != null)
            {
                // The live dictionary only carries channels that call Publish;
                // fall back to the just-stored row so a TCP-only or a very
                // recent stream still gives the precheck something to show.
                Dictionary<string, object> row = _service.Store.Latest(_device);
                if (row != null && s != null &&
                    Store.Now() - L(row, "received_ms") <= s.Precheck.FreshMs)
                {
                    t = FromStoreRow(row);
                }
            }
            if (t == null && _device == null)
            {
                // Only choose a device when none was passed in.  Falling back
                // after a non-null selection would silently switch a scripted
                // test from its requested device to another live board.
                foreach (string d in _service.LiveDevices())
                {
                    Telemetry candidate = _service.Latest(d);
                    if (candidate != null)
                    {
                        _device = d;
                        t = candidate;
                        break;
                    }
                }
            }
            RefreshMetrics(t);

            if (s == null)
            {
                SetPrecheck(false, "Chọn một kịch bản.", "vi_tri_bad");
                return;
            }

            string msg;
            string cue;
            bool ok = CheckPrecheck(s, t, out msg, out cue);
            SetPrecheck(ok, msg, cue);
        }

        bool CheckPrecheck(TestScenario s, Telemetry t, out string msg, out string cue)
        {
            msg = "";
            cue = "vi_tri_bad";
            if (t == null)
            {
                msg = "Chưa có telemetry cho thiết bị " + (_device ?? "(chưa chọn)") +
                      ". Kiểm tra kết nối rồi chờ vài giây.";
                return false;
            }

            double ageMs = (DateTime.UtcNow - _service.DeviceSeenUtc).TotalMilliseconds;
            if (ageMs > s.Precheck.FreshMs)
            {
                msg = "Telemetry đã cũ (" + (ageMs / 1000.0).ToString("0.0", CultureInfo.InvariantCulture) +
                      " giây). Kiểm tra thiết bị hoặc Start monitoring.";
                cue = "giu_yen";
                return false;
            }

            if (t.Alarm)
            {
                msg = "Còi đang bật. Hãy mở mắt và chờ còi tắt trước khi đo.";
                cue = "giu_mo";
                return false;
            }

            PrecheckDef p = s.Precheck;

            // Check visibility before anything else: a missing face has no
            // usable measurement, and telling the operator to "move closer"
            // while no face is detected sends them in the wrong direction.
            if (p.Obs.Count > 0 && !p.Obs.Contains(t.Obs ?? ""))
            {
                if (t.Obs == "TOO_CLOSE")
                {
                    msg = "Bạn đang quá gần. Lùi lại khoảng 50 cm.";
                    cue = "lui_lai";
                }
                else if (t.Obs == "TOO_SMALL" || t.Obs == "FACE_LOST")
                {
                    msg = "Chưa thấy mặt đủ lớn. Nhích lại gần và giữ mặt trong khung.";
                    cue = "nhich_lai";
                }
                else if (t.Obs == "EYES_HIDDEN")
                {
                    msg = "Mắt đang bị che. Bỏ tay/kính che, giữ mắt mở và đủ sáng.";
                    cue = "giu_yen";
                }
                else if (t.Obs == "WARMUP")
                {
                    msg = "Thiết bị đang warm-up. Giữ yên vài giây.";
                    cue = "giu_yen";
                }
                else
                {
                    msg = "Cần OBS " + string.Join(", ", p.Obs.ToArray()) +
                          " nhưng hiện tại là " + (t.Obs ?? "(trống)") + ".";
                    cue = "vi_tri_bad";
                }
                return false;
            }

            if (p.MaxPerclos.HasValue)
            {
                if (!t.Perclos.HasValue)
                {
                    msg = "Chưa có PERCLOS. Giữ mặt trong khung thêm vài giây.";
                    cue = "giu_yen";
                    return false;
                }
                if (t.Perclos.Value > p.MaxPerclos.Value)
                {
                    msg = "PERCLOS còn cao (" + P(t.Perclos) + " > " + F(p.MaxPerclos) +
                          "). Giữ mắt mở cho đến khi giảm.";
                    cue = "drain";
                    return false;
                }
            }

            if (p.MinCoverage.HasValue)
            {
                if (!t.Coverage.HasValue)
                {
                    msg = "Chưa có coverage. Giữ mặt trong khung thêm vài giây.";
                    cue = "giu_yen";
                    return false;
                }
                if (t.Coverage.Value < p.MinCoverage.Value)
                {
                    msg = "Coverage thấp (" + F(t.Coverage) + " < " + F(p.MinCoverage) +
                          "). Giữ mặt trong khung, đủ sáng.";
                    cue = "giu_yen";
                    return false;
                }
            }

            msg = "Vị trí đạt: OBS " + (t.Obs ?? "-") +
                  ", PERCLOS " + P(t.Perclos) + ". Có thể bắt đầu.";
            cue = "vi_tri_ok";
            return true;
        }

        void SetPrecheck(bool ok, string msg, string cue)
        {
            _precheckOk = ok;
            _precheckCue = cue;
            _lblPrecheck.Text = msg;
            _lblPrecheck.ForeColor = ok ? Ui.Green : Ui.Amber;
            _btnRun.Enabled = ok && _scenarios.Count > 0 && _runner == null && !_batchRunning;
            _btnBatch.Enabled = _scenarios.Count > 0 && _runner == null && !_batchRunning;
        }

        void RefreshMetrics(Telemetry t)
        {
            if (t == null)
            {
                _lblIod.Text = "IOD: -";
                _lblObs.Text = "OBS: -";
                _lblPcl.Text = "PERCLOS: -";
                _lblCov.Text = "COVER: -";
                _lblAlarm.Text = "CÒI: -";
                _lblObs.ForeColor = Ui.Muted;
                _lblAlarm.ForeColor = Ui.Muted;
                return;
            }

            _lblIod.Text = "IOD: " + F(t.Iod);
            _lblObs.Text = "OBS: " + (t.Obs ?? "-");
            _lblPcl.Text = "PERCLOS: " + P(t.Perclos);
            _lblCov.Text = "COVER: " + F(t.Coverage);
            _lblAlarm.Text = "CÒI: " + (t.Alarm ? "BẬT" : "tắt");
            _lblAlarm.ForeColor = t.Alarm ? Ui.Red : Ui.Green;
            _lblObs.ForeColor = t.Obs == "OBSERVABLE" ? Ui.Green
                : (t.Obs == "TOO_CLOSE" || t.Obs == "EYES_HIDDEN") ? Ui.Red
                : Ui.Amber;
        }

        static Telemetry FromStoreRow(Dictionary<string, object> row)
        {
            if (row == null) return null;
            var t = new Telemetry();
            t.Dev = S(row, "dev");
            t.Boot = L(row, "boot");
            t.Seq = L(row, "seq");
            t.TMs = L(row, "t_ms");
            t.St = S(row, "st");
            t.Obs = S(row, "obs");
            t.Perclos = D(row, "perclos");
            t.Coverage = D(row, "coverage");
            t.Iod = D(row, "iod");
            t.PLeft = D(row, "p_left");
            t.PRight = D(row, "p_right");
            t.Mar = D(row, "mar");
            t.Yawns = L(row, "yawns");
            t.Yawns60 = L(row, "yawns_60");
            t.Alarm = L(row, "alarm") != 0;
            t.SoundingMs = L(row, "sounding_ms");
            t.Nod = D(row, "nod");
            t.Yaw = D(row, "yaw");
            return t;
        }

        static object Cell(Dictionary<string, object> row, string key)
        {
            object v;
            return row.TryGetValue(key, out v) ? v : null;
        }

        static string S(Dictionary<string, object> row, string key)
        {
            object v = Cell(row, key);
            return v == null || v is DBNull ? "" : Convert.ToString(v, CultureInfo.InvariantCulture);
        }

        static long L(Dictionary<string, object> row, string key)
        {
            object v = Cell(row, key);
            if (v == null || v is DBNull) return 0;
            return Convert.ToInt64(v, CultureInfo.InvariantCulture);
        }

        static double? D(Dictionary<string, object> row, string key)
        {
            object v = Cell(row, key);
            if (v == null || v is DBNull) return null;
            return Convert.ToDouble(v, CultureInfo.InvariantCulture);
        }

        // ------------------------------------------------------------------
        // test run
        // ------------------------------------------------------------------

        void StartRun()
        {
            if (_runner != null || _batchRunning) return;
            if (_service == null)
            {
                MessageBox.Show(this, "Chưa chạy monitoring.", "Test mode",
                                MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return;
            }
            TestScenario s = Selected;
            if (s == null) return;

            UpdatePrecheck();
            if (!_precheckOk)
            {
                _voice.Play(_precheckCue);
                return;
            }

            string dir;
            try
            {
                dir = CreateRunDir(s);
            }
            catch (Exception e)
            {
                MessageBox.Show(this, "Không tạo được thư mục kết quả:\r\n" + e.Message,
                                "Test mode", MessageBoxButtons.OK, MessageBoxIcon.Error);
                return;
            }
            StartRunner(s, dir, false);
        }

        // ------------------------------------------------------------------
        // Bản 3: run every scenario (or every scenario N times) and compare.
        // ------------------------------------------------------------------

        void StartBatch()
        {
            if (_runner != null || _batchRunning) return;
            if (_service == null)
            {
                MessageBox.Show(this, "Chưa chạy monitoring.", "Test mode",
                                MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return;
            }
            if (_scenarios.Count == 0) return;

            try
            {
                _batchDir = CreateBatchDir();
            }
            catch (Exception e)
            {
                MessageBox.Show(this, "Không tạo được thư mục batch:\r\n" + e.Message,
                                "Test mode", MessageBoxButtons.OK, MessageBoxIcon.Error);
                return;
            }

            _batchQueue.Clear();
            int repeat = (int)_numRepeat.Value;
            for (int r = 0; r < repeat; r++)
            {
                foreach (TestScenario s in _scenarios) _batchQueue.Add(s);
            }
            _batchOutcomes.Clear();
            _batchIndex = 0;
            _batchAbort = false;
            _batchRunning = true;
            _batchStartedUtc = DateTime.UtcNow;
            _batchCooldownUntil = DateTime.MinValue;
            _batchCueAt = DateTime.MinValue;
            _lastOutDir = _batchDir;

            _btnRun.Enabled = false;
            _btnBatch.Enabled = false;
            _btnStop.Enabled = true;
            _btnCheck.Enabled = false;
            _btnOpen.Enabled = false;
            _list.Enabled = false;
            _cboDev.Enabled = false;
            _numRepeat.Enabled = false;
            _pillState.Set("HÀNG LOẠT", Ui.Blue);
            _lblResult.Text = "Chuẩn bị chạy " + _batchQueue.Count + " bài...";
            _lblResult.ForeColor = Ui.Blue;
            _lblPath.Text = _batchDir;
            _progress.Value = 0;
            _log.AppendText("Bắt đầu hàng loạt: " + _batchQueue.Count + " bài\r\n");
            _log.AppendText("Thư mục: " + _batchDir + "\r\n");
            _log.SelectionStart = _log.TextLength;
            _log.ScrollToCaret();

            SelectBatchScenario(_batchQueue[0]);
            UpdatePrecheck();
            MaybeStartBatch();
        }

        void SelectBatchScenario(TestScenario s)
        {
            int idx = _scenarios.IndexOf(s);
            if (idx >= 0 && _list.SelectedIndex != idx) _list.SelectedIndex = idx;
            _details.Text = Describe(s);
            _lblStep.Text = "HÀNG LOẠT " + (_batchIndex + 1) + "/" + _batchQueue.Count +
                            "  ·  " + s.Title;
            if (_batchQueue.Count > 0)
            {
                _progress.Value = Math.Max(0, Math.Min(100,
                    _batchIndex * 100 / _batchQueue.Count));
            }
        }

        void MaybeStartBatch()
        {
            if (!_batchRunning || _runner != null) return;
            if (_batchAbort || _batchIndex >= _batchQueue.Count)
            {
                FinishBatch(_batchAbort);
                return;
            }

            TestScenario s = _batchQueue[_batchIndex];
            SelectBatchScenario(s);

            if (DateTime.UtcNow < _batchCooldownUntil)
            {
                _lblCountdown.Text = "Chờ chuyển sang bài tiếp theo...";
                return;
            }

            UpdatePrecheck();
            if (!_precheckOk)
            {
                _lblCountdown.Text = "Chờ vị trí đạt yêu cầu: " + _lblPrecheck.Text;
                MaybeBatchCue();
                return;
            }

            string dir = CreateRunDir(s, _batchDir, _batchIndex + 1);
            StartRunner(s, dir, true);
        }

        void MaybeBatchCue()
        {
            DateTime now = DateTime.UtcNow;
            if ((now - _batchCueAt).TotalSeconds < 5.0) return;
            _batchCueAt = now;
            if (!string.IsNullOrEmpty(_precheckCue)) _voice.Play(_precheckCue);
        }

        void StartRunner(TestScenario s, string dir, bool batch)
        {
            var runner = new TestRunner(s, _service, _device, dir, _voice, _cameraUrl);
            try
            {
                runner.Start();
            }
            catch (Exception e)
            {
                AppLog.Exception("test: start runner", e);
                MessageBox.Show(this, "Không bắt đầu được bài đo:\r\n" + e.Message,
                                "Test mode", MessageBoxButtons.OK, MessageBoxIcon.Error);
                if (batch) { _batchAbort = true; FinishBatch(true); }
                return;
            }

            _runner = runner;
            _lastOutDir = batch ? _batchDir : dir;
            _btnRun.Enabled = false;
            _btnBatch.Enabled = false;
            _btnStop.Enabled = true;
            _btnCheck.Enabled = false;
            _btnOpen.Enabled = false;
            _list.Enabled = false;
            _cboDev.Enabled = false;
            _numRepeat.Enabled = false;
            _pillState.Set(batch ? "HÀNG LOẠT" : "ĐANG CHẠY", Ui.Blue);
            _lblResult.Text = batch
                ? "Đang chạy bài " + (_batchIndex + 1) + "/" + _batchQueue.Count + ": " + s.Title
                : "Đang chạy...";
            _lblResult.ForeColor = Ui.Blue;
            _lblPath.Text = batch ? _batchDir : dir;
            _log.AppendText((batch ? "Bài " + (_batchIndex + 1) + "/" + _batchQueue.Count + ": " : "Bắt đầu: ") +
                            s.Title + "\r\nThư mục: " + dir + "\r\n");
            _log.SelectionStart = _log.TextLength;
            _log.ScrollToCaret();
        }

        void StopRun()
        {
            if (_batchRunning)
            {
                _batchAbort = true;
                if (_runner == null)
                {
                    FinishBatch(true);
                    return;
                }
            }
            if (_runner == null) return;
            _runner.Stop("người dùng bấm Dừng");
            FinishUi();
        }

        void FinishUi()
        {
            TestRunner runner = _runner;
            if (runner == null) return;
            _runner = null;
            TestRunnerResult result = runner.Result;
            if (result == null)
            {
                _pillState.Set("LỖI", Ui.Red);
                _lblResult.Text = "Không có kết quả.";
                _lblResult.ForeColor = Ui.Red;
                if (_batchRunning) { _batchAbort = true; FinishBatch(true); }
                else ResetButtons();
                return;
            }

            if (_batchRunning)
            {
                BatchOutcome o = BatchOutcome.From(runner.Scenario, result,
                                                   Path.GetFileName(result.Dir));
                _batchOutcomes.Add(o);
                _batchIndex++;
                _batchCooldownUntil = DateTime.UtcNow.AddSeconds(2);
                _batchCueAt = DateTime.UtcNow;

                _pillState.Set("HÀNG LOẠT", Ui.Blue);
                _lblResult.Text = "Bài " + _batchIndex + "/" + _batchQueue.Count + ": " +
                                  (result.Passed ? "ĐẠT" : "KHÔNG ĐẠT") +
                                  " · " + result.Rows + " dòng · " + result.VideoFrames + " khung hình";
                _lblResult.ForeColor = result.Passed ? Ui.Green : Ui.Red;
                _lblPath.Text = "Đã xong " + _batchIndex + "/" + _batchQueue.Count +
                                " bài · " + _batchDir;
                _log.AppendText("  -> " + (result.Passed ? "ĐẠT" : "KHÔNG ĐẠT") +
                                " · " + result.VideoFrames + " khung hình\r\n");
                _log.SelectionStart = _log.TextLength;
                _log.ScrollToCaret();
                _progress.Value = Math.Max(0, Math.Min(100,
                    _batchIndex * 100 / _batchQueue.Count));

                if (_batchAbort || _batchIndex >= _batchQueue.Count)
                {
                    FinishBatch(_batchAbort);
                }
                else
                {
                    _lblStep.Text = "Chờ bài tiếp theo...";
                    _lblCountdown.Text = "Nghỉ 2 giây rồi kiểm tra vị trí.";
                    _btnStop.Enabled = true;
                    _btnOpen.Enabled = true;
                }
                return;
            }

            _pillState.Set(result.Passed ? "ĐẠT" : "KHÔNG ĐẠT", result.Passed ? Ui.Green : Ui.Red);
            _lblResult.Text = (result.Passed ? "ĐẠT" : "KHÔNG ĐẠT") +
                              "  ·  " + result.Rows + " dòng telemetry  ·  " +
                              (result.DurationMs / 1000.0).ToString("0.0", CultureInfo.InvariantCulture) + " giây" +
                              "  ·  " + result.VideoFrames + " khung hình";
            _lblResult.ForeColor = result.Passed ? Ui.Green : Ui.Red;
            _lblPath.Text = "Kết quả: " + result.Dir;
            _lastOutDir = result.Dir;
            _log.AppendText("Kết thúc: " + (result.Passed ? "ĐẠT" : "KHÔNG ĐẠT") + "\r\n");
            foreach (string reason in result.Reasons) _log.AppendText("  - " + reason + "\r\n");
            _log.AppendText("Xem report.html, summary.txt và result.json trong thư mục kết quả.\r\n");
            _log.SelectionStart = _log.TextLength;
            _log.ScrollToCaret();
            ResetButtons();
            UpdatePrecheck();
        }

        void FinishBatch(bool aborted)
        {
            if (!_batchRunning) return;
            _batchRunning = false;
            _batchAbort = false;
            DateTime ended = DateTime.UtcNow;
            try
            {
                TestBatch.Write(_batchDir, _batchStartedUtc, ended, aborted, _batchOutcomes);
            }
            catch (Exception e)
            {
                AppLog.Exception("test: write batch", e);
                _log.AppendText("Lỗi ghi báo cáo batch: " + e.Message + "\r\n");
            }

            int passed = 0;
            foreach (BatchOutcome o in _batchOutcomes) if (o.Passed) passed++;
            _pillState.Set(aborted ? "DỪNG" : "HOÀN TẤT",
                           aborted ? Ui.Amber : Ui.Green);
            _lblResult.Text = "HÀNG LOẠT  ·  " + passed + "/" + _batchOutcomes.Count +
                              " bài đạt  ·  kế hoạch " + _batchQueue.Count + " bài";
            _lblResult.ForeColor = passed == _batchOutcomes.Count && !aborted ? Ui.Green : Ui.Red;
            _lblPath.Text = "Kết quả: " + _batchDir + "\\report.html";
            _lastOutDir = _batchDir;
            _lblStep.Text = aborted ? "Đã dừng hàng loạt." : "Đã chạy xong hàng loạt.";
            _lblCountdown.Text = aborted
                ? "Có thể mở thư mục để xem các bài đã chạy."
                : "Mở report.html để so sánh các bài.";
            _progress.Value = 100;
            _log.AppendText("Kết thúc hàng loạt: " + passed + "/" + _batchOutcomes.Count +
                            " ĐẠT\r\nBáo cáo: " + _batchDir + "\\report.html\r\n");
            _log.SelectionStart = _log.TextLength;
            _log.ScrollToCaret();
            ResetButtons();
            UpdatePrecheck();
        }

        void ResetButtons()
        {
            _btnRun.Enabled = _precheckOk && _scenarios.Count > 0 && !_batchRunning;
            _btnBatch.Enabled = _scenarios.Count > 0 && !_batchRunning;
            _btnStop.Enabled = false;
            _btnCheck.Enabled = true;
            _btnOpen.Enabled = _lastOutDir != null;
            _list.Enabled = true;
            _cboDev.Enabled = true;
            _numRepeat.Enabled = true;
            _progress.Value = 100;
        }

        void UpdateProgress()
        {
            if (_runner == null) return;
            TestStep step = _runner.CurrentStep;
            long elapsed = _runner.ElapsedMs;
            long total = _runner.Scenario.TotalMs;
            int stepNo = _runner.StepIndex + 1;
            int stepCount = _runner.Scenario.Steps.Count;
            if (step != null)
            {
                _lblStep.Text = "BƯỚC " + stepNo + "/" + stepCount + "  ·  " + step.Text;
            }
            long remain = Math.Max(0, total - elapsed);
            _lblCountdown.Text = "Còn " + (remain / 1000.0).ToString("0.0", CultureInfo.InvariantCulture) +
                                 " giây  ·  đã ghi " + (_runner.ElapsedMs / 1000.0).ToString("0.0", CultureInfo.InvariantCulture) + " giây";
            if (total > 0)
            {
                int pct = (int)Math.Min(100, elapsed * 100 / total);
                _progress.Value = Math.Max(0, Math.Min(100, pct));
            }
        }

        void OpenOutDir()
        {
            if (string.IsNullOrEmpty(_lastOutDir) || !Directory.Exists(_lastOutDir)) return;
            try { Process.Start("explorer.exe", "\"" + _lastOutDir + "\""); }
            catch (Exception e) { AppLog.Exception("test: open output", e); }
        }

        static string CreateRunDir(TestScenario s)
        {
            return CreateRunDir(s, null, 0);
        }

        static string CreateRunDir(TestScenario s, string root, int index)
        {
            if (string.IsNullOrEmpty(root)) root = Path.Combine(ProjectRoot(), "output");
            Directory.CreateDirectory(root);
            string prefix = index > 0 ? index.ToString("D2", CultureInfo.InvariantCulture) + "-" : "";
            string baseName = prefix + "test-" + SafeName(s.Id) + "-" +
                              DateTime.Now.ToString("yyyyMMdd-HHmmss", CultureInfo.InvariantCulture);
            string dir = Path.Combine(root, baseName);
            int n = 2;
            while (Directory.Exists(dir))
            {
                dir = Path.Combine(root, baseName + "-" + n.ToString(CultureInfo.InvariantCulture));
                n++;
            }
            Directory.CreateDirectory(dir);
            return dir;
        }

        static string CreateBatchDir()
        {
            string root = Path.Combine(ProjectRoot(), "output");
            Directory.CreateDirectory(root);
            string baseName = "batch-" + DateTime.Now.ToString("yyyyMMdd-HHmmss", CultureInfo.InvariantCulture);
            string dir = Path.Combine(root, baseName);
            int n = 2;
            while (Directory.Exists(dir))
            {
                dir = Path.Combine(root, baseName + "-" + n.ToString(CultureInfo.InvariantCulture));
                n++;
            }
            Directory.CreateDirectory(dir);
            return dir;
        }

        static string ProjectRoot()
        {
            string dir = AppDomain.CurrentDomain.BaseDirectory;
            for (int i = 0; i < 6; i++)
            {
                if (Directory.Exists(Path.Combine(dir, "firmware")) &&
                    Directory.Exists(Path.Combine(dir, "desktop")))
                {
                    return dir;
                }
                DirectoryInfo parent = Directory.GetParent(dir.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar));
                if (parent == null) break;
                dir = parent.FullName;
            }
            return AppDomain.CurrentDomain.BaseDirectory;
        }

        static string SafeName(string s)
        {
            if (string.IsNullOrEmpty(s)) return "test";
            var sb = new StringBuilder();
            foreach (char c in s)
            {
                sb.Append(Array.IndexOf(Path.GetInvalidFileNameChars(), c) >= 0 ? '_' : c);
            }
            return sb.ToString();
        }

        // ------------------------------------------------------------------
        // formatting / close
        // ------------------------------------------------------------------

        static string F(double? v)
        {
            return v.HasValue ? v.Value.ToString("0.0", CultureInfo.InvariantCulture) : "-";
        }

        static string P(double? v)
        {
            return v.HasValue ? (v.Value * 100.0).ToString("0.0", CultureInfo.InvariantCulture) + "%" : "-";
        }

        protected override void OnFormClosing(FormClosingEventArgs e)
        {
            if (_timer != null) _timer.Stop();
            if (_runner != null)
            {
                try { _runner.Stop("đóng cửa sổ test"); } catch (Exception) { }
                FinishUi();
            }
            else if (_batchRunning)
            {
                _batchAbort = true;
                FinishBatch(true);
            }
            _runner = null;
            if (_voice != null) _voice.Dispose();
            base.OnFormClosing(e);
        }
    }
}
