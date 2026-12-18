using System;
using System.Collections.Generic;
using System.IO;
using System.Media;

namespace Drowsy.App
{
    /// <summary>
    /// Vietnamese cue pack.  The WAV files are generated once (see
    /// desktop/app/cues/vi) and shipped beside the executable, so the operator
    /// needs neither a Vietnamese SAPI voice nor an internet connection.
    /// </summary>
    internal sealed class VoiceCues : IDisposable
    {
        readonly string _dir;
        readonly Dictionary<string, string> _cache = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        SoundPlayer _current;

        public VoiceCues(string baseDir)
        {
            _dir = Path.Combine(baseDir, "cues", "vi");
        }

        public string Dir { get { return _dir; } }

        public bool Has(string cue)
        {
            return cue != null && File.Exists(CuePath(cue));
        }

        string CuePath(string cue)
        {
            string path;
            if (!_cache.TryGetValue(cue, out path))
            {
                path = Path.Combine(_dir, SafeName(cue) + ".wav");
                _cache[cue] = path;
            }
            return path;
        }

        static string SafeName(string cue)
        {
            foreach (char c in Path.GetInvalidFileNameChars())
            {
                if (cue.IndexOf(c) >= 0) return "";
            }
            return cue;
        }

        /// <summary>Play one cue, replacing the previous one.</summary>
        public void Play(string cue)
        {
            if (string.IsNullOrEmpty(cue)) return;
            string path = CuePath(cue);
            if (!File.Exists(path))
            {
                AppLog.Line("voice: missing cue " + path);
                return;
            }
            try
            {
                Stop();
                var p = new SoundPlayer(path);
                p.Load();
                p.Play();
                _current = p;
            }
            catch (Exception e)
            {
                AppLog.Exception("voice play " + cue, e);
            }
        }

        public void Stop()
        {
            if (_current == null) return;
            try { _current.Stop(); } catch (Exception) { }
            try { _current.Dispose(); } catch (Exception) { }
            _current = null;
        }

        public void Dispose()
        {
            Stop();
        }
    }
}
