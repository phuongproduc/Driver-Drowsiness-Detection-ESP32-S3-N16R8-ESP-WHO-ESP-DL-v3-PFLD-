using System;
using System.Runtime.InteropServices;
using System.Text;

namespace Drowsy
{
    /// <summary>
    /// Minimal SQLite native binding over the <c>winsqlite3.dll</c> that ships
    /// with Windows (verified 3.43.2 on this box).  This is the zero-install
    /// alternative to <c>System.Data.SQLite</c>: no NuGet, no native download,
    /// one assembly that already exists in <c>System32</c>.
    ///
    /// Only the calls the ingest needs are bound: open, exec, prepare/step with
    /// text/int64/double binding, column reads, and close.  Everything is UTF-8;
    /// text columns are copied out by byte length rather than through
    /// <c>Marshal.PtrToStringAnsi</c>, which would use the ANSI code page and
    /// mangle a non-ASCII device id.
    /// </summary>
    public static class Native
    {
        const string Dll = "winsqlite3.dll";

        public const int OK = 0;
        public const int ROW = 100;
        public const int DONE = 101;

        // Column types.
        public const int ColInteger = 1;
        public const int ColFloat = 2;
        public const int ColText = 3;
        public const int ColBlob = 4;
        public const int ColNull = 5;

        public const int OpenReadWrite = 0x00000002;
        public const int OpenCreate = 0x00000004;
        public const int OpenFullMutex = 0x00010000;

        static readonly IntPtr Transient = new IntPtr(-1); // SQLITE_TRANSIENT

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        public static extern IntPtr sqlite3_libversion();

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int sqlite3_open_v2(byte[] filename, out IntPtr db, int flags, IntPtr vfs);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int sqlite3_close_v2(IntPtr db);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int sqlite3_busy_timeout(IntPtr db, int ms);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int sqlite3_exec(IntPtr db, byte[] sql, IntPtr cb, IntPtr arg, out IntPtr err);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern IntPtr sqlite3_errmsg(IntPtr db);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int sqlite3_prepare_v2(IntPtr db, byte[] sql, int nByte, out IntPtr stmt, out IntPtr tail);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int sqlite3_step(IntPtr stmt);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int sqlite3_reset(IntPtr stmt);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int sqlite3_clear_bindings(IntPtr stmt);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int sqlite3_finalize(IntPtr stmt);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int sqlite3_bind_text(IntPtr stmt, int idx, byte[] text, int nBytes, IntPtr destructor);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int sqlite3_bind_int64(IntPtr stmt, int idx, long v);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int sqlite3_bind_double(IntPtr stmt, int idx, double v);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int sqlite3_bind_null(IntPtr stmt, int idx);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int sqlite3_column_count(IntPtr stmt);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern IntPtr sqlite3_column_name(IntPtr stmt, int col);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int sqlite3_column_type(IntPtr stmt, int col);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern long sqlite3_column_int64(IntPtr stmt, int col);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern double sqlite3_column_double(IntPtr stmt, int col);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern IntPtr sqlite3_column_text(IntPtr stmt, int col);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int sqlite3_column_bytes(IntPtr stmt, int col);

        static byte[] Utf8(string s)
        {
            return Encoding.UTF8.GetBytes(s);
        }

        /// <summary>
        /// NUL-terminated UTF-8.  sqlite3_open_v2/exec/prepare_v2 take C
        /// strings, and <see cref="Encoding.UTF8.GetBytes(string)"/> does not
        /// append the terminator: passing it raw lets the native parser read
        /// past the managed array.
        /// </summary>
        static byte[] Utf8z(string s)
        {
            byte[] b = Encoding.UTF8.GetBytes(s);
            Array.Resize(ref b, b.Length + 1);
            return b;
        }

        public static string Version()
        {
            return Marshal.PtrToStringAnsi(sqlite3_libversion());
        }

        // --- connection -----------------------------------------------------

        public static IntPtr Open(string path, out string error)
        {
            IntPtr db;
            int rc = sqlite3_open_v2(Utf8z(path), out db, OpenReadWrite | OpenCreate | OpenFullMutex, IntPtr.Zero);
            if (rc != OK)
            {
                error = "open rc=" + rc;
                if (db != IntPtr.Zero)
                {
                    error = Marshal.PtrToStringAnsi(sqlite3_errmsg(db));
                    sqlite3_close_v2(db);
                }
                return IntPtr.Zero;
            }
            sqlite3_busy_timeout(db, 5000);
            error = null;
            return db;
        }

        public static void Close(IntPtr db)
        {
            if (db != IntPtr.Zero)
            {
                sqlite3_close_v2(db);
            }
        }

        public static void Exec(IntPtr db, string sql)
        {
            IntPtr err;
            int rc = sqlite3_exec(db, Utf8z(sql), IntPtr.Zero, IntPtr.Zero, out err);
            if (rc != OK)
            {
                string msg = err != IntPtr.Zero ? Marshal.PtrToStringAnsi(err) : ("rc=" + rc);
                throw new InvalidOperationException("sqlite exec: " + msg + " :: " + sql);
            }
        }

        public static IntPtr Prepare(IntPtr db, string sql)
        {
            IntPtr stmt;
            IntPtr tail;
            int rc = sqlite3_prepare_v2(db, Utf8z(sql), -1, out stmt, out tail);
            if (rc != OK)
            {
                throw new InvalidOperationException("sqlite prepare rc=" + rc + " :: " + sql);
            }
            return stmt;
        }

        // --- statement ------------------------------------------------------

        public static void BindText(IntPtr stmt, int idx, string s)
        {
            if (s == null)
            {
                BindNull(stmt, idx);
                return;
            }
            byte[] b = Utf8(s);
            sqlite3_bind_text(stmt, idx, b, b.Length, Transient);
        }

        public static void BindNull(IntPtr stmt, int idx)
        {
            sqlite3_bind_null(stmt, idx);
        }

        public static void BindInt64(IntPtr stmt, int idx, long v)
        {
            sqlite3_bind_int64(stmt, idx, v);
        }

        public static void BindDouble(IntPtr stmt, int idx, double v)
        {
            sqlite3_bind_double(stmt, idx, v);
        }

        public static bool Step(IntPtr stmt)
        {
            int rc = sqlite3_step(stmt);
            if (rc == ROW)
            {
                return true;
            }
            if (rc == DONE)
            {
                return false;
            }
            throw new InvalidOperationException("sqlite step rc=" + rc);
        }

        public static void Reset(IntPtr stmt)
        {
            sqlite3_reset(stmt);
            sqlite3_clear_bindings(stmt);
        }

        public static void Finalize(IntPtr stmt)
        {
            if (stmt != IntPtr.Zero)
            {
                sqlite3_finalize(stmt);
            }
        }

        public static int ColumnCount(IntPtr stmt)
        {
            return sqlite3_column_count(stmt);
        }

        public static string ColumnName(IntPtr stmt, int col)
        {
            return Marshal.PtrToStringAnsi(sqlite3_column_name(stmt, col));
        }

        public static int ColumnType(IntPtr stmt, int col)
        {
            return sqlite3_column_type(stmt, col);
        }

        public static bool IsNull(IntPtr stmt, int col)
        {
            return sqlite3_column_type(stmt, col) == ColNull;
        }

        public static long GetInt64(IntPtr stmt, int col)
        {
            return sqlite3_column_int64(stmt, col);
        }

        public static double GetDouble(IntPtr stmt, int col)
        {
            return sqlite3_column_double(stmt, col);
        }

        public static string GetText(IntPtr stmt, int col)
        {
            if (sqlite3_column_type(stmt, col) == ColNull)
            {
                return null;
            }
            IntPtr p = sqlite3_column_text(stmt, col);
            int n = sqlite3_column_bytes(stmt, col);
            if (p == IntPtr.Zero || n <= 0)
            {
                return string.Empty;
            }
            byte[] b = new byte[n];
            Marshal.Copy(p, b, 0, n);
            return Encoding.UTF8.GetString(b);
        }

        public static double? GetNullableDouble(IntPtr stmt, int col)
        {
            return IsNull(stmt, col) ? (double?)null : GetDouble(stmt, col);
        }
    }
}
