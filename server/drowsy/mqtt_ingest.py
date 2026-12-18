"""MQTT ingest: events on ``<dev>/event``, last will on ``<dev>/status``.

The device's guarantee is *per publish*: an event leaves its ring only when the
broker sends PUBACK.  So the broker, not this process, is what makes the event
durable on the device side; this process's job is simply to store every message
it receives, exactly once, keyed by ``(dev, boot, seq)``.

The subscription is wildcarded (``+/event``) because the device id is derived
from the MAC and is not known before the first boot.  The client id is fixed and
``clean_session`` is off, so a QoS1 subscription survives a server restart and
the broker queues events while this process is down.

``handle_message`` is separate from the paho callbacks: paho needs a live
connection to construct a message object, and the parsing path is worth testing
without one.
"""

from __future__ import annotations

import logging

from . import wire
from .session import SessionRegistry

LOG = logging.getLogger("drowsy.mqtt")

TOPICS = [("+/event", 1), ("+/status", 1), ("+/telemetry", 0)]


class MqttIngest:
    def __init__(
        self,
        registry: SessionRegistry,
        host: str = "127.0.0.1",
        port: int = 1883,
        client_id: str = "drowsy-server",
        username: str | None = None,
        password: str | None = None,
        keepalive: int = 30,
    ):
        self.registry = registry
        self.host = host
        self.port = port
        self.client_id = client_id
        self.username = username
        self.password = password
        self.keepalive = keepalive
        self.connected = False
        self.received = 0
        self.rejected = 0
        self.unexpected = 0
        self._client = None

    # --- message path (no broker needed) ------------------------------------

    def handle_message(self, topic: str, payload: bytes) -> str:
        """Store one message.  Returns what it was, for tests and logs."""
        self.received += 1
        try:
            dev, leaf = wire.mqtt_topic(topic)
            obj = wire.json_of(payload, f"mqtt {topic}")
        except wire.BadPayload as e:
            return self._bad(e)

        now = self.registry.store.clock()
        try:
            if leaf == "event":
                ev = wire.event(obj)
                if ev.dev != dev:
                    raise wire.BadPayload(
                        f"topic dev {dev!r} != payload dev {ev.dev!r}"
                    )
                accepted, _ = self.registry.on_event(ev, "mqtt", now)
                return "event" if accepted else "duplicate"
            if leaf == "status":
                off = wire.offline(obj)
                if off.dev != dev:
                    raise wire.BadPayload(f"topic dev {dev!r} != payload dev {off.dev!r}")
                self.registry.on_offline(off, now)
                return "offline"
            tm = wire.telemetry(obj)
            if tm.dev != dev:
                raise wire.BadPayload(f"topic dev {dev!r} != payload dev {tm.dev!r}")
            self.registry.on_telemetry(tm, "mqtt", now)
            self.registry.store.bump("mqtt_telemetry")
            return "telemetry"
        except wire.BadPayload as e:
            return self._bad(e)

    def _bad(self, e: Exception) -> str:
        self.rejected += 1
        self.registry.totals.bad_payloads += 1
        self.registry.store.bump("bad_payload")
        LOG.warning("mqtt: %s", e)
        return "rejected"

    # --- connection ---------------------------------------------------------

    def start(self) -> bool:
        try:
            import paho.mqtt.client as mqtt
        except ImportError:
            LOG.error("paho-mqtt is not installed: MQTT ingest disabled")
            return False

        # paho 2.x requires the callback API version to be explicit.
        self._client = mqtt.Client(
            mqtt.CallbackAPIVersion.VERSION2,
            client_id=self.client_id,
            clean_session=False,
            protocol=mqtt.MQTTv311,
        )
        if self.username:
            self._client.username_pw_set(self.username, self.password)
        self._client.reconnect_delay_set(min_delay=1, max_delay=30)
        self._client.on_connect = self._on_connect
        self._client.on_disconnect = self._on_disconnect
        self._client.on_message = self._on_message
        try:
            # connect_async + loop_start: a dead broker must not delay the UDP
            # and TCP listeners from coming up.
            self._client.connect_async(self.host, self.port, self.keepalive)
            self._client.loop_start()
        except Exception as e:  # paho raises ValueError on a bad host
            LOG.error("mqtt: %s", e)
            self._client = None
            return False
        LOG.info("mqtt: connecting to %s:%d as %s", self.host, self.port, self.client_id)
        return True

    def stop(self) -> None:
        if self._client is not None:
            self._client.loop_stop()
            self._client.disconnect()
            self._client = None

    def _on_connect(self, client, userdata, flags, reason_code, properties=None):
        # paho 2.x hands a ReasonCode object for the v2 API; ``is_failure`` is
        # the documented way to read it.
        if getattr(reason_code, "is_failure", False):
            LOG.error("mqtt: connect refused: %s", reason_code)
            return
        self.connected = True
        client.subscribe(TOPICS)
        LOG.info("mqtt: connected, subscribed to %s", ", ".join(t for t, _ in TOPICS))

    def _on_disconnect(self, client, userdata, flags, reason_code, properties=None):
        self.connected = False
        LOG.warning("mqtt: disconnected: %s", reason_code)

    def _on_message(self, client, userdata, msg):
        self.handle_message(msg.topic, msg.payload)
