using System;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using System.Windows.Forms;

namespace Drowsy.App
{
    /// <summary>
    /// Last-resort diagnostics for a GUI that is supposed to run unattended.
    ///
    /// Two things are needed after a native failure: what the managed code was
    /// doing (the file log gets every unhandled exception, including the ones
    /// that would otherwise only show a dialog nobody is there to click), and
    /// a dump that can be opened in a debugger.  <c>WerRegisterAppLocalDump</c>
    /// asks Windows Error Reporting for a dump of this one process without the
    /// elevation that an HKLM LocalDumps key would need.
    /// </summary>
    internal static class CrashGuard
    {
        /// <summary>
        /// Tells WER to keep a dump of this process in
        /// %LOCALAPPDATA%\&lt;localAppDataRelativePath&gt;.  Windows 8.1+;
        /// older systems simply do not have the entry point.
        /// </summary>
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = false)]
        static extern int WerRegisterAppLocalDump(string localAppDataRelativePath);

        public static void Install()
        {
            RegisterDumps();
            InstallHandlers();
        }

        static void RegisterDumps()
        {
            string relative = AppPaths.DumpDirRelative;
            try
            {
                int hr = WerRegisterAppLocalDump(relative);
                AppLog.Line(hr == 0
                    ? "crash dumps: %LOCALAPPDATA%\\" + relative
                    : "crash dumps: WerRegisterAppLocalDump failed hr=0x" + hr.ToString("X8"));
            }
            catch (Exception e)
            {
                AppLog.Line("crash dumps: not available on this Windows (" + e.GetType().Name + ")");
            }
        }

        static void InstallHandlers()
        {
            // Without CatchException the ThreadException event never fires and
            // WinForms shows its own dialog instead.
            try
            {
                Application.SetUnhandledExceptionMode(UnhandledExceptionMode.CatchException);
            }
            catch (InvalidOperationException)
            {
                // A window handle already exists; nothing we can do this late.
            }

            Application.ThreadException += delegate(object sender, System.Threading.ThreadExceptionEventArgs e)
            {
                AppLog.Exception("ui thread", e.Exception);
                try
                {
                    MessageBox.Show(
                        "The window hit an error and kept running.\r\n\r\n" +
                        e.Exception.Message + "\r\n\r\n" +
                        "Details are in " + AppPaths.LogDir,
                        "Drowsiness Monitor", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                }
                catch (Exception)
                {
                }
            };

            AppDomain.CurrentDomain.UnhandledException += delegate(object sender, UnhandledExceptionEventArgs e)
            {
                AppLog.Exception("process" + (e.IsTerminating ? " (terminating)" : ""),
                    e.ExceptionObject as Exception);
                AppLog.Line("=== unhandled exception, process " + (e.IsTerminating ? "exiting" : "continuing") + " ===");
                AppLog.Close();
            };

            TaskScheduler.UnobservedTaskException += delegate(object sender, UnobservedTaskExceptionEventArgs e)
            {
                AppLog.Exception("task", e.Exception);
                e.SetObserved();
            };
        }
    }
}
