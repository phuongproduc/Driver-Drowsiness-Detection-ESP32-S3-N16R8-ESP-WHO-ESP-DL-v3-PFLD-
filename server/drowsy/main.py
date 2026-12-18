"""Ingest server: UDP telemetry, TCP snapshot/backfill, MQTT events, HTTP query.

    python -m drowsy.main --db sqlite:data/server.db
    python -m drowsy.main --db "mysql:host=localhost;user=drowsy;pass=drowsy;db=drowsy"

Nothing here decides anything about drowsiness: the alarm is decided on the
device and the network is a reporting channel.  If this process is down, the
device keeps working and its 48-event ring keeps the events until the broker or
the TCP backfill picks them up.
"""

from __future__ import annotations

import argparse
import logging
import threading
import time

from .http_api import Context, HttpServer
from .mqtt_ingest import MqttIngest
from .session import SessionRegistry
from .store import Store
from .tcp_ingest import TcpServer
from .udp_ingest import UdpServer

LOG = logging.getLogger("drowsy.main")


def _serve(server, name: str) -> threading.Thread:
    t = threading.Thread(target=server.serve_forever, name=name, daemon=True)
    t.start()
    return t


def build(args: argparse.Namespace) -> dict:
    store = Store.for_url(args.db)
    registry = SessionRegistry(store)
    ctx = Context(store, registry)

    servers: dict = {"store": store, "registry": registry, "ctx": ctx, "threads": []}

    if args.udp_port:
        udp = UdpServer((args.bind, args.udp_port), registry)
        ctx.udp = udp
        servers["udp"] = udp
        servers["threads"].append(_serve(udp, "udp"))
        LOG.info("udp telemetry on %s:%d", args.bind, args.udp_port)

    if args.tcp_port:
        tcp = TcpServer((args.bind, args.tcp_port), registry)
        ctx.tcp = tcp
        servers["tcp"] = tcp
        servers["threads"].append(_serve(tcp, "tcp"))
        LOG.info("tcp snapshot/backfill on %s:%d", args.bind, args.tcp_port)

    if args.http_port:
        http = HttpServer((args.bind, args.http_port), ctx)
        servers["http"] = http
        servers["threads"].append(_serve(http, "http"))
        LOG.info("http api on http://%s:%d/", args.bind, args.http_port)

    if not args.no_mqtt:
        mqtt = MqttIngest(
            registry,
            host=args.mqtt_host,
            port=args.mqtt_port,
            username=args.mqtt_user,
            password=args.mqtt_pass,
        )
        if mqtt.start():
            ctx.mqtt = mqtt
            servers["mqtt"] = mqtt

    return servers


def shutdown(servers: dict) -> None:
    for key in ("udp", "tcp", "http"):
        s = servers.get(key)
        if s is not None:
            s.shutdown()
            s.server_close()
    mqtt = servers.get("mqtt")
    if mqtt is not None:
        mqtt.stop()
    servers["store"].close()


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description="driver-drowsiness ingest server")
    p.add_argument("--db", default="sqlite:data/server.db",
                   help="sqlite:PATH or mysql:host=..;user=..;pass=..;db=..")
    p.add_argument("--bind", default="0.0.0.0")
    p.add_argument("--udp-port", type=int, default=5000)
    p.add_argument("--tcp-port", type=int, default=5001)
    p.add_argument("--http-port", type=int, default=8080)
    p.add_argument("--mqtt-host", default="127.0.0.1")
    p.add_argument("--mqtt-port", type=int, default=1883)
    p.add_argument("--mqtt-user", default=None)
    p.add_argument("--mqtt-pass", default=None)
    p.add_argument("--no-mqtt", action="store_true", help="run without a broker")
    p.add_argument("--log-level", default="INFO")
    args = p.parse_args(argv)

    logging.basicConfig(
        level=getattr(logging, args.log_level.upper(), logging.INFO),
        format="%(asctime)s %(levelname)-7s %(name)-14s %(message)s",
        datefmt="%H:%M:%S",
    )

    servers = build(args)
    LOG.info("ready: db=%s", args.db)
    try:
        while True:
            time.sleep(1.0)
    except KeyboardInterrupt:
        LOG.info("stopping")
    finally:
        shutdown(servers)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
