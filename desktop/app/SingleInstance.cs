using System;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;
using System.Windows.Forms;

namespace Drowsy.App
{
    /// <summary>
    /// One window per session.  Two copies would both try to bind UDP 5000 and
    /// TCP 5001; the second would fail with a message about ports in use, which
    /// looks like a bug rather than "it is already running".  A named mutex is
    /// the whole mechanism -- it disappears with the process, so a crash leaves
    /// nothing to clean up.
    /// </summary>
    internal static class SingleInstance
    {
        const string MutexName = @"Local\Drowsy.App.Monitor";

        static Mutex _mutex;

        /// <summary>True when this process is the only instance.</summary>
        public static bool Acquire()
        {
            bool created;
            try
            {
                _mutex = new Mutex(true, MutexName, out created);
            }
            catch (Exception e)
            {
                AppLog.Line("single instance: mutex unavailable (" + e.GetType().Name + "), continuing");
                return true;
            }
            if (created)
            {
                return true;
            }
            _mutex.Dispose();
            _mutex = null;
            return false;
        }

        public static void Release()
        {
            if (_mutex == null)
            {
                return;
            }
            try { _mutex.ReleaseMutex(); }
            catch (Exception) { }
            _mutex.Dispose();
            _mutex = null;
        }

        /// <summary>Bring the copy that already owns the mutex to the front.</summary>
        public static void ShowOther()
        {
            Process current = Process.GetCurrentProcess();
            string name = Path.GetFileNameWithoutExtension(Application.ExecutablePath);
            Process[] all;
            try { all = Process.GetProcessesByName(name); }
            catch (Exception) { return; }

            for (int i = 0; i < all.Length; i++)
            {
                Process p = all[i];
                try
                {
                    if (p.Id == current.Id)
                    {
                        continue;
                    }
                    IntPtr h = p.MainWindowHandle;
                    if (h == IntPtr.Zero)
                    {
                        continue;   // still starting up; nothing to raise yet
                    }
                    ShowWindow(h, SW_RESTORE);
                    SetForegroundWindow(h);
                    AppLog.Line("single instance: raised the window of pid " + p.Id);
                    return;
                }
                catch (Exception) { }
                finally
                {
                    p.Dispose();
                }
            }
            AppLog.Line("single instance: no other window found to raise");
        }

        const int SW_RESTORE = 9;

        [DllImport("user32.dll")]
        static extern bool ShowWindow(IntPtr hWnd, int cmd);

        [DllImport("user32.dll")]
        static extern bool SetForegroundWindow(IntPtr hWnd);
    }
}
