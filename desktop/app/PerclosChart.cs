using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Globalization;
using System.Windows.Forms;

namespace Drowsy.App
{
    /// <summary>
    /// PERCLOS trend for the selected boot.  The line is state-coloured so a
    /// high PERCLOS under UNRELIABLE still reads as data, not as a verdict.
    /// One SQL query per visible refresh; no Chart package.
    /// </summary>
    public sealed class PerclosChart : Control
    {
        const double WindowSec = 120.0;
        const double Threshold = 0.15;

        static readonly Font TitleFont = Ui.F(11f, FontStyle.Bold);
        static readonly Font SubFont = Ui.F(8f, FontStyle.Regular);
        static readonly Font AxisFont = Ui.F(7.5f, FontStyle.Regular);
        static readonly Font ValueFont = Ui.F(15f, FontStyle.Bold);

        static readonly Pen PenAwake = MakePen(Ui.Green);
        static readonly Pen PenDrowsy = MakePen(Ui.Amber);
        static readonly Pen PenMicro = MakePen(Ui.Red);
        static readonly Pen PenUnrel = MakePen(Ui.Slate);
        static readonly Pen PenOther = MakePen(Ui.Blue);

        struct Sample
        {
            public long Ms;
            public double Pcl;
            public string State;
        }

        readonly List<Sample> _samples = new List<Sample>();
        long _nowMs;

        public PerclosChart()
        {
            BackColor = Ui.Surface;
            DoubleBuffered = true;
            SetStyle(ControlStyles.OptimizedDoubleBuffer | ControlStyles.AllPaintingInWmPaint |
                     ControlStyles.UserPaint | ControlStyles.ResizeRedraw, true);
        }

        public void SetData(List<Dictionary<string, object>> rows, long nowMs)
        {
            _samples.Clear();
            if (rows != null)
            {
                foreach (var r in rows)
                {
                    object v;
                    if (!r.TryGetValue("perclos", out v) || v == null) continue;
                    double pcl;
                    try { pcl = Convert.ToDouble(v, CultureInfo.InvariantCulture); }
                    catch { continue; }

                    if (!r.TryGetValue("received_ms", out v) || v == null) continue;
                    long ms;
                    try { ms = Convert.ToInt64(v, CultureInfo.InvariantCulture); }
                    catch { continue; }

                    string st = "";
                    if (r.TryGetValue("st", out v) && v != null)
                    {
                        st = Convert.ToString(v, CultureInfo.InvariantCulture);
                    }
                    _samples.Add(new Sample { Ms = ms, Pcl = pcl, State = st });
                }
            }
            _samples.Sort((a, b) => a.Ms.CompareTo(b.Ms));
            _nowMs = nowMs > 0 ? nowMs : DateTimeOffset.UtcNow.ToUnixTimeMilliseconds();
            Invalidate();
        }

        public void Clear()
        {
            _samples.Clear();
            _nowMs = 0;
            Invalidate();
        }

        static Pen MakePen(Color c)
        {
            var p = new Pen(c, 2.2f);
            p.StartCap = LineCap.Round;
            p.EndCap = LineCap.Round;
            return p;
        }

        static Pen PenFor(string st)
        {
            switch (st)
            {
                case "AWAKE": return PenAwake;
                case "DROWSY": return PenDrowsy;
                case "MICROSLEEP": return PenMicro;
                case "UNRELIABLE": return PenUnrel;
                default: return PenOther;
            }
        }

        static string Pct(double v)
        {
            return (v * 100.0).ToString("0.0", CultureInfo.InvariantCulture) + "%";
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;

            var r = new Rectangle(0, 0, Width - 1, Height - 1);
            using (var path = Ui.Round(r, 10))
            using (var fill = new SolidBrush(Ui.Surface))
            using (var pen = new Pen(Ui.Border))
            {
                g.FillPath(fill, path);
                g.DrawPath(pen, path);
            }

            Ui.Text(g, "PERCLOS", TitleFont, Ui.Ink, 16, 10);

            string value = _samples.Count > 0 ? Pct(_samples[_samples.Count - 1].Pcl) : "-";
            Size vs = TextRenderer.MeasureText(value, ValueFont);
            TextRenderer.DrawText(g, value, ValueFont,
                new Point(Math.Max(16, Width - 16 - vs.Width), 8), Ui.Ink);

            Ui.Text(g, "last 2 min · state-coloured · drowsy ≥ 15%", SubFont, Ui.Muted, 16, 32);

            if (Width >= 820)
            {
                int lx = Width - 248;
                Ui.Text(g, "AWAKE", AxisFont, Ui.Green, lx, 34);
                lx += 46;
                Ui.Text(g, "DROWSY", AxisFont, Ui.Amber, lx, 34);
                lx += 52;
                Ui.Text(g, "MICROSLEEP", AxisFont, Ui.Red, lx, 34);
                lx += 66;
                Ui.Text(g, "UNRELIABLE", AxisFont, Ui.Slate, lx, 34);
            }

            var plot = new Rectangle(52, 58, Math.Max(1, Width - 70), Math.Max(1, Height - 88));
            if (plot.Width < 80 || plot.Height < 50)
            {
                return;
            }

            using (var b = new SolidBrush(Color.FromArgb(249, 250, 251)))
            {
                g.FillRectangle(b, plot);
            }

            using (var gp = new Pen(Ui.Border))
            {
                for (int i = 0; i <= 4; i++)
                {
                    int y = plot.Bottom - plot.Height * i / 4;
                    g.DrawLine(gp, plot.Left, y, plot.Right, y);
                }
            }

            for (int i = 0; i <= 4; i++)
            {
                int y = plot.Bottom - plot.Height * i / 4;
                string lab = (i * 25).ToString(CultureInfo.InvariantCulture);
                Size s = TextRenderer.MeasureText(lab, AxisFont);
                Ui.Text(g, lab, AxisFont, Ui.Muted, plot.Left - 8 - s.Width, y - 7);
            }

            Ui.Text(g, "-2m", AxisFont, Ui.Muted, plot.Left, plot.Bottom + 6);
            Ui.Text(g, "-1m", AxisFont, Ui.Muted, plot.Left + plot.Width / 2 - 8, plot.Bottom + 6);
            Ui.Text(g, "now", AxisFont, Ui.Muted, plot.Right - 18, plot.Bottom + 6);

            int ty = plot.Bottom - (int)(plot.Height * Threshold);
            using (var tp = new Pen(Ui.Amber, 1f) { DashStyle = DashStyle.Dash })
            {
                g.DrawLine(tp, plot.Left, ty, plot.Right, ty);
            }
            Ui.Text(g, "15%", AxisFont, Ui.Amber, plot.Left + 4, ty - 14);

            if (_samples.Count == 0)
            {
                Ui.Text(g, "waiting for telemetry", SubFont, Ui.Muted, plot.Left + 8, plot.Top + 8);
                return;
            }

            PointF? prev = null;
            long prevMs = 0;
            foreach (var s in _samples)
            {
                double t = (s.Ms - _nowMs) / 1000.0;
                if (t < -WindowSec) continue;
                if (t > 0) t = 0;
                float x = plot.Left + (float)((t + WindowSec) / WindowSec * plot.Width);
                float y = plot.Bottom - (float)(Math.Max(0.0, Math.Min(1.0, s.Pcl)) * plot.Height);
                var p = new PointF(x, y);
                if (prev.HasValue && s.Ms - prevMs <= 3000)
                {
                    g.DrawLine(PenFor(s.State), prev.Value, p);
                }
                prev = p;
                prevMs = s.Ms;
            }

            if (prev.HasValue)
            {
                Color dot = Ui.ForState(_samples[_samples.Count - 1].State);
                using (var b = new SolidBrush(dot))
                {
                    g.FillEllipse(b, prev.Value.X - 4, prev.Value.Y - 4, 8, 8);
                }
            }
        }
    }
}
