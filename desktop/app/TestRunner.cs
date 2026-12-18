using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Text;

namespace Drowsy.App
{
    /// <summary>What a finished scripted test found.  Kept serialisable and small.</summary>
    internal sealed class TestRunnerResult
    {
        public bool Passed;
        public string Dir = "";
        public List<string> Reasons = new List<string>();
        public int Rows;
        public long DurationMs;
        public double? MaxPerclos;
        public double? MinPerclos;
        public double? MaxIod;
        public double? MinIod;
        public double? MaxCoverage;
        public double? MinCoverage;
        public long ReleaseMs = -1;
        public bool AlarmSeen;
        public int VideoFrames;
        public int VideoWidth;
        public int VideoHeight;
        public string VideoError;
    }

    /// <summary>
    /// Runs one <see cref="TestScenario"/> against the live ingest.  It writes
    /// <c>telemetry.csv</c>, <c>events.csv</c>, <c>meta.json</c>,
    /// <c>result.json</c> and <c>summary.txt</c> under the run directory.
    /// Video is deliberately not part of this first version.
    /// </summary>
    internal sealed class TestRunner
    {
        public readonly TestScenario Scenario;
        public readonly string Dir;
        public readonly string Device;
        public TestRunnerResult Result { get; private set; }

        readonly IngestService _service;
        readonly VoiceCues _voice;
        readonly string _cameraUrl;
        readonly Stopwatch _clock = new Stopwatch();
        readonly object _lock = new object();

        StreamWriter _csv;
        StreamWriter _events;
        CameraRecorder _recorder;
        VideoReport _videoReport;
        List<ReportPoint> _points = new List<ReportPoint>();
        List<ReportEvent> _eventLog = new List<ReportEvent>();
        bool _running;
        bool _finished;
        DateTime _startedUtc;
        DateTime _endedUtc;
        int _stepIndex = -1;
        int _rows;
        string _lastState;
        bool _lastAlarm;
        bool _alarmSeen;
        long _firstAlarmOnAt = -1;
        long _firstAlarmOffAt = -1;
        double? _maxPcl, _minPcl;
        double? _maxIod, _minIod;
        double? _maxCov, _minCov;
        readonly HashSet<string> _states = new HashSet<string>(StringComparer.Ordinal);
        readonly HashSet<string> _obs = new HashSet<string>(StringComparer.Ordinal);

        public TestRunner(TestScenario scenario, IngestService service, string device,
                          string dir, VoiceCues voice, string cameraUrl)
        {
            Scenario = scenario;
            _service = service;
            Device = device;
            Dir = dir;
            _voice = voice;
            _cameraUrl = cameraUrl;
        }

        public bool Running { get { return _running; } }
        public int StepIndex { get { return _stepIndex; } }
        public long ElapsedMs { get { return _clock.ElapsedMilliseconds; } }

        public TestStep CurrentStep
        {
            get
            {
                if (_stepIndex < 0 || _stepIndex >= Scenario.Steps.Count) return null;
                return Scenario.Steps[_stepIndex];
            }
        }

        public void Start()
        {
            if (_running) return;
            Directory.CreateDirectory(Dir);
            _startedUtc = DateTime.UtcNow;
            _clock.Reset();
            _clock.Start();
            _running = true;
            _finished = false;
            _stepIndex = -1;
            _rows = 0;
            _lastState = null;
            _lastAlarm = false;
            _alarmSeen = false;
            _firstAlarmOnAt = -1;
            _firstAlarmOffAt = -1;
            _maxPcl = _minPcl = null;
            _maxIod = _minIod = null;
            _maxCov = _minCov = null;
            _states.Clear();
            _obs.Clear();
            _points = new List<ReportPoint>();
            _eventLog = new List<ReportEvent>();
            _videoReport = null;
            _recorder = null;

            _csv = new StreamWriter(Path.Combine(Dir, "telemetry.csv"), false, new UTF8Encoding(false));
            _csv.WriteLine("wall_utc,elapsed_ms,dev,boot,seq,t_ms,st,obs,perclos,coverage,iod,pl,pr,mar,yawns,yawns60,alarm,sounding_ms,nod,yaw");
            _csv.Flush();

            _events = new StreamWriter(Path.Combine(Dir, "events.csv"), false, new UTF8Encoding(false));
            _events.WriteLine("wall_utc,elapsed_ms,kind,detail");
            _events.Flush();

            if (!string.IsNullOrEmpty(_cameraUrl))
            {
                _recorder = new CameraRecorder(_cameraUrl, Dir);
                _recorder.Start();
            }

            _service.TelemetryReceived += OnTelemetry;
            AppLog.Line("test: start " + Scenario.Id + " device=" + (Device ?? "*") + " dir=" + Dir);
        }

        /// <summary>
        /// UI-thread pump.  Advances scenario steps, plays their voice cue, and
        /// returns false once the recording is finished.
        /// </summary>
        public bool Tick()
        {
            if (!_running) return false;
            long elapsed = _clock.ElapsedMilliseconds;

            while (_stepIndex + 1 < Scenario.Steps.Count &&
                   elapsed >= Scenario.Steps[_stepIndex + 1].AtMs)
            {
                _stepIndex++;
                TestStep step = Scenario.Steps[_stepIndex];
                lock (_lock)
                {
                    WriteEvent(elapsed, "step", "[" + _stepIndex + "] " + step.Text +
                                             (step.Mark.Length > 0 ? " mark=" + step.Mark : ""));
                }
                _voice.Play(step.Cue);
            }

            if (elapsed >= Scenario.TotalMs)
            {
                Finish(true, "hoàn tất");
                return false;
            }
            return true;
        }

        public void Stop(string reason)
        {
            Finish(false, reason);
        }

        void Finish(bool natural, string reason)
        {
            TestRunnerResult result;
            long elapsed;
            lock (_lock)
            {
                if (_finished) return;
                _finished = true;
                _running = false;
                _clock.Stop();
                elapsed = _clock.ElapsedMilliseconds;
                _endedUtc = DateTime.UtcNow;
                WriteEvent(elapsed, "end", reason);
                try
                {
                    _service.TelemetryReceived -= OnTelemetry;
                }
                catch (Exception) { }

                if (_recorder != null)
                {
                    try { _recorder.Stop(); }
                    catch (Exception e) { AppLog.Exception("test video: stop", e); }
                }
                _videoReport = BuildVideoReport();
                if (_csv != null) { try { _csv.Flush(); _csv.Dispose(); } catch (Exception) { } _csv = null; }
                if (_events != null) { try { _events.Flush(); _events.Dispose(); } catch (Exception) { } _events = null; }
                result = Evaluate(natural, elapsed);
                result.VideoFrames = _videoReport.Frames;
                result.VideoWidth = _videoReport.Width;
                result.VideoHeight = _videoReport.Height;
                result.VideoError = _videoReport.Error;
                Result = result;
            }

            try
            {
                WriteJson(result, elapsed);
                WriteSummary(result, elapsed);
                TestReport.WriteRun(Dir, Scenario, Device, _startedUtc, _endedUtc,
                                    result, _points, _eventLog, _videoReport);
            }
            catch (Exception e)
            {
                AppLog.Exception("test: write result", e);
            }
            AppLog.Line("test: done " + Scenario.Id + " pass=" + result.Passed +
                        " rows=" + result.Rows + " dir=" + Dir);
            if (natural) _voice.Play("ket_thuc");
        }

        void OnTelemetry(Telemetry t)
        {
            if (t == null) return;
            if (Device != null && !string.Equals(t.Dev, Device, StringComparison.Ordinal)) return;

            long elapsed;
            try { elapsed = _clock.ElapsedMilliseconds; }
            catch (Exception) { return; }

            lock (_lock)
            {
                if (!_running) return;
                _rows++;
                Accumulate(t);
                WriteTelemetry(t, elapsed);
                var point = new ReportPoint();
                point.ElapsedMs = elapsed;
                point.Perclos = t.Perclos;
                point.Iod = t.Iod;
                point.State = t.St ?? "";
                point.Alarm = t.Alarm;
                _points.Add(point);

                if (t.Alarm != _lastAlarm)
                {
                    WriteEvent(elapsed, t.Alarm ? "alarm_on" : "alarm_off",
                               t.Alarm ? "còi bật" : "còi tắt");
                    if (t.Alarm)
                    {
                        _alarmSeen = true;
                        if (_firstAlarmOnAt < 0) _firstAlarmOnAt = elapsed;
                    }
                    else if (_firstAlarmOnAt >= 0 && _firstAlarmOffAt < 0)
                    {
                        _firstAlarmOffAt = elapsed;
                    }
                    _lastAlarm = t.Alarm;
                }

                string state = t.St ?? "";
                if (_lastState != state)
                {
                    if (_lastState != null)
                    {
                        WriteEvent(elapsed, "state", _lastState + " -> " + state);
                    }
                    _lastState = state;
                }
            }
        }

        void Accumulate(Telemetry t)
        {
            if (t.St != null) _states.Add(t.St);
            if (t.Obs != null) _obs.Add(t.Obs);

            if (t.Perclos.HasValue)
            {
                double v = t.Perclos.Value;
                if (!_maxPcl.HasValue || v > _maxPcl.Value) _maxPcl = v;
                if (!_minPcl.HasValue || v < _minPcl.Value) _minPcl = v;
            }
            if (t.Iod.HasValue && t.Iod.Value > 0)
            {
                double v = t.Iod.Value;
                if (!_maxIod.HasValue || v > _maxIod.Value) _maxIod = v;
                if (!_minIod.HasValue || v < _minIod.Value) _minIod = v;
            }
            if (t.Coverage.HasValue)
            {
                double v = t.Coverage.Value;
                if (!_maxCov.HasValue || v > _maxCov.Value) _maxCov = v;
                if (!_minCov.HasValue || v < _minCov.Value) _minCov = v;
            }
        }

        TestRunnerResult Evaluate(bool natural, long elapsed)
        {
            var r = new TestRunnerResult();
            r.Dir = Dir;
            r.Rows = _rows;
            r.DurationMs = elapsed;
            r.MaxPerclos = _maxPcl;
            r.MinPerclos = _minPcl;
            r.MaxIod = _maxIod;
            r.MinIod = _minIod;
            r.MaxCoverage = _maxCov;
            r.MinCoverage = _minCov;
            r.AlarmSeen = _alarmSeen;

            var reasons = new List<string>();
            if (!natural) reasons.Add("Bài test bị dừng trước khi hết thời gian.");
            if (_rows == 0) reasons.Add("Không nhận được dòng telemetry nào cho thiết bị " + (Device ?? "*") + ".");

            if (Scenario.Expect.Obs.Count > 0)
            {
                bool any = false;
                foreach (string want in Scenario.Expect.Obs)
                {
                    if (_obs.Contains(want)) { any = true; break; }
                }
                if (!any)
                {
                    reasons.Add("Không thấy trạng thái quan sát: " + Join(Scenario.Expect.Obs) +
                                " (đã thấy: " + Join(_obs) + ").");
                }
            }

            if (Scenario.Expect.States.Count > 0)
            {
                bool any = false;
                foreach (string want in Scenario.Expect.States)
                {
                    if (_states.Contains(want)) { any = true; break; }
                }
                if (!any)
                {
                    reasons.Add("Không thấy trạng thái: " + Join(Scenario.Expect.States) +
                                " (đã thấy: " + Join(_states) + ").");
                }
            }

            if (Scenario.Expect.Alarm == true)
            {
                if (!_alarmSeen) reasons.Add("Còi không bật.");
            }
            else if (Scenario.Expect.Alarm == false)
            {
                if (_alarmSeen) reasons.Add("Còi đã bật nhưng kịch bản yêu cầu không được bật.");
            }

            if (Scenario.Expect.MaxPerclos.HasValue && _maxPcl.HasValue &&
                _maxPcl.Value > Scenario.Expect.MaxPerclos.Value)
            {
                reasons.Add("PERCLOS cao nhất " + F(_maxPcl) + " vượt ngưỡng " +
                            F(Scenario.Expect.MaxPerclos) + ".");
            }

            if (Scenario.Expect.ReleaseMs > 0)
            {
                if (_firstAlarmOnAt < 0)
                {
                    reasons.Add("Không có lần bật còi để đo thời gian tắt.");
                }
                else if (_firstAlarmOffAt < 0)
                {
                    reasons.Add("Còi không tắt sau khi mở mắt.");
                }
                else
                {
                    r.ReleaseMs = _firstAlarmOffAt - _firstAlarmOnAt;
                    if (r.ReleaseMs > Scenario.Expect.ReleaseMs)
                    {
                        reasons.Add("Còi tắt sau " + r.ReleaseMs + " ms, chậm hơn " +
                                    Scenario.Expect.ReleaseMs + " ms.");
                    }
                }
            }

            r.Reasons = reasons;
            r.Passed = reasons.Count == 0;
            return r;
        }

        static string Join(IEnumerable<string> values)
        {
            var sb = new StringBuilder();
            foreach (string v in values)
            {
                if (sb.Length > 0) sb.Append(", ");
                sb.Append(v);
            }
            return sb.Length == 0 ? "(trống)" : sb.ToString();
        }

        void WriteTelemetry(Telemetry t, long elapsed)
        {
            if (_csv == null) return;
            var sb = new StringBuilder(256);
            sb.Append(Csv(DateTime.UtcNow.ToString("o", CultureInfo.InvariantCulture))).Append(',');
            sb.Append(elapsed).Append(',');
            sb.Append(Csv(t.Dev)).Append(',');
            sb.Append(t.Boot).Append(',');
            sb.Append(t.Seq).Append(',');
            sb.Append(t.TMs).Append(',');
            sb.Append(Csv(t.St)).Append(',');
            sb.Append(Csv(t.Obs)).Append(',');
            sb.Append(F(t.Perclos)).Append(',');
            sb.Append(F(t.Coverage)).Append(',');
            sb.Append(F(t.Iod)).Append(',');
            sb.Append(F(t.PLeft)).Append(',');
            sb.Append(F(t.PRight)).Append(',');
            sb.Append(F(t.Mar)).Append(',');
            sb.Append(t.Yawns).Append(',');
            sb.Append(t.Yawns60).Append(',');
            sb.Append(t.Alarm ? "1" : "0").Append(',');
            sb.Append(t.SoundingMs).Append(',');
            sb.Append(F(t.Nod)).Append(',');
            sb.Append(F(t.Yaw));
            _csv.WriteLine(sb.ToString());
            _csv.Flush();
        }

        void WriteEvent(long elapsed, string kind, string detail)
        {
            var e = new ReportEvent();
            e.ElapsedMs = elapsed;
            e.Kind = kind ?? "";
            e.Detail = detail ?? "";
            _eventLog.Add(e);
            if (_events == null) return;
            _events.WriteLine(
                Csv(DateTime.UtcNow.ToString("o", CultureInfo.InvariantCulture)) + "," +
                elapsed + "," + Csv(kind) + "," + Csv(detail));
            _events.Flush();
        }

        VideoReport BuildVideoReport()
        {
            var v = new VideoReport();
            v.Requested = _recorder != null && _recorder.Requested;
            v.BaseUrl = _cameraUrl;
            if (_recorder == null) return v;
            v.Frames = _recorder.Frames;
            v.Width = _recorder.Width;
            v.Height = _recorder.Height;
            v.Error = _recorder.Error;
            v.Available = v.Frames > 0;
            return v;
        }

        void WriteJson(TestRunnerResult r, long elapsed)
        {
            var sb = new StringBuilder();
            sb.Append("{\n");
            sb.Append("  \"scenario\": ").Append(Json.Quote(Scenario.Id)).Append(",\n");
            sb.Append("  \"title\": ").Append(Json.Quote(Scenario.Title)).Append(",\n");
            sb.Append("  \"device\": ").Append(Json.Quote(Device ?? "")).Append(",\n");
            sb.Append("  \"passed\": ").Append(r.Passed ? "true" : "false").Append(",\n");
            sb.Append("  \"started_utc\": ").Append(Json.Quote(_startedUtc.ToString("o", CultureInfo.InvariantCulture))).Append(",\n");
            sb.Append("  \"ended_utc\": ").Append(Json.Quote(_endedUtc.ToString("o", CultureInfo.InvariantCulture))).Append(",\n");
            sb.Append("  \"duration_ms\": ").Append(elapsed).Append(",\n");
            sb.Append("  \"telemetry_rows\": ").Append(r.Rows).Append(",\n");
            sb.Append("  \"report\": \"report.html\",\n");
            sb.Append("  \"reasons\": [");
            for (int i = 0; i < r.Reasons.Count; i++)
            {
                if (i > 0) sb.Append(", ");
                sb.Append(Json.Quote(r.Reasons[i]));
            }
            sb.Append("],\n");
            sb.Append("  \"metrics\": {\n");
            sb.Append("    \"perclos_max\": ").Append(N(r.MaxPerclos)).Append(",\n");
            sb.Append("    \"perclos_min\": ").Append(N(r.MinPerclos)).Append(",\n");
            sb.Append("    \"iod_max\": ").Append(N(r.MaxIod)).Append(",\n");
            sb.Append("    \"iod_min\": ").Append(N(r.MinIod)).Append(",\n");
            sb.Append("    \"coverage_max\": ").Append(N(r.MaxCoverage)).Append(",\n");
            sb.Append("    \"coverage_min\": ").Append(N(r.MinCoverage)).Append(",\n");
            sb.Append("    \"alarm_seen\": ").Append(r.AlarmSeen ? "true" : "false").Append(",\n");
            sb.Append("    \"release_ms\": ").Append(r.ReleaseMs < 0 ? "null" : r.ReleaseMs.ToString(CultureInfo.InvariantCulture)).Append(",\n");
            sb.Append("    \"video_frames\": ").Append(r.VideoFrames).Append(",\n");
            sb.Append("    \"video_width\": ").Append(r.VideoWidth).Append(",\n");
            sb.Append("    \"video_height\": ").Append(r.VideoHeight).Append("\n");
            sb.Append("  }\n");
            sb.Append("}\n");
            File.WriteAllText(Path.Combine(Dir, "result.json"), sb.ToString(), new UTF8Encoding(false));

            var meta = new StringBuilder();
            meta.Append("{\n");
            meta.Append("  \"app\": \"Drowsy desktop\",\n");
            meta.Append("  \"mode\": \"scripted-test-v2\",\n");
            meta.Append("  \"video\": ").Append(r.VideoFrames > 0 ? "true" : "false").Append(",\n");
            meta.Append("  \"video_frames\": ").Append(r.VideoFrames).Append(",\n");
            meta.Append("  \"video_file\": ").Append(r.VideoFrames > 0 ? "\"video.avi\"" : "null").Append(",\n");
            meta.Append("  \"video_error\": ").Append(Json.Quote(r.VideoError)).Append(",\n");
            meta.Append("  \"camera\": ").Append(Json.Quote(_cameraUrl)).Append(",\n");
            meta.Append("  \"voice\": \"vi-VN offline WAV cue pack (HoaiMy)\",\n");
            meta.Append("  \"scenario\": ").Append(Json.Quote(Scenario.Id)).Append(",\n");
            meta.Append("  \"title\": ").Append(Json.Quote(Scenario.Title)).Append(",\n");
            meta.Append("  \"device\": ").Append(Json.Quote(Device ?? "")).Append(",\n");
            meta.Append("  \"started_utc\": ").Append(Json.Quote(_startedUtc.ToString("o", CultureInfo.InvariantCulture))).Append(",\n");
            meta.Append("  \"ended_utc\": ").Append(Json.Quote(_endedUtc.ToString("o", CultureInfo.InvariantCulture))).Append(",\n");
            meta.Append("  \"report\": \"report.html\"\n");
            meta.Append("}\n");
            File.WriteAllText(Path.Combine(Dir, "meta.json"), meta.ToString(), new UTF8Encoding(false));
        }

        void WriteSummary(TestRunnerResult r, long elapsed)
        {
            var sb = new StringBuilder();
            sb.AppendLine("KỊCH BẢN: " + Scenario.Title + " (" + Scenario.Id + ")");
            sb.AppendLine("THIẾT BỊ: " + (Device ?? "(tự động)"));
            sb.AppendLine("BẮT ĐẦU: " + _startedUtc.ToLocalTime().ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture));
            sb.AppendLine("KẾT THÚC: " + _endedUtc.ToLocalTime().ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture));
            sb.AppendLine("THỜI LƯỢNG: " + (elapsed / 1000.0).ToString("0.0", CultureInfo.InvariantCulture) + " giây");
            sb.AppendLine("KẾT QUẢ: " + (r.Passed ? "ĐẠT" : "KHÔNG ĐẠT"));
            sb.AppendLine("SỐ DÒNG TELEMETRY: " + r.Rows);
            sb.AppendLine("PERCLOS: max " + F(r.MaxPerclos) + ", min " + F(r.MinPerclos));
            sb.AppendLine("IOD: max " + F(r.MaxIod) + ", min " + F(r.MinIod));
            sb.AppendLine("COVERAGE: max " + F(r.MaxCoverage) + ", min " + F(r.MinCoverage));
            sb.AppendLine("CÒI: " + (r.AlarmSeen ? "có bật" : "không bật") +
                          (r.ReleaseMs >= 0 ? ", tắt sau " + r.ReleaseMs + " ms" : ""));
            sb.AppendLine("VIDEO: " + (r.VideoFrames > 0
                ? r.VideoFrames + " khung, " + r.VideoWidth + "x" + r.VideoHeight + " (video.avi)"
                : "không ghi được" + (string.IsNullOrEmpty(r.VideoError) ? "" : " (" + r.VideoError + ")")));
            sb.AppendLine("BÁO CÁO: report.html");
            if (r.Reasons.Count > 0)
            {
                sb.AppendLine("LÝ DO:");
                foreach (string reason in r.Reasons) sb.AppendLine("  - " + reason);
            }
            sb.AppendLine("THƯ MỤC: " + Dir);
            File.WriteAllText(Path.Combine(Dir, "summary.txt"), sb.ToString(), new UTF8Encoding(false));
        }

        static string F(double? v)
        {
            return v.HasValue ? v.Value.ToString("0.######", CultureInfo.InvariantCulture) : "";
        }

        static string N(double? v)
        {
            return v.HasValue ? v.Value.ToString("0.######", CultureInfo.InvariantCulture) : "null";
        }

        static string Csv(string s)
        {
            if (s == null) return "";
            if (s.IndexOfAny(new char[] { ',', '"', '\r', '\n' }) < 0) return s;
            return "\"" + s.Replace("\"", "\"\"") + "\"";
        }
    }
}
