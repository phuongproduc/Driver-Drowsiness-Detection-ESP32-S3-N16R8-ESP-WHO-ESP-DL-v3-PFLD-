"""Per-boot state: gap accounting and the backfill/ack decisions.

This is the part of the server that can be wrong in a way nobody notices: a
server that silently accepts a hole in the event log produces a report that
looks complete.  So it lives in its own module, takes no sockets, and returns
the exact command lines to write back to the device.

Three rules, each with a reason:

1. **``B`` is answered from the database, never from memory.**  ``None`` from
   ``Store.high_water()`` means "I have nothing", and the server then asks for
   everything from seq 0.  The one row that cannot be re-requested is the
   ``boot`` event (seq 0), and the ``hello`` that triggered the request already
   carries the same information, so nothing is actually lost.
2. **A gap is counted when a *hole* is first observed**, i.e. when an incoming
   ``seq`` skips ahead of the stored high-water.  A replay that fills the hole
   later does not decrement the counter: the counter answers "did loss happen",
   while ``high_water + 1 - count`` answers "how big is the hole now".
3. **``A`` is sent as events are stored, not only after a backfill.**  A device
   whose MQTT broker is unreachable but whose TCP link is up would otherwise
   keep its 48-entry ring full forever and start dropping events.  The rate is
   capped at one ``A`` per second so the two control lines do not eat the
   snapshot bandwidth.
"""

from __future__ import annotations

import logging
from collections import OrderedDict
from dataclasses import dataclass, field

from . import wire
from .store import Store

LOG = logging.getLogger("drowsy.session")

#: Minimum spacing between two ``A`` lines on one connection.
ACK_MIN_INTERVAL_MS = 1000

#: Boots whose state is kept in memory.  Everything is re-derivable from the
#: database, so eviction only costs one query.
MAX_STATES = 64


@dataclass
class BootState:
    dev: str
    boot: int
    #: Highest ``seq`` known to be stored.  ``None`` = nothing stored yet.
    high_water: int | None = None
    hello_dropped: int | None = None
    gaps_observed: int = 0
    duplicates: int = 0
    ack_sent_through: int = -1
    #: Negative so the very first event on a fresh boot is acknowledged even
    #: when the clock is a test clock that starts at 0.
    last_ack_ms: int = -ACK_MIN_INTERVAL_MS
    hello_seen: int = 0

    @property
    def key(self) -> tuple[str, int]:
        return (self.dev, self.boot)


@dataclass
class Totals:
    """Process-lifetime counters, for the health endpoint."""

    telemetry: int = 0
    events_new: int = 0
    events_duplicate: int = 0
    events_gap: int = 0
    bad_payloads: int = 0
    backfills: int = 0
    acks: int = 0
    per_source: dict[str, int] = field(default_factory=dict)


class SessionRegistry:
    def __init__(self, store: Store, clock=None):
        self._store = store
        self._clock = clock or store.clock
        self._states: OrderedDict[tuple[str, int], BootState] = OrderedDict()
        self.totals = Totals()

    # --- state --------------------------------------------------------------

    @property
    def store(self) -> Store:
        return self._store

    def state(self, dev: str, boot: int) -> BootState:
        st = self._states.get((dev, boot))
        if st is None:
            st = BootState(dev=dev, boot=boot)
            st.high_water = self._store.high_water(dev, boot)
            self._states[(dev, boot)] = st
            if len(self._states) > MAX_STATES:
                self._states.popitem(last=False)
        self._states.move_to_end((dev, boot))
        return st

    def _count(self, name: str) -> None:
        self._store.bump(name)

    # --- ingest -------------------------------------------------------------

    def on_hello(self, h: wire.Hello, received_ms: int) -> list[str]:
        self._store.note_hello(h, received_ms)
        st = self.state(h.dev, h.boot)
        st.hello_dropped = h.dropped
        st.hello_seen += 1
        # A reconnect is a fresh chance to resume; ask again even if the
        # previous connection already asked, because the answer may have
        # changed (the ring kept growing while the link was down).
        st.high_water = self._store.high_water(h.dev, h.boot)
        from_seq = 0 if st.high_water is None else st.high_water
        LOG.info(
            "hello dev=%s boot=%u dropped=%u stored_through=%s -> B %u",
            h.dev, h.boot, h.dropped, st.high_water, from_seq,
        )
        return [f"B {from_seq}"]

    def on_telemetry(self, t: wire.Telemetry, source: str, received_ms: int) -> None:
        self._store.add_telemetry(t, source, received_ms)
        self.totals.telemetry += 1
        self.totals.per_source[source] = self.totals.per_source.get(source, 0) + 1

    def on_event(self, e: wire.Event, source: str, received_ms: int) -> tuple[bool, list[str]]:
        st = self.state(e.dev, e.boot)
        prev = st.high_water
        accepted = self._store.add_event(e, source, received_ms)
        cmds: list[str] = []

        if not accepted:
            st.duplicates += 1
            self.totals.events_duplicate += 1
            self._count("event_duplicate")
            return False, cmds

        self.totals.events_new += 1
        self.totals.per_source[source] = self.totals.per_source.get(source, 0) + 1
        if prev is None:
            missing = e.seq  # 0..seq-1 are unknown: we hold no watermark
        elif e.seq > prev + 1:
            missing = e.seq - prev - 1
        else:
            missing = 0
        if missing > 0:
            st.gaps_observed += missing
            self.totals.events_gap += missing
            self._count("event_gap")
            LOG.warning(
                "event gap dev=%s boot=%u: %d event(s) missing before seq %u%s",
                e.dev, e.boot, missing, e.seq,
                " (device reported dropped=%u)" % st.hello_dropped
                if st.hello_dropped else "",
            )

        if prev is None or e.seq > prev:
            st.high_water = e.seq

        cmds.extend(self._ack(st, received_ms, force=False))
        return True, cmds

    def on_backfill_end(self, b: wire.BackfillEnd, dev: str, boot: int, received_ms: int) -> list[str]:
        self.totals.backfills += 1
        self._count("backfill")
        st = self.state(dev, boot)
        # Refresh from the database: on_backfill_end is the point where the
        # device believes the replay is complete.
        st.high_water = self._store.high_water(dev, boot)
        LOG.info("backfill_end dev=%s boot=%u sent=%u stored_through=%s",
                 dev, boot, b.sent, st.high_water)
        return self._ack(st, received_ms, force=True)

    def on_offline(self, o: wire.Offline, received_ms: int) -> None:
        self._store.note_offline(o, received_ms)
        self._count("offline")

    def _ack(self, st: BootState, received_ms: int, force: bool) -> list[str]:
        if st.high_water is None:
            return []
        if st.high_water <= st.ack_sent_through:
            return []
        if not force and received_ms - st.last_ack_ms < ACK_MIN_INTERVAL_MS:
            return []
        st.ack_sent_through = st.high_water
        st.last_ack_ms = received_ms
        self.totals.acks += 1
        self._count("ack")
        return [f"A {st.high_water}"]

    # --- introspection ------------------------------------------------------

    def boot_state(self, dev: str, boot: int) -> BootState:
        return self.state(dev, boot)

    def snapshot(self) -> list[dict]:
        return [
            {
                "dev": s.dev,
                "boot": s.boot,
                "high_water": s.high_water,
                "ack_sent_through": s.ack_sent_through,
                "gaps_observed": s.gaps_observed,
                "duplicates": s.duplicates,
                "hello_dropped": s.hello_dropped,
                "hello_seen": s.hello_seen,
            }
            for s in self._states.values()
        ]
