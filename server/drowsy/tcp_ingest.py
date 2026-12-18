"""TCP snapshot + backfill channel.

The device dials out and speaks newline-delimited lines (``docs/protocol.md``
§6).  The framing and the state machine live in :class:`TcpSession`, which
consumes bytes and returns the command lines to write back; the socketserver
handler is a thin adapter.  That split is what lets the whole channel be tested
on loopback -- and, more importantly, tested with *partial* reads, which is the
case that usually breaks a naive line reader.
"""

from __future__ import annotations

import logging
import socketserver

from . import wire
from .session import SessionRegistry

LOG = logging.getLogger("drowsy.tcp")

#: Longest legal line: 400 B in the firmware, a JSON object with a device id.
MAX_LINE = 1024

#: A line that grows past this without a newline is thrown away rather than
#: buffered forever; the device reconnects and the ring still has the events.
MAX_BUFFER = 8 * 1024

#: The device sends a snapshot every second; silence means a dead link.
IDLE_TIMEOUT_S = 30.0


class TcpSession:
    """One TCP connection's framing + protocol state."""

    def __init__(self, registry: SessionRegistry, peer: str = "?"):
        self.registry = registry
        self.peer = peer
        self.dev: str | None = None
        self.boot: int | None = None
        self.hello: wire.Hello | None = None
        self._buf = bytearray()
        self._discarding = False
        self.closed = False
        #: Counters the health endpoint reports.
        self.lines = 0
        self.bad = 0
        self.orphans = 0
        self.snapshots = 0
        self.events = 0
        self.too_long = 0

    # --- framing ------------------------------------------------------------

    def feed(self, data: bytes) -> list[str]:
        """Consume raw bytes, return command lines to send back."""
        out: list[str] = []
        self._buf.extend(data)
        while True:
            nl = self._buf.find(b"\n")
            if nl < 0:
                if len(self._buf) > MAX_BUFFER:
                    # Unrecoverable garbage: drop it and resynchronise on the
                    # next newline instead of killing a session that has a ring
                    # full of events to replay.
                    self._buf.clear()
                    self._discarding = True
                    self.too_long += 1
                return out
            raw = bytes(self._buf[:nl])
            del self._buf[: nl + 1]
            if self._discarding:
                self._discarding = False
                continue
            out.extend(self._line(raw))
            if self.closed:
                return out

    def _line(self, raw: bytes) -> list[str]:
        line = raw.decode("utf-8", "replace").rstrip("\r")
        if not line.strip():
            return []
        self.lines += 1
        if len(line) > MAX_LINE:
            self.too_long += 1
            self.bad += 1
            return []
        try:
            kind, obj = wire.parse_line(line)
        except wire.BadPayload as e:
            self.bad += 1
            self.registry.totals.bad_payloads += 1
            self.registry.store.bump("bad_payload")
            LOG.warning("tcp %s: %s (%d B)", self.peer, e, len(line))
            return []

        now = self.registry.store.clock()
        if kind == "hello":
            try:
                h = wire.hello(obj)
            except wire.BadPayload as e:
                return self._bad(e)
            self.dev, self.boot = h.dev, h.boot
            self.hello = h
            return self.registry.on_hello(h, now)

        if kind == "telemetry":
            try:
                t = wire.telemetry(obj)
            except wire.BadPayload as e:
                return self._bad(e)
            self.registry.on_telemetry(t, "tcp", now)
            self.snapshots += 1
            return []

        if kind == "event":
            try:
                e = wire.event(obj)
            except wire.BadPayload as exc:
                return self._bad(exc)
            _, cmds = self.registry.on_event(e, "tcp", now)
            self.events += 1
            return cmds

        # backfill_end carries no device id: it only means something after a
        # hello on the same connection.
        try:
            b = wire.backfill_end(obj)
        except wire.BadPayload as exc:
            return self._bad(exc)
        if self.dev is None or self.boot is None:
            self.orphans += 1
            return []
        return self.registry.on_backfill_end(b, self.dev, self.boot, now)

    def _bad(self, e: Exception) -> list[str]:
        self.bad += 1
        self.registry.totals.bad_payloads += 1
        self.registry.store.bump("bad_payload")
        LOG.warning("tcp %s: %s", self.peer, e)
        return []


class _Handler(socketserver.BaseRequestHandler):
    def handle(self) -> None:
        peer = f"{self.client_address[0]}:{self.client_address[1]}"
        LOG.info("tcp: connection from %s", peer)
        session = TcpSession(self.server.registry, peer)  # type: ignore[attr-defined]
        self.request.settimeout(IDLE_TIMEOUT_S)
        try:
            while True:
                data = self.request.recv(4096)
                if not data:
                    break
                for cmd in session.feed(data):
                    self.request.sendall((cmd + "\n").encode("ascii"))
        except (TimeoutError, OSError) as e:
            LOG.info("tcp: %s ended: %s", peer, e)
        finally:
            if session.dev is not None and session.boot is not None:
                self.server.registry.store.set_tcp_connected(  # type: ignore[attr-defined]
                    session.dev, session.boot, False
                )
            LOG.info(
                "tcp: %s closed (lines=%d snapshots=%d events=%d bad=%d orphans=%d too_long=%d)",
                peer, session.lines, session.snapshots, session.events,
                session.bad, session.orphans, session.too_long,
            )


class TcpServer(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True

    def __init__(self, addr: tuple[str, int], registry: SessionRegistry):
        super().__init__(addr, _Handler)
        self.registry = registry
