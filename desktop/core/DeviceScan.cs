using System;
using System.Collections.Generic;
using System.Net;
using System.Net.NetworkInformation;
using System.Net.Sockets;

namespace Drowsy
{
    /// <summary>
    /// Finds the board on the local link by asking every host for
    /// <c>/api/status</c>.
    ///
    /// The board's address is handed out by whatever network it is on, so it
    /// changes when the rig moves from the house to a phone hotspot to a
    /// classroom. Discovery by broadcast would be nicer, but several access
    /// points drop client-to-client broadcast, and this one does. A /24 sweep is
    /// a couple of seconds and works on every network, including the board's own
    /// access point.
    /// </summary>
    public static class DeviceScan
    {
        /// <summary>Hosts above this count are not swept: a /16 is not a home LAN.</summary>
        const int MAX_HOSTS = 1022;

        /// <summary>One local IPv4 address and the prefix length of its mask.</summary>
        public sealed class LocalNet
        {
            public string Address;
            public int PrefixLength;
        }

        /// <summary>Every usable IPv4 address on an interface that is up.</summary>
        public static List<LocalNet> LocalNets()
        {
            var found = new List<LocalNet>();
            foreach (NetworkInterface ni in NetworkInterface.GetAllNetworkInterfaces())
            {
                if (ni.OperationalStatus != OperationalStatus.Up)
                {
                    continue;
                }
                if (ni.NetworkInterfaceType == NetworkInterfaceType.Loopback)
                {
                    continue;
                }
                IPInterfaceProperties props;
                try
                {
                    props = ni.GetIPProperties();
                }
                catch (NetworkInformationException)
                {
                    continue;
                }
                foreach (UnicastIPAddressInformation ua in props.UnicastAddresses)
                {
                    if (ua.Address.AddressFamily != AddressFamily.InterNetwork)
                    {
                        continue;
                    }
                    if (IPAddress.IsLoopback(ua.Address))
                    {
                        continue;
                    }
                    byte[] b = ua.Address.GetAddressBytes();
                    if (b[0] == 169 && b[1] == 254)
                    {
                        continue; // APIPA: no DHCP answer, nothing to find there
                    }
                    found.Add(new LocalNet
                    {
                        Address = ua.Address.ToString(),
                        PrefixLength = PrefixOf(ua.IPv4Mask),
                    });
                }
            }
            return found;
        }

        /// <summary>Prefix length of a dotted netmask, e.g. 255.255.255.0 -> 24.</summary>
        public static int PrefixOf(IPAddress mask)
        {
            if (mask == null)
            {
                return 24; // the common case, and the one the firmware also assumes
            }
            int bits = 0;
            foreach (byte b in mask.GetAddressBytes())
            {
                for (int i = 7; i >= 0; --i)
                {
                    if ((b & (1 << i)) == 0)
                    {
                        return bits;
                    }
                    ++bits;
                }
            }
            return bits;
        }

        /// <summary>
        /// Every host address in the subnet, network and broadcast excluded.
        /// Empty when the subnet is too large to sweep.
        /// </summary>
        public static List<string> Candidates(string localIp, int prefixLength)
        {
            var list = new List<string>();
            IPAddress parsed;
            if (!IPAddress.TryParse(localIp, out parsed) ||
                parsed.AddressFamily != AddressFamily.InterNetwork)
            {
                return list;
            }
            if (prefixLength < 0 || prefixLength > 32)
            {
                return list;
            }
            uint ip = ToUint(parsed.GetAddressBytes());
            uint mask = prefixLength == 0 ? 0u : 0xFFFFFFFFu << (32 - prefixLength);
            uint network = ip & mask;
            uint broadcast = network | ~mask;
            if (broadcast <= network + 1)
            {
                return list; // /31 or /32: no room for a host
            }
            ulong count = (ulong)(broadcast - network - 1);
            if (count > MAX_HOSTS)
            {
                return list;
            }
            for (uint a = network + 1; a < broadcast; ++a)
            {
                list.Add(FromUint(a));
            }
            return list;
        }

        /// <summary>
        /// True when the body is the device's status JSON. Checked structurally
        /// rather than by substring so a router login page cannot be mistaken
        /// for the board.
        /// </summary>
        public static bool LooksLikeStatus(string body)
        {
            if (string.IsNullOrEmpty(body))
            {
                return false;
            }
            object v;
            if (!Json.TryParse(body, out v))
            {
                return false;
            }
            Dictionary<string, object> o = Json.AsObject(v);
            return o != null && o.ContainsKey("level") && o.ContainsKey("perclos") &&
                   o.ContainsKey("fps");
        }

        /// <summary>
        /// Sweep every local subnet and return the first address that answers
        /// with a status document, or null. Answers the address as a string so
        /// the caller does not have to format it again.
        /// </summary>
        public static string Find(int httpPort, int timeoutMs)
        {
            var targets = new List<string>();
            foreach (LocalNet net in LocalNets())
            {
                targets.AddRange(Candidates(net.Address, net.PrefixLength));
            }
            if (targets.Count == 0)
            {
                return null;
            }

            // A board that is busy serving the preview can take longer than the
            // first pass allows, so a miss is retried once with a wider timeout
            // rather than reported as "not here".
            string hit = Sweep(targets, httpPort, timeoutMs);
            if (hit == null)
            {
                hit = Sweep(targets, httpPort, timeoutMs * 3);
            }
            return hit;
        }

        /// <summary>One pass over every address. Returns the first responder.</summary>
        static string Sweep(List<string> targets, int httpPort, int timeoutMs)
        {
            // Worker threads rather than Parallel.ForEach: every probe blocks
            // while Windows gives up on a dead address, and the thread pool only
            // grows a thread at a time, which turns a short sweep into a long
            // one. Own threads start immediately.
            const int WORKERS = 64;
            string hit = null;
            int next = -1;
            var gate = new object();
            var workers = new List<System.Threading.Thread>();
            int count = Math.Min(WORKERS, targets.Count);
            for (int w = 0; w < count; ++w)
            {
                var t = new System.Threading.Thread(delegate()
                {
                    while (true)
                    {
                        if (hit != null)
                        {
                            return; // someone already found it
                        }
                        int i = System.Threading.Interlocked.Increment(ref next);
                        if (i >= targets.Count)
                        {
                            return;
                        }
                        string err;
                        string body = Http.Get("http://" + targets[i] + ":" + httpPort + "/api/status",
                                               timeoutMs, out err);
                        if (LooksLikeStatus(body))
                        {
                            lock (gate)
                            {
                                if (hit == null)
                                {
                                    hit = targets[i];
                                }
                            }
                            return;
                        }
                    }
                });
                t.IsBackground = true;
                t.Start();
                workers.Add(t);
            }
            foreach (System.Threading.Thread t in workers)
            {
                t.Join();
            }
            return hit;
        }

        static uint ToUint(byte[] b)
        {
            return ((uint)b[0] << 24) | ((uint)b[1] << 16) | ((uint)b[2] << 8) | b[3];
        }

        static string FromUint(uint v)
        {
            return ((v >> 24) & 0xFF) + "." + ((v >> 16) & 0xFF) + "." +
                   ((v >> 8) & 0xFF) + "." + (v & 0xFF);
        }
    }
}
