"""A fake device that speaks the wire format, for testing without hardware.

There is no camera and no board on this machine, so the server's transports have
never seen a real device.  This script is the other end of the wire: it produces
the same payloads ``firmware/main/reporter.cpp`` produces, sends telemetry over
UDP at 5 Hz, and speaks the TCP line protocol -- hello, ``B <seq>`` replay two
events at a time, ``backfill_end`` -- exactly as ``tcp_link.cpp`` does.

It is not a simulator of drowsiness detection; the numbers are a scripted
scenario whose only purpose is to make every field move, so a dashboard or a
query has something to show:

    0 s   boot
    6 s   a yawn (MAR up for ~1 s, then a `yawn` event)
    8 s   PERCLOS climbs to 0.22, state -> DROWSY
   14 s   alarm on, snapshot rate on MQTT would be 1 Hz
   18 s   alarm off
   20 s   FACE_LOST for 4 s (PERCLOS frozen, not averaged)
   26 s   back to OBSERVABLE

    python -m drowsy.fake_device --seconds 30
"""

from __future__ import annotations

import argparse
import json
import logging
import random
import select
import socket
import time

LOG = logging.getLogger("drowsy.fake")

OBS = ("WARMUP", "OBSERVABLE", "EYES_HIDDEN", "FACE_LOST", "TOO_SMALL",
       "TOO_CLOSE")
LEVELS = ("INIT", "AWAKE", "DROWSY", "MICROSLEEP", "UNRELIABLE")

#: Only two events per tick, like the firmware's four-deep queue: the backfill
#: must not starve the snapshot stream.
EVENTS_PER_TICK = 2

TICK_S = 0.2           # 5 Hz telemetry
TCP_RECONNECT_S = 3.0


class MqttPublisher:
    """The device's MQTT side: QoS1 events, 1 Hz snapshot, last will.

    Optional on purpose.  A fake device must still run on a machine with no
    broker, and the board treats an empty broker address the same way: MQTT is
    a reporting channel, not part of the alarm.

    ``wait_for_publish`` is what makes the QoS1 claim real -- it returns after
    PUBACK, which is the same condition ``reporter.cpp`` waits for before an
    event leaves its ring.
    """

    SNAPSHOT_S = 1.0

    def __init__(self, host: str, port: int, dev: str, boot: int, keepalive: int = 30):
        self.host = host
        self.port = port
        self.dev = dev
        self.boot = boot
        self.keepalive = keepalive
        self.connected = False
        self.published = 0
        self.acked = 0
        self.snapshots = 0
        self._client = None

    def offline_payload(self, reason: str) -> dict:
        return {"v": 1, "dev": self.dev, "boot": self.boot, "kind": "offline", "reason": reason}

    def start(self) -> bool:
        try:
            import paho.mqtt.client as mqtt
        except ImportError:
            LOG.error("paho-mqtt is not installed: MQTT disabled")
            return False
        client = mqtt.Client(
            mqtt.CallbackAPIVersion.VERSION2,
            client_id=f"{self.dev}-fake",
            clean_session=True,
            protocol=mqtt.MQTTv311,
        )
        # The will is the whole point: kill this process and the broker tells
        # the server the link died, without the device doing anything.
        client.will_set(
            f"{self.dev}/status", json.dumps(self.offline_payload("link_lost")), qos=1
        )
        client.on_connect = self._on_connect
        client.on_disconnect = self._on_disconnect
        try:
            client.connect(self.host, self.port, self.keepalive)
        except OSError as e:
            LOG.error("mqtt: cannot connect to %s:%d (%s)", self.host, self.port, e)
            return False
        client.loop_start()
        self._client = client
        return True

    def _on_connect(self, client, userdata, flags, reason_code, properties=None):
        self.connected = not getattr(reason_code, "is_failure", True)
        LOG.info("mqtt connected: %s", self.connected)

    def _on_disconnect(self, client, userdata, flags, reason_code, properties=None):
        self.connected = False

    def publish_event(self, event: dict) -> bool:
        if self._client is None:
            return False
        info = self._client.publish(f"{self.dev}/event", json.dumps(event), qos=1)
        self.published += 1
        try:
            info.wait_for_publish(timeout=2.0)
            self.acked += 1
            return True
        except (RuntimeError, ValueError) as e:
            LOG.warning("mqtt: event %s not acked (%s)", event.get("seq"), e)
            return False

    def publish_snapshot(self, telemetry: dict) -> None:
        if self._client is None:
            return
        self._client.publish(f"{self.dev}/telemetry", json.dumps(telemetry), qos=0)
        self.snapshots += 1

    def stop(self) -> None:
        if self._client is not None:
            self._client.loop_stop()
            self._client.disconnect()
            self._client = None
            self.connected = False


class FakeDevice:
    def __init__(self, dev: str, boot: int | None = None, seed: int = 7):
        self.dev = dev
        self.boot = boot if boot is not None else random.randrange(1, 2**31)
        self.tlm_seq = 0
        self.next_event_seq = 0
        self.ring: list[dict] = []
        self.acked_through = -1
        self.dropped = 0
        self.t0 = time.monotonic()
        self._rnd = random.Random(seed)
        self.sent_udp = 0
        self.sent_events = 0
        self._backfill_next: int | None = None
        self._backfill_from = 0
        self._backfill_sent = 0
        #: Events waiting for the TCP channel.  Real firmware puts live events
        #: on MQTT and uses TCP only for a requested replay; the fake mirrors
        #: that when an MQTT broker is given, and still sends them on TCP so the
        #: server's dedupe of a live event against the same event replayed
        #: later is exercised.
        self._outbox: list[dict] = []
        self._fired = [False] * len(self._TIMELINE)
        self.mqtt: MqttPublisher | None = None
        self._last_tlm: dict | None = None

    # --- clock --------------------------------------------------------------

    def uptime_ms(self) -> int:
        return int((time.monotonic() - self.t0) * 1000)

    # --- scenario -----------------------------------------------------------

    def scenario(self, t_s: float) -> tuple[str, str, float, float | None, bool]:
        """(state, obs, perclos, mar, alarm) for this instant."""
        if t_s < 8.0:
            st, pcl = "AWAKE", 0.05
        elif t_s < 14.0:
            st, pcl = "DROWSY", 0.10 + (t_s - 8.0) * 0.02
        elif t_s < 18.0:
            st, pcl = "MICROSLEEP", 0.22
        else:
            st, pcl = "AWAKE", 0.06
        obs = "OBSERVABLE"
        if 20.0 <= t_s < 24.0:
            obs = "FACE_LOST"
        mar = 0.03
        if 6.0 <= t_s < 6.8:
            mar = 0.45  # one yawn
        alarm = 14.0 <= t_s < 18.0
        return st, obs, round(pcl, 3), mar, alarm

    # --- payloads -----------------------------------------------------------

    def telemetry(self, t_s: float) -> dict:
        st, obs, pcl, mar, alarm = self.scenario(t_s)
        self.tlm_seq += 1
        face = obs not in ("FACE_LOST", "WARMUP")
        return {
            "v": 1, "dev": self.dev, "boot": self.boot, "seq": self.tlm_seq,
            "t": self.uptime_ms(), "st": st, "obs": obs,
            "pcl": pcl, "cov": 0.97,
            "iod": round(61.0 + self._rnd.uniform(-1.5, 1.5), 1) if face else 0.0,
            "pl": round(self._rnd.uniform(0.05, 0.95), 3) if face else -1.0,
            "pr": round(self._rnd.uniform(0.05, 0.95), 3) if face else -1.0,
            "mar": mar if face else None,
            "yw": 1 if t_s >= 6.8 else 0,
            "yw60": 1 if 6.8 <= t_s < 66.8 else 0,
            "alm": alarm,
            "snd": int((t_s - 14.0) * 1000) if alarm else 0,
            "nod": 9.4, "yaw": -2.1,
        }

    def push_event(self, kind: str, t_s: float, obs: str, st: str, aux: int = 0) -> dict:
        e = {
            "v": 1, "dev": self.dev, "boot": self.boot, "seq": self.next_event_seq,
            "t": self.uptime_ms(), "kind": kind, "st": st, "obs": obs, "aux": aux,
        }
        self.next_event_seq += 1
        if len(self.ring) >= 48:
            # Same policy as the firmware: drop the oldest, count it, never
            # renumber.
            self.ring.pop(0)
            self.dropped += 1
        self.ring.append(e)
        self._outbox.append(e)
        if self.mqtt is not None:
            # QoS1: this blocks until PUBACK, like the firmware's ring release.
            self.mqtt.publish_event(e)
        LOG.debug("event seq=%d %s", e["seq"], kind)
        return e

    def hello(self) -> dict:
        return {
            "v": 1, "type": "hello", "dev": self.dev, "boot": self.boot,
            "uptime_ms": self.uptime_ms(), "dropped": self.dropped,
        }

    # --- scripted timeline --------------------------------------------------

    def scripted(self, t_s: float) -> list[tuple[str, str, str, int]]:
        """Events due at this instant: (kind, state, obs, aux)."""
        out = []
        for i, (at, kind, st, obs, aux) in enumerate(self._TIMELINE):
            if not self._fired[i] and t_s >= at:
                self._fired[i] = True
                out.append((kind, st, obs, aux))
        return out

    _TIMELINE = [
        (0.0, "boot", "INIT", "WARMUP", 0),
        (6.8, "yawn", "AWAKE", "OBSERVABLE", 1),
        (14.0, "alarm_on", "MICROSLEEP", "OBSERVABLE", 0),
        (18.0, "alarm_off", "AWAKE", "OBSERVABLE", 4000),
        (20.0, "obs_change", "AWAKE", "FACE_LOST", OBS.index("OBSERVABLE")),
        (24.0, "obs_change", "AWAKE", "OBSERVABLE", OBS.index("FACE_LOST")),
    ]

    # --- run ----------------------------------------------------------------

    def run(self, seconds: float, udp_addr=None, tcp_addr=None, mqtt: MqttPublisher | None = None) -> None:
        self._fired = [False] * len(self._TIMELINE)
        udp_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM) if udp_addr else None
        tcp_sock = None
        tcp_buf = b""
        next_tcp_attempt = 0.0
        next_tick = 0.0
        next_snap = 0.0
        end = time.monotonic() + seconds
        if mqtt is not None and mqtt.start():
            self.mqtt = mqtt
        LOG.info("dev=%s boot=%u for %.0f s%s", self.dev, self.boot, seconds,
                 ", mqtt on" if self.mqtt else "")

        while True:
            now = time.monotonic()
            if now >= end:
                break
            t_s = now - self.t0

            for kind, st, obs, aux in self.scripted(t_s):
                self.push_event(kind, t_s, obs, st, aux)

            if now >= next_tick:
                next_tick = now + TICK_S
                self._last_tlm = self.telemetry(t_s)
                payload = json.dumps(self._last_tlm).encode()
                if udp_sock:
                    udp_sock.sendto(payload, udp_addr)
                    self.sent_udp += 1

            # 1 Hz snapshot on MQTT: the same object, so `seq` is not inflated
            # by the second channel (the server stores it with source='mqtt').
            if self.mqtt is not None and self._last_tlm is not None and now >= next_snap:
                next_snap = now + MqttPublisher.SNAPSHOT_S
                self.mqtt.publish_snapshot(self._last_tlm)

            # --- TCP out-dial, connect, hello, B/A ------------------------
            if tcp_addr and tcp_sock is None and now >= next_tcp_attempt:
                next_tcp_attempt = now + TCP_RECONNECT_S
                try:
                    tcp_sock = socket.create_connection(tcp_addr, timeout=2)
                    tcp_sock.setblocking(False)
                    tcp_buf = b""
                    self._send(tcp_sock, json.dumps(self.hello()))
                    LOG.info("tcp connected")
                except OSError:
                    tcp_sock = None

            if tcp_sock is not None:
                try:
                    ready, _, _ = select.select([tcp_sock], [], [], 0)
                except OSError:
                    ready = []
                if ready:
                    chunk = tcp_sock.recv(4096)
                    if not chunk:
                        LOG.info("tcp closed by server")
                        tcp_sock.close()
                        tcp_sock = None
                        self._backfill_next = None
                    else:
                        tcp_buf += chunk
                        while b"\n" in tcp_buf:
                            line, tcp_buf = tcp_buf.split(b"\n", 1)
                            self._command(tcp_sock, line.decode("ascii", "replace").strip())

                if tcp_sock is not None:
                    # Live events first, then a requested replay.  Both are
                    # two per tick, like the firmware's four-deep queue.
                    for _ in range(EVENTS_PER_TICK):
                        if not self._outbox:
                            break
                        self._send(tcp_sock, "E" + json.dumps(self._outbox.pop(0)))
                        self.sent_events += 1
                    for _ in range(EVENTS_PER_TICK):
                        if self._backfill_next is None:
                            break
                        ev = next((e for e in self.ring if e["seq"] >= self._backfill_next), None)
                        if ev is None:
                            self._send(tcp_sock, json.dumps(
                                {"v": 1, "type": "backfill_end", "sent": self._backfill_sent}))
                            LOG.info("backfill_end sent=%d", self._backfill_sent)
                            self._backfill_next = None
                            break
                        self._send(tcp_sock, "E" + json.dumps(ev))
                        self._backfill_sent += 1
                        self.sent_events += 1
                        self._backfill_next = ev["seq"] + 1

            time.sleep(0.02)

        if tcp_sock is not None:
            tcp_sock.close()
        if udp_sock is not None:
            udp_sock.close()
        LOG.info("done: %d telemetry datagrams, %d events replayed, dropped=%d",
                 self.sent_udp, self.sent_events, self.dropped)
        if self.mqtt is not None:
            LOG.info("mqtt: %d events published, %d PUBACKed, %d snapshots",
                     self.mqtt.published, self.mqtt.acked, self.mqtt.snapshots)
            self.mqtt.stop()
            self.mqtt = None

    @staticmethod
    def _send(sock: socket.socket, line: str) -> None:
        sock.setblocking(True)
        sock.sendall((line + "\n").encode())
        sock.setblocking(False)

    def _command(self, sock: socket.socket, line: str) -> None:
        if not line:
            return
        op, _, arg = line.partition(" ")
        try:
            seq = int(arg)
        except ValueError:
            LOG.warning("server sent an unparsable line: %r", line)
            return
        if op == "B":
            self._backfill_next = seq + 1
            self._backfill_from = seq + 1
            self._backfill_sent = 0
            LOG.info("backfill requested from seq %d", self._backfill_next)
        elif op == "A":
            self.acked_through = seq
            before = len(self.ring)
            self.ring = [e for e in self.ring if e["seq"] > seq]
            LOG.info("ack through %d: ring %d -> %d entries, sent_events=%d",
                     seq, before, len(self.ring), self.sent_events)
        else:
            LOG.warning("unknown command %r", line)


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description="fake device for the ingest server")
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--udp-port", type=int, default=5000)
    p.add_argument("--tcp-port", type=int, default=5001)
    p.add_argument("--seconds", type=float, default=30.0)
    p.add_argument("--dev", default="esp32-fake01")
    p.add_argument("--boot", type=int, default=None)
    p.add_argument("--no-udp", action="store_true")
    p.add_argument("--no-tcp", action="store_true")
    p.add_argument("--mqtt-host", default=None,
                   help="broker host; omit to run without MQTT (the supported offline mode)")
    p.add_argument("--mqtt-port", type=int, default=1883)
    p.add_argument("--log-level", default="INFO")
    args = p.parse_args(argv)
    logging.basicConfig(level=getattr(logging, args.log_level.upper(), logging.INFO),
                        format="%(asctime)s %(levelname)-7s %(name)-12s %(message)s",
                        datefmt="%H:%M:%S")
    d = FakeDevice(args.dev, args.boot)
    mqtt = MqttPublisher(args.mqtt_host, args.mqtt_port, d.dev, d.boot) if args.mqtt_host else None
    d.run(
        args.seconds,
        udp_addr=None if args.no_udp else (args.host, args.udp_port),
        tcp_addr=None if args.no_tcp else (args.host, args.tcp_port),
        mqtt=mqtt,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
