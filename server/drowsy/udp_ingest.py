"""UDP telemetry ingest.

One flat JSON object per datagram, no reply, no retransmission -- that is the
whole contract.  The server is therefore allowed to be lossy here and must not
block: a dropped datagram costs one row out of five per second, and the TCP
snapshot stream carries the same numbers at 1 Hz as a cross-check.

``handle_datagram`` takes bytes and holds no socket, so the parser path is
tested without a network.
"""

from __future__ import annotations

import logging
import socket
import socketserver

from . import wire
from .session import SessionRegistry

LOG = logging.getLogger("drowsy.udp")

#: A telemetry object is ~250 B.  64 KB is the largest legal IPv4 datagram and
#: would let one hostile packet allocate a lot; 4 KB is generous and bounded.
RECV_BUFFER = 4096


class UdpIngest:
    def __init__(self, registry: SessionRegistry):
        self.registry = registry
        #: Datagrams received / stored / rejected, for the health endpoint.
        self.received = 0
        self.stored = 0
        self.rejected = 0
        self.wrong_source = 0

    def handle_datagram(self, data: bytes, addr: tuple[str, int] | None = None) -> bool:
        self.received += 1
        try:
            t = wire.udp_datagram(data)
        except wire.BadPayload as e:
            self.rejected += 1
            self.registry.totals.bad_payloads += 1
            self.registry.store.bump("bad_payload")
            LOG.warning("udp %s: %s", addr, e)
            return False
        self.registry.on_telemetry(t, "udp", self.registry.store.clock())
        self.stored += 1
        return True


class _Handler(socketserver.BaseRequestHandler):
    def handle(self) -> None:
        data, sock = self.request
        self.server.ingest.handle_datagram(data, self.client_address)  # type: ignore[attr-defined]


class UdpServer(socketserver.ThreadingUDPServer):
    allow_reuse_address = True
    daemon_threads = True
    #: Telemetry is fire-and-forget; a slow DB write must not make the OS drop
    #: packets that are already in the socket buffer.
    request_queue_size = 32

    def __init__(self, addr: tuple[str, int], registry: SessionRegistry):
        super().__init__(addr, _Handler)
        self.ingest = UdpIngest(registry)
        try:
            self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 256 * 1024)
        except OSError:
            pass

    # The counters live in the ingest object; the HTTP layer only needs to read
    # them, so the server delegates instead of duplicating the attributes.
    @property
    def received(self) -> int:
        return self.ingest.received

    @property
    def stored(self) -> int:
        return self.ingest.stored

    @property
    def rejected(self) -> int:
        return self.ingest.rejected
