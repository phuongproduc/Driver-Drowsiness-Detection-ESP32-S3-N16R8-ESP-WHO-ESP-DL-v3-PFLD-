using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text;

namespace Drowsy.App
{
    internal sealed class ReportPoint
    {
        public long ElapsedMs;
        public double? Perclos;
        public double? Iod;
        public string State = "";
        public bool Alarm;
    }

    internal sealed class ReportEvent
    {
        public long ElapsedMs;
        public string Kind = "";
        public string Detail = "";
    }

    internal sealed class VideoReport
    {
        public bool Requested;
        public bool Available;
        public int Frames;
        public int Width;
        public int Height;
        public string Error;
        public string BaseUrl;
    }

    /// <summary>
    /// Bản 2's self-contained HTML report.  It is written beside the CSVs so a
    /// marker can open one file and see the verdict, the numbers, the alarm
    /// timeline and a few recorded frames without installing anything.
    /// </summary>
    internal static class TestReport
    {
        public static void WriteRun(string dir, TestScenario scenario, string device,
                                    DateTime startedUtc, DateTime endedUtc,
                                    TestRunnerResult result, List<ReportPoint> points,
                                    List<ReportEvent> events, VideoReport video)
        {
            var sb = new StringBuilder(32 * 1024);
            Head(sb, "Kết quả test - " + scenario.Title);
            sb.Append("<body><div class=\"wrap\">\n");
            sb.Append("<header class=\"hero ").Append(result.Passed ? "pass" : "fail").Append("\">\n");
            sb.Append("<div class=\"eyebrow\">BẢN 2 · GHI HÌNH + BÁO CÁO</div>\n");
            sb.Append("<h1>").Append(E(scenario.Title)).Append("</h1>\n");
            sb.Append("<div class=\"id\">").Append(E(scenario.Id)).Append("</div>\n");
            sb.Append("<div class=\"verdict\">").Append(result.Passed ? "ĐẠT" : "KHÔNG ĐẠT").Append("</div>\n");
            sb.Append("</header>\n");

            sb.Append("<section class=\"grid\">\n");
            Card(sb, "Thiết bị", device ?? "(tự động)");
            Card(sb, "Bắt đầu", startedUtc.ToLocalTime().ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture));
            Card(sb, "Kết thúc", endedUtc.ToLocalTime().ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture));
            Card(sb, "Thời lượng", Seconds(result.DurationMs));
            Card(sb, "Telemetry", result.Rows.ToString(CultureInfo.InvariantCulture) + " dòng");
            Card(sb, "Video", video != null && video.Available
                ? video.Frames + " khung · " + video.Width + "×" + video.Height
                : "không có");
            sb.Append("</section>\n");

            if (result.Reasons.Count > 0)
            {
                sb.Append("<section class=\"panel\"><h2>Lý do không đạt</h2><ul class=\"reasons\">\n");
                foreach (string reason in result.Reasons)
                {
                    sb.Append("<li>").Append(E(reason)).Append("</li>\n");
                }
                sb.Append("</ul></section>\n");
            }
            else
            {
                sb.Append("<section class=\"panel ok\"><h2>Kết luận</h2>");
                sb.Append("<p>Mọi điều kiện của kịch bản đều đạt.</p></section>\n");
            }

            sb.Append("<section class=\"panel\"><h2>Số đo</h2><table class=\"metrics\">\n");
            Metric(sb, "PERCLOS", F(result.MinPerclos) + " – " + F(result.MaxPerclos));
            Metric(sb, "IOD (px)", F(result.MinIod) + " – " + F(result.MaxIod));
            Metric(sb, "Coverage", F(result.MinCoverage) + " – " + F(result.MaxCoverage));
            Metric(sb, "Còi", result.AlarmSeen ? "có bật" : "không bật");
            Metric(sb, "Nhả còi", result.ReleaseMs >= 0 ? result.ReleaseMs + " ms" : "-");
            sb.Append("</table></section>\n");

            sb.Append("<section class=\"panel\"><h2>Dòng thời gian PERCLOS</h2>\n");
            sb.Append(Chart(points, scenario.TotalMs));
            sb.Append("<p class=\"muted\">Vùng đỏ là lúc còi bật. Trục ngang tính từ lúc bắt đầu bài đo.</p></section>\n");

            sb.Append("<section class=\"panel\"><h2>Hình ảnh</h2>\n");
            if (video != null && video.Available)
            {
                sb.Append("<div class=\"video\">");
                sb.Append("<a href=\"video.avi\">video.avi</a>");
                sb.Append(" · ").Append(video.Frames).Append(" khung · ");
                sb.Append("nguồn ").Append(E(video.BaseUrl ?? ""));
                sb.Append("</div>\n");
                List<string> shots = Shots(Path.Combine(dir, "frames"), 3);
                if (shots.Count > 0)
                {
                    sb.Append("<div class=\"shots\">\n");
                    foreach (string shot in shots)
                    {
                        string rel = "frames/" + Path.GetFileName(shot);
                        sb.Append("<figure><img src=\"").Append(E(rel)).Append("\" alt=\"frame\">");
                        sb.Append("<figcaption>").Append(E(Path.GetFileName(shot))).Append("</figcaption></figure>\n");
                    }
                    sb.Append("</div>\n");
                }
            }
            else
            {
                sb.Append("<p class=\"muted\">Không ghi được video trong lần chạy này");
                if (video != null && !string.IsNullOrEmpty(video.Error))
                {
                    sb.Append(": ").Append(E(video.Error));
                }
                sb.Append(".</p>\n");
            }
            sb.Append("</section>\n");

            if (events.Count > 0)
            {
                sb.Append("<section class=\"panel\"><h2>Sự kiện</h2><table class=\"events\">\n");
                sb.Append("<tr><th>ms</th><th>loại</th><th>chi tiết</th></tr>\n");
                foreach (ReportEvent e in events)
                {
                    sb.Append("<tr><td>").Append(e.ElapsedMs).Append("</td><td>")
                      .Append(E(e.Kind)).Append("</td><td>").Append(E(e.Detail)).Append("</td></tr>\n");
                }
                sb.Append("</table></section>\n");
            }

            sb.Append("<section class=\"panel\"><h2>Tệp</h2><ul class=\"files\">\n");
            FileLink(sb, "result.json");
            FileLink(sb, "summary.txt");
            FileLink(sb, "meta.json");
            FileLink(sb, "telemetry.csv");
            FileLink(sb, "events.csv");
            if (video != null && video.Available)
            {
                FileLink(sb, "frames.csv");
                FileLink(sb, "video.avi");
            }
            sb.Append("</ul></section>\n");
            sb.Append("<footer>Drowsy desktop · báo cáo tự sinh, không cần Internet.</footer>\n");
            sb.Append("</div></body></html>\n");
            File.WriteAllText(Path.Combine(dir, "report.html"), sb.ToString(), new UTF8Encoding(false));
        }

        public static void WriteBatch(string dir, DateTime startedUtc, DateTime endedUtc,
                                      bool aborted, List<BatchOutcome> outcomes)
        {
            int passed = 0;
            foreach (BatchOutcome o in outcomes) if (o.Passed) passed++;
            var sb = new StringBuilder(24 * 1024);
            Head(sb, "So sánh nhiều bài test");
            sb.Append("<body><div class=\"wrap\">\n");
            sb.Append("<header class=\"hero batch\">\n");
            sb.Append("<div class=\"eyebrow\">BẢN 3 · CHẠY HÀNG LOẠT + SO SÁNH</div>\n");
            sb.Append("<h1>So sánh nhiều bài test</h1>\n");
            sb.Append("<div class=\"verdict\">").Append(passed).Append("/").Append(outcomes.Count).Append(" ĐẠT</div>\n");
            sb.Append("</header>\n");

            sb.Append("<section class=\"grid\">\n");
            Card(sb, "Bắt đầu", startedUtc.ToLocalTime().ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture));
            Card(sb, "Kết thúc", endedUtc.ToLocalTime().ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture));
            Card(sb, "Số bài", outcomes.Count.ToString(CultureInfo.InvariantCulture));
            Card(sb, "Đạt", passed.ToString(CultureInfo.InvariantCulture));
            Card(sb, "Không đạt", (outcomes.Count - passed).ToString(CultureInfo.InvariantCulture));
            Card(sb, "Trạng thái", aborted ? "dừng giữa chừng" : "hoàn tất");
            sb.Append("</section>\n");

            sb.Append("<section class=\"panel\"><h2>Bảng so sánh</h2><table class=\"compare\">\n");
            sb.Append("<tr><th>#</th><th>Kịch bản</th><th>Kết quả</th><th>Dòng</th>");
            sb.Append("<th>PERCLOS max</th><th>IOD min–max</th><th>Còi</th><th>Nhả còi</th><th>Video</th></tr>\n");
            int n = 0;
            foreach (BatchOutcome o in outcomes)
            {
                n++;
                sb.Append("<tr class=\"").Append(o.Passed ? "rowpass" : "rowfail").Append("\">");
                sb.Append("<td>").Append(n).Append("</td>");
                sb.Append("<td><a href=\"").Append(E(o.RelDir + "/report.html")).Append("\">")
                  .Append(E(o.Title)).Append("</a><div class=\"muted\">").Append(E(o.ScenarioId)).Append("</div></td>");
                sb.Append("<td>").Append(o.Passed ? "ĐẠT" : "KHÔNG ĐẠT").Append("</td>");
                sb.Append("<td>").Append(o.Rows).Append("</td>");
                sb.Append("<td>").Append(F(o.MaxPerclos)).Append("</td>");
                sb.Append("<td>").Append(F(o.MinIod)).Append(" – ").Append(F(o.MaxIod)).Append("</td>");
                sb.Append("<td>").Append(o.AlarmSeen ? "bật" : "tắt").Append("</td>");
                sb.Append("<td>").Append(o.ReleaseMs >= 0 ? o.ReleaseMs + " ms" : "-").Append("</td>");
                sb.Append("<td>").Append(o.VideoFrames > 0 ? o.VideoFrames + " khung" : "-").Append("</td>");
                sb.Append("</tr>\n");
                if (!o.Passed && o.Reasons.Count > 0)
                {
                    sb.Append("<tr class=\"reasonrow\"><td></td><td colspan=\"8\">");
                    sb.Append(E(string.Join(" · ", o.Reasons.ToArray())));
                    sb.Append("</td></tr>\n");
                }
            }
            sb.Append("</table></section>\n");
            sb.Append("<section class=\"panel\"><h2>Tệp</h2><ul class=\"files\">\n");
            FileLink(sb, "batch.json");
            FileLink(sb, "batch.csv");
            FileLink(sb, "summary.txt");
            sb.Append("</ul></section>\n");
            sb.Append("<footer>Drowsy desktop · so sánh tự sinh từ result.json của từng bài.</footer>\n");
            sb.Append("</div></body></html>\n");
            File.WriteAllText(Path.Combine(dir, "report.html"), sb.ToString(), new UTF8Encoding(false));
        }

        static void Head(StringBuilder sb, string title)
        {
            sb.Append("<!doctype html><html lang=\"vi\"><head><meta charset=\"utf-8\">");
            sb.Append("<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">");
            sb.Append("<title>").Append(E(title)).Append("</title><style>\n");
            sb.Append(":root{--ink:#111827;--muted:#6b7280;--line:#e5e7eb;--pass:#16a34a;--fail:#dc2626;--blue:#2563eb}");
            sb.Append("*{box-sizing:border-box}body{margin:0;background:#f3f4f6;color:var(--ink);font:14px/1.45 Segoe UI,Arial,sans-serif}");
            sb.Append(".wrap{max-width:1120px;margin:0 auto;padding:24px}.hero{border-radius:16px;padding:26px 30px;color:#fff;margin-bottom:18px}");
            sb.Append(".hero.pass{background:linear-gradient(135deg,#166534,#16a34a)}.hero.fail{background:linear-gradient(135deg,#991b1b,#dc2626)}");
            sb.Append(".hero.batch{background:linear-gradient(135deg,#1e3a8a,#2563eb)}.eyebrow{font-size:11px;letter-spacing:.14em;opacity:.8}");
            sb.Append("h1{font-size:27px;margin:8px 0 4px}h2{font-size:15px;margin:0 0 12px}.id{opacity:.8;font-size:12px}");
            sb.Append(".verdict{display:inline-block;margin-top:18px;padding:7px 16px;border:1px solid rgba(255,255,255,.5);border-radius:999px;font-size:18px;font-weight:700}");
            sb.Append(".grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(160px,1fr));gap:10px;margin-bottom:18px}");
            sb.Append(".card{background:#fff;border:1px solid var(--line);border-radius:12px;padding:12px 14px}.card b{display:block;color:var(--muted);font-size:10px;letter-spacing:.08em;text-transform:uppercase;margin-bottom:4px}");
            sb.Append(".panel{background:#fff;border:1px solid var(--line);border-radius:14px;padding:18px 20px;margin-bottom:16px}.panel.ok{border-left:5px solid var(--pass)}");
            sb.Append("table{width:100%;border-collapse:collapse}th,td{text-align:left;padding:8px 10px;border-bottom:1px solid var(--line);vertical-align:top}th{color:var(--muted);font-size:11px;text-transform:uppercase;letter-spacing:.05em}");
            sb.Append(".metrics td:first-child{width:180px;color:var(--muted)}.events td:nth-child(1){width:80px}.events td:nth-child(2){width:140px}");
            sb.Append(".compare td:nth-child(3){font-weight:700}.rowpass td:nth-child(3){color:var(--pass)}.rowfail td:nth-child(3){color:var(--fail)}");
            sb.Append(".reasonrow td{color:var(--fail);background:#fff7f7;font-size:12px}.reasons{margin:0;padding-left:20px;color:#991b1b}");
            sb.Append(".muted{color:var(--muted)}a{color:var(--blue);text-decoration:none}a:hover{text-decoration:underline}.files{display:flex;flex-wrap:wrap;gap:8px 18px;margin:0;padding:0;list-style:none}");
            sb.Append(".shots{display:grid;grid-template-columns:repeat(auto-fit,minmax(220px,1fr));gap:12px;margin-top:14px}.shots figure{margin:0;background:#0f172a;border-radius:10px;overflow:hidden}");
            sb.Append(".shots img{display:block;width:100%;height:auto}.shots figcaption{color:#cbd5e1;font-size:11px;padding:6px 8px}");
            sb.Append(".video{margin-bottom:6px}svg{width:100%;height:auto;display:block;background:#fafafa;border:1px solid var(--line);border-radius:8px}");
            sb.Append("footer{color:var(--muted);font-size:11px;text-align:center;padding:8px 0 24px}@media(max-width:600px){.wrap{padding:12px}.hero{padding:20px}}");
            sb.Append("</style></head>\n");
        }

        static void Card(StringBuilder sb, string label, string value)
        {
            sb.Append("<div class=\"card\"><b>").Append(E(label)).Append("</b>")
              .Append(E(value)).Append("</div>\n");
        }

        static void Metric(StringBuilder sb, string label, string value)
        {
            sb.Append("<tr><td>").Append(E(label)).Append("</td><td>").Append(E(value)).Append("</td></tr>\n");
        }

        static void FileLink(StringBuilder sb, string name)
        {
            sb.Append("<li><a href=\"").Append(E(name)).Append("\">").Append(E(name)).Append("</a></li>\n");
        }

        static string Chart(List<ReportPoint> points, long totalMs)
        {
            if (points == null || points.Count < 2) return "<p class=\"muted\">Không đủ dữ liệu để vẽ.</p>";
            const int w = 760, h = 230, left = 44, right = 12, top = 14, bottom = 28;
            double maxP = 0.10;
            foreach (ReportPoint p in points)
            {
                if (p.Perclos.HasValue && p.Perclos.Value > maxP) maxP = p.Perclos.Value;
            }
            maxP = Math.Min(1.0, Math.Ceiling(maxP * 10.0) / 10.0);
            if (maxP < 0.2) maxP = 0.2;
            double span = Math.Max(1, totalMs);
            var sb = new StringBuilder(8 * 1024);
            sb.Append("<svg viewBox=\"0 0 ").Append(w).Append(" ").Append(h)
              .Append("\" role=\"img\" aria-label=\"PERCLOS chart\">\n");
            sb.Append("<line x1=\"").Append(left).Append("\" y1=\"").Append(top)
              .Append("\" x2=\"").Append(left).Append("\" y2=\"").Append(h - bottom)
              .Append("\" stroke=\"#cbd5e1\"/>\n");
            sb.Append("<line x1=\"").Append(left).Append("\" y1=\"").Append(h - bottom)
              .Append("\" x2=\"").Append(w - right).Append("\" y2=\"").Append(h - bottom)
              .Append("\" stroke=\"#cbd5e1\"/>\n");
            for (int i = 0; i <= 4; i++)
            {
                double v = maxP * i / 4.0;
                int y = Y(v, maxP, top, h - bottom);
                sb.Append("<line x1=\"").Append(left).Append("\" y1=\"").Append(y)
                  .Append("\" x2=\"").Append(w - right).Append("\" y2=\"").Append(y)
                  .Append("\" stroke=\"#f1f5f9\"/>");
                sb.Append("<text x=\"").Append(left - 6).Append("\" y=\"").Append(y + 4)
                  .Append("\" text-anchor=\"end\" font-size=\"10\" fill=\"#64748b\">")
                  .Append(v.ToString("0.0", CultureInfo.InvariantCulture)).Append("</text>\n");
            }

            // Alarm bands first, so the PERCLOS line stays legible.
            long bandStart = -1;
            foreach (ReportPoint p in points)
            {
                if (p.Alarm && bandStart < 0) bandStart = p.ElapsedMs;
                if (!p.Alarm && bandStart >= 0)
                {
                    Band(sb, bandStart, p.ElapsedMs, span, left, w - right, top, h - bottom);
                    bandStart = -1;
                }
            }
            if (bandStart >= 0) Band(sb, bandStart, totalMs, span, left, w - right, top, h - bottom);

            string path = null;
            double lastX = 0, lastY = 0;
            foreach (ReportPoint p in points)
            {
                if (!p.Perclos.HasValue) { path = null; continue; }
                double x = left + (w - left - right) * Math.Min(1.0, p.ElapsedMs / span);
                double y = Y(p.Perclos.Value, maxP, top, h - bottom);
                if (path == null)
                {
                    path = "M" + X(x) + " " + X(y);
                }
                else
                {
                    path += " L" + X(x) + " " + X(y);
                }
                lastX = x;
                lastY = y;
            }
            if (path != null)
            {
                sb.Append("<path d=\"").Append(path)
                  .Append("\" fill=\"none\" stroke=\"#2563eb\" stroke-width=\"2.2\"/>\n");
                sb.Append("<circle cx=\"").Append(X(lastX)).Append("\" cy=\"").Append(X(lastY))
                  .Append("\" r=\"3\" fill=\"#2563eb\"/>\n");
            }
            sb.Append("<text x=\"").Append(left).Append("\" y=\"").Append(h - 8)
              .Append("\" font-size=\"10\" fill=\"#64748b\">0 s</text>");
            sb.Append("<text x=\"").Append(w - right).Append("\" y=\"").Append(h - 8)
              .Append("\" text-anchor=\"end\" font-size=\"10\" fill=\"#64748b\">")
              .Append(Seconds(totalMs)).Append("</text>\n");
            sb.Append("</svg>\n");
            return sb.ToString();
        }

        static void Band(StringBuilder sb, long a, long b, double span, int left, int right, int top, int bottom)
        {
            double x1 = left + (right - left) * Math.Min(1.0, Math.Max(0, a / span));
            double x2 = left + (right - left) * Math.Min(1.0, Math.Max(0, b / span));
            if (x2 <= x1) x2 = x1 + 1;
            sb.Append("<rect x=\"").Append(X(x1)).Append("\" y=\"").Append(top)
              .Append("\" width=\"").Append(X(x2 - x1)).Append("\" height=\"")
              .Append(bottom - top).Append("\" fill=\"#ef4444\" opacity=\"0.12\"/>\n");
        }

        static int Y(double v, double max, int top, int bottom)
        {
            if (max <= 0) max = 1;
            return (int)Math.Round(bottom - (bottom - top) * Math.Min(1.0, Math.Max(0, v / max)));
        }

        static string X(double v)
        {
            return v.ToString("0.##", CultureInfo.InvariantCulture);
        }

        static List<string> Shots(string dir, int max)
        {
            var list = new List<string>();
            if (!Directory.Exists(dir)) return list;
            string[] files = Directory.GetFiles(dir, "*.jpg");
            Array.Sort(files, StringComparer.OrdinalIgnoreCase);
            if (files.Length == 0) return list;
            if (files.Length <= max)
            {
                list.AddRange(files);
                return list;
            }
            list.Add(files[0]);
            list.Add(files[files.Length / 2]);
            list.Add(files[files.Length - 1]);
            return list;
        }

        static string Seconds(long ms)
        {
            return (ms / 1000.0).ToString("0.0", CultureInfo.InvariantCulture) + " s";
        }

        static string F(double? v)
        {
            return v.HasValue ? v.Value.ToString("0.###", CultureInfo.InvariantCulture) : "-";
        }

        static string E(string s)
        {
            if (string.IsNullOrEmpty(s)) return "";
            return s.Replace("&", "&amp;").Replace("<", "&lt;").Replace(">", "&gt;")
                    .Replace("\"", "&quot;").Replace("'", "&#39;");
        }
    }
}
