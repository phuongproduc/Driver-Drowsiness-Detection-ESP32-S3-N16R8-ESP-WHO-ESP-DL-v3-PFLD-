using System;
using System.Windows.Forms;

namespace Drowsy.App
{
    internal static class Program
    {
        [STAThread]
        static void Main()
        {
            // Logging and dump registration come first, so a failure during
            // startup is on disk like any other.
            AppPaths.EnsureDirs();
            AppLog.Open(AppPaths.LogDir);
            AppLog.Line("=== Drowsiness Monitor starting (" +
                        (IntPtr.Size == 8 ? "x64" : "x86") + ") ===");
            AppLog.Line("exe: " + AppDomain.CurrentDomain.BaseDirectory);

            CrashGuard.Install();

            // One window per session: two copies would fight over UDP/TCP.
            if (!SingleInstance.Acquire())
            {
                AppLog.Line("another instance is already running; raising it and exiting");
                SingleInstance.ShowOther();
                AppLog.Line("=== exit (second instance) ===");
                AppLog.Close();
                return;
            }

            string sqlite;
            try { sqlite = Native.Version(); }
            catch (Exception e)
            {
                sqlite = "unavailable";
                AppLog.Exception("winsqlite3", e);
            }
            AppLog.Line("sqlite: " + sqlite);

            try
            {
                // Older builds used a working-directory-relative "drowsy.db";
                // pull that history into the one absolute location once.
                string moved = AppPaths.MigrateLegacyDb(AppPaths.DefaultDbFile);
                if (moved != null)
                {
                    AppLog.Line("db: moved the old database from " + moved);
                }
                AppLog.Line("db: " + AppPaths.DefaultDbFile);
            }
            catch (Exception e)
            {
                AppLog.Exception("db migration", e);
            }

            try
            {
                Application.EnableVisualStyles();
                Application.SetCompatibleTextRenderingDefault(false);
                Application.Run(new MainForm());
            }
            catch (Exception e)
            {
                AppLog.Exception("main loop", e);
                throw;
            }
            finally
            {
                AppLog.Line("=== exit ===");
                SingleInstance.Release();
                AppLog.Close();
            }
        }
    }
}
