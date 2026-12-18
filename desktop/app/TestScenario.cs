using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;

namespace Drowsy.App
{
    /// <summary>
    /// One scripted test: where the operator must sit, what the app says, and
    /// what telemetry has to prove afterwards.  The JSON files live next to
    /// the executable under <c>scenarios\</c> so a test can be changed without
    /// a rebuild.
    /// </summary>
    internal sealed class TestScenario
    {
        public string Id = "";
        public string Title = "";
        public string Description = "";
        public PrecheckDef Precheck = new PrecheckDef();
        public List<TestStep> Steps = new List<TestStep>();
        public ExpectDef Expect = new ExpectDef();

        public long TotalMs
        {
            get
            {
                long end = 0;
                foreach (TestStep s in Steps)
                {
                    long e = s.AtMs + s.DurationMs;
                    if (e > end) end = e;
                }
                return end;
            }
        }

        public override string ToString()
        {
            return Title;
        }

        public static List<TestScenario> LoadDir(string dir)
        {
            var list = new List<TestScenario>();
            if (!Directory.Exists(dir))
            {
                throw new DirectoryNotFoundException(
                    "Không thấy thư mục kịch bản: " + dir);
            }

            string[] files = Directory.GetFiles(dir, "*.json");
            Array.Sort(files, StringComparer.OrdinalIgnoreCase);
            foreach (string file in files)
            {
                try
                {
                    list.Add(LoadFile(file));
                }
                catch (Exception e)
                {
                    throw new FormatException(
                        "Kịch bản lỗi " + Path.GetFileName(file) + ": " + e.Message, e);
                }
            }
            if (list.Count == 0)
            {
                throw new InvalidOperationException("Không có kịch bản JSON nào trong " + dir);
            }
            return list;
        }

        static TestScenario LoadFile(string path)
        {
            object parsed = Json.Parse(File.ReadAllText(path));
            Dictionary<string, object> o = Json.AsObject(parsed);
            if (o == null) throw new FormatException("JSON gốc phải là object");

            var s = new TestScenario();
            s.Id = Str(o, "id");
            s.Title = Str(o, "title");
            s.Description = Str(o, "description");
            if (s.Id.Length == 0) throw new FormatException("thiếu id");
            if (s.Title.Length == 0) s.Title = s.Id;

            Dictionary<string, object> p = Obj(o, "precheck");
            if (p != null)
            {
                s.Precheck.MaxPerclos = Num(p, "max_perclos");
                s.Precheck.MinCoverage = Num(p, "min_coverage");
                s.Precheck.FreshMs = (long)(Num(p, "fresh_ms") ?? 3000);
                s.Precheck.Obs = StrList(p, "obs");
            }

            List<object> steps = Arr(o, "steps");
            if (steps == null || steps.Count == 0) throw new FormatException("thiếu steps");
            foreach (object item in steps)
            {
                Dictionary<string, object> so = Json.AsObject(item);
                if (so == null) throw new FormatException("step phải là object");
                var step = new TestStep();
                step.AtMs = (long)(Num(so, "at_ms") ?? -1);
                step.DurationMs = (long)(Num(so, "duration_ms") ?? -1);
                step.Cue = Str(so, "cue");
                step.Text = Str(so, "text");
                step.Mark = Str(so, "mark");
                if (step.AtMs < 0 || step.DurationMs < 0)
                {
                    throw new FormatException("step cần at_ms và duration_ms >= 0");
                }
                s.Steps.Add(step);
            }
            s.Steps.Sort(delegate (TestStep a, TestStep b) { return a.AtMs.CompareTo(b.AtMs); });

            Dictionary<string, object> e = Obj(o, "expect");
            if (e != null)
            {
                s.Expect.Obs = StrList(e, "obs");
                s.Expect.States = StrList(e, "states");
                if (e.ContainsKey("alarm"))
                {
                    s.Expect.Alarm = Bool(e, "alarm") ? (bool?)true : (bool?)false;
                }
                s.Expect.MaxPerclos = Num(e, "max_perclos");
                s.Expect.MinCoverage = Num(e, "min_coverage");
                s.Expect.ReleaseMs = (long)(Num(e, "release_ms") ?? 0);
            }
            return s;
        }

        static string Str(Dictionary<string, object> o, string key)
        {
            object v;
            if (o == null || !o.TryGetValue(key, out v) || v == null) return "";
            return Convert.ToString(v, CultureInfo.InvariantCulture);
        }

        static double? Num(Dictionary<string, object> o, string key)
        {
            object v;
            if (o == null || !o.TryGetValue(key, out v) || v == null) return null;
            if (v is string && ((string)v).Length == 0) return null;
            return Json.ToDouble(v);
        }

        static bool Bool(Dictionary<string, object> o, string key)
        {
            object v;
            if (o == null || !o.TryGetValue(key, out v) || v == null) return false;
            if (v is bool) return (bool)v;
            return Convert.ToString(v, CultureInfo.InvariantCulture) == "true";
        }

        static Dictionary<string, object> Obj(Dictionary<string, object> o, string key)
        {
            object v;
            if (o == null || !o.TryGetValue(key, out v)) return null;
            return Json.AsObject(v);
        }

        static List<object> Arr(Dictionary<string, object> o, string key)
        {
            object v;
            if (o == null || !o.TryGetValue(key, out v)) return null;
            return v as List<object>;
        }

        static List<string> StrList(Dictionary<string, object> o, string key)
        {
            var list = new List<string>();
            List<object> a = Arr(o, key);
            if (a == null) return list;
            foreach (object v in a)
            {
                if (v != null) list.Add(Convert.ToString(v, CultureInfo.InvariantCulture));
            }
            return list;
        }
    }

    internal sealed class PrecheckDef
    {
        public double? MaxPerclos;
        public double? MinCoverage;
        public long FreshMs = 3000;
        public List<string> Obs = new List<string>();
    }

    internal sealed class TestStep
    {
        public long AtMs;
        public long DurationMs;
        public string Cue = "";
        public string Text = "";
        public string Mark = "";
    }

    internal sealed class ExpectDef
    {
        public List<string> Obs = new List<string>();
        public List<string> States = new List<string>();
        /// <summary>true = còi phải bật; false = không được bật; null = không kiểm tra.</summary>
        public bool? Alarm;
        public double? MaxPerclos;
        public double? MinCoverage;
        public long ReleaseMs;
    }
}
