using System;
using System.Collections.Generic;
using System.IO;

namespace Drowsy
{
    /// <summary>
    /// Where the app keeps its state.  Everything lives under one absolute
    /// folder, %LOCALAPPDATA%\Drowsy, so nothing depends on the working
    /// directory any more.
    ///
    /// Why this exists: the old default was the bare name "drowsy.db", which
    /// SQLite resolves against the process working directory.  Launching from
    /// the repo root and double-clicking the exe therefore wrote to two
    /// different files (both still on disk), and the operator had no way to
    /// tell which one the app had opened.
    ///
    /// Set DROWSY_DB to a full path to override (tests, portable runs).
    /// </summary>
    public static class AppPaths
    {
        public const string FolderName = "Drowsy";
        public const string DbFileName = "drowsy.db";
        public const string EnvDb = "DROWSY_DB";

        /// <summary>%LOCALAPPDATA%\Drowsy, falling back to the exe folder.</summary>
        public static string DataDir
        {
            get
            {
                string root = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
                if (string.IsNullOrEmpty(root))
                {
                    root = AppDomain.CurrentDomain.BaseDirectory;
                }
                return Path.Combine(root, FolderName);
            }
        }

        public static string LogDir { get { return Path.Combine(DataDir, "logs"); } }

        public static string DumpDir { get { return Path.Combine(DataDir, "CrashDumps"); } }

        /// <summary>
        /// The dump folder as <c>WerRegisterAppLocalDump</c> wants it: relative
        /// to %LOCALAPPDATA%, so Windows writes the dump without an elevated
        /// HKLM\...\Windows Error Reporting\LocalDumps key.
        /// </summary>
        public static string DumpDirRelative
        {
            get { return FolderName + Path.DirectorySeparatorChar + "CrashDumps"; }
        }

        public static string DefaultDbFile { get { return Path.Combine(DataDir, DbFileName); } }

        /// <summary>
        /// %APPDATA%\Drowsy for the JSON settings (roaming, unlike the
        /// database); falls back to <see cref="DataDir"/> when unavailable.
        /// </summary>
        public static string ConfigDir
        {
            get
            {
                string root = Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData);
                if (string.IsNullOrEmpty(root))
                {
                    return DataDir;
                }
                return Path.Combine(root, FolderName);
            }
        }

        public static string ConfigFile { get { return Path.Combine(ConfigDir, "config.json"); } }

        /// <summary>Best effort: a missing folder is reported later by the DB open.</summary>
        public static void EnsureDirs()
        {
            Create(DataDir);
            Create(LogDir);
            Create(DumpDir);
            Create(ConfigDir);
        }

        static void Create(string dir)
        {
            try { Directory.CreateDirectory(dir); }
            catch (Exception) { }
        }

        /// <summary>
        /// One absolute database path from whatever was configured.
        /// DROWSY_DB wins, then the configured value (empty means the default),
        /// and a relative value is still resolved against the working
        /// directory as Windows normally does -- the UI shows the absolute
        /// default, so this is only a fallback for hand-typed values.
        /// </summary>
        public static string ResolveDb(string configured)
        {
            string env = Environment.GetEnvironmentVariable(EnvDb);
            if (!string.IsNullOrEmpty(env))
            {
                return Absolute(env, DefaultDbFile);
            }
            string want = configured == null ? "" : configured.Trim();
            if (want.Length == 0)
            {
                return DefaultDbFile;
            }
            return Absolute(want, DefaultDbFile);
        }

        static string Absolute(string path, string fallback)
        {
            // ":memory:" and "file:..." are SQLite names, not file paths.
            if (IsSpecialSqliteName(path))
            {
                return path;
            }
            try { return Path.GetFullPath(path); }
            catch (Exception) { return fallback; }
        }

        static bool IsSpecialSqliteName(string path)
        {
            if (string.IsNullOrEmpty(path)) return false;
            return string.Equals(path, ":memory:", StringComparison.OrdinalIgnoreCase)
                || path.StartsWith("file:", StringComparison.OrdinalIgnoreCase);
        }

        /// <summary>
        /// One-time move of a database written by an older build, which opened
        /// "drowsy.db" relative to the working directory -- so the only copy
        /// may sit in the exe folder, in the repo root, or in desktop\.
        /// Copies the newest candidate; never deletes the original.
        /// Returns the path that was copied, or null when there was nothing
        /// to do (or the move failed, which is logged).
        /// </summary>
        public static string MigrateLegacyDb(string target)
        {
            return MigrateLegacyDb(target, DefaultLegacyCandidates());
        }

        /// <summary>Testable core of <see cref="MigrateLegacyDb(string)"/>.</summary>
        public static string MigrateLegacyDb(string target, IEnumerable<string> candidates)
        {
            if (string.IsNullOrEmpty(target) || IsSpecialSqliteName(target))
            {
                return null;
            }
            string full;
            try { full = Path.GetFullPath(target); }
            catch (Exception) { return null; }
            if (File.Exists(full))
            {
                return null;   // already have a database; nothing to move
            }

            string best = null;
            DateTime bestStamp = DateTime.MinValue;
            foreach (string candidate in candidates)
            {
                if (string.IsNullOrEmpty(candidate)) continue;
                string path;
                try { path = Path.GetFullPath(candidate); }
                catch (Exception) { continue; }
                if (string.Equals(path, full, StringComparison.OrdinalIgnoreCase)) continue;
                if (!File.Exists(path)) continue;

                long length;
                DateTime stamp;
                try
                {
                    var info = new FileInfo(path);
                    length = info.Length;
                    stamp = info.LastWriteTimeUtc;
                }
                catch (Exception) { continue; }
                if (length < 512)
                {
                    continue;   // an empty leftover is not an upgrade
                }
                if (stamp > bestStamp)
                {
                    bestStamp = stamp;
                    best = path;
                }
            }
            if (best == null)
            {
                return null;
            }

            try
            {
                string dir = Path.GetDirectoryName(full);
                if (!string.IsNullOrEmpty(dir))
                {
                    Directory.CreateDirectory(dir);
                }
                // Fold the write-ahead log in first: after this the main file
                // is self-contained (the -wal is 0 bytes), so a plain copy is
                // consistent.  If the old file is locked by a running instance
                // the checkpoint is skipped and the -wal is copied alongside.
                FoldWal(best);
                File.Copy(best, full, false);
                string wal = best + "-wal";
                if (File.Exists(wal) && new FileInfo(wal).Length > 32)
                {
                    File.Copy(wal, full + "-wal", true);
                }
                return best;
            }
            catch (Exception e)
            {
                AppLog.Line("db: could not move the old database from " + best + " (" + e.Message + ")");
                TryDelete(full);
                TryDelete(full + "-wal");
                return null;
            }
        }

        /// <summary>
        /// Where older builds may have left "drowsy.db": the working
        /// directory, the exe folder, and up to three parents of it (which
        /// covers desktop\ and the repo root when the exe runs from
        /// desktop\app\bin).
        /// </summary>
        public static IList<string> DefaultLegacyCandidates()
        {
            var outp = new List<string>();
            string cwd = null;
            try { cwd = Directory.GetCurrentDirectory(); }
            catch (Exception) { }
            if (!string.IsNullOrEmpty(cwd))
            {
                AddCandidate(outp, cwd);
            }

            string dir = AppDomain.CurrentDomain.BaseDirectory;
            for (int i = 0; i < 4 && !string.IsNullOrEmpty(dir); i++)
            {
                AddCandidate(outp, dir);
                string trimmed = dir.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
                string parent = Path.GetDirectoryName(trimmed);
                if (string.IsNullOrEmpty(parent) || string.Equals(parent, dir, StringComparison.OrdinalIgnoreCase))
                {
                    break;
                }
                dir = parent;
            }
            return outp;
        }

        static void AddCandidate(List<string> list, string dir)
        {
            try
            {
                string path = Path.GetFullPath(Path.Combine(dir, DbFileName));
                for (int i = 0; i < list.Count; i++)
                {
                    if (string.Equals(list[i], path, StringComparison.OrdinalIgnoreCase))
                    {
                        return;
                    }
                }
                list.Add(path);
            }
            catch (Exception) { }
        }

        static void FoldWal(string path)
        {
            try
            {
                string error;
                IntPtr db = Native.Open(path, out error);
                if (db == IntPtr.Zero)
                {
                    return;
                }
                try { Native.Exec(db, "PRAGMA wal_checkpoint(TRUNCATE)"); }
                finally { Native.Close(db); }
            }
            catch (Exception)
            {
                // A locked or damaged old file: the copy below is still worth
                // trying, and the -wal is carried over when it has content.
            }
        }

        static void TryDelete(string path)
        {
            try { if (File.Exists(path)) File.Delete(path); }
            catch (Exception) { }
        }
    }
}
