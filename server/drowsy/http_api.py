"""Read-only HTTP API + a local status page.

What this endpoint deliberately does **not** do: silence the device.  The
device dials out and has no inbound route (``docs/protocol.md`` §1), so nothing
this server does can reach it.  ``POST /api/ack`` therefore records an *operator
acknowledgement* in the database -- who acknowledged, when -- which is what an
audit trail needs.  The alarm itself is still stopped by the button on the
device or by ``POST /api/ack`` on the device's own web page.

All handlers are plain functions over a :class:`Context`, so a test can call
them without an HTTP client.
"""

from __future__ import annotations

import json
import logging
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

from .session import SessionRegistry
from .store import Store, utc_iso

LOG = logging.getLogger("drowsy.http")


class Context:
    def __init__(self, store: Store, registry: SessionRegistry, udp=None, tcp=None, mqtt=None):
        self.store = store
        self.registry = registry
        self.udp = udp
        self.tcp = tcp
        self.mqtt = mqtt
        self.started_ms = store.clock()


def _json(obj) -> tuple[int, str]:
    return 200, json.dumps(obj, separators=(",", ":"), default=str)


def _q(params: dict[str, list[str]], key: str, default=None, cast=str):
    v = params.get(key)
    if not v:
        return default
    try:
        return cast(v[0])
    except (TypeError, ValueError):
        return default


def health(ctx: Context, params: dict[str, list[str]] | None = None) -> tuple[int, str]:
    up_s = (ctx.store.clock() - ctx.started_ms) / 1000.0
    stats = ctx.store.stats()
    return _json(
        {
            "ok": True,
            "uptime_s": round(up_s, 1),
            "stats": stats,
            "totals": {
                "telemetry": ctx.registry.totals.telemetry,
                "events_new": ctx.registry.totals.events_new,
                "events_duplicate": ctx.registry.totals.events_duplicate,
                "events_gap": ctx.registry.totals.events_gap,
                "bad_payloads": ctx.registry.totals.bad_payloads,
                "backfills": ctx.registry.totals.backfills,
                "acks": ctx.registry.totals.acks,
                "per_source": ctx.registry.totals.per_source,
            },
            "udp": None
            if ctx.udp is None
            else {
                "received": ctx.udp.received,
                "stored": ctx.udp.stored,
                "rejected": ctx.udp.rejected,
            },
            "mqtt": None
            if ctx.mqtt is None
            else {
                "connected": ctx.mqtt.connected,
                "received": ctx.mqtt.received,
                "rejected": ctx.mqtt.rejected,
            },
            "boots": ctx.registry.snapshot(),
        }
    )


def sessions(ctx: Context, params: dict[str, list[str]]) -> tuple[int, str]:
    limit = min(200, max(1, _q(params, "limit", 20, int)))
    return _json({"sessions": ctx.store.sessions(limit)})


def latest(ctx: Context, params: dict[str, list[str]]) -> tuple[int, str]:
    dev = _q(params, "dev")
    if not dev:
        return 400, json.dumps({"error": "dev is required"})
    row = ctx.store.latest(dev)
    if row is None:
        return 404, json.dumps({"error": "no telemetry for device"})
    row.pop("payload", None)
    return _json(row)


def series(ctx: Context, params: dict[str, list[str]]) -> tuple[int, str]:
    dev = _q(params, "dev")
    if not dev:
        return 400, json.dumps({"error": "dev is required"})
    boot = _q(params, "boot", None, int)
    minutes = min(240, max(1, _q(params, "minutes", 5, int)))
    observable = _q(params, "observable", "1") not in ("0", "false", "no")
    since = ctx.store.clock() - minutes * 60_000
    rows = ctx.store.series(dev, boot, since_ms=since, observable_only=observable)
    return _json(
        {
            "dev": dev,
            "boot": boot,
            "observable_only": observable,
            "since_utc": utc_iso(since),
            "rows": rows,
        }
    )


def events(ctx: Context, params: dict[str, list[str]]) -> tuple[int, str]:
    dev = _q(params, "dev")
    if not dev:
        return 400, json.dumps({"error": "dev is required"})
    boot = _q(params, "boot", None, int)
    since_seq = _q(params, "since_seq", 0, int)
    rows = ctx.store.events(dev, boot, since_seq)
    for r in rows:
        r.pop("payload", None)
    return _json({"dev": dev, "boot": boot, "events": rows})


def summary(ctx: Context, params: dict[str, list[str]]) -> tuple[int, str]:
    dev = _q(params, "dev")
    boot = _q(params, "boot", None, int)
    if not dev or boot is None:
        return 400, json.dumps({"error": "dev and boot are required"})
    return _json(
        {
            "perclos": ctx.store.perclos_summary(dev, boot),
            "event_loss": ctx.store.event_loss(dev, boot),
            "telemetry_loss": ctx.store.telemetry_loss(dev, boot),
            "acks": ctx.store.operator_acks(dev),
        }
    )


def ack_post(ctx: Context, params: dict[str, list[str]], body: dict) -> tuple[int, str]:
    dev = body.get("dev") or _q(params, "dev")
    if not dev or not isinstance(dev, str):
        return 400, json.dumps({"error": "dev is required"})
    boot = body.get("boot")
    note = body.get("note")
    if boot is not None and not isinstance(boot, int):
        return 400, json.dumps({"error": "boot must be an integer"})
    if note is not None and not isinstance(note, str):
        return 400, json.dumps({"error": "note must be a string"})
    ack_id = ctx.store.record_operator_ack(dev, note[:255] if note else None, boot)
    LOG.info("operator ack recorded id=%d dev=%s boot=%s", ack_id, dev, boot)
    return _json({"ok": True, "id": ack_id, "recorded_utc": utc_iso(ctx.store.clock()),
                  "note": "recorded in the database; the device is not reachable from here"})


PAGE = """<!doctype html><meta charset=utf-8><title>drowsiness server</title>
<style>body{font:14px system-ui;margin:2rem;max-width:60rem;color:#222}
table{border-collapse:collapse;margin:.6rem 0}td,th{padding:.15rem .6rem;border-bottom:1px solid #eee;text-align:left}
th{color:#666;font-weight:600}code{background:#f4f4f4;padding:0 .2rem}</style>
<h2>Drowsiness server</h2><p id=h>loading&hellip;</p>
<h3>Sessions</h3><table id=s></table>
<h3>Endpoints</h3><ul>
<li><code>/api/health</code> ingest counters, per-boot high-water and gaps</li>
<li><code>/api/sessions?limit=20</code></li>
<li><code>/api/latest?dev=&hellip;</code> last telemetry row</li>
<li><code>/api/series?dev=&hellip;&amp;minutes=5&amp;observable=1</code> PERCLOS on the wall clock</li>
<li><code>/api/events?dev=&hellip;&amp;boot=&hellip;</code></li>
<li><code>/api/summary?dev=&hellip;&amp;boot=&hellip;</code> PERCLOS aggregates + loss accounting</li>
<li><code>POST /api/ack {"dev":"&hellip;","note":"&hellip;"}</code> records an operator acknowledgement</li>
</ul>
<script>
async function tick(){
  try{
    const h=await (await fetch('/api/health')).json();
    document.getElementById('h').textContent=
      `up ${h.uptime_s}s · telemetry ${h.totals.telemetry} · events ${h.totals.events_new}`+
      ` · dup ${h.totals.events_duplicate} · gaps ${h.totals.events_gap} · bad ${h.totals.bad_payloads}`+
      ` · backfills ${h.totals.backfills} · acks ${h.totals.acks}`;
    const s=await (await fetch('/api/sessions?limit=10')).json();
    document.getElementById('s').innerHTML=
      '<tr><th>dev</th><th>boot</th><th>started (UTC)</th><th>last seen</th><th>dropped</th><th>tcp</th></tr>'+
      s.sessions.map(r=>`<tr><td>${r.dev}</td><td>${r.boot}</td><td>${r.started_utc}</td>`+
      `<td>${r.last_seen_utc}</td><td>${r.hello_dropped===null?'-':r.hello_dropped}</td><td>${r.tcp_connected?'up':'down'}</td></tr>`).join('');
  }catch(e){}
}
setInterval(tick,2000);tick();
</script>"""


class Handler(BaseHTTPRequestHandler):
    server_version = "drowsy/1"
    protocol_version = "HTTP/1.1"

    def _send(self, code: int, body: str, ctype: str) -> None:
        raw = body.encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(raw)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(raw)

    def do_GET(self) -> None:  # noqa: N802 - BaseHTTPRequestHandler API
        url = urlparse(self.path)
        params = parse_qs(url.query)
        ctx: Context = self.server.ctx  # type: ignore[attr-defined]
        try:
            if url.path in ("/", "/index.html"):
                self._send(200, PAGE, "text/html; charset=utf-8")
                return
            routes = {
                "/api/health": health,
                "/api/sessions": sessions,
                "/api/latest": latest,
                "/api/series": series,
                "/api/events": events,
                "/api/summary": summary,
            }
            fn = routes.get(url.path)
            if fn is None:
                self._send(404, json.dumps({"error": "not found"}), "application/json")
                return
            code, body = fn(ctx, params)
            self._send(code, body, "application/json")
        except Exception as e:  # a query must never kill the server
            LOG.exception("http: %s", url.path)
            self._send(500, json.dumps({"error": str(e)[:200]}), "application/json")

    def do_POST(self) -> None:  # noqa: N802
        url = urlparse(self.path)
        ctx: Context = self.server.ctx  # type: ignore[attr-defined]
        if url.path != "/api/ack":
            self._send(404, json.dumps({"error": "not found"}), "application/json")
            return
        n = int(self.headers.get("Content-Length") or 0)
        if n < 0 or n > 4096:
            self._send(413, json.dumps({"error": "body too large"}), "application/json")
            return
        try:
            body = json.loads(self.rfile.read(n) or b"{}")
            if not isinstance(body, dict):
                raise ValueError("body must be an object")
        except (ValueError, json.JSONDecodeError) as e:
            self._send(400, json.dumps({"error": str(e)[:120]}), "application/json")
            return
        code, resp = ack_post(ctx, parse_qs(url.query), body)
        self._send(code, resp, "application/json")

    def log_message(self, fmt: str, *args) -> None:
        # The default writes a line per request to stderr, which at 2 Hz of
        # polling is noise in the ingest log.
        LOG.debug("http: " + fmt, *args)


class HttpServer(ThreadingHTTPServer):
    allow_reuse_address = True
    daemon_threads = True

    def __init__(self, addr: tuple[str, int], ctx: Context):
        super().__init__(addr, Handler)
        self.ctx = ctx

    def handle_error(self, request, client_address) -> None:
        """A client that hangs up is not a server error.

        ``socketserver`` prints a full traceback for anything that escapes a
        handler, and a keep-alive connection closed by a browser refresh or a
        poller timeout raises ``ConnectionResetError`` every time.  Left alone
        that noise buries the errors that matter; a 500 from a handler is still
        logged with its traceback.
        """
        exc = sys.exc_info()[1]
        if isinstance(exc, (ConnectionError, TimeoutError)):
            LOG.debug("http: %s went away (%s)", client_address, type(exc).__name__)
            return
        super().handle_error(request, client_address)
