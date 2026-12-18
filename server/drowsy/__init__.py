"""Server-side ingestion for the driver-drowsiness device.

Modules:

* ``wire``     -- parse/validate the device payloads (no I/O)
* ``store``    -- one schema, SQLite and MySQL backends
* ``session``  -- per-boot gap accounting, ``B``/``A`` decisions (no I/O)
* ``udp_ingest``, ``tcp_ingest``, ``mqtt_ingest`` -- the three channels
* ``http_api`` -- read-only queries + operator acknowledgement
* ``main``     -- wire it together

The wire format is ``docs/protocol.md``.
"""

__all__ = ["wire", "store", "session", "udp_ingest", "tcp_ingest", "mqtt_ingest", "http_api"]
