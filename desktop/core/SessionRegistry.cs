using System;
using System.Collections.Generic;

namespace Drowsy
{
    /// <summary>Per-boot state: gap accounting and the backfill/ack decisions.</summary>
    public sealed class BootState
    {
        public string Dev;
        public long Boot;
        /// <summary>Highest seq known to be stored. null = nothing stored yet.</summary>
        public long? HighWater;
        public long? HelloDropped;
        public long GapsObserved;
        public long Duplicates;
        public long AckSentThrough = -1;
        /// <summary>Negative so the first event on a fresh boot is acked even at clock 0.</summary>
        public long LastAckMs = -SessionRegistry.AckMinIntervalMs;
        public long HelloSeen;
    }

    /// <summary>Process-lifetime counters, for the health view.</summary>
    public sealed class Totals
    {
        public long Telemetry;
        public long EventsNew;
        public long EventsDuplicate;
        public long EventsGap;
        public long BadPayloads;
        public long Backfills;
        public long Acks;
        public readonly Dictionary<string, long> PerSource = new Dictionary<string, long>(StringComparer.Ordinal);
    }

    /// <summary>
    /// This is the part that can be wrong in a way nobody notices: a server that
    /// silently accepts a hole in the event log produces a report that looks
    /// complete.  A port of <c>server/drowsy/session.py</c>.
    ///
    ///   1. <c>B</c> is answered from the database, never from memory.
    ///   2. A gap is counted when a hole is *first* observed.
    ///   3. <c>A</c> is sent as events are stored, capped at one per second.
    /// </summary>
    public sealed class SessionRegistry
    {
        public const long AckMinIntervalMs = 1000;
        const int MaxStates = 64;

        readonly Store _store;
        readonly Func<long> _clock;
        readonly object _lock = new object();
        readonly Dictionary<string, BootState> _states = new Dictionary<string, BootState>(StringComparer.Ordinal);
        readonly LinkedList<string> _order = new LinkedList<string>();

        public readonly Totals Totals = new Totals();

        public SessionRegistry(Store store, Func<long> clock = null)
        {
            _store = store;
            _clock = clock ?? store.Clock;
        }

        public Store Store { get { return _store; } }

        static string Key(string dev, long boot) { return dev + "#" + boot; }

        public BootState State(string dev, long boot)
        {
            lock (_lock)
            {
                string k = Key(dev, boot);
                BootState st;
                if (!_states.TryGetValue(k, out st))
                {
                    st = new BootState { Dev = dev, Boot = boot };
                    st.HighWater = _store.HighWater(dev, boot);
                    _states[k] = st;
                    _order.AddLast(k);
                    if (_states.Count > MaxStates)
                    {
                        string old = _order.First.Value;
                        _order.RemoveFirst();
                        _states.Remove(old);
                    }
                }
                else
                {
                    _order.Remove(k);
                    _order.AddLast(k);
                }
                return st;
            }
        }

        public List<BootState> Snapshot()
        {
            lock (_lock)
            {
                return new List<BootState>(_states.Values);
            }
        }

        void Count(string name) { _store.Bump(name); }

        void Source(string source)
        {
            long n;
            Totals.PerSource.TryGetValue(source, out n);
            Totals.PerSource[source] = n + 1;
        }

        public List<string> OnHello(Hello h, long receivedMs)
        {
            _store.NoteHello(h, receivedMs);
            BootState st = State(h.Dev, h.Boot);
            st.HelloDropped = h.Dropped;
            st.HelloSeen++;
            st.HighWater = _store.HighWater(h.Dev, h.Boot);
            long fromSeq = st.HighWater.HasValue ? st.HighWater.Value : 0;
            AppLog.Line(string.Format("hello dev={0} boot={1} dropped={2} stored_through={3} -> B {4}",
                h.Dev, h.Boot, h.Dropped, st.HighWater.HasValue ? st.HighWater.Value.ToString() : "none", fromSeq));
            return new List<string> { "B " + fromSeq };
        }

        public void OnTelemetry(Telemetry t, string source, long receivedMs)
        {
            _store.AddTelemetry(t, source, receivedMs);
            Totals.Telemetry++;
            Source(source);
        }

        public bool OnEvent(EventMsg e, string source, long receivedMs, out List<string> cmds)
        {
            BootState st = State(e.Dev, e.Boot);
            long? prev = st.HighWater;
            bool accepted = _store.AddEvent(e, source, receivedMs);
            cmds = new List<string>();

            if (!accepted)
            {
                st.Duplicates++;
                Totals.EventsDuplicate++;
                Count("event_duplicate");
                return false;
            }

            Totals.EventsNew++;
            Source(source);
            long missing;
            if (!prev.HasValue)
            {
                missing = e.Seq;
            }
            else if (e.Seq > prev.Value + 1)
            {
                missing = e.Seq - prev.Value - 1;
            }
            else
            {
                missing = 0;
            }
            if (missing > 0)
            {
                st.GapsObserved += missing;
                Totals.EventsGap += missing;
                Count("event_gap");
                AppLog.Line(string.Format("event gap dev={0} boot={1}: {2} event(s) missing before seq {3}{4}",
                    e.Dev, e.Boot, missing, e.Seq,
                    st.HelloDropped.HasValue && st.HelloDropped.Value > 0
                        ? " (device reported dropped=" + st.HelloDropped.Value + ")" : ""));
            }

            if (!prev.HasValue || e.Seq > prev.Value)
            {
                st.HighWater = e.Seq;
            }

            cmds.AddRange(Ack(st, receivedMs, false));
            return true;
        }

        public List<string> OnBackfillEnd(BackfillEnd b, string dev, long boot, long receivedMs)
        {
            Totals.Backfills++;
            Count("backfill");
            BootState st = State(dev, boot);
            st.HighWater = _store.HighWater(dev, boot);
            AppLog.Line(string.Format("backfill_end dev={0} boot={1} sent={2} stored_through={3}",
                dev, boot, b.Sent, st.HighWater.HasValue ? st.HighWater.Value.ToString() : "none"));
            return Ack(st, receivedMs, true);
        }

        public void OnOffline(Offline o, long receivedMs)
        {
            _store.NoteOffline(o, receivedMs);
            Count("offline");
            AppLog.Line(string.Format("offline dev={0} boot={1} reason={2}", o.Dev, o.Boot, o.Reason));
        }

        List<string> Ack(BootState st, long receivedMs, bool force)
        {
            var outp = new List<string>();
            if (!st.HighWater.HasValue)
            {
                return outp;
            }
            if (st.HighWater.Value <= st.AckSentThrough)
            {
                return outp;
            }
            if (!force && receivedMs - st.LastAckMs < AckMinIntervalMs)
            {
                return outp;
            }
            st.AckSentThrough = st.HighWater.Value;
            st.LastAckMs = receivedMs;
            Totals.Acks++;
            Count("ack");
            outp.Add("A " + st.HighWater.Value);
            return outp;
        }
    }
}
