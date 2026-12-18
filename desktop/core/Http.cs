using System;
using System.IO;
using System.Net;
using System.Text;

namespace Drowsy
{
    /// <summary>
    /// Tiny synchronous HTTP client for the device's own status page.
    ///
    /// The device exposes <c>GET /api/status</c> and <c>POST /api/ack</c> with
    /// no auth (docs/protocol.md §5).  <see cref="System.Net.HttpWebRequest"/>
    /// is used rather than <c>HttpClient</c> so the app needs only the base
    /// framework assemblies.  The proxy is disabled: on a LAN a configured
    /// system proxy turns a 10 ms request into a 10 s timeout.
    /// </summary>
    public static class Http
    {
        static HttpWebRequest Make(string url, string method, int timeoutMs)
        {
            var req = (HttpWebRequest)WebRequest.Create(url);
            req.Method = method;
            req.Timeout = timeoutMs;
            req.ReadWriteTimeout = timeoutMs;
            req.Proxy = null;
            req.KeepAlive = false;
            req.AutomaticDecompression = DecompressionMethods.None;
            return req;
        }

        static string Read(HttpWebRequest req, out string error)
        {
            try
            {
                using (var resp = (HttpWebResponse)req.GetResponse())
                using (var sr = new StreamReader(resp.GetResponseStream(), Encoding.UTF8))
                {
                    error = null;
                    return sr.ReadToEnd();
                }
            }
            catch (WebException e)
            {
                using (var r = e.Response as HttpWebResponse)
                {
                    error = r != null ? ("HTTP " + (int)r.StatusCode) : e.Message;
                }
                return null;
            }
            catch (Exception e)
            {
                error = e.Message;
                return null;
            }
        }

        public static string Get(string url, int timeoutMs, out string error)
        {
            try
            {
                return Read(Make(url, "GET", timeoutMs), out error);
            }
            catch (Exception e)
            {
                error = e.Message;
                return null;
            }
        }

        public static string Post(string url, string body, int timeoutMs, out string error)
        {
            try
            {
                HttpWebRequest req = Make(url, "POST", timeoutMs);
                if (body != null)
                {
                    byte[] b = Encoding.UTF8.GetBytes(body);
                    req.ContentType = "application/json";
                    req.ContentLength = b.Length;
                    using (Stream s = req.GetRequestStream())
                    {
                        s.Write(b, 0, b.Length);
                    }
                }
                return Read(req, out error);
            }
            catch (Exception e)
            {
                // A refused connection or a timeout happens before there is a
                // response to read. Callers treat a null body as "not reachable",
                // so this must not throw out of a background work item.
                error = e.Message;
                return null;
            }
        }
    }
}
