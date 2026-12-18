using System;
using System.Collections.Generic;
using System.Globalization;
using System.Text;

namespace Drowsy
{
    /// <summary>
    /// A small, self-contained JSON reader/writer.
    ///
    /// Why not <c>System.Web.Extensions</c>'s <c>JavaScriptSerializer</c>: it is
    /// present here, but it hands back <c>decimal</c>/<c>int</c> and hides the
    /// integer-vs-float distinction the wire validation depends on, and it is one
    /// more assembly that has to load before the first row can be stored.  The
    /// payloads are flat objects with simple values (docs/protocol.md), so a
    /// hand-written recursive-descent reader is ~150 lines and is unit-tested.
    ///
    /// Values are represented as:
    ///   object        -&gt; Dictionary&lt;string, object&gt;
    ///   array         -&gt; List&lt;object&gt;
    ///   string        -&gt; string
    ///   integer       -&gt; long      (no '.', 'e' or 'E')
    ///   real          -&gt; double
    ///   true / false  -&gt; bool
    ///   null          -&gt; null
    /// The integer/real split mirrors Python's <c>int</c>/<c>float</c> so the
    /// ported validation in <see cref="Wire"/> behaves the same way.
    /// </summary>
    public static class Json
    {
        public static object Parse(string text)
        {
            if (text == null)
            {
                throw new FormatException("json: null input");
            }
            int i = 0;
            object v = ParseValue(text, ref i);
            SkipWs(text, ref i);
            if (i != text.Length)
            {
                throw new FormatException("json: trailing bytes at " + i);
            }
            return v;
        }

        public static bool TryParse(string text, out object value)
        {
            try
            {
                value = Parse(text);
                return true;
            }
            catch (FormatException)
            {
                value = null;
                return false;
            }
        }

        static void SkipWs(string s, ref int i)
        {
            while (i < s.Length)
            {
                char c = s[i];
                if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
                {
                    i++;
                    continue;
                }
                break;
            }
        }

        static object ParseValue(string s, ref int i)
        {
            SkipWs(s, ref i);
            if (i >= s.Length)
            {
                throw new FormatException("json: unexpected end of input");
            }
            char c = s[i];
            switch (c)
            {
                case '{':
                    return ParseObject(s, ref i);
                case '[':
                    return ParseArray(s, ref i);
                case '"':
                    return ParseString(s, ref i);
                case 't':
                    Expect(s, ref i, "true");
                    return true;
                case 'f':
                    Expect(s, ref i, "false");
                    return false;
                case 'n':
                    Expect(s, ref i, "null");
                    return null;
                default:
                    return ParseNumber(s, ref i);
            }
        }

        static void Expect(string s, ref int i, string word)
        {
            if (i + word.Length > s.Length || string.CompareOrdinal(s, i, word, 0, word.Length) != 0)
            {
                throw new FormatException("json: expected '" + word + "' at " + i);
            }
            i += word.Length;
        }

        static Dictionary<string, object> ParseObject(string s, ref int i)
        {
            var o = new Dictionary<string, object>(StringComparer.Ordinal);
            i++; // '{'
            SkipWs(s, ref i);
            if (i < s.Length && s[i] == '}')
            {
                i++;
                return o;
            }
            while (true)
            {
                SkipWs(s, ref i);
                if (i >= s.Length || s[i] != '"')
                {
                    throw new FormatException("json: expected key at " + i);
                }
                string key = ParseString(s, ref i);
                SkipWs(s, ref i);
                if (i >= s.Length || s[i] != ':')
                {
                    throw new FormatException("json: expected ':' at " + i);
                }
                i++;
                o[key] = ParseValue(s, ref i);
                SkipWs(s, ref i);
                if (i >= s.Length)
                {
                    throw new FormatException("json: unterminated object");
                }
                if (s[i] == ',')
                {
                    i++;
                    continue;
                }
                if (s[i] == '}')
                {
                    i++;
                    return o;
                }
                throw new FormatException("json: expected ',' or '}' at " + i);
            }
        }

        static List<object> ParseArray(string s, ref int i)
        {
            var a = new List<object>();
            i++; // '['
            SkipWs(s, ref i);
            if (i < s.Length && s[i] == ']')
            {
                i++;
                return a;
            }
            while (true)
            {
                a.Add(ParseValue(s, ref i));
                SkipWs(s, ref i);
                if (i >= s.Length)
                {
                    throw new FormatException("json: unterminated array");
                }
                if (s[i] == ',')
                {
                    i++;
                    continue;
                }
                if (s[i] == ']')
                {
                    i++;
                    return a;
                }
                throw new FormatException("json: expected ',' or ']' at " + i);
            }
        }

        static string ParseString(string s, ref int i)
        {
            i++; // opening quote
            var sb = new StringBuilder();
            while (i < s.Length)
            {
                char c = s[i++];
                if (c == '"')
                {
                    return sb.ToString();
                }
                if (c != '\\')
                {
                    sb.Append(c);
                    continue;
                }
                if (i >= s.Length)
                {
                    break;
                }
                char e = s[i++];
                switch (e)
                {
                    case '"': sb.Append('"'); break;
                    case '\\': sb.Append('\\'); break;
                    case '/': sb.Append('/'); break;
                    case 'b': sb.Append('\b'); break;
                    case 'f': sb.Append('\f'); break;
                    case 'n': sb.Append('\n'); break;
                    case 'r': sb.Append('\r'); break;
                    case 't': sb.Append('\t'); break;
                    case 'u':
                        if (i + 4 > s.Length)
                        {
                            throw new FormatException("json: bad \\u escape");
                        }
                        ushort code = ushort.Parse(s.Substring(i, 4), NumberStyles.HexNumber,
                                                    CultureInfo.InvariantCulture);
                        i += 4;
                        sb.Append((char)code);
                        break;
                    default:
                        throw new FormatException("json: bad escape '\\" + e + "'");
                }
            }
            throw new FormatException("json: unterminated string");
        }

        static object ParseNumber(string s, ref int i)
        {
            int start = i;
            bool isFloat = false;
            if (i < s.Length && (s[i] == '-' || s[i] == '+'))
            {
                i++;
            }
            while (i < s.Length)
            {
                char c = s[i];
                if (c >= '0' && c <= '9')
                {
                    i++;
                    continue;
                }
                if (c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-')
                {
                    isFloat = true;
                    i++;
                    continue;
                }
                break;
            }
            string tok = s.Substring(start, i - start);
            if (tok.Length == 0)
            {
                throw new FormatException("json: expected a value at " + start);
            }
            if (!isFloat)
            {
                long l;
                if (long.TryParse(tok, NumberStyles.Integer, CultureInfo.InvariantCulture, out l))
                {
                    return l;
                }
            }
            double d;
            if (double.TryParse(tok, NumberStyles.Float, CultureInfo.InvariantCulture, out d))
            {
                return d;
            }
            throw new FormatException("json: bad number '" + tok + "'");
        }

        /// <summary>Escape and quote a string for output.</summary>
        public static string Quote(string s)
        {
            if (s == null)
            {
                return "null";
            }
            var sb = new StringBuilder(s.Length + 2);
            sb.Append('"');
            foreach (char c in s)
            {
                switch (c)
                {
                    case '"': sb.Append("\\\""); break;
                    case '\\': sb.Append("\\\\"); break;
                    case '\b': sb.Append("\\b"); break;
                    case '\f': sb.Append("\\f"); break;
                    case '\n': sb.Append("\\n"); break;
                    case '\r': sb.Append("\\r"); break;
                    case '\t': sb.Append("\\t"); break;
                    default:
                        if (c < 0x20)
                        {
                            sb.Append("\\u").Append(((int)c).ToString("x4", CultureInfo.InvariantCulture));
                        }
                        else
                        {
                            sb.Append(c);
                        }
                        break;
                }
            }
            sb.Append('"');
            return sb.ToString();
        }

        // --- typed accessors used by Wire and the GUI -----------------------

        public static Dictionary<string, object> AsObject(object v)
        {
            return v as Dictionary<string, object>;
        }

        public static bool IsInt(object v)
        {
            return v is long;
        }

        public static bool IsNumber(object v)
        {
            return v is long || v is double;
        }

        public static double ToDouble(object v)
        {
            if (v is long)
            {
                return (long)v;
            }
            return (double)v;
        }
    }
}
