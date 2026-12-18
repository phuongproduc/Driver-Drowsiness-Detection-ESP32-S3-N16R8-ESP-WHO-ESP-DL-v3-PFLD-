using System;
using System.Collections.Generic;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Text;
using System.Threading;
using System.Windows.Forms;

namespace Drowsy.App
{
    /// <summary>
    /// The desktop operator's view of all four device channels.
    ///
    /// It is not a thin client for another server: this window *is* the server.
    /// It binds UDP 5000 and TCP 5001, subscribes to the MQTT broker, polls the
    /// device's own HTTP status page, and writes every row to SQLite.  That is
    /// the "app replaces the Python server" architecture, so the Python server
    /// must not be running at the same time.
    /// </summary>
    public sealed class MainForm : Form
    {
        IngestService _service;
        System.Windows.Forms.Timer _timer;

        // Live spoken reminder. The device's piezo is easy to miss when the rig
        // is not the focus of attention, so the alarm state is also announced in
        // Vietnamese by this workstation while it lasts.
        VoiceCues _voice;
        bool _voiceAlarm;
        long _voiceAlarmAt;

        // Header.
        Panel _topBar;
        Pill _pillRun;
        Button _btnStart;
        Button _btnTest;
        TestForm _testForm;

        // Connection settings.
        TextBox _txtUdp, _txtTcp, _txtMqttHost, _txtMqttPort, _txtDb, _txtHttp;
        CheckBox _chkUdp, _chkTcp, _chkMqtt;
        ComboBox _cboDevice;

        // State banner and channel cards.
        HeroCard _hero;
        Card _cardUdp, _cardTcp, _cardMqtt, _cardDevice;

        // Live tab.
        Label _lblUdpStats;
        DataGridView _gridLive;

        // Camera tab.
        CameraPanel _camera;

        // PERCLOS tab.
        PerclosChart _chart;

        // Events tab.
        DataGridView _gridEvents;

        // TCP tab.
        Label _lblTcpStats;
        DataGridView _gridBoots;

        // MQTT tab.
        Label _lblMqttStats;
        TextBox _txtMqtt;

        // Device HTTP tab.
        Button _btnPoll, _btnAck, _btnConnect, _btnScan;
        TextBox _txtDeviceIp;
        CheckBox _chkAutoPoll;
        Label _lblStatusErr;
        DataGridView _gridStatus;

        // Log tab.
        TextBox _txtLog;

        string _selectedDev;
        // Head-down display hysteresis: enter at 15 deg, leave below 9 deg.
        bool _headDown;
        int _headDownSince;
        string _lastLogText = "";
        string _lastMqttText = "";
        long _lastPollTick;
        int _lastAnnounceTick;
        volatile bool _polling;
        Dictionary<string, object> _lastStatus;
        AppConfig _cfg;
        readonly Font _bold9 = Ui.F(9f, FontStyle.Bold);

        public MainForm()
        {
            Text = "Drowsiness Monitor";
            // The layout below is written in 96-dpi pixels; AutoScaleMode.Dpi
            // multiplies it by the monitor's real scale factor so the window is
            // sharp and correctly sized at 125%/150% (app.manifest asks for
            // per-monitor awareness).  AutoScaleDimensions is set at the end of
            // the constructor -- see the note there.
            AutoScaleMode = AutoScaleMode.Dpi;
            MinimumSize = new Size(960, 620);
            Rectangle wa = Screen.PrimaryScreen.WorkingArea;
            Width = Math.Min(1240, wa.Width - 40);
            Height = Math.Min(840, wa.Height - 40);
            StartPosition = FormStartPosition.CenterScreen;
            BackColor = Ui.Bg;
            Font = Ui.F(9f, FontStyle.Regular);
            DoubleBuffered = true;

            BuildUi();
            ApplyConfig();

            // Set last: anything that lays out the form before this (font,
            // sizes, controls) resets AutoScaleDimensions to the current dpi,
            // and a 1.00 factor means no scaling at all.
            AutoScaleDimensions = new SizeF(96f, 96f);

            // The top bar is laid out manually.  BuildUi() runs before the form
            // has its final size, so do not rely on the panel's first Resize
            // event alone: at 125 % DPI that event can arrive while the client
            // width is still zero, leaving the Start button off the right edge.
            LayoutTopBar();
            Resize += delegate { LayoutTopBar(); };

            _timer = new System.Windows.Forms.Timer();
            _timer.Interval = 500;
            _timer.Tick += OnTick;

            _voice = new VoiceCues(AppDomain.CurrentDomain.BaseDirectory);
        }

        protected override void OnShown(EventArgs e)
        {
            base.OnShown(e);
            using (Graphics g = CreateGraphics())
            {
                AppLog.Line("ui: " + g.DpiX.ToString("0", CultureInfo.InvariantCulture) + " dpi, scale " +
                            (g.DpiX / 96.0).ToString("0.00", CultureInfo.InvariantCulture) +
                            ", client " + ClientSize.Width + "x" + ClientSize.Height);
            }

            // AutoScale runs at load, so the size picked in the constructor is
            // multiplied by the scale factor afterwards; on a 125% screen it
            // can end up taller than the work area.  Shrink and re-centre.
            Rectangle wa = Screen.FromControl(this).WorkingArea;
            if (Width > wa.Width || Height > wa.Height)
            {
                Width = Math.Min(Width, wa.Width);
                Height = Math.Min(Height, wa.Height);
                Location = new Point(wa.Left + (wa.Width - Width) / 2,
                                     wa.Top + (wa.Height - Height) / 2);
            }

            // Final layout pass after AutoScale and the work-area clamp.  This
            // is the position the operator actually sees.
            LayoutTopBar();

            if (_cfg != null && _cfg.AutoStart)
            {
                AppLog.Line("config: auto-starting the ingest (it was running when the window closed)");
                BeginInvoke(new Action(Toggle));
            }

            // Developer/automation seam: start monitoring if needed and open
            // the test window without a mouse click.  Normal launches never
            // set this variable.
            if (string.Equals(Environment.GetEnvironmentVariable("DROWSY_OPEN_TEST"), "1",
                              StringComparison.Ordinal))
            {
                BeginInvoke(new Action(delegate
                {
                    if (_service == null) Toggle();
                    if (_service != null) OpenTest();
                }));
            }
        }

        /// <summary>Copy the remembered settings into the controls.</summary>
        void ApplyConfig()
        {
            _cfg = AppConfig.Load(AppPaths.ConfigFile);
            _chkUdp.Checked = _cfg.UdpEnabled;
            _chkTcp.Checked = _cfg.TcpEnabled;
            _chkMqtt.Checked = _cfg.MqttEnabled;
            _txtUdp.Text = Num(_cfg.UdpPort);
            _txtTcp.Text = Num(_cfg.TcpPort);
            _txtMqttHost.Text = _cfg.MqttHost;
            _txtMqttPort.Text = Num(_cfg.MqttPort);
            _txtHttp.Text = Num(_cfg.DeviceHttpPort);
            if (_txtDeviceIp != null) _txtDeviceIp.Text = _cfg.DeviceIp;
            _txtDb.Text = _cfg.DbPath.Length > 0 ? _cfg.DbPath : AppPaths.DefaultDbFile;
            AppLog.Line("config: " + AppPaths.ConfigFile + (_cfg.AutoStart ? " (was running)" : ""));
        }

        /// <summary>
        /// Remember what the operator had set and whether the ingest was
        /// running.  Called on every start/stop as well as on close, so a
        /// power cut does not lose the last good settings.
        /// </summary>
        void SaveConfig(bool autoStart)
        {
            try
            {
                var c = new AppConfig();
                c.UdpEnabled = _chkUdp.Checked;
                c.TcpEnabled = _chkTcp.Checked;
                c.MqttEnabled = _chkMqtt.Checked;
                c.UdpPort = PortOr(_txtUdp.Text, _cfg.UdpPort);
                c.TcpPort = PortOr(_txtTcp.Text, _cfg.TcpPort);
                c.MqttPort = PortOr(_txtMqttPort.Text, _cfg.MqttPort);
                c.DeviceHttpPort = PortOr(_txtHttp.Text, _cfg.DeviceHttpPort);
                c.DeviceIp = _cfg.DeviceIp;
                c.MqttHost = _txtMqttHost.Text.Trim();
                if (c.MqttHost.Length == 0)
                {
                    c.MqttHost = "127.0.0.1";
                }
                c.DbPath = _txtDb.Text.Trim();
                c.AutoStart = autoStart;
                c.Save(AppPaths.ConfigFile);
                _cfg = c;
                AppLog.Line("config: saved (auto-start " + (autoStart ? "on" : "off") + ")");
            }
            catch (Exception e)
            {
                AppLog.Exception("config save", e);
            }
        }

        static int PortOr(string s, int fallback)
        {
            int v;
            return int.TryParse(s, out v) && v >= 1 && v <= 65535 ? v : fallback;
        }

        static string Num(int v)
        {
            return v.ToString(CultureInfo.InvariantCulture);
        }

        // ------------------------------------------------------------------
        // layout
        // ------------------------------------------------------------------

        static Label Lbl(string text, int width = 0)
        {
            var l = new Label();
            l.Text = text;
            l.AutoSize = width == 0;
            if (width > 0) l.Width = width;
            l.TextAlign = ContentAlignment.MiddleLeft;
            l.Margin = new Padding(4, 7, 2, 2);
            return l;
        }

        static Label Caption(string text)
        {
            Label l = Lbl(text);
            l.ForeColor = Ui.Muted;
            l.Font = Ui.F(8f, FontStyle.Bold);
            return l;
        }

        static TextBox Txt(string value, int width)
        {
            var t = new TextBox();
            t.Text = value;
            t.Width = width;
            t.BorderStyle = BorderStyle.FixedSingle;
            t.Margin = new Padding(0, 5, 10, 2);
            return t;
        }

        static DataGridView Grid(params string[] columns)
        {
            var g = new DataGridView();
            g.Dock = DockStyle.Fill;
            g.ReadOnly = true;
            g.AllowUserToAddRows = false;
            g.AllowUserToDeleteRows = false;
            g.AllowUserToResizeRows = false;
            g.RowHeadersVisible = false;
            g.AutoSizeColumnsMode = DataGridViewAutoSizeColumnsMode.Fill;
            g.SelectionMode = DataGridViewSelectionMode.FullRowSelect;
            g.BorderStyle = BorderStyle.None;
            g.CellBorderStyle = DataGridViewCellBorderStyle.SingleHorizontal;
            g.GridColor = Color.FromArgb(243, 244, 246);
            g.BackgroundColor = Ui.Surface;
            g.RowTemplate.Height = 27;
            g.ColumnHeadersHeight = 34;
            g.ColumnHeadersHeightSizeMode = DataGridViewColumnHeadersHeightSizeMode.DisableResizing;
            g.EnableHeadersVisualStyles = false;
            g.ColumnHeadersDefaultCellStyle.BackColor = Ui.DarkSoft;
            g.ColumnHeadersDefaultCellStyle.ForeColor = Color.White;
            g.ColumnHeadersDefaultCellStyle.SelectionBackColor = Ui.DarkSoft;
            g.ColumnHeadersDefaultCellStyle.Font = Ui.F(8.5f, FontStyle.Bold);
            g.DefaultCellStyle.Font = Ui.F(9f, FontStyle.Regular);
            g.DefaultCellStyle.ForeColor = Ui.Ink;
            g.DefaultCellStyle.SelectionBackColor = Color.FromArgb(219, 234, 254);
            g.DefaultCellStyle.SelectionForeColor = Ui.Ink;
            g.AlternatingRowsDefaultCellStyle.BackColor = Color.FromArgb(249, 250, 251);
            foreach (string c in columns)
            {
                var col = new DataGridViewTextBoxColumn();
                col.Name = c;
                col.HeaderText = c;
                col.SortMode = DataGridViewColumnSortMode.NotSortable;
                if (c == "state" || c == "st" || c == "obs") col.FillWeight = 170f;
                else if (c == "seq") col.FillWeight = 80f;
                else if (c == "dev") col.FillWeight = 120f;
                g.Columns.Add(col);
            }
            return g;
        }

        void BuildUi()
        {
            // ---- header ------------------------------------------------------
            _topBar = new Panel();
            _topBar.Dock = DockStyle.Top;
            _topBar.Height = 76;
            _topBar.BackColor = Ui.Dark;

            var title = new Label();
            title.Text = "Drowsiness Monitor";
            title.ForeColor = Color.White;
            title.Font = Ui.F(17f, FontStyle.Bold);
            title.AutoSize = true;
            title.Location = new Point(24, 12);

            var subtitle = new Label();
            subtitle.Text = "desktop ingest  ·  UDP / TCP / MQTT / SQLite";
            subtitle.ForeColor = Color.FromArgb(148, 163, 184);
            subtitle.Font = Ui.F(9f, FontStyle.Regular);
            subtitle.AutoSize = true;
            subtitle.Location = new Point(26, 44);

            _pillRun = new Pill();
            _pillRun.BackColor = Ui.Dark;
            _pillRun.Anchor = AnchorStyles.Top | AnchorStyles.Right;
            _pillRun.Set("STOPPED", Ui.Muted);

            _btnStart = new Button();
            _btnStart.Text = "Start monitoring";
            _btnStart.Width = 172;
            _btnStart.Height = 40;
            _btnStart.FlatStyle = FlatStyle.Flat;
            _btnStart.FlatAppearance.BorderSize = 0;
            _btnStart.BackColor = Ui.Green;
            _btnStart.ForeColor = Color.White;
            _btnStart.Font = Ui.F(9.5f, FontStyle.Bold);
            _btnStart.Cursor = Cursors.Hand;
            _btnStart.Anchor = AnchorStyles.Top | AnchorStyles.Right;
            _btnStart.Click += delegate { Toggle(); };

            _btnTest = new Button();
            _btnTest.Text = "Test mode";
            _btnTest.Width = 120;
            _btnTest.Height = 40;
            _btnTest.FlatStyle = FlatStyle.Flat;
            _btnTest.FlatAppearance.BorderSize = 0;
            _btnTest.BackColor = Ui.Blue;
            _btnTest.ForeColor = Color.White;
            _btnTest.Font = Ui.F(9f, FontStyle.Bold);
            _btnTest.Cursor = Cursors.Hand;
            _btnTest.Anchor = AnchorStyles.Top | AnchorStyles.Right;
            _btnTest.Enabled = false;
            _btnTest.Click += delegate { OpenTest(); };

            _topBar.Controls.Add(title);
            _topBar.Controls.Add(subtitle);
            _topBar.Controls.Add(_pillRun);
            _topBar.Controls.Add(_btnStart);
            _topBar.Controls.Add(_btnTest);
            _topBar.Resize += delegate { LayoutTopBar(); };

            // ---- settings ----------------------------------------------------
            var cfgBar = new Panel();
            cfgBar.Dock = DockStyle.Top;
            cfgBar.Height = 58;
            cfgBar.BackColor = Ui.Surface;

            var flow = new FlowLayoutPanel();
            flow.Dock = DockStyle.Fill;
            flow.WrapContents = false;
            flow.AutoScroll = true;
            flow.Padding = new Padding(18, 10, 12, 4);
            flow.BackColor = Ui.Surface;

            _chkUdp = new CheckBox { Text = "UDP", Checked = true, Width = 52, Margin = new Padding(0, 7, 2, 2) };
            _txtUdp = Txt("5000", 64);
            _chkTcp = new CheckBox { Text = "TCP", Checked = true, Width = 52, Margin = new Padding(6, 7, 2, 2) };
            _txtTcp = Txt("5001", 64);
            _chkMqtt = new CheckBox { Text = "MQTT", Checked = true, Width = 60, Margin = new Padding(6, 7, 2, 2) };
            _txtMqttHost = Txt("127.0.0.1", 110);
            _txtMqttPort = Txt("1194", 58);

            flow.Controls.Add(_chkUdp);
            flow.Controls.Add(_txtUdp);
            flow.Controls.Add(_chkTcp);
            flow.Controls.Add(_txtTcp);
            flow.Controls.Add(_chkMqtt);
            flow.Controls.Add(_txtMqttHost);
            flow.Controls.Add(Lbl(":", 8));
            flow.Controls.Add(_txtMqttPort);

            flow.Controls.Add(Caption("HTTP"));
            _txtHttp = Txt("80", 48);
            flow.Controls.Add(_txtHttp);

            flow.Controls.Add(Caption("SQLITE"));
            // Absolute and outside the working directory: the old bare name
            // silently wrote a second database when the exe was launched from
            // a different folder (see AppPaths).
            _txtDb = Txt(AppPaths.DefaultDbFile, 300);
            flow.Controls.Add(_txtDb);

            flow.Controls.Add(Caption("DEVICE"));
            _cboDevice = new ComboBox();
            _cboDevice.Width = 160;
            _cboDevice.DropDownStyle = ComboBoxStyle.DropDownList;
            _cboDevice.Margin = new Padding(0, 5, 4, 2);
            _cboDevice.SelectedIndexChanged += delegate
            {
                if (_cboDevice.SelectedItem != null)
                {
                    _selectedDev = _cboDevice.SelectedItem.ToString();
                    if (_service != null) { RefreshCards(); RefreshHero(); }
                }
            };
            flow.Controls.Add(_cboDevice);
            cfgBar.Controls.Add(flow);

            // ---- hero + channel cards ---------------------------------------
            var heroWrap = new Panel();
            heroWrap.Dock = DockStyle.Top;
            heroWrap.Height = 218;
            heroWrap.BackColor = Ui.Bg;
            heroWrap.Padding = new Padding(16, 12, 16, 6);

            var heroGrid = new TableLayoutPanel();
            heroGrid.Dock = DockStyle.Fill;
            heroGrid.ColumnCount = 2;
            heroGrid.RowCount = 1;
            heroGrid.BackColor = Ui.Bg;
            heroGrid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 60f));
            heroGrid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 40f));

            _hero = new HeroCard();
            _hero.Dock = DockStyle.Fill;
            _hero.Margin = new Padding(0, 0, 8, 0);

            var cards = new TableLayoutPanel();
            cards.Dock = DockStyle.Fill;
            cards.ColumnCount = 2;
            cards.RowCount = 2;
            cards.BackColor = Ui.Bg;
            cards.Margin = new Padding(8, 0, 0, 0);
            cards.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 50f));
            cards.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 50f));
            cards.RowStyles.Add(new RowStyle(SizeType.Percent, 50f));
            cards.RowStyles.Add(new RowStyle(SizeType.Percent, 50f));

            _cardUdp = new Card(); _cardUdp.Dock = DockStyle.Fill;
            _cardTcp = new Card(); _cardTcp.Dock = DockStyle.Fill;
            _cardMqtt = new Card(); _cardMqtt.Dock = DockStyle.Fill;
            _cardDevice = new Card(); _cardDevice.Dock = DockStyle.Fill;
            cards.Controls.Add(_cardUdp, 0, 0);
            cards.Controls.Add(_cardTcp, 1, 0);
            cards.Controls.Add(_cardMqtt, 0, 1);
            cards.Controls.Add(_cardDevice, 1, 1);

            heroGrid.Controls.Add(_hero, 0, 0);
            heroGrid.Controls.Add(cards, 1, 0);
            heroWrap.Controls.Add(heroGrid);

            // ---- tabs --------------------------------------------------------
            var tabs = new TabControl();
            tabs.Dock = DockStyle.Fill;
            tabs.Font = Ui.F(9.5f, FontStyle.Regular);
            tabs.Padding = new Point(18, 6);

            var tabLive = new TabPage("Live");
            tabLive.BackColor = Ui.Surface;
            tabLive.Padding = new Padding(8);
            _lblUdpStats = new Label { Dock = DockStyle.Top, Height = 26, Padding = new Padding(2, 6, 0, 0), ForeColor = Ui.Muted, Font = Ui.F(8.5f, FontStyle.Regular) };
            _gridLive = Grid("seq", "t ms", "state", "obs", "pcl", "cov", "iod", "pl", "pr", "nod", "yaw", "alm", "src");
            _gridLive.CellFormatting += ColorLiveCell;
            tabLive.Controls.Add(_gridLive);
            tabLive.Controls.Add(_lblUdpStats);

            // Camera next to Live: the preview exists to explain an UNRELIABLE
            // verdict (a covered lens, a face lit from behind), so it belongs
            // beside the telemetry rather than at the end of the strip.
            var tabCam = new TabPage("Camera");
            tabCam.BackColor = Ui.Surface;
            tabCam.Padding = new Padding(8);
            _camera = new CameraPanel();
            _camera.Dock = DockStyle.Fill;
            tabCam.Controls.Add(_camera);

            var tabPerclos = new TabPage("PERCLOS");
            tabPerclos.BackColor = Ui.Surface;
            tabPerclos.Padding = new Padding(8);
            _chart = new PerclosChart();
            _chart.Dock = DockStyle.Fill;
            tabPerclos.Controls.Add(_chart);

            var tabEvents = new TabPage("Events");
            tabEvents.BackColor = Ui.Surface;
            tabEvents.Padding = new Padding(8);
            _gridEvents = Grid("seq", "t ms", "kind", "state", "obs", "aux", "source", "recv ms");
            tabEvents.Controls.Add(_gridEvents);

            var tabTcp = new TabPage("TCP sessions");
            tabTcp.BackColor = Ui.Surface;
            tabTcp.Padding = new Padding(8);
            _lblTcpStats = new Label { Dock = DockStyle.Top, Height = 34, Padding = new Padding(2, 6, 0, 0), ForeColor = Ui.Muted, Font = Ui.F(8.5f, FontStyle.Regular) };
            _gridBoots = Grid("dev", "boot", "high-water", "acked-through", "gaps", "duplicates", "hello dropped", "hellos");
            tabTcp.Controls.Add(_gridBoots);
            tabTcp.Controls.Add(_lblTcpStats);

            var tabMqtt = new TabPage("MQTT");
            tabMqtt.BackColor = Ui.Surface;
            tabMqtt.Padding = new Padding(8);
            _lblMqttStats = new Label { Dock = DockStyle.Top, Height = 28, Padding = new Padding(2, 6, 0, 0), ForeColor = Ui.Muted, Font = Ui.F(8.5f, FontStyle.Regular) };
            _txtMqtt = new TextBox();
            _txtMqtt.Dock = DockStyle.Fill;
            _txtMqtt.Multiline = true;
            _txtMqtt.ReadOnly = true;
            _txtMqtt.ScrollBars = ScrollBars.Vertical;
            _txtMqtt.Font = new Font("Consolas", 9f);
            _txtMqtt.BorderStyle = BorderStyle.None;
            _txtMqtt.BackColor = Ui.Surface;
            tabMqtt.Controls.Add(_txtMqtt);
            tabMqtt.Controls.Add(_lblMqttStats);

            var tabDev = new TabPage("Device HTTP");
            tabDev.BackColor = Ui.Surface;
            tabDev.Padding = new Padding(8);
            var devTop = new FlowLayoutPanel();
            devTop.Dock = DockStyle.Top;
            devTop.Height = 38;
            devTop.Padding = new Padding(2, 4, 4, 4);
            _btnPoll = new Button { Text = "Poll /api/status", Width = 132, Height = 28, FlatStyle = FlatStyle.Flat };
            _btnPoll.Click += delegate { PollOnce(true); };
            _chkAutoPoll = new CheckBox { Text = "auto (1 s)", Checked = true, Width = 96, Margin = new Padding(8, 7, 4, 2) };
            _btnAck = new Button { Text = "POST /api/ack", Width = 124, Height = 28, FlatStyle = FlatStyle.Flat, Margin = new Padding(14, 1, 4, 2) };
            _btnAck.Click += delegate { DoAck(); };
            _lblStatusErr = new Label { AutoSize = true, Margin = new Padding(12, 8, 4, 2), ForeColor = Ui.Muted };
            // The board's address is only known once a packet arrives, and some
            // access points drop the discovery broadcast. This box is the manual
            // way in: type the address, press Connect, and the device is told
            // where this app is.
            _txtDeviceIp = new TextBox { Width = 118, Margin = new Padding(16, 5, 4, 2) };
            _btnConnect = new Button { Text = "Connect", Width = 84, Height = 26, FlatStyle = FlatStyle.Flat, Margin = new Padding(4, 1, 4, 2) };
            _btnConnect.Click += delegate { ConnectToDevice(); };
            // The board's address changes when it joins another network, and the
            // discovery broadcast is not reliable here, so offer a sweep of the
            // local subnet as the way to find it without anyone reading a router
            // page.
            _btnScan = new Button { Text = "Scan", Width = 64, Height = 26, FlatStyle = FlatStyle.Flat, Margin = new Padding(4, 1, 4, 2) };
            _btnScan.Click += delegate { ScanForDevice(); };
            devTop.Controls.Add(_btnPoll);
            devTop.Controls.Add(_chkAutoPoll);
            devTop.Controls.Add(_btnAck);
            devTop.Controls.Add(_lblStatusErr);
            devTop.Controls.Add(_txtDeviceIp);
            devTop.Controls.Add(_btnConnect);
            devTop.Controls.Add(_btnScan);
            _gridStatus = Grid("field", "value");
            tabDev.Controls.Add(_gridStatus);
            tabDev.Controls.Add(devTop);

            var tabLog = new TabPage("Protocol log");
            tabLog.BackColor = Ui.Surface;
            tabLog.Padding = new Padding(8);
            _txtLog = new TextBox();
            _txtLog.Dock = DockStyle.Fill;
            _txtLog.Multiline = true;
            _txtLog.ReadOnly = true;
            _txtLog.ScrollBars = ScrollBars.Both;
            _txtLog.WordWrap = false;
            _txtLog.Font = new Font("Consolas", 9f);
            _txtLog.BorderStyle = BorderStyle.None;
            _txtLog.BackColor = Ui.Surface;
            tabLog.Controls.Add(_txtLog);

            tabs.TabPages.Add(tabLive);
            tabs.TabPages.Add(tabCam);
            tabs.TabPages.Add(tabPerclos);
            tabs.TabPages.Add(tabEvents);
            tabs.TabPages.Add(tabTcp);
            tabs.TabPages.Add(tabMqtt);
            tabs.TabPages.Add(tabDev);
            tabs.TabPages.Add(tabLog);
            tabs.SelectedIndexChanged += delegate
            {
                if (tabs.SelectedTab == tabPerclos) RefreshPerclos();
            };

            // Dock order matters: add Fill first, then the Top panels.
            Controls.Add(tabs);
            Controls.Add(heroWrap);
            Controls.Add(cfgBar);
            Controls.Add(_topBar);

            ResetPanels();
            // While stopped, keep the card titles in step with the port boxes.
            _txtUdp.TextChanged += delegate { if (_service == null) ResetPanels(); };
            _txtTcp.TextChanged += delegate { if (_service == null) ResetPanels(); };
            _txtMqttPort.TextChanged += delegate { if (_service == null) ResetPanels(); };
        }

        void LayoutTopBar()
        {
            if (_topBar == null || _btnStart == null || _pillRun == null) return;
            if (_topBar.ClientSize.Width <= 0) return;

            int right = _topBar.ClientSize.Width - 24;
            _btnStart.Left = right - _btnStart.Width;
            _btnStart.Top = (_topBar.Height - _btnStart.Height) / 2;
            _pillRun.Left = _btnStart.Left - _pillRun.Width - 14;
            _pillRun.Top = (_topBar.Height - _pillRun.Height) / 2;
            _btnTest.Left = _pillRun.Left - _btnTest.Width - 12;
            _btnTest.Top = (_topBar.Height - _btnTest.Height) / 2;
        }

        // ------------------------------------------------------------------
        // start / stop
        // ------------------------------------------------------------------

        void Toggle()
        {
            if (_service != null)
            {
                StopAll();
                return;
            }
            IngestConfig cfg;
            try
            {
                cfg = ReadConfig();
            }
            catch (Exception e)
            {
                MessageBox.Show(this, "Bad setting: " + e.Message, "Cannot start",
                                MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return;
            }

            var svc = new IngestService(cfg);
            try
            {
                svc.Start();
            }
            catch (Exception e)
            {
                svc.Dispose();
                MessageBox.Show(this,
                    "Could not start the ingest.\r\n\r\n" + e.Message +
                    "\r\n\r\nA UDP/TCP port may already be in use (is the Python server running?).",
                    "Cannot start", MessageBoxButtons.OK, MessageBoxIcon.Error);
                return;
            }

            _service = svc;
            _service.TelemetryReceived += OnTelemetry;
            _service.EventReceived += delegate { };
            _service.DeviceSeen += OnDeviceSeen;
            SetRunning(true);
            _timer.Start();
            AppLog.Line("service started");
            SaveConfig(true);

            // Some access points drop the discovery broadcast, so the first
            // packet may never arrive. Speak first to the address the board used
            // last time: one POST is enough for it to start sending here.
            string lastIp = _cfg.DeviceIp;
            if (!string.IsNullOrEmpty(lastIp))
            {
                IngestService s = svc;
                ThreadPool.QueueUserWorkItem(delegate
                {
                    string err;
                    if (s.AnnouncePeer(lastIp, out err))
                    {
                        AppLog.Line("startup announce to " + lastIp);
                    }
                    else
                    {
                        AppLog.Line("startup announce to " + lastIp + " failed: " + (err ?? "unknown"));
                    }
                });
            }
        }

        void SetRunning(bool on)
        {
            _btnStart.Text = on ? "Stop monitoring" : "Start monitoring";
            _btnStart.BackColor = on ? Ui.Red : Ui.Green;
            _pillRun.Set(on ? "RUNNING" : "STOPPED", on ? Ui.Green : Ui.Muted);
            if (_btnTest != null) _btnTest.Enabled = on;
            SetConfigEnabled(!on);
            LayoutTopBar();
        }

        /// <summary>
        /// Open the scripted-test window.  The ingest service is the single
        /// source of telemetry for both windows, so monitoring must already be
        /// running; the test window never opens its own UDP/TCP listeners.
        /// </summary>
        void OpenTest()
        {
            if (_service == null)
            {
                MessageBox.Show(this, "Hãy bấm Start monitoring trước khi mở Test mode.",
                                "Test mode", MessageBoxButtons.OK, MessageBoxIcon.Information);
                return;
            }
            if (_testForm != null && !_testForm.IsDisposed)
            {
                _testForm.Activate();
                return;
            }

            string dev = _selectedDev;
            string forced = Environment.GetEnvironmentVariable("DROWSY_TEST_DEVICE");
            if (!string.IsNullOrEmpty(forced))
            {
                // Developer/automation seam: lets a fake UDP device be used
                // for a scripted test while the real board keeps running.
                dev = forced.Trim();
            }
            if (string.IsNullOrEmpty(dev))
            {
                var live = _service.LiveDevices();
                if (live.Count > 0)
                {
                    dev = live[0];
                }
                else
                {
                    var known = _service.Store.Devices();
                    if (known.Count > 0) dev = known[known.Count - 1];
                }
            }
            if (string.IsNullOrEmpty(dev))
            {
                MessageBox.Show(this, "Chưa có thiết bị nào gửi telemetry. Hãy chờ vài giây rồi thử lại.",
                                "Test mode", MessageBoxButtons.OK, MessageBoxIcon.Information);
                return;
            }

            string camera = Environment.GetEnvironmentVariable("DROWSY_TEST_CAMERA");
            if (string.IsNullOrEmpty(camera) && string.IsNullOrEmpty(forced))
            {
                // A fake UDP device has no camera on 127.0.0.1; only use the
                // ingest-learned camera for a real board.
                camera = CameraSource();
            }

            _testForm = new TestForm(_service, dev, camera);
            _testForm.FormClosed += delegate { _testForm = null; };
            _testForm.Show(this);
            AnnounceAlarm(false);
            AppLog.Line("test: window opened for " + dev + " camera=" + (camera ?? "none"));
        }

        // The camera endpoint lives on the IP the ingest learned from UDP/TCP
        // telemetry, on the port in the HTTP box (80 by default).
        string CameraSource()
        {
            if (_service == null) return null;
            string ip = _service.DeviceIp;
            if (string.IsNullOrEmpty(ip)) return null;
            int port;
            if (!int.TryParse(_txtHttp.Text.Trim(), NumberStyles.Integer,
                    CultureInfo.InvariantCulture, out port) || port < 1 || port > 65535)
            {
                port = 80;
            }
            return CameraClient.BuildBaseUrl(ip, port);
        }

        IngestConfig ReadConfig()
        {
            var c = new IngestConfig();
            c.UdpEnabled = _chkUdp.Checked;
            c.TcpEnabled = _chkTcp.Checked;
            c.MqttEnabled = _chkMqtt.Checked;
            if (c.UdpEnabled) c.UdpPort = ParsePort(_txtUdp.Text, "UDP port");
            if (c.TcpEnabled) c.TcpPort = ParsePort(_txtTcp.Text, "TCP port");
            c.MqttHost = _txtMqttHost.Text.Trim();
            if (c.MqttHost.Length == 0) c.MqttHost = "127.0.0.1";
            c.MqttPort = ParsePort(_txtMqttPort.Text, "MQTT port");
            c.DeviceHttpPort = ParsePort(_txtHttp.Text, "device HTTP port");
            c.DbPath = AppPaths.ResolveDb(_txtDb.Text);
            return c;
        }

        static int ParsePort(string s, string what)
        {
            int v;
            if (!int.TryParse(s, out v) || v < 1 || v > 65535)
            {
                throw new FormatException(what + " must be 1..65535");
            }
            return v;
        }

        void StopAll()
        {
            _timer.Stop();
            // Close the test window first: it shares TelemetryReceived with
            // this form and must write its result before the service dies.
            if (_testForm != null && !_testForm.IsDisposed)
            {
                _testForm.Close();
                _testForm = null;
            }
            if (_service != null)
            {
                _service.Dispose();
                _service = null;
            }
            // The timer is stopped now, so this is the last chance to stop the
            // preview worker; otherwise it would keep polling while the tab is open.
            if (_camera != null)
            {
                _camera.SetEngineRunning(false);
                _camera.Tick();
            }
            SetRunning(false);
            ResetPanels();
            AppLog.Line("service stopped");
            SaveConfig(false);
        }

        void SetConfigEnabled(bool on)
        {
            _txtUdp.Enabled = on;
            _txtTcp.Enabled = on;
            _txtMqttHost.Enabled = on;
            _txtMqttPort.Enabled = on;
            _txtHttp.Enabled = on;
            _txtDb.Enabled = on;
            _chkUdp.Enabled = on;
            _chkTcp.Enabled = on;
            _chkMqtt.Enabled = on;
        }

        void ResetPanels()
        {
            if (_cardUdp == null) return;
            string[] none = { "-", "-", "-", "-", "-", "-", "-", "-" };
            _cardUdp.Set("UDP " + _txtUdp.Text, "off", "not listening", Ui.Gray);
            _cardTcp.Set("TCP " + _txtTcp.Text, "off", "not listening", Ui.Gray);
            _cardMqtt.Set("MQTT " + _txtMqttPort.Text, "off", "not subscribed", Ui.Gray);
            _cardDevice.Set("DEVICE HTTP", "-", "no device", Ui.Gray);
            _headDown = false;
            _headDownSince = 0;
            _hero.Reason = "press Start monitoring";
            _hero.Unv = "";
            _hero.HeadDown = false;
            _hero.Stale = false;
            _hero.Set("STOPPED", Ui.Gray, false, "press Start monitoring", none);
            if (_chart != null) _chart.Clear();
        }

        void OnTelemetry(Telemetry t)
        {
            if (_selectedDev == null)
            {
                _selectedDev = t.Dev;
            }
        }

        // ------------------------------------------------------------------
        // refresh
        // ------------------------------------------------------------------

        static string Fmt(object v)
        {
            if (v == null) return "-";
            if (v is double) return ((double)v).ToString("0.###", CultureInfo.InvariantCulture);
            if (v is bool) return ((bool)v) ? "yes" : "no";
            return Convert.ToString(v, CultureInfo.InvariantCulture);
        }

        static string Pct(object v)
        {
            if (v == null) return "-";
            return (Convert.ToDouble(v, CultureInfo.InvariantCulture) * 100.0)
                .ToString("0.0", CultureInfo.InvariantCulture) + "%";
        }

        void OnTick(object sender, EventArgs e)
        {
            // Before the null check: the camera panel also has to learn that
            // monitoring stopped, and StopAll() runs while _service is already null.
            if (_camera != null)
            {
                _camera.SetEngineRunning(_service != null);
                _camera.SetSource(_service != null ? CameraSource() : null);
                _camera.Tick();
            }
            if (_service == null)
            {
                return;
            }
            // Until a packet proves the board heard us, keep re-announcing every
            // few seconds: it may still be booting when the app starts, and the
            // discovery broadcast is not reliable on every access point.
            if (_service.DeviceIp == null && !string.IsNullOrEmpty(_cfg.DeviceIp) &&
                Environment.TickCount - _lastAnnounceTick >= 5000)
            {
                _lastAnnounceTick = Environment.TickCount;
                IngestService svc = _service;
                string ip = _cfg.DeviceIp;
                ThreadPool.QueueUserWorkItem(delegate
                {
                    string err;
                    svc.AnnouncePeer(ip, out err);
                });
            }
            try
            {
                RefreshDevices();
                RefreshStatus();
                RefreshLive();
                if (_chart != null && _chart.Visible) RefreshPerclos();
                RefreshEvents();
                RefreshTcp();
                RefreshMqtt();
                RefreshLog();
                if (_chkAutoPoll.Checked && Environment.TickCount - _lastPollTick >= 1000)
                {
                    PollOnce(false);
                }
            }
            catch (Exception ex)
            {
                AppLog.Line("ui refresh: " + ex.Message);
            }
        }

        void RefreshStatus()
        {
            RefreshCards();
            RefreshHero();
        }

        void RefreshCards()
        {
            var h = _service.Health();
            DateTime seen = _service.DeviceSeenUtc;
            bool fresh = seen != DateTime.MinValue && (DateTime.UtcNow - seen).TotalSeconds < 3.0;
            long udp = Convert.ToInt64(h["udp_received"]);
            bool udpOn = fresh && udp > 0;
            _cardUdp.Set("UDP " + _txtUdp.Text,
                udpOn ? "receiving" : "waiting",
                udp + " pkt · " + h["udp_stored"] + " rows",
                udpOn ? Ui.Green : Ui.Amber);

            bool tcpOn = h["tcp_connected"] is bool && (bool)h["tcp_connected"];
            _cardTcp.Set("TCP " + _txtTcp.Text,
                tcpOn ? "connected" : "no link",
                h["tcp_connections"] + " conn · " + h["tcp_snapshots"] + " snapshots",
                tcpOn ? Ui.Green : Ui.Amber);

            bool mqOn = h["mqtt_connected"] is bool && (bool)h["mqtt_connected"];
            _cardMqtt.Set("MQTT " + _txtMqttPort.Text,
                mqOn ? "connected" : "down",
                _txtMqttHost.Text + " · " + h["mqtt_received"] + " msg",
                mqOn ? Ui.Green : Ui.Red);

            string ip = _service.DeviceIp;
            bool devOn = fresh && !string.IsNullOrEmpty(ip);
            _cardDevice.Set("DEVICE HTTP",
                string.IsNullOrEmpty(ip) ? "-" : ip,
                "port " + _txtHttp.Text + (devOn ? " · online" : " · no device"),
                devOn ? Ui.Green : Ui.Gray);
        }

        static double? Num(Dictionary<string, object> row, string key)
        {
            object v;
            if (row == null || !row.TryGetValue(key, out v) || v == null) return null;
            return Convert.ToDouble(v, CultureInfo.InvariantCulture);
        }

        /// <summary>Percent without the decimal, for the compact eye columns.</summary>
        static string Pct0(object v)
        {
            if (v == null) return "-";
            return (Convert.ToDouble(v, CultureInfo.InvariantCulture) * 100.0)
                .ToString("0", CultureInfo.InvariantCulture);
        }

        /// <summary>Compact age for the hero subtitle and stale banner.</summary>
        static string AgeShort(long ms)
        {
            if (ms < 1000) return ms + " ms";
            if (ms < 60000) return (ms / 1000.0).ToString("0.0", CultureInfo.InvariantCulture) + " s";
            if (ms < 3600000) return (ms / 60000.0).ToString("0", CultureInfo.InvariantCulture) + " min";
            return (ms / 3600000.0).ToString("0.0", CultureInfo.InvariantCulture) + " h";
        }

        static string ObsShort(string obs)
        {
            switch (obs)
            {
                case "OBSERVABLE": return "OK";
                case "EYES_HIDDEN": return "HIDDEN";
                case "FACE_LOST": return "NO FACE";
                case "TOO_SMALL": return "SMALL";
                case "TOO_CLOSE": return "CLOSE";
                case "WARMUP": return "WARMUP";
                default: return string.IsNullOrEmpty(obs) ? "-" : obs;
            }
        }

        static string ObsReason(string obs)
        {
            switch (obs)
            {
                case "EYES_HIDDEN": return "eyes hidden — raise the camera or add light";
                case "FACE_LOST": return "no face in view — align the camera";
                case "TOO_SMALL": return "face too small — move closer";
                case "TOO_CLOSE": return "too close — move back to 50–60 cm";
                case "WARMUP": return "warming up — hold still";
                default: return "only partial eye data — hold still";
            }
        }

        /// <summary>The firmware's UNVERIFIED stage, carried in the raw payload.</summary>
        static string UnvOf(Dictionary<string, object> row)
        {
            object p;
            if (row == null || !row.TryGetValue("payload", out p) || !(p is string)) return "IDLE";
            object raw;
            if (!Json.TryParse((string)p, out raw)) return "IDLE";
            Dictionary<string, object> o = Json.AsObject(raw);
            object v;
            if (o != null && o.TryGetValue("unv", out v) && v is string) return (string)v;
            return "IDLE";
        }

        void HeroWaiting()
        {
            AnnounceAlarm(false);
            _headDown = false;
            _headDownSince = 0;
            _hero.Reason = "listening · no telemetry yet";
            _hero.Unv = "";
            _hero.HeadDown = false;
            _hero.Stale = false;
            _hero.Set("WAITING", Ui.Amber, false, "listening · no telemetry yet",
                new[] { "-", "-", "-", "-", "-", "-", "-", "-" });
        }

        void RefreshHero()
        {
            if (_service == null || _selectedDev == null)
            {
                HeroWaiting();
                return;
            }
            Dictionary<string, object> t = _service.Store.Latest(_selectedDev);
            if (t == null)
            {
                HeroWaiting();
                return;
            }

            string st = Convert.ToString(t["st"], CultureInfo.InvariantCulture);
            string obs = Convert.ToString(t["obs"], CultureInfo.InvariantCulture);
            string unv = UnvOf(t);
            bool alarm = Convert.ToInt64(t["alarm"], CultureInfo.InvariantCulture) != 0;
            double? pcl = Num(t, "perclos");
            double? cov = Num(t, "coverage");
            double? nod = Num(t, "nod");
            double? yaw = Num(t, "yaw");
            long age = Math.Max(0, Store.Now() - Convert.ToInt64(t["received_ms"], CultureInfo.InvariantCulture));
            string sub = "seq " + Fmt(t["seq"]) + " · " + Fmt(t["source"]) + " · " + AgeShort(age) + " ago";

            // A gap this large means the device is offline; never dress the last
            // row up as a live verdict.
            if (age > 10000)
            {
                AnnounceAlarm(false);
                _headDown = false;
                _headDownSince = 0;
                _hero.Stale = true;
                _hero.Unv = "IDLE";
                _hero.HeadDown = false;
                _hero.Reason = "no telemetry for " + AgeShort(age) + " — device offline";
                _hero.Set("UNRELIABLE", Ui.Slate, false, sub,
                    new[] { "-", "-", "-", "-", "-", "-", "-", "-" });
                return;
            }
            _hero.Stale = false;

            // 15 deg enter / 9 deg leave, matching the firmware's head-down gate.
            // A null pose (face lost) cannot show a head-down badge.
            bool down = nod.HasValue && (_headDown ? nod.Value >= 9.0 : nod.Value >= 15.0);
            _headDown = down;
            if (down)
            {
                if (_headDownSince == 0) _headDownSince = Environment.TickCount;
            }
            else
            {
                _headDownSince = 0;
            }
            double downSec = _headDownSince == 0 ? 0.0 : (Environment.TickCount - _headDownSince) / 1000.0;
            bool headBadge = down || unv == "PROMPT" || unv == "ALARM";

            string reason;
            if (st == "MICROSLEEP")
            {
                reason = "eyes closed continuously — alarm latched";
            }
            else if (st == "DROWSY")
            {
                reason = "eyes closing " + Pct(pcl) + " of the last minute (≥ 15%)";
            }
            else if (unv == "ALARM")
            {
                reason = "head down 30 s+ · eyes not visible · unverified alarm";
            }
            else if (unv == "PROMPT")
            {
                reason = "head down 10 s+ · eyes not visible · look up";
            }
            else if (headBadge)
            {
                reason = "head down " + downSec.ToString("0.0", CultureInfo.InvariantCulture) + " s · " +
                         (obs == "OBSERVABLE" ? "eyes visible" : "eyes not visible");
            }
            else if (st == "UNRELIABLE")
            {
                if (obs == "OBSERVABLE" && cov.HasValue && cov.Value < 50.0)
                    reason = "coverage " + Pct(cov) + " (need 50%) — move closer";
                else if (obs == "OBSERVABLE")
                    reason = "warming up — hold still";
                else
                    reason = ObsReason(obs) + (cov.HasValue ? " · coverage " + Pct(cov) + " (need 50%)" : "");
                if (alarm) reason += " · alarm latched from earlier";
            }
            else if (st == "AWAKE")
            {
                if (obs == "TOO_CLOSE")
                {
                    reason = ObsReason(obs);
                    if (alarm) reason += " · alarm latched from earlier";
                }
                else
                {
                    reason = "PERCLOS " + Pct(pcl) + " · coverage " + Pct(cov);
                    if (alarm) reason += " · alarm latched from earlier";
                }
            }
            else
            {
                reason = "listening · no telemetry yet";
            }

            Color heroColor = Ui.ForState(st);
            if (st == "UNRELIABLE")
            {
                if (unv == "ALARM") heroColor = Ui.Red;
                else if (unv == "PROMPT" || down) heroColor = Ui.Amber;
            }

            string nodText = nod.HasValue
                ? nod.Value.ToString("0.0", CultureInfo.InvariantCulture) + "°"
                : "-";
            string yawText = yaw.HasValue
                ? yaw.Value.ToString("0.0", CultureInfo.InvariantCulture) + "°"
                : "-";
            string yawnsText = Fmt(t["yawns"]);
            string yawns60Text = Fmt(t["yawns_60"]);

            _hero.Reason = reason;
            _hero.Unv = unv;
            _hero.HeadDown = headBadge;
            AnnounceAlarm(st == "MICROSLEEP" || st == "DROWSY");
            _hero.Set(st, heroColor, alarm, sub, new[]
            {
                Pct(pcl),
                Pct(cov),
                Pct0(t["p_left"]) + "% / " + Pct0(t["p_right"]) + "%",
                nodText,
                yawText,
                yawnsText,
                yawns60Text,
                ObsShort(obs)
            });
        }

        /// <summary>
        /// Speak a short "mở mắt" reminder while the device is in an alarm
        /// state, and shut up the moment it clears. The first cue fires on the
        /// transition; while the alarm latches the cue repeats every 4 s so a
        /// single missed syllable is not the whole alert.
        /// </summary>
        void AnnounceAlarm(bool active)
        {
            // Test mode has its own voice cues ("nhắm mắt", "mở mắt", ...).
            // The alarm cue would talk over them and confuse the operator, so
            // the app's alarm voice stays quiet while the test window is open.
            // The buzzer on the device is unaffected.
            if (_testForm != null && !_testForm.IsDisposed)
            {
                if (_voiceAlarm)
                {
                    _voice.Stop();
                    _voiceAlarm = false;
                    _voiceAlarmAt = 0;
                }
                return;
            }
            if (!active)
            {
                if (_voiceAlarm)
                {
                    _voice.Stop();
                    _voiceAlarm = false;
                    _voiceAlarmAt = 0;
                }
                return;
            }
            long now = Environment.TickCount;
            if (!_voiceAlarm || now - _voiceAlarmAt >= 4000)
            {
                _voice.Play("mo_mat");
                _voiceAlarm = true;
                _voiceAlarmAt = now;
            }
        }

        void ColorLiveCell(object sender, DataGridViewCellFormattingEventArgs e)
        {
            if (e.RowIndex < 0 || e.ColumnIndex < 0) return;
            string name = _gridLive.Columns[e.ColumnIndex].Name;
            if (name == "state")
            {
                string st = Convert.ToString(e.Value, CultureInfo.InvariantCulture);
                e.CellStyle.ForeColor = Ui.ForState(st);
                e.CellStyle.Font = _bold9;
            }
            else if (name == "alm")
            {
                long v;
                long.TryParse(Convert.ToString(e.Value, CultureInfo.InvariantCulture), out v);
                e.CellStyle.ForeColor = v != 0 ? Ui.Red : Ui.Muted;
                if (v != 0) e.CellStyle.Font = _bold9;
            }
        }

        void RefreshDevices()
        {
            var devs = _service.Store.Devices();
            if (devs.Count == 0)
            {
                return;
            }
            bool changed = devs.Count != _cboDevice.Items.Count;
            if (!changed)
            {
                for (int i = 0; i < devs.Count; i++)
                {
                    if (!Equals(devs[i], _cboDevice.Items[i])) { changed = true; break; }
                }
            }
            if (changed)
            {
                string keep = _selectedDev;
                _cboDevice.Items.Clear();
                foreach (string d in devs) _cboDevice.Items.Add(d);
                if (keep != null && _cboDevice.Items.Contains(keep)) _cboDevice.SelectedItem = keep;
                else _cboDevice.SelectedIndex = 0;
            }
            if (_selectedDev == null && _cboDevice.SelectedItem != null)
            {
                _selectedDev = _cboDevice.SelectedItem.ToString();
            }
        }

        void FillGrid(DataGridView g, List<Dictionary<string, object>> rows, string[] keys)
        {
            g.SuspendLayout();
            g.Rows.Clear();
            foreach (var r in rows)
            {
                var cells = new object[keys.Length];
                for (int i = 0; i < keys.Length; i++)
                {
                    object v;
                    r.TryGetValue(keys[i], out v);
                    cells[i] = Fmt(v);
                }
                g.Rows.Add(cells);
            }
            g.ResumeLayout();
        }

        void RefreshLive()
        {
            if (_selectedDev == null)
            {
                _lblUdpStats.Text = "waiting for the first datagram on UDP " + _txtUdp.Text + " ...";
                return;
            }
            var rows = _service.Store.RecentTelemetry(_selectedDev, 50);
            var loss = _service.Store.TelemetryLoss(_selectedDev, BootOf(_selectedDev));
            _lblUdpStats.Text = string.Format(CultureInfo.InvariantCulture,
                "dev {0}   rows {1}   udp datagrams {2}   distinct {3}   lost {4} ({5})",
                _selectedDev, rows.Count, loss["datagrams"], loss["distinct"], loss["lost"],
                loss["loss_fraction"] == null ? "-" : ((double)loss["loss_fraction"]).ToString("P2", CultureInfo.InvariantCulture));
            FillGrid(_gridLive, rows, new[]
            {
                "seq", "t_ms", "st", "obs", "perclos", "coverage", "iod", "p_left", "p_right",
                "nod", "yaw", "alarm", "source"
            });
        }

        void RefreshPerclos()
        {
            if (_chart == null) return;
            if (_service == null || _selectedDev == null)
            {
                _chart.Clear();
                return;
            }
            long now = Store.Now();
            _chart.SetData(_service.Store.PerclosSeries(_selectedDev, BootOf(_selectedDev), now - 120000, 600), now);
        }

        long BootOf(string dev)
        {
            var sess = _service.Store.Sessions(50);
            foreach (var s in sess)
            {
                if (Equals(s["dev"], dev)) return Convert.ToInt64(s["boot"]);
            }
            return 0;
        }

        void RefreshEvents()
        {
            if (_selectedDev == null) return;
            var rows = _service.Store.Events(_selectedDev, null, 0, 100);
            FillGrid(_gridEvents, rows, new[] { "seq", "t_ms", "kind", "st", "obs", "aux", "source", "received_ms" });
        }

        void RefreshTcp()
        {
            var h = _service.Health();
            _lblTcpStats.Text = string.Format(CultureInfo.InvariantCulture,
                "connections {0}   lines {1}   snapshots {2}   events {3}   bad {4}   orphans {5}   too_long {6}",
                h["tcp_connections"], h["tcp_lines"], h["tcp_snapshots"], h["tcp_events"],
                h["tcp_bad"], h["tcp_orphans"], h["tcp_too_long"]);

            var rows = new List<Dictionary<string, object>>();
            foreach (BootState st in _service.Registry.Snapshot())
            {
                var r = new Dictionary<string, object>(StringComparer.Ordinal);
                r["dev"] = st.Dev;
                r["boot"] = st.Boot;
                r["high_water"] = st.HighWater;
                r["acked"] = st.AckSentThrough;
                r["gaps"] = st.GapsObserved;
                r["duplicates"] = st.Duplicates;
                r["hello_dropped"] = st.HelloDropped;
                r["hellos"] = st.HelloSeen;
                rows.Add(r);
            }
            FillGrid(_gridBoots, rows, new[]
            { "dev", "boot", "high_water", "acked", "gaps", "duplicates", "hello_dropped", "hellos" });
        }

        void RefreshMqtt()
        {
            var h = _service.Health();
            _lblMqttStats.Text = string.Format(CultureInfo.InvariantCulture,
                "broker {0}:{1}   {2}   received {3}   rejected {4}   LWT/offline {5}",
                _txtMqttHost.Text, _txtMqttPort.Text,
                h["mqtt_connected"] is bool && (bool)h["mqtt_connected"] ? "connected" : "down",
                h["mqtt_received"], h["mqtt_rejected"], h["mqtt_offline"]);

            var lines = new List<string>();
            foreach (string line in AppLog.Recent(1500))
            {
                if (line.IndexOf("mqtt", StringComparison.OrdinalIgnoreCase) >= 0)
                {
                    lines.Add(line);
                }
            }
            if (lines.Count > 200)
            {
                lines.RemoveRange(0, lines.Count - 200);
            }
            string text = string.Join("\r\n", lines.ToArray());
            if (text != _lastMqttText)
            {
                _lastMqttText = text;
                _txtMqtt.Text = text;
                _txtMqtt.SelectionStart = _txtMqtt.TextLength;
                _txtMqtt.ScrollToCaret();
            }
        }

        void RefreshLog()
        {
            var lines = AppLog.Recent(400);
            string text = string.Join("\r\n", lines.ToArray());
            if (text != _lastLogText)
            {
                _lastLogText = text;
                _txtLog.Text = text;
                _txtLog.SelectionStart = _txtLog.TextLength;
                _txtLog.ScrollToCaret();
            }
        }

        // ------------------------------------------------------------------
        // device HTTP
        // ------------------------------------------------------------------

        void PollOnce(bool reportErrors)
        {
            if (_service == null || _polling) return;
            _polling = true;
            _lastPollTick = Environment.TickCount;
            // The device HTTP call can take up to HttpTimeoutMs.  Doing it on
            // the UI thread would freeze the window for that long whenever the
            // board is off, so the request runs on the pool and only the result
            // comes back here.
            IngestService svc = _service;
            ThreadPool.QueueUserWorkItem(delegate
            {
                string err;
                Dictionary<string, object> st;
                try
                {
                    st = svc.PollStatus(out err);
                }
                catch (Exception e)
                {
                    st = null;
                    err = e.Message;
                }
                try
                {
                    if (!IsDisposed)
                    {
                        BeginInvoke((Action)delegate { ApplyStatus(st, err, reportErrors); });
                    }
                }
                catch (Exception)
                {
                }
                finally
                {
                    _polling = false;
                }
            });
        }

        void ApplyStatus(Dictionary<string, object> st, string err, bool reportErrors)
        {
            if (st == null)
            {
                _lblStatusErr.Text = "status: " + err;
                if (reportErrors)
                {
                    MessageBox.Show(this, err, "Poll failed", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                }
                return;
            }
            _lastStatus = st;
            _lblStatusErr.Text = "status: ok";
            var rows = new List<Dictionary<string, object>>();
            foreach (var kv in st)
            {
                var r = new Dictionary<string, object>(StringComparer.Ordinal);
                r["field"] = kv.Key;
                r["value"] = kv.Value;
                rows.Add(r);
            }
            FillGrid(_gridStatus, rows, new[] { "field", "value" });
        }

        void OnDeviceSeen(string ip)
        {
            // Fires when the ingest first sees a board, and again whenever its
            // address changes. That is exactly when the device needs to be told
            // where to send: it remembers the last announcer in NVS, so this
            // also keeps the next cold boot working without any discovery.
            IngestService svc = _service;
            if (svc == null) return;
            try
            {
                BeginInvoke((Action)delegate
                {
                    if (_cfg == null || _cfg.DeviceIp == ip) return;
                    _cfg.DeviceIp = ip;
                    if (_txtDeviceIp != null) _txtDeviceIp.Text = ip;
                    SaveConfig(true);
                });
            }
            catch (Exception) { }
            ThreadPool.QueueUserWorkItem(delegate
            {
                string err;
                if (svc.AnnouncePeer(ip, out err))
                {
                    AppLog.Line("peer announced to " + ip);
                }
                else
                {
                    AppLog.Line("peer announce to " + ip + " failed: " + (err ?? "unknown"));
                }
            });
        }

        void ScanForDevice()
        {
            if (_service == null)
            {
                MessageBox.Show(this, "Start the monitoring first.", "Not running");
                return;
            }
            int port = _cfg.DeviceHttpPort;
            _btnScan.Enabled = false;
            AppLog.Line("scan: asking the local subnet for a board");
            ThreadPool.QueueUserWorkItem(delegate
            {
                string ip = DeviceScan.Find(port, 250);
                try
                {
                    BeginInvoke((Action)delegate
                    {
                        _btnScan.Enabled = true;
                        if (ip == null)
                        {
                            AppLog.Line("scan: no board answered");
                            MessageBox.Show(this,
                                "No board answered on this network.\r\n\r\n" +
                                "Check that the PC and the board are on the same Wi-Fi " +
                                "(or the board's drowsy-preview access point), then scan again.",
                                "Scan", MessageBoxButtons.OK, MessageBoxIcon.Information);
                            return;
                        }
                        AppLog.Line("scan: found " + ip);
                        _txtDeviceIp.Text = ip;
                        ConnectToDevice();
                    });
                }
                catch (Exception)
                {
                    // The window closed while the sweep was running; nothing left
                    // to update and nothing to report.
                }
            });
        }

        void ConnectToDevice()
        {
            if (_service == null)
            {
                MessageBox.Show(this, "Start the monitoring first.", "Not running");
                return;
            }
            string ip = _txtDeviceIp.Text.Trim();
            if (ip.Length == 0)
            {
                MessageBox.Show(this, "Type the board's address, for example 192.168.1.236.",
                                "No address");
                return;
            }
            _cfg.DeviceIp = ip;
            SaveConfig(true);
            IngestService svc = _service;
            ThreadPool.QueueUserWorkItem(delegate
            {
                string err;
                if (svc.AnnouncePeer(ip, out err))
                {
                    AppLog.Line("manual announce to " + ip);
                }
                else
                {
                    AppLog.Line("manual announce to " + ip + " failed: " + (err ?? "unknown"));
                }
            });
        }

        void DoAck()
        {
            if (_service == null)
            {
                MessageBox.Show(this, "Start the service first.", "Not running");
                return;
            }
            string err;
            bool ok = _service.AckDevice(out err);
            if (!ok)
            {
                MessageBox.Show(this, err, "Ack failed", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return;
            }
            AppLog.Line("http: device acknowledged from the desktop");
        }

        protected override void OnFormClosing(FormClosingEventArgs e)
        {
            SaveConfig(_service != null);
            if (_testForm != null && !_testForm.IsDisposed)
            {
                _testForm.Close();
                _testForm = null;
            }
            if (_camera != null) _camera.StopNow();
            if (_voice != null)
            {
                _voice.Dispose();
                _voice = null;
            }
            if (_service != null)
            {
                _service.Dispose();
                _service = null;
            }
            base.OnFormClosing(e);
        }
    }
}
