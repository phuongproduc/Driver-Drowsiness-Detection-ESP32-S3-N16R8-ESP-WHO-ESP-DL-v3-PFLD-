"""Parsing and validation of the device -> server wire format.

The spec is ``docs/protocol.md``; the producer is ``firmware/main/reporter.cpp``
and ``firmware/main/tcp_link.cpp``.  Everything here is pure functions on
strings/bytes, so the whole layer is testable without a socket.

Validation policy, and why it is not "reject anything unexpected":

* **Structure is strict.**  A payload with a missing device id, a negative
  sequence number, a non-finite float or a string where a number belongs is
  rejected.  Storing it would corrupt every aggregate computed from the table.
* **Vocabulary is lenient.**  An unknown ``st``/``obs``/``kind`` string is
  *stored*, not dropped.  A firmware that renames a state must not silently
  lose rows; the queries filter on known values and the unknown ones stay
  visible in the raw payload.  ``Telemetry.state_known`` is what a dashboard
  should check before trusting ``st``.
* **Numbers are clamped, not trusted.**  ``pcl``/``cov`` are fractions; a
  device that sends 1.4 (float drift after a long stall) becomes 1.0 rather
  than a row that breaks every ``AVG()``.
"""

from __future__ import annotations

import json
import math
import re
from dataclasses import dataclass, field
from typing import Any

SCHEMA_VERSION = 1

#: The device never emits more than ~300 B; anything far larger is not ours.
MAX_PAYLOAD_BYTES = 1024

_DEV_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,31}$")

LEVELS = ("INIT", "AWAKE", "DROWSY", "MICROSLEEP", "UNRELIABLE")
OBS_STATES = ("WARMUP", "OBSERVABLE", "EYES_HIDDEN", "FACE_LOST", "TOO_SMALL",
              "TOO_CLOSE")
EVENT_KINDS = ("boot", "alarm_on", "alarm_off", "yawn", "obs_change")

#: ``seq``/``boot`` are 32-bit on the device (uint32).  Rejecting anything
#: larger keeps the SQL column types honest.
_U32_MAX = 0xFFFFFFFF


class BadPayload(ValueError):
    """A payload that must not be stored: wrong shape or impossible values."""


# --- primitive readers ------------------------------------------------------


def _object(raw: Any, what: str) -> dict:
    if not isinstance(raw, dict):
        raise BadPayload(f"{what}: not a JSON object")
    return raw


def _str(obj: dict, key: str, what: str, maxlen: int = 32) -> str:
    v = obj.get(key)
    if not isinstance(v, str) or not v:
        raise BadPayload(f"{what}: {key!r} must be a non-empty string")
    if len(v) > maxlen:
        raise BadPayload(f"{what}: {key!r} longer than {maxlen}")
    return v


def _dev(obj: dict, what: str) -> str:
    v = _str(obj, "dev", what)
    if not _DEV_RE.match(v):
        raise BadPayload(f"{what}: dev {v!r} is not a device id")
    return v


def _int(obj: dict, key: str, what: str, default: Any = ..., lo: int = 0, hi: int = _U32_MAX) -> int:
    if key not in obj:
        if default is ...:
            raise BadPayload(f"{what}: {key!r} is required")
        return default
    v = obj[key]
    # ``bool`` is an ``int`` in Python and ``true`` must never become 1.
    if isinstance(v, bool) or not isinstance(v, int):
        raise BadPayload(f"{what}: {key!r} must be an integer")
    if v < lo or v > hi:
        raise BadPayload(f"{what}: {key!r} out of range ({v})")
    return v


def _num(obj: dict, key: str, what: str, default: Any = ...) -> float | None:
    if key not in obj:
        if default is ...:
            raise BadPayload(f"{what}: {key!r} is required")
        return default
    v = obj[key]
    if v is None:
        return None
    if isinstance(v, bool) or not isinstance(v, (int, float)):
        raise BadPayload(f"{what}: {key!r} must be a number or null")
    f = float(v)
    if not math.isfinite(f):
        # json.loads accepts NaN/Infinity, which no SQL engine stores sanely.
        raise BadPayload(f"{what}: {key!r} is not finite")
    return f


def _frac(obj: dict, key: str, what: str, default: Any = ...) -> float | None:
    v = _num(obj, key, what, default)
    if v is None:
        return None
    return min(1.0, max(0.0, v))


def _bool(obj: dict, key: str, what: str, default: Any = ...) -> bool:
    if key not in obj:
        if default is ...:
            raise BadPayload(f"{what}: {key!r} is required")
        return default
    v = obj[key]
    if not isinstance(v, bool):
        raise BadPayload(f"{what}: {key!r} must be a boolean")
    return v


def _version(obj: dict, what: str) -> int:
    v = _int(obj, "v", what, default=SCHEMA_VERSION, hi=255)
    if v > SCHEMA_VERSION:
        # A newer device sending fields this server does not know about: the
        # known ones still mean the same thing, so accept and keep the raw row.
        return v
    if v < 1:
        raise BadPayload(f"{what}: v must be >= 1")
    return v


# --- telemetry --------------------------------------------------------------


@dataclass(frozen=True)
class Telemetry:
    """One periodic snapshot.  ``seq`` is *not* a key: telemetry is lossy."""

    dev: str
    boot: int
    seq: int
    t_ms: int
    st: str
    obs: str
    perclos: float | None
    coverage: float | None
    iod: float | None
    p_left: float | None
    p_right: float | None
    mar: float | None  # None = landmarks unusable, not "mouth closed"
    yawns: int
    yawns_60: int
    alarm: bool
    sounding_ms: int
    nod: float | None  # head pitch, degrees, + = chin towards chest; None = fit failed
    yaw: float | None  # head yaw, degrees
    raw: dict = field(default_factory=dict, repr=False)

    @property
    def state_known(self) -> bool:
        return self.st in LEVELS

    @property
    def obs_known(self) -> bool:
        return self.obs in OBS_STATES

    @property
    def observable(self) -> bool:
        """The only rows whose ``perclos`` is comparable with each other.

        ``docs/protocol.md`` §3: averaging PERCLOS across ``EYES_HIDDEN`` rows
        mixes a measurement with a non-measurement.
        """
        return self.obs == "OBSERVABLE"

    @property
    def payload_json(self) -> str:
        return json.dumps(self.raw, separators=(",", ":"), sort_keys=True)


def telemetry(raw: Any) -> Telemetry:
    o = _object(raw, "telemetry")
    _version(o, "telemetry")
    return Telemetry(
        dev=_dev(o, "telemetry"),
        boot=_int(o, "boot", "telemetry"),
        seq=_int(o, "seq", "telemetry"),
        t_ms=_int(o, "t", "telemetry"),
        st=_str(o, "st", "telemetry", 16),
        obs=_str(o, "obs", "telemetry", 16),
        perclos=_frac(o, "pcl", "telemetry"),
        coverage=_frac(o, "cov", "telemetry"),
        # iod/pl/pr are -1 when not computed; negative is meaningful, so they
        # are read with a wide range instead of the fraction clamp.
        iod=_num(o, "iod", "telemetry", default=None),
        p_left=_num(o, "pl", "telemetry", default=None),
        p_right=_num(o, "pr", "telemetry", default=None),
        mar=_num(o, "mar", "telemetry", default=None),
        yawns=_int(o, "yw", "telemetry", default=0),
        yawns_60=_int(o, "yw60", "telemetry", default=0),
        alarm=_bool(o, "alm", "telemetry", default=False),
        sounding_ms=_int(o, "snd", "telemetry", default=0),
        nod=_num(o, "nod", "telemetry", default=None),
        yaw=_num(o, "yaw", "telemetry", default=None),
        raw=o,
    )


# --- events -----------------------------------------------------------------


@dataclass(frozen=True)
class Event:
    """One state change.  ``(dev, boot, seq)`` is the primary key."""

    dev: str
    boot: int
    seq: int
    t_ms: int
    kind: str
    st: str
    obs: str
    aux: int
    raw: dict = field(default_factory=dict, repr=False)

    @property
    def kind_known(self) -> bool:
        return self.kind in EVENT_KINDS

    @property
    def payload_json(self) -> str:
        return json.dumps(self.raw, separators=(",", ":"), sort_keys=True)


def event(raw: Any) -> Event:
    o = _object(raw, "event")
    _version(o, "event")
    kind = _str(o, "kind", "event", 16)
    if kind == "offline":
        # The LWT is not an event: no seq, no state.  Callers must dispatch on
        # the topic, not guess from the payload.
        raise BadPayload("event: 'offline' is a last will, not an event")
    return Event(
        dev=_dev(o, "event"),
        boot=_int(o, "boot", "event"),
        seq=_int(o, "seq", "event"),
        t_ms=_int(o, "t", "event"),
        kind=kind,
        st=_str(o, "st", "event", 16),
        obs=_str(o, "obs", "event", 16),
        aux=_int(o, "aux", "event", default=0),
        raw=o,
    )


# --- control payloads -------------------------------------------------------


@dataclass(frozen=True)
class Hello:
    dev: str
    boot: int
    uptime_ms: int
    #: How many events the device dropped because its 48-entry ring overflowed.
    #: ``0`` means an observed ``seq`` gap is server-side loss, not device loss.
    dropped: int
    raw: dict = field(default_factory=dict, repr=False)


def hello(raw: Any) -> Hello:
    o = _object(raw, "hello")
    _version(o, "hello")
    if o.get("type") != "hello":
        raise BadPayload("hello: type != 'hello'")
    return Hello(
        dev=_dev(o, "hello"),
        boot=_int(o, "boot", "hello"),
        uptime_ms=_int(o, "uptime_ms", "hello"),
        dropped=_int(o, "dropped", "hello", default=0),
        raw=o,
    )


@dataclass(frozen=True)
class BackfillEnd:
    sent: int
    raw: dict = field(default_factory=dict, repr=False)


def backfill_end(raw: Any) -> BackfillEnd:
    o = _object(raw, "backfill_end")
    _version(o, "backfill_end")
    if o.get("type") != "backfill_end":
        raise BadPayload("backfill_end: type mismatch")
    return BackfillEnd(sent=_int(o, "sent", "backfill_end", default=0), raw=o)


@dataclass(frozen=True)
class Offline:
    dev: str
    boot: int
    reason: str
    raw: dict = field(default_factory=dict, repr=False)


def offline(raw: Any) -> Offline:
    o = _object(raw, "offline")
    _version(o, "offline")
    if o.get("kind") != "offline":
        raise BadPayload("offline: kind != 'offline'")
    return Offline(
        dev=_dev(o, "offline"),
        boot=_int(o, "boot", "offline"),
        reason=_str(o, "reason", "offline", 32),
        raw=o,
    )


# --- framing ----------------------------------------------------------------


def json_of(payload: bytes | str, what: str = "payload") -> dict:
    """Decode one JSON payload, with the size and encoding guards."""
    if isinstance(payload, (bytes, bytearray)):
        if len(payload) > MAX_PAYLOAD_BYTES:
            raise BadPayload(f"{what}: {len(payload)} B is larger than any device payload")
        try:
            text = payload.decode("utf-8")
        except UnicodeDecodeError as e:
            raise BadPayload(f"{what}: not UTF-8") from e
    else:
        text = payload
        if len(text) > MAX_PAYLOAD_BYTES:
            raise BadPayload(f"{what}: {len(text)} B is larger than any device payload")
    try:
        return json.loads(text)
    except json.JSONDecodeError as e:
        raise BadPayload(f"{what}: invalid JSON: {e.msg}") from e


def parse_line(line: str) -> tuple[str, object]:
    """Parse one newline-delimited TCP line.

    Returns ``(kind, payload)`` where kind is ``telemetry``, ``event``,
    ``hello`` or ``backfill_end``.

    The ``S``/``E`` prefixes are mandatory: a snapshot that arrived without one
    means the framing on the device broke, and guessing from the field names
    would hide exactly the bug this server is supposed to detect.
    """
    s = line.strip()
    if not s:
        raise BadPayload("line: empty")
    head = s[0]
    if head in "SE":
        raw = json_of(s[1:], "line")
        return ("telemetry" if head == "S" else "event", raw)
    if head == "{":
        raw = json_of(s, "line")
        t = raw.get("type") if isinstance(raw, dict) else None
        if t == "hello":
            return ("hello", raw)
        if t == "backfill_end":
            return ("backfill_end", raw)
        raise BadPayload("line: bare JSON without a known 'type'")
    raise BadPayload(f"line: unknown prefix {head!r}")


def udp_datagram(payload: bytes) -> Telemetry:
    """UDP carries telemetry only, with no framing."""
    return telemetry(json_of(payload, "udp"))


def mqtt_topic(topic: str) -> tuple[str, str]:
    """Split ``<dev>/<leaf>`` and validate both halves."""
    parts = topic.split("/")
    if len(parts) != 2:
        raise BadPayload(f"topic: {topic!r} is not <dev>/<leaf>")
    dev, leaf = parts
    if not _DEV_RE.match(dev):
        raise BadPayload(f"topic: {dev!r} is not a device id")
    if leaf not in ("event", "status", "telemetry"):
        raise BadPayload(f"topic: unknown leaf {leaf!r}")
    return dev, leaf
