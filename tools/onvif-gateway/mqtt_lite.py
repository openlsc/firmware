# SPDX-License-Identifier: MIT
# Copyright (c) 2026 OpenLSC contributors
"""Minimal MQTT 3.1.1 publisher (Python standard library only).

Supports what the ONVIF gateway needs and nothing more: CONNECT with an
optional username/password, PUBLISH at QoS 0, PINGREQ keepalive, DISCONNECT
and automatic reconnection. Incoming packets other than CONNACK and PINGRESP
are read and ignored. The password is never logged.
"""

import logging
import select
import socket
import struct
import threading
import time

log = logging.getLogger("mqtt")

CONNECT = 0x10
CONNACK = 0x20
PUBLISH = 0x30
PINGREQ = 0xC0
PINGRESP = 0xD0
DISCONNECT = 0xE0

CONNACK_ERRORS = {
    1: "unacceptable protocol version",
    2: "client identifier rejected",
    3: "server unavailable",
    4: "bad user name or password",
    5: "not authorized",
}


class MqttError(Exception):
    pass


def encode_remaining_length(n):
    if n < 0 or n > 268435455:
        raise ValueError("remaining length out of range")
    out = bytearray()
    while True:
        digit = n % 128
        n //= 128
        if n:
            digit |= 0x80
        out.append(digit)
        if not n:
            return bytes(out)


def encode_string(s):
    b = s.encode("utf-8") if isinstance(s, str) else bytes(s)
    if len(b) > 65535:
        raise ValueError("string too long for MQTT")
    return struct.pack("!H", len(b)) + b


def packet(ptype, body=b""):
    return bytes([ptype]) + encode_remaining_length(len(body)) + body


def connect_packet(client_id, username=None, password=None, keepalive=30, clean=True):
    flags = 0x02 if clean else 0
    payload = encode_string(client_id)
    if username:
        flags |= 0x80
        payload += encode_string(username)
        if password:
            flags |= 0x40
            payload += encode_string(password)
    var = encode_string("MQTT") + bytes([4, flags]) + struct.pack("!H", keepalive)
    return packet(CONNECT, var + payload)


def publish_packet(topic, payload, retain=False):
    if isinstance(payload, str):
        payload = payload.encode("utf-8")
    return packet(PUBLISH | (0x01 if retain else 0), encode_string(topic) + payload)


def read_packet(sock):
    """Read one MQTT packet and return (first_byte, body). Raises MqttError on EOF."""
    head = _recv_exact(sock, 1)
    mult, length = 1, 0
    for _ in range(4):
        b = _recv_exact(sock, 1)[0]
        length += (b & 0x7F) * mult
        if not b & 0x80:
            break
        mult *= 128
    else:
        raise MqttError("malformed remaining length")
    return head[0], (_recv_exact(sock, length) if length else b"")


def _recv_exact(sock, n):
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise MqttError("connection closed by broker")
        buf += chunk
    return bytes(buf)


class MqttClient:
    """Thread-safe QoS 0 publisher with a background keepalive/reconnect loop."""

    def __init__(self, host, port=1883, username=None, password=None,
                 client_id="openlsc-onvif-gw", keepalive=30, connect_timeout=5.0):
        self.host = host
        self.port = int(port)
        self.username = username or None
        self._password = password or None
        self.client_id = client_id
        self.keepalive = max(5, int(keepalive))
        self.connect_timeout = connect_timeout
        self._sock = None
        self._lock = threading.RLock()
        self._stop = threading.Event()
        self._thread = None
        self._last_send = 0.0
        self._ping_sent = None
        self._backoff = 1.0
        self._next_try = 0.0

    def __repr__(self):
        return "MqttClient(%s:%d, user=%s)" % (self.host, self.port, "set" if self.username else "none")

    @property
    def connected(self):
        return self._sock is not None

    def start(self):
        """Start the background loop (connects, keeps alive, reconnects)."""
        if self._thread is None:
            self._stop.clear()
            self._thread = threading.Thread(target=self._loop, name="mqtt", daemon=True)
            self._thread.start()

    def close(self):
        self._stop.set()
        with self._lock:
            if self._sock is not None:
                try:
                    self._sock.sendall(packet(DISCONNECT))
                except OSError:
                    pass
            self._drop()
        if self._thread is not None:
            self._thread.join(timeout=2)
            self._thread = None

    def connect(self):
        """Connect now (blocking). Raises MqttError or OSError on failure."""
        with self._lock:
            if self._sock is not None:
                return
            sock = socket.create_connection((self.host, self.port), timeout=self.connect_timeout)
            try:
                sock.sendall(connect_packet(self.client_id, self.username, self._password, self.keepalive))
                ptype, body = read_packet(sock)
                if ptype & 0xF0 != CONNACK or len(body) != 2:
                    raise MqttError("unexpected reply to CONNECT")
                if body[1] != 0:
                    raise MqttError("broker refused connection: %s" % CONNACK_ERRORS.get(body[1], body[1]))
            except Exception:
                sock.close()
                raise
            self._sock = sock
            self._last_send = time.monotonic()
            self._ping_sent = None
            self._backoff = 1.0
            log.info("connected to %s:%d", self.host, self.port)

    def publish(self, topic, payload, retain=False):
        """Publish at QoS 0, connecting (once more after a failure) if needed. Raises MqttError."""
        data = publish_packet(topic, payload, retain)
        with self._lock:
            for attempt in (1, 2):
                try:
                    if self._sock is None:
                        self.connect()
                    self._sock.sendall(data)
                    self._last_send = time.monotonic()
                    log.debug("published %s <- %r", topic, payload)
                    return
                except (OSError, MqttError) as e:
                    self._drop()
                    if attempt == 2:
                        raise MqttError("publish to %s failed: %s" % (topic, e)) from e

    def _drop(self):
        with self._lock:
            if self._sock is not None:
                try:
                    self._sock.close()
                except OSError:
                    pass
                self._sock = None

    def _loop(self):
        while not self._stop.is_set():
            sock = self._sock
            if sock is None:
                now = time.monotonic()
                if now >= self._next_try:
                    try:
                        self.connect()
                    except (OSError, MqttError) as e:
                        log.warning("cannot connect to %s:%d: %s (retry in %.0f s)",
                                    self.host, self.port, e, self._backoff)
                        self._next_try = now + self._backoff
                        self._backoff = min(self._backoff * 2, 60.0)
                self._stop.wait(0.5)
                continue
            try:
                readable, _, _ = select.select([sock], [], [], 0.5)
                with self._lock:
                    if self._sock is not sock:
                        continue
                    if readable:
                        ptype, _ = read_packet(sock)
                        if ptype & 0xF0 == PINGRESP:
                            self._ping_sent = None
                    now = time.monotonic()
                    if self._ping_sent is not None and now - self._ping_sent > self.keepalive:
                        raise MqttError("no PINGRESP from broker")
                    if self._ping_sent is None and now - self._last_send >= self.keepalive / 2:
                        sock.sendall(packet(PINGREQ))
                        self._last_send = self._ping_sent = now
            except (OSError, ValueError, MqttError) as e:
                if not self._stop.is_set():
                    log.warning("connection lost: %s", e)
                with self._lock:
                    if self._sock is sock:
                        self._drop()
                self._next_try = time.monotonic() + 1.0
