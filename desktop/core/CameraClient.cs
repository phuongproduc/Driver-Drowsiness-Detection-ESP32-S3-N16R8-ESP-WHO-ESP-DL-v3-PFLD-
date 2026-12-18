using System;
using System.IO;
using System.Net;
using System.Net.Cache;

namespace Drowsy
{
    /// <summary>
    /// One JPEG per request from the device's <c>GET /snapshot</c>.
    ///
    /// The device also has <c>GET /stream</c> (MJPEG), but its HTTP server
    /// runs one request at a time: with a stream open, <c>/api/status</c>
    /// timed out after 4 s, and answered in 152 ms once the stream was closed.
    /// Polling the snapshot keeps the status poll and the operator ack alive;
    /// the camera itself runs at ~3.4 fps, so a 280 ms poll loses nothing.
    ///
    /// Core stays free of System.Drawing: this returns the JPEG bytes and the
    /// app decodes them.
    /// </summary>
    public sealed class CameraClient
    {
        /// <summary>A 640x480 JPEG measures ~18 KB; anything past this is not one.</summary>
        const int MaxBytes = 4 * 1024 * 1024;

        /// <summary><c>http://host:port</c>, no trailing slash.</summary>
        public string BaseUrl { get; private set; }

        public CameraClient(string baseUrl)
        {
            if (string.IsNullOrEmpty(baseUrl))
            {
                throw new ArgumentException("camera url is empty", "baseUrl");
            }
            BaseUrl = baseUrl.TrimEnd('/');
        }

        /// <summary>
        /// Build the base url from whatever the operator typed in the HTTP
        /// field and the source IP the ingest learned.  Accepts a bare host,
        /// <c>host:port</c>, or a full <c>http://host:port/</c>; a path is cut.
        /// </summary>
        public static string BuildBaseUrl(string host, int port)
        {
            if (host == null)
            {
                return null;
            }
            string h = host.Trim();
            if (h.Length == 0)
            {
                return null;
            }
            int scheme = h.IndexOf("://", StringComparison.Ordinal);
            if (scheme >= 0)
            {
                h = h.Substring(scheme + 3);
            }
            int slash = h.IndexOf('/');
            if (slash >= 0)
            {
                h = h.Substring(0, slash);
            }
            h = h.TrimEnd('/');
            if (h.Length == 0)
            {
                return null;
            }
            if (h.IndexOf(':') < 0 && port > 0)
            {
                h = h + ":" + port;
            }
            return "http://" + h;
        }

        /// <summary>
        /// Fetch one plain JPEG.  Returns null and sets <paramref name="error"/>
        /// when there is no usable JPEG; <paramref name="contentType"/> is
        /// kept even on failure so the UI can say what the device sent.
        /// </summary>
        public byte[] Snapshot(int timeoutMs, out string error, out string contentType)
        {
            int status;
            byte[] body = Fetch("/snapshot", timeoutMs, MaxBytes,
                                out error, out contentType, out status);
            if (body == null)
            {
                return null;
            }
            if (!IsJpeg(body, 0))
            {
                error = "not a JPEG (" + (contentType ?? "no type") + ", " +
                        body.Length + " bytes)";
                return null;
            }
            return body;
        }

        /// <summary>
        /// Fetch one JPEG plus the geometry of that same frame from
        /// <c>GET /frame</c> (overlay block, then JPEG).  The pair comes from
        /// one response, so the points can never describe a later frame than
        /// the pixels.
        ///
        /// <paramref name="endpointMissing"/> is true only when the device
        /// answered 404, which lets the caller fall back to
        /// <see cref="Snapshot"/> on firmware that predates <c>/frame</c>.
        /// A 404 also means "no frame yet" at boot, so the caller must check
        /// whether the fallback actually produced a frame before giving up.
        /// </summary>
        public byte[] Frame(int timeoutMs, out OverlayData overlay, out string error,
                            out string contentType, out bool endpointMissing)
        {
            overlay = null;
            int status;
            byte[] body = Fetch("/frame", timeoutMs, MaxBytes + OverlayData.BytesOnWire,
                                out error, out contentType, out status);
            endpointMissing = status == 404;
            if (body == null)
            {
                return null;
            }
            if (body.Length < OverlayData.BytesOnWire + 4)
            {
                error = "short /frame packet (" + body.Length + " bytes)";
                return null;
            }
            overlay = OverlayData.Parse(body, 0, OverlayData.BytesOnWire);
            if (overlay == null)
            {
                error = "bad /frame overlay header (magic/version)";
                return null;
            }
            int at = OverlayData.BytesOnWire;
            if (!IsJpeg(body, at))
            {
                error = "no JPEG after the overlay header (" + (contentType ?? "no type") +
                        ", " + body.Length + " bytes)";
                overlay = null;
                return null;
            }
            var jpeg = new byte[body.Length - at];
            Buffer.BlockCopy(body, at, jpeg, 0, jpeg.Length);
            return jpeg;
        }

        static bool IsJpeg(byte[] b, int at)
        {
            return b != null && b.Length >= at + 2 && b[at] == 0xFF && b[at + 1] == 0xD8;
        }

        /// <summary>One GET, whole body. Sets <paramref name="status"/> even on failure.</summary>
        byte[] Fetch(string path, int timeoutMs, int maxBytes, out string error,
                     out string contentType, out int status)
        {
            error = null;
            contentType = null;
            status = 0;
            try
            {
                var req = (HttpWebRequest)WebRequest.Create(BaseUrl + path);
                req.Method = "GET";
                req.Timeout = timeoutMs;
                req.ReadWriteTimeout = timeoutMs;
                req.Proxy = null;
                req.KeepAlive = false;   // the device closes the session anyway
                req.AutomaticDecompression = DecompressionMethods.None;
                req.CachePolicy = new RequestCachePolicy(RequestCacheLevel.NoCacheNoStore);

                using (var resp = (HttpWebResponse)req.GetResponse())
                using (Stream s = resp.GetResponseStream())
                using (var ms = new MemoryStream(32 * 1024))
                {
                    status = (int)resp.StatusCode;
                    contentType = resp.ContentType;
                    var buf = new byte[16 * 1024];
                    int n;
                    while ((n = s.Read(buf, 0, buf.Length)) > 0)
                    {
                        if (ms.Length + n > maxBytes)
                        {
                            error = "response larger than " + (maxBytes / 1024) + " KB";
                            return null;
                        }
                        ms.Write(buf, 0, n);
                    }
                    return ms.ToArray();
                }
            }
            catch (WebException e)
            {
                using (var r = e.Response as HttpWebResponse)
                {
                    if (r != null)
                    {
                        status = (int)r.StatusCode;
                        contentType = r.ContentType;
                        error = "HTTP " + (int)r.StatusCode + " " + r.StatusDescription;
                    }
                    else
                    {
                        error = e.Status == WebExceptionStatus.Timeout
                            ? "timeout after " + timeoutMs + " ms"
                            : e.Message;
                    }
                }
                return null;
            }
            catch (Exception e)
            {
                error = e.Message;
                return null;
            }
        }
    }
}
