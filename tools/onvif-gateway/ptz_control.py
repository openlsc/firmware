# SPDX-License-Identifier: MIT
# Copyright (c) 2026 OpenLSC contributors
"""Camera side of the gateway: read-only queries on the OpenLSC control port
(TCP 8091, "GET key" -> "key=value") and pan/tilt nudges sent over MQTT.

The camera only accepts relative "button" moves (one nudge = about 100 motor
steps). ONVIF ContinuousMove is emulated by repeating nudges, RelativeMove by
sending a number of nudges proportional to the requested translation.
"""

import logging
import socket
import threading
import time

log = logging.getLogger("ptz")

DIRECTIONS = ("up", "down", "left", "right")


class ControlError(Exception):
    pass


class ControlClient:
    """Client for the camera's read-only text control port."""

    def __init__(self, host, port=8091, timeout=2.0):
        self.host = host
        self.port = int(port)
        self.timeout = timeout

    def query(self, keys):
        """Return {key: value} for the keys the camera answered (ERR replies are skipped).

        One short connection per call: the camera has few control slots.
        """
        result = {}
        try:
            with socket.create_connection((self.host, self.port), timeout=self.timeout) as s:
                f = s.makefile("rwb", buffering=0)
                for key in keys:
                    f.write(("GET %s\n" % key).encode("ascii"))
                    line = f.readline(512).decode("utf-8", "replace").strip()
                    if not line:
                        raise ControlError("connection closed by camera")
                    k, sep, v = line.partition("=")
                    if sep and k == key:
                        result[key] = v
                    else:
                        log.debug("GET %s -> %s", key, line)
                try:
                    f.write(b"QUIT\n")
                except OSError:
                    pass
        except OSError as e:
            raise ControlError("control port %s:%d: %s" % (self.host, self.port, e)) from e
        return result


def parse_range(text):
    """'20,3730,450,1580' -> (pan_min, pan_max, tilt_min, tilt_max) or None."""
    try:
        vals = tuple(int(v) for v in text.split(","))
    except (AttributeError, ValueError):
        return None
    if len(vals) != 4 or vals[0] >= vals[1] or vals[2] >= vals[3]:
        return None
    return vals


def to_generic(value, lo, hi, invert=False):
    """Map a motor position in [lo, hi] to the ONVIF generic space [-1, 1]."""
    x = 2.0 * (value - lo) / float(hi - lo) - 1.0
    x = max(-1.0, min(1.0, x))
    return -x if invert else x


class PtzController:
    """Turns ONVIF moves into MQTT nudges and reads the position over the control port.

    cfg keys (see the example config): topics/payloads per direction and stop,
    nudge_interval, steps_per_nudge, deadzone, max_nudges, default_timeout,
    max_timeout, send_stop, pan_invert, tilt_invert, default_range.
    """

    def __init__(self, cfg, publish, control):
        self.cfg = cfg
        self._publish = publish
        self.control = control
        self._lock = threading.Lock()
        self._gen = 0
        self._wake = threading.Event()
        self._worker = None
        self._range = None
        self._status_cache = (0.0, None)

    # ---- moves -------------------------------------------------------

    def _send(self, what):
        topic = self.cfg["topic_" + what]
        payload = self.cfg["payload_" + what]
        self._publish(topic, payload)

    def _axis_dirs(self, x, y):
        dz = self.cfg["deadzone"]
        dirs = []
        if x > dz:
            dirs.append("right")
        elif x < -dz:
            dirs.append("left")
        if y > dz:
            dirs.append("up")
        elif y < -dz:
            dirs.append("down")
        return dirs

    def _start(self, target, *args):
        """Cancel the running job and start a new one. Returns the job's generation."""
        with self._lock:
            self._gen += 1
            gen = self._gen
            self._wake.set()
            self._wake = threading.Event()
            wake = self._wake
            t = threading.Thread(target=self._run_job, args=(gen, wake, target) + args,
                                 name="ptz-job", daemon=True)
            self._worker = t
        t.start()
        return gen

    def _alive(self, gen):
        return gen == self._gen

    def _run_job(self, gen, wake, target, *args):
        try:
            target(gen, wake, *args)
        except Exception as e:  # MQTT down: nothing more to do in this job
            log.warning("move aborted: %s", e)
        finally:
            with self._lock:
                if self._gen == gen:
                    self._worker = None

    def continuous_move(self, x, y, timeout=None):
        """Start nudging in the direction of (x, y). First nudge is sent before returning."""
        dirs = self._axis_dirs(x, y)
        if not dirs:
            self.stop()
            return
        if timeout is None or timeout <= 0:
            timeout = self.cfg["default_timeout"]
        timeout = min(timeout, self.cfg["max_timeout"])
        self.cancel()
        self._send(dirs[0])  # raises when MQTT is unreachable, so the client gets a fault
        self._start(self._continuous_job, dirs, time.monotonic() + timeout)

    def _continuous_job(self, gen, wake, dirs, deadline):
        interval = self.cfg["nudge_interval"]
        i = 1
        while True:
            left = deadline - time.monotonic()
            if wake.wait(min(interval, max(left, 0))) or not self._alive(gen):
                return
            if time.monotonic() >= deadline:
                log.info("continuous move timed out")
                if self.cfg["send_stop"]:
                    self._send("stop")
                return
            self._send(dirs[i % len(dirs)])
            i += 1

    def nudges_for(self, dx, dy):
        """Number of (pan, tilt) nudges for a generic translation; 1.0 = half the axis range."""
        pmin, pmax, tmin, tmax = self.get_range()
        steps = float(self.cfg["steps_per_nudge"])
        cap = self.cfg["max_nudges"]
        dz = self.cfg["deadzone"]

        def count(d, span):
            if abs(d) <= dz:
                return 0
            return min(cap, max(1, int(round(abs(d) * span / 2.0 / steps))))

        return count(dx, pmax - pmin), count(dy, tmax - tmin)

    def relative_move(self, dx, dy):
        n_pan, n_tilt = self.nudges_for(dx, dy)
        seq = ["right" if dx > 0 else "left"] * n_pan + ["up" if dy > 0 else "down"] * n_tilt
        self.cancel()
        if not seq:
            return 0
        self._send(seq[0])
        self._start(self._sequence_job, seq[1:])
        return len(seq)

    def _sequence_job(self, gen, wake, seq):
        for what in seq:
            if wake.wait(self.cfg["nudge_interval"]) or not self._alive(gen):
                return
            self._send(what)

    def cancel(self):
        """Stop the running job without publishing anything."""
        with self._lock:
            self._gen += 1
            self._wake.set()
            self._worker = None

    def stop(self):
        self.cancel()
        if self.cfg["send_stop"]:
            self._send("stop")

    def is_moving(self):
        w = self._worker
        return w is not None and w.is_alive()

    # ---- status ------------------------------------------------------

    def get_range(self):
        if self._range is None:
            try:
                r = parse_range(self.control.query(["ptz.range"]).get("ptz.range"))
                if r:
                    self._range = r
            except ControlError as e:
                log.debug("range: %s", e)
        return self._range or self.cfg["default_range"]

    def status(self):
        """Return dict(x, y, state, error) from the control port (cached for ~1 s)."""
        now = time.monotonic()
        ts, cached = self._status_cache
        if cached is not None and now - ts < self.cfg["status_cache"]:
            return dict(cached)
        out = {"x": None, "y": None, "state": None, "error": None}
        try:
            keys = ["ptz.pan", "ptz.tilt", "ptz.state"]
            if self._range is None:
                keys.append("ptz.range")
            vals = self.control.query(keys)
            r = parse_range(vals.get("ptz.range"))
            if r:
                self._range = r
            pmin, pmax, tmin, tmax = self.get_range()
            out["state"] = vals.get("ptz.state")
            if "ptz.pan" in vals and "ptz.tilt" in vals:
                out["x"] = to_generic(int(vals["ptz.pan"]), pmin, pmax, self.cfg["pan_invert"])
                out["y"] = to_generic(int(vals["ptz.tilt"]), tmin, tmax, self.cfg["tilt_invert"])
            elif out["state"] in ("uncalibrated", "calibrating"):
                out["error"] = "PTZ " + out["state"]
            else:
                out["error"] = "position not available"
        except (ControlError, ValueError) as e:
            out["error"] = "control port unreachable"
            log.warning("status: %s", e)
        self._status_cache = (now, out)
        return dict(out)
