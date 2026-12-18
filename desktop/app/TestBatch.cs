using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text;

namespace Drowsy.App
{
    internal sealed class BatchOutcome
    {
        public string ScenarioId = "";
        public string Title = "";
        public string RelDir = "";
        public bool Passed;
        public int Rows;
        public long DurationMs;
        public double? MaxPerclos;
        public double? MinPerclos;
        public double? MaxIod;
        public double? MinIod;
        public double? MaxCoverage;
        public double? MinCoverage;
        public bool AlarmSeen;
        public long ReleaseMs = -1;
        public int VideoFrames;
        public List<string> Reasons = new List<string>();

        public static BatchOutcome From(TestScenario scenario, TestRunnerResult result, string relDir)
        {
            var o = new BatchOutcome();
            o.ScenarioId = scenario.Id;
            o.Title = scenario.Title;
            o.RelDir = relDir;
            o.Passed = result.Passed;
            o.Rows = result.Rows;
            o.DurationMs = result.DurationMs;
            o.MaxPerclos = result.MaxPerclos;
            o.MinPerclos = result.MinPerclos;
            o.MaxIod = result.MaxIod;
            o.MinIod = result.MinIod;
            o.MaxCoverage = result.MaxCoverage;
            o.MinCoverage = result.MinCoverage;
            o.AlarmSeen = result.AlarmSeen;
            o.ReleaseMs = result.ReleaseMs;
            o.VideoFrames = result.VideoFrames;
            o.Reasons.AddRange(result.Reasons);
            return o;
        }
    }

    /// <summary>
    /// Bản 3's batch evidence: one machine-readable batch record, a CSV that
    /// opens in Excel and a comparison HTML that links every run report.
    /// </summary>
    internal static class TestBatch
    {
        public static void Write(string dir, DateTime startedUtc, DateTime endedUtc,
                                 bool aborted, List<BatchOutcome> outcomes)
        {
            int passed = 0;
            foreach (BatchOutcome o in outcomes) if (o.Passed) passed++;

            var json = new StringBuilder(8 * 1024);
            json.Append("{\n");
            json.Append("  \"mode\": \"scripted-batch-v1\",\n");
            json.Append("  \"started_utc\": ").Append(Json.Quote(startedUtc.ToString("o", CultureInfo.InvariantCulture))).Append(",\n");
            json.Append("  \"ended_utc\": ").Append(Json.Quote(endedUtc.ToString("o", CultureInfo.InvariantCulture))).Append(",\n");
            json.Append("  \"aborted\": ").Append(aborted ? "true" : "false").Append(",\n");
            json.Append("  \"total\": ").Append(outcomes.Count).Append(",\n");
            json.Append("  \"passed\": ").Append(passed).Append(",\n");
            json.Append("  \"outcomes\": [");
            for (int i = 0; i < outcomes.Count; i++)
            {
                BatchOutcome o = outcomes[i];
                if (i > 0) json.Append(",");
                json.Append("\n    {");
                json.Append("\"scenario\": ").Append(Json.Quote(o.ScenarioId)).Append(", ");
                json.Append("\"title\": ").Append(Json.Quote(o.Title)).Append(", ");
                json.Append("\"dir\": ").Append(Json.Quote(o.RelDir)).Append(", ");
                json.Append("\"passed\": ").Append(o.Passed ? "true" : "false").Append(", ");
                json.Append("\"telemetry_rows\": ").Append(o.Rows).Append(", ");
                json.Append("\"duration_ms\": ").Append(o.DurationMs).Append(", ");
                json.Append("\"metrics\": {");
                json.Append("\"perclos_max\": ").Append(N(o.MaxPerclos)).Append(", ");
                json.Append("\"perclos_min\": ").Append(N(o.MinPerclos)).Append(", ");
                json.Append("\"iod_max\": ").Append(N(o.MaxIod)).Append(", ");
                json.Append("\"iod_min\": ").Append(N(o.MinIod)).Append(", ");
                json.Append("\"coverage_max\": ").Append(N(o.MaxCoverage)).Append(", ");
                json.Append("\"coverage_min\": ").Append(N(o.MinCoverage)).Append(", ");
                json.Append("\"alarm_seen\": ").Append(o.AlarmSeen ? "true" : "false").Append(", ");
                json.Append("\"release_ms\": ").Append(o.ReleaseMs < 0 ? "null" : o.ReleaseMs.ToString(CultureInfo.InvariantCulture)).Append(", ");
                json.Append("\"video_frames\": ").Append(o.VideoFrames);
                json.Append("}, \"reasons\": [");
                for (int j = 0; j < o.Reasons.Count; j++)
                {
                    if (j > 0) json.Append(", ");
                    json.Append(Json.Quote(o.Reasons[j]));
                }
                json.Append("]}");
            }
            json.Append("\n  ]\n}\n");
            File.WriteAllText(Path.Combine(dir, "batch.json"), json.ToString(), new UTF8Encoding(false));

            var csv = new StringBuilder();
            csv.AppendLine("n,scenario,title,dir,passed,telemetry_rows,duration_ms,perclos_max,perclos_min,iod_max,iod_min,alarm_seen,release_ms,video_frames,reasons");
            int n = 0;
            foreach (BatchOutcome o in outcomes)
            {
                n++;
                csv.Append(n).Append(',');
                csv.Append(Csv(o.ScenarioId)).Append(',');
                csv.Append(Csv(o.Title)).Append(',');
                csv.Append(Csv(o.RelDir)).Append(',');
                csv.Append(o.Passed ? "1" : "0").Append(',');
                csv.Append(o.Rows).Append(',');
                csv.Append(o.DurationMs).Append(',');
                csv.Append(N(o.MaxPerclos)).Append(',');
                csv.Append(N(o.MinPerclos)).Append(',');
                csv.Append(N(o.MaxIod)).Append(',');
                csv.Append(N(o.MinIod)).Append(',');
                csv.Append(o.AlarmSeen ? "1" : "0").Append(',');
                csv.Append(o.ReleaseMs < 0 ? "" : o.ReleaseMs.ToString(CultureInfo.InvariantCulture)).Append(',');
                csv.Append(o.VideoFrames).Append(',');
                csv.Append(Csv(string.Join(" | ", o.Reasons.ToArray())));
                csv.AppendLine();
            }
            File.WriteAllText(Path.Combine(dir, "batch.csv"), csv.ToString(), new UTF8Encoding(false));

            var summary = new StringBuilder();
            summary.AppendLine("SO SÁNH NHIỀU BÀI TEST");
            summary.AppendLine("BẮT ĐẦU: " + startedUtc.ToLocalTime().ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture));
            summary.AppendLine("KẾT THÚC: " + endedUtc.ToLocalTime().ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture));
            summary.AppendLine("TRẠNG THÁI: " + (aborted ? "dừng giữa chừng" : "hoàn tất"));
            summary.AppendLine("KẾT QUẢ: " + passed + "/" + outcomes.Count + " ĐẠT");
            summary.AppendLine();
            n = 0;
            foreach (BatchOutcome o in outcomes)
            {
                n++;
                summary.AppendLine(n + ". " + (o.Passed ? "ĐẠT   " : "KHÔNG ") + o.Title + "  [" + o.ScenarioId + "]");
                summary.AppendLine("   " + o.Rows + " dòng · " +
                    (o.DurationMs / 1000.0).ToString("0.0", CultureInfo.InvariantCulture) + " s · " +
                    "PERCLOS max " + F(o.MaxPerclos) + " · IOD " + F(o.MinIod) + "–" + F(o.MaxIod) +
                    " · video " + o.VideoFrames + " khung");
                if (o.Reasons.Count > 0)
                {
                    foreach (string reason in o.Reasons) summary.AppendLine("   - " + reason);
                }
            }
            summary.AppendLine();
            summary.AppendLine("THƯ MỤC: " + dir);
            File.WriteAllText(Path.Combine(dir, "summary.txt"), summary.ToString(), new UTF8Encoding(false));

            TestReport.WriteBatch(dir, startedUtc, endedUtc, aborted, outcomes);
        }

        static string N(double? v)
        {
            return v.HasValue ? v.Value.ToString("0.######", CultureInfo.InvariantCulture) : "null";
        }

        static string F(double? v)
        {
            return v.HasValue ? v.Value.ToString("0.###", CultureInfo.InvariantCulture) : "-";
        }

        static string Csv(string s)
        {
            if (s == null) return "";
            if (s.IndexOfAny(new char[] { ',', '"', '\r', '\n' }) < 0) return s;
            return "\"" + s.Replace("\"", "\"\"") + "\"";
        }
    }
}
