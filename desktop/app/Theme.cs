using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Text;
using System.Globalization;
using System.Windows.Forms;

namespace Drowsy.App
{
    /// <summary>Colours and small painted controls for the operator window.</summary>
    internal static class Ui
    {
        public static readonly Color Bg = Color.FromArgb(243, 244, 246);
        public static readonly Color Surface = Color.White;
        public static readonly Color Border = Color.FromArgb(229, 231, 235);
        public static readonly Color Ink = Color.FromArgb(17, 24, 39);
        public static readonly Color Muted = Color.FromArgb(107, 114, 128);
        public static readonly Color Dark = Color.FromArgb(15, 23, 42);
        public static readonly Color DarkSoft = Color.FromArgb(30, 41, 59);

        public static readonly Color Green = Color.FromArgb(22, 163, 74);
        public static readonly Color Amber = Color.FromArgb(217, 119, 6);
        public static readonly Color Red = Color.FromArgb(220, 38, 38);
        public static readonly Color Blue = Color.FromArgb(37, 99, 235);
        public static readonly Color Gray = Color.FromArgb(107, 114, 128);
        /// <summary>UNRELIABLE: no verdict, deliberately cooler than AWAKE.</summary>
        public static readonly Color Slate = Color.FromArgb(71, 85, 105);

        public static Font F(float points, FontStyle style)
        {
            return new Font("Segoe UI", points, style);
        }

        public static Color ForState(string state)
        {
            switch (state)
            {
                case "AWAKE": return Green;
                case "DROWSY": return Amber;
                case "MICROSLEEP": return Red;
                case "UNRELIABLE": return Slate;
                case "INIT":
                case "WARMUP": return Blue;
                default: return Gray;
            }
        }

        public static Color Tint(Color c, double amount)
        {
            return Color.FromArgb(
                255,
                (int)(255 - (255 - c.R) * amount),
                (int)(255 - (255 - c.G) * amount),
                (int)(255 - (255 - c.B) * amount));
        }

        public static GraphicsPath Round(Rectangle r, int radius)
        {
            var p = new GraphicsPath();
            int d = radius * 2;
            p.AddArc(r.X, r.Y, d, d, 180, 90);
            p.AddArc(r.Right - d, r.Y, d, d, 270, 90);
            p.AddArc(r.Right - d, r.Bottom - d, d, d, 0, 90);
            p.AddArc(r.X, r.Bottom - d, d, d, 90, 90);
            p.CloseFigure();
            return p;
        }

        public static void Text(Graphics g, string s, Font font, Color color, int x, int y)
        {
            g.TextRenderingHint = TextRenderingHint.ClearTypeGridFit;
            using (var b = new SolidBrush(color))
            {
                g.DrawString(s, font, b, x, y);
            }
        }
    }

    /// <summary>Rounded connection card: title, big value, detail, status dot.</summary>
    public sealed class Card : Control
    {
        // Cached: per-paint Font allocation is unnecessary churn at 2 Hz.
        static readonly Font TitleFont = Ui.F(8.5f, FontStyle.Bold);
        static readonly Font ValueFont = Ui.F(13f, FontStyle.Bold);
        static readonly Font DetailFont = Ui.F(8f, FontStyle.Regular);

        public string Title = "";
        public string Value = "-";
        public string Detail = "";
        public Color Dot = Ui.Gray;

        public Card()
        {
            BackColor = Ui.Bg;
            DoubleBuffered = true;
            SetStyle(ControlStyles.OptimizedDoubleBuffer | ControlStyles.AllPaintingInWmPaint |
                     ControlStyles.UserPaint | ControlStyles.ResizeRedraw, true);
            Margin = new Padding(5);
        }

        public void Set(string title, string value, string detail, Color dot)
        {
            Title = title;
            Value = value;
            Detail = detail;
            Dot = dot;
            Invalidate();
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            var r = new Rectangle(0, 0, Width - 1, Height - 1);
            using (var path = Ui.Round(r, 9))
            using (var fill = new SolidBrush(Ui.Surface))
            using (var pen = new Pen(Ui.Border))
            {
                g.FillPath(fill, path);
                g.DrawPath(pen, path);
            }
            using (var dot = new SolidBrush(Dot))
            {
                g.FillEllipse(dot, 16, 17, 10, 10);
            }
            Ui.Text(g, Title, TitleFont, Ui.Muted, 34, 14);
            Ui.Text(g, Value, ValueFont, Ui.Ink, 16, 34);
            Ui.Text(g, Detail, DetailFont, Ui.Muted, 16, 62);
        }
    }

    /// <summary>Rounded label with a solid fill, used for RUNNING / ALARM.</summary>
    public sealed class Pill : Control
    {
        public Color Fill = Ui.Gray;

        public Pill()
        {
            BackColor = Ui.Bg;
            Height = 26;
            Font = Ui.F(8f, FontStyle.Bold);
            DoubleBuffered = true;
            SetStyle(ControlStyles.OptimizedDoubleBuffer | ControlStyles.AllPaintingInWmPaint |
                     ControlStyles.UserPaint | ControlStyles.ResizeRedraw, true);
        }

        public void Set(string text, Color fill)
        {
            Text = text;
            Fill = fill;
            Width = TextRenderer.MeasureText(text, Font).Width + 26;
            Invalidate();
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            var r = new Rectangle(0, 0, Width - 1, Height - 1);
            using (var path = Ui.Round(r, Height / 2))
            using (var b = new SolidBrush(Fill))
            {
                g.FillPath(b, path);
            }
            TextRenderer.DrawText(g, Text, Font, r, Color.White,
                TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter);
        }
    }

    /// <summary>
    /// The live state banner: the judged state, a plain-language reason, the
    /// four-state ladder, an immediate HEAD DOWN badge and the metrics that
    /// explain the decision.
    ///
    /// UNRELIABLE is deliberately not rendered like a quiet AWAKE: it is slate
    /// with a "?" (no decision) and always says why.  When the firmware's
    /// head-down timer is running, the banner switches to amber (PROMPT) or red
    /// (ALARM) so looking down is visible even though the level is still
    /// UNRELIABLE.
    /// </summary>
    public sealed class HeroCard : Control
    {
        static readonly string[] Names = { "PERCLOS", "COVER", "EYES L / R", "NOD", "YAW", "YAWN", "YAWN 60s", "OBS" };
        static readonly string[] Ladder = { "AWAKE", "DROWSY", "MICROSLEEP", "UNRELIABLE" };

        // Cached: this control repaints at 2 Hz; per-paint Font churn is pure waste.
        static readonly Font LabelFont = Ui.F(8.5f, FontStyle.Bold);
        static readonly Font SubFont = Ui.F(8f, FontStyle.Regular);
        static readonly Font StateFont = Ui.F(26f, FontStyle.Bold);
        static readonly Font ReasonFont = Ui.F(9f, FontStyle.Bold);
        static readonly Font PillFont = Ui.F(8f, FontStyle.Bold);
        static readonly Font ValueFont = Ui.F(11.5f, FontStyle.Bold);
        static readonly Font MetricFont = Ui.F(7.5f, FontStyle.Regular);
        static readonly Font LadderFont = Ui.F(7.5f, FontStyle.Bold);
        static readonly Font IconFont = Ui.F(12f, FontStyle.Bold);

        string _state = "STOPPED";
        string _sub = "press Start monitoring";
        string[] _values = { "-", "-", "-", "-", "-", "-", "-", "-" };
        Color _color = Ui.Gray;
        bool _alarm;

        /// <summary>Plain-language sentence under the state word.</summary>
        public string Reason = "press Start monitoring";
        /// <summary>Head-down timer stage from the firmware (IDLE/PROMPT/ALARM).</summary>
        public string Unv = "IDLE";
        /// <summary>Raw pitch is beyond the firmware's head-down gate.</summary>
        public bool HeadDown;
        /// <summary>Data is older than the live threshold; label the card LAST STATE.</summary>
        public bool Stale;

        public HeroCard()
        {
            BackColor = Ui.Bg;
            DoubleBuffered = true;
            SetStyle(ControlStyles.OptimizedDoubleBuffer | ControlStyles.AllPaintingInWmPaint |
                     ControlStyles.UserPaint | ControlStyles.ResizeRedraw, true);
        }

        public void Set(string state, Color color, bool alarm, string sub, string[] values)
        {
            _state = state;
            _color = color;
            _alarm = alarm;
            _sub = sub;
            if (values != null) _values = values;
            Invalidate();
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;

            bool hazard = Unv == "ALARM" || Unv == "PROMPT" || HeadDown;
            Color hazardColor = Unv == "ALARM" ? Ui.Red : Ui.Amber;

            var r = new Rectangle(0, 0, Width - 1, Height - 1);
            using (var path = Ui.Round(r, 10))
            using (var fill = new SolidBrush(Ui.Tint(hazard ? hazardColor : _color, hazard ? 0.10 : 0.07)))
            using (var pen = new Pen(_alarm ? Ui.Red : Ui.Border, _alarm ? 2f : 1f))
            {
                g.FillPath(fill, path);
                g.DrawPath(pen, path);
            }

            // Accent bar on the left edge; a hazard overrides the level colour.
            var bar = new Rectangle(1, 12, 5, Height - 25);
            using (var path = Ui.Round(bar, 2))
            using (var b = new SolidBrush(hazard ? hazardColor : _color))
            {
                g.FillPath(b, path);
            }

            Ui.Text(g, Stale ? "LAST STATE" : "LIVE STATE", LabelFont, Ui.Muted, 24, 10);

            TextRenderer.DrawText(g, _sub, SubFont, new Rectangle(24, 10, Width - 48, 16), Ui.Muted,
                TextFormatFlags.Right | TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix);

            DrawIcon(g, new Rectangle(24, 27, 30, 30), _state, _color);

            Ui.Text(g, _state, StateFont, _color, 64, 23);

            TextRenderer.DrawText(g, Reason, ReasonFont, new Rectangle(24, 66, Width - 48, 18),
                hazard ? hazardColor : _color,
                TextFormatFlags.Left | TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix);

            DrawLadder(g, 24, 92);

            string alarmText = _alarm ? "ALARM ACTIVE" : "ALARM SILENT";
            int pillX = DrawPill(g, alarmText, PillFont, 24, 120,
                _alarm ? Ui.Red : Color.FromArgb(220, 252, 231),
                _alarm ? Color.White : Ui.Green);
            if (HeadDown)
            {
                DrawPill(g, "HEAD DOWN", PillFont, pillX + 8, 120, hazardColor, Color.White);
            }

            int colW = Math.Max(1, (Width - 48) / Names.Length);
            for (int i = 0; i < Names.Length; i++)
            {
                int x = 24 + i * colW;
                Color vc = Ui.Ink;
                if (i == 0 && (_state == "DROWSY" || _state == "MICROSLEEP")) vc = _color;
                if (i == 1)
                {
                    double cov;
                    if (double.TryParse(_values[i].TrimEnd('%'), NumberStyles.Float,
                            CultureInfo.InvariantCulture, out cov) && cov < 50.0) vc = Ui.Amber;
                }
                if (i == 3 && HeadDown) vc = Ui.Amber;
                if (i == 7 && _values[i] != "OK") vc = Ui.Amber;
                Ui.Text(g, _values[i], ValueFont, vc, x, 148);
                Ui.Text(g, Names[i], MetricFont, Ui.Muted, x, 167);
            }
        }

        void DrawLadder(Graphics g, int x, int y)
        {
            for (int i = 0; i < Ladder.Length; i++)
            {
                string name = Ladder[i];
                Size sz = TextRenderer.MeasureText(name, LadderFont);
                var rr = new Rectangle(x, y, sz.Width + 18, 21);
                bool active = _state == name;
                Color fill = active ? _color : Color.FromArgb(237, 239, 243);
                Color ink = active ? Color.White : Ui.Muted;
                using (var path = Ui.Round(rr, 10))
                using (var b = new SolidBrush(fill))
                {
                    g.FillPath(b, path);
                    if (!active)
                    {
                        using (var pen = new Pen(Ui.Border)) g.DrawPath(pen, path);
                    }
                }
                TextRenderer.DrawText(g, name, LadderFont, rr, ink,
                    TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter);
                x = rr.Right + 6;
            }
        }

        static int DrawPill(Graphics g, string text, Font f, int x, int y, Color fill, Color ink)
        {
            Size sz = TextRenderer.MeasureText(text, f);
            var rr = new Rectangle(x, y, sz.Width + 20, 22);
            using (var path = Ui.Round(rr, 11))
            using (var b = new SolidBrush(fill))
            {
                g.FillPath(b, path);
            }
            TextRenderer.DrawText(g, text, f, rr, ink,
                TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter);
            return rr.Right;
        }

        static void DrawIcon(Graphics g, Rectangle r, string state, Color color)
        {
            int cx = r.X + r.Width / 2;
            int cy = r.Y + r.Height / 2;
            int rad = r.Width / 2;

            using (var b = new SolidBrush(color))
            {
                if (state == "DROWSY")
                {
                    var pts = new[]
                    {
                        new Point(cx, cy - rad),
                        new Point(cx + rad, cy + rad),
                        new Point(cx - rad, cy + rad)
                    };
                    g.FillPolygon(b, pts);
                }
                else if (state == "MICROSLEEP")
                {
                    using (var path = Octagon(cx, cy, rad)) g.FillPath(b, path);
                }
                else
                {
                    g.FillEllipse(b, r);
                }
            }

            if (state == "AWAKE")
            {
                using (var pen = new Pen(Color.White, 2.4f))
                {
                    pen.StartCap = LineCap.Round;
                    pen.EndCap = LineCap.Round;
                    g.DrawLines(pen, new[]
                    {
                        new Point(r.X + 8, cy),
                        new Point(cx - 1, cy + 5),
                        new Point(r.Right - 7, cy - 6)
                    });
                }
                return;
            }

            string glyph = (state == "DROWSY" || state == "MICROSLEEP") ? "!" : "?";
            TextRenderer.DrawText(g, glyph, IconFont, r, Color.White,
                TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter);
        }

        static GraphicsPath Octagon(int cx, int cy, int rad)
        {
            float k = rad * 0.42f;
            var p = new GraphicsPath();
            p.AddPolygon(new[]
            {
                new PointF(cx - k, cy - rad), new PointF(cx + k, cy - rad),
                new PointF(cx + rad, cy - k), new PointF(cx + rad, cy + k),
                new PointF(cx + k, cy + rad), new PointF(cx - k, cy + rad),
                new PointF(cx - rad, cy + k), new PointF(cx - rad, cy - k)
            });
            p.CloseFigure();
            return p;
        }
    }
}
