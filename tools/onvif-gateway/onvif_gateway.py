#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 OpenLSC contributors
"""onvif_gateway.py - ONVIF gateway (Profile S subset + PTZ) for an OpenLSC camera.

Standard library only. Runs on a host next to the camera (not on the camera):

  - WS-Discovery target (UDP 3702): Hello at start, ProbeMatches, Bye at exit;
  - SOAP 1.2 over HTTP: Device, Media (ver10) and PTZ (ver20) services;
  - the stream URI is only advertised: the gateway never opens RTSP itself
    (the camera serves one RTSP client at a time, point it at a restream);
  - PTZ position/state are read from the camera's read-only control port
    (TCP 8091), moves are sent as MQTT button presses (nudges).

usage: python3 onvif_gateway.py --config gateway.ini [options]   (see --help and README.md)
"""

import argparse
import base64
import configparser
import datetime
import hashlib
import hmac
import ipaddress
import logging
import os
import re
import signal
import socket
import sys
import threading
import time
import uuid
import xml.etree.ElementTree as ET
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import quote
from xml.sax.saxutils import escape

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from mqtt_lite import MqttClient, MqttError  # noqa: E402
from ptz_control import ControlClient, ControlError, PtzController, parse_range  # noqa: E402
from wsdiscovery import DiscoveryService  # noqa: E402

__version__ = "0.1.0"

log = logging.getLogger("onvif-gw")

NS_SOAP12 = "http://www.w3.org/2003/05/soap-envelope"
NS_SOAP11 = "http://schemas.xmlsoap.org/soap/envelope/"
NS_TDS = "http://www.onvif.org/ver10/device/wsdl"
NS_TRT = "http://www.onvif.org/ver10/media/wsdl"
NS_TPTZ = "http://www.onvif.org/ver20/ptz/wsdl"
NS_TT = "http://www.onvif.org/ver10/schema"
NS_TER = "http://www.onvif.org/ver10/error"
NS_WSSE = "http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-wssecurity-secext-1.0.xsd"
NS_WSU = "http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-wssecurity-utility-1.0.xsd"

SPACE_POS = "http://www.onvif.org/ver10/tptz/PanTiltSpaces/PositionGenericSpace"
SPACE_TRANS = "http://www.onvif.org/ver10/tptz/PanTiltSpaces/TranslationGenericSpace"
SPACE_VEL = "http://www.onvif.org/ver10/tptz/PanTiltSpaces/VelocityGenericSpace"
SPACE_SPEED = "http://www.onvif.org/ver10/tptz/PanTiltSpaces/GenericSpeedSpace"

PROFILE = "openlsc_main"
VS = "openlsc_vs"
VSC = "openlsc_vsc"
VEC = "openlsc_vec"
PTZ_CFG = "openlsc_ptz_cfg"
PTZ_NODE = "openlsc_ptz_node"

PATHS = {NS_TDS: "/onvif/device_service", NS_TRT: "/onvif/media_service", NS_TPTZ: "/onvif/ptz_service"}

# Operations a client may call before authenticating (ONVIF access class PRE_AUTH).
PRE_AUTH = {"GetSystemDateAndTime", "GetCapabilities", "GetServices", "GetServiceCapabilities",
            "GetWsdlUrl", "GetEndpointReference"}

MAX_BODY = 256 * 1024

# ---------------------------------------------------------------------------
# configuration

DEFAULTS = {
    "gateway": {
        "bind": "0.0.0.0", "http_port": "8000", "advertise_host": "", "name": "OpenLSC camera",
        "location": "", "uuid": "", "timezone": "", "log_level": "INFO",
    },
    "auth": {"username": "", "password": "", "allow_password_text": "true", "max_clock_skew": "600"},
    "discovery": {
        "enabled": "true", "bind": "0.0.0.0", "port": "3702", "multicast": "true",
        "interface_ip": "", "hello": "true", "hello_address": "239.255.255.250:3702",
    },
    "camera": {
        "host": "", "control_port": "8091", "control_timeout": "2", "rtsp_uri": "", "snapshot_uri": "",
        "width": "2560", "height": "1440", "fps": "15", "bitrate_kbps": "2048", "gov_length": "30",
        "manufacturer": "OpenLSC", "model": "AK3918AV100 PTZ", "hardware_id": "AK3918AV100",
        "firmware_version": "", "serial_number": "", "mac": "", "hostname": "",
    },
    "mqtt": {
        "host": "", "port": "1883", "username": "", "password": "", "client_id": "",
        "keepalive": "30", "base_topic": "",
    },
    "ptz": {
        "move_topic": "",
        "topic_up": "{base}/ptz_up/set", "topic_down": "{base}/ptz_down/set",
        "topic_left": "{base}/ptz_left/set", "topic_right": "{base}/ptz_right/set",
        "stop_topic": "{base}/ptz_stop/set",
        "payload_up": "PRESS", "payload_down": "PRESS", "payload_left": "PRESS", "payload_right": "PRESS",
        "payload_stop": "PRESS", "nudge_interval": "0.6", "steps_per_nudge": "100", "deadzone": "0.05",
        "max_nudges": "40", "default_timeout": "10", "max_timeout": "60", "send_stop": "true",
        "pan_invert": "false", "tilt_invert": "true", "default_range": "20,3730,450,1580",
        "status_cache": "1.0",
    },
}

SECRET_KEYS = {("auth", "password"), ("mqtt", "password")}
ENV_SECRETS = {("auth", "password"): "ONVIF_GW_PASSWORD", ("mqtt", "password"): "ONVIF_GW_MQTT_PASSWORD"}


def load_config(path=None, overrides=None):
    """Read an INI file over the defaults, then apply environment secrets and CLI overrides."""
    cp = configparser.ConfigParser(interpolation=None)
    cp.read_dict(DEFAULTS)
    if path:
        with open(path, encoding="utf-8") as f:
            cp.read_file(f)
    for (sec, key), env in ENV_SECRETS.items():
        if os.environ.get(env):
            cp.set(sec, key, os.environ[env])
    for (sec, key), val in (overrides or {}).items():
        if val is not None:
            cp.set(sec, key, str(val))
    return cp


def ptz_settings(cp):
    p = cp["ptz"]
    base = cp.get("mqtt", "base_topic").strip().rstrip("/")
    # move_topic, when set, replaces all five topics (shared-topic layout).
    move = p.get("move_topic").strip()
    out = {}
    for what in ("up", "down", "left", "right"):
        out["topic_" + what] = (move or p.get("topic_" + what)).replace("{base}", base)
        out["payload_" + what] = p.get("payload_" + what)
    out["topic_stop"] = (move or p.get("stop_topic")).replace("{base}", base)
    out["payload_stop"] = p.get("payload_stop")
    for k in ("nudge_interval", "deadzone", "default_timeout", "max_timeout", "status_cache"):
        out[k] = p.getfloat(k)
    for k in ("steps_per_nudge", "max_nudges"):
        out[k] = p.getint(k)
    for k in ("send_stop", "pan_invert", "tilt_invert"):
        out[k] = p.getboolean(k)
    out["default_range"] = parse_range(p.get("default_range")) or (20, 3730, 450, 1580)
    if not all(out["topic_" + w] for w in ("up", "down", "left", "right", "stop")):
        raise ValueError("every ptz topic must be set (or set ptz.move_topic)")
    if out["steps_per_nudge"] <= 0 or out["nudge_interval"] <= 0:
        raise ValueError("ptz.steps_per_nudge and ptz.nudge_interval must be > 0")
    return out


def redacted(cp):
    lines = []
    for sec in cp.sections():
        lines.append("[%s]" % sec)
        for k, v in cp.items(sec):
            if (sec, k) in SECRET_KEYS and v:
                v = "(set)"
            lines.append("%s = %s" % (k, v))
        lines.append("")
    return "\n".join(lines)


# ---------------------------------------------------------------------------
# small helpers


class SoapFault(Exception):
    def __init__(self, code, subcodes, reason, status=None):
        super().__init__(reason)
        self.code = code  # "Sender" or "Receiver"
        self.subcodes = subcodes
        self.reason = reason
        self.status = status or (400 if code == "Sender" else 500)


def fault_xml(f):
    sub = ""
    for s in reversed(f.subcodes):
        sub = "<s:Subcode><s:Value>%s</s:Value>%s</s:Subcode>" % (s, sub)
    return ('<s:Fault><s:Code><s:Value>s:%s</s:Value>%s</s:Code>'
            '<s:Reason><s:Text xml:lang="en">%s</s:Text></s:Reason></s:Fault>'
            % (f.code, sub, escape(f.reason)))


def not_supported(what="action not supported"):
    return SoapFault("Receiver", ["ter:ActionNotSupported"], what)


def local(tag):
    return tag.rsplit("}", 1)[-1]


def child(el, name):
    if el is None:
        return None
    for c in el:
        if local(c.tag) == name:
            return c
    return None


def children(el, name):
    return [c for c in el if local(c.tag) == name] if el is not None else []


def text_of(el, name, default=""):
    c = child(el, name)
    return (c.text or "").strip() if c is not None and c.text else default


def as_bool(text, default):
    if text == "":
        return default
    return text.strip().lower() in ("true", "1")


_DUR = re.compile(r"^P(?:(\d+)D)?(?:T(?:(\d+)H)?(?:(\d+)M)?(?:(\d+(?:\.\d+)?)S)?)?$")


def parse_duration(text):
    """xs:duration (days and smaller units only) to seconds; None if empty or invalid."""
    m = _DUR.match((text or "").strip())
    if not m or text.strip() in ("P", "PT"):
        return None
    d, h, mi, s = m.groups()
    return int(d or 0) * 86400 + int(h or 0) * 3600 + int(mi or 0) * 60 + float(s or 0)


def fmt_duration(seconds):
    return "PT%gS" % seconds


def num(v):
    return ("%.6f" % v).rstrip("0").rstrip(".") if v is not None else "0"


def parse_created(text):
    t = text.strip()
    if t.endswith("Z"):
        t = t[:-1] + "+00:00"
    m = re.match(r"^(.*T\d\d:\d\d:\d\d)(\.\d+)?(.*)$", t)
    if m:  # fromisoformat() needs at most 6 fraction digits before Python 3.11
        frac = (m.group(2) or "")[:7]
        t = m.group(1) + frac + m.group(3)
    dt = datetime.datetime.fromisoformat(t)
    if dt.tzinfo is None:
        dt = dt.replace(tzinfo=datetime.timezone.utc)
    return dt


def local_ip_towards(addr="192.0.2.1"):
    """Source address used to reach addr (UDP connect: no packet is sent)."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect((addr, 9))
        return s.getsockname()[0]
    except OSError:
        return "127.0.0.1"
    finally:
        s.close()


# ---------------------------------------------------------------------------
# WS-Security UsernameToken


class UsernameTokenAuth:
    def __init__(self, username, password, allow_text=True, max_skew=600):
        self.username = username
        self._password = password
        self.allow_text = allow_text
        self.max_skew = max_skew
        self._nonces = {}
        self._lock = threading.Lock()

    @staticmethod
    def digest(nonce_b64, created, password):
        raw = base64.b64decode(nonce_b64) if nonce_b64 else b""
        return base64.b64encode(hashlib.sha1(raw + created.encode() + password.encode()).digest()).decode()

    def check(self, header):
        """Raise SoapFault unless the header holds a valid UsernameToken."""
        tok = child(child(header, "Security"), "UsernameToken")
        if tok is None:
            raise SoapFault("Sender", ["ter:NotAuthorized"], "authentication required")
        user = text_of(tok, "Username")
        pw_el = child(tok, "Password")
        given = (pw_el.text or "").strip() if pw_el is not None and pw_el.text else ""
        ptype = pw_el.get("Type", "") if pw_el is not None else ""
        nonce = text_of(tok, "Nonce")
        created = text_of(tok, "Created")
        ok = False
        if ptype.endswith("#PasswordDigest"):
            try:
                expected = self.digest(nonce, created, self._password)
            except (ValueError, TypeError):
                expected = ""
            ok = hmac.compare_digest(expected.encode(), given.encode()) and self._fresh(nonce, created)
        elif self.allow_text:
            ok = hmac.compare_digest(self._password.encode(), given.encode())
        ok = ok and hmac.compare_digest(self.username.encode(), user.encode())
        if not ok:
            log.warning("authentication failed for user %r", user)
            raise SoapFault("Sender", ["ter:NotAuthorized"], "sender not authorized")

    def _fresh(self, nonce, created):
        if not created:
            return self.max_skew <= 0
        try:
            ts = parse_created(created).timestamp()
        except ValueError:
            return False
        now = time.time()
        if self.max_skew > 0 and abs(now - ts) > self.max_skew:
            log.warning("UsernameToken Created is %.0f s away from the gateway clock", ts - now)
            return False
        with self._lock:
            keep = max(self.max_skew, 300) * 2
            self._nonces = {k: t for k, t in self._nonces.items() if now - t < keep}
            key = (nonce, created)
            if nonce and key in self._nonces:
                return False
            self._nonces[key] = now
        return True


# ---------------------------------------------------------------------------
# the ONVIF services


class OnvifService:
    def __init__(self, cp, ptz, control, endpoint_uuid):
        self.cp = cp
        self.cam = cp["camera"]
        self.gw = cp["gateway"]
        self.ptz = ptz
        self.control = control
        self.uuid = endpoint_uuid
        user = cp.get("auth", "username")
        self.auth = None
        if user:
            self.auth = UsernameTokenAuth(user, cp.get("auth", "password"),
                                          cp.getboolean("auth", "allow_password_text"),
                                          cp.getfloat("auth", "max_clock_skew"))
        self._info = None
        self._info_time = -1e9
        self._info_lock = threading.Lock()
        self.handlers = {}
        for name in dir(self):
            for prefix, ns in (("device_", NS_TDS), ("media_", NS_TRT), ("ptz_", NS_TPTZ)):
                if name.startswith(prefix) and name[len(prefix)].isupper():
                    self.handlers[(ns, name[len(prefix):])] = getattr(self, name)

    # ---- dispatch ------------------------------------------------------

    def handle(self, body, base_url):
        """Return (http_status, xml_bytes) for a SOAP request body."""
        try:
            if b"<!DOCTYPE" in body or b"<!ENTITY" in body:
                raise SoapFault("Sender", ["ter:WellFormed"], "DTD not allowed")
            try:
                env = ET.fromstring(body)
            except ET.ParseError:
                raise SoapFault("Sender", ["ter:WellFormed"], "XML not well formed")
            if env.tag not in ("{%s}Envelope" % NS_SOAP12, "{%s}Envelope" % NS_SOAP11):
                raise SoapFault("Sender", ["ter:WellFormed"], "not a SOAP envelope")
            header = child(env, "Header")
            soap_body = child(env, "Body")
            if soap_body is None or len(soap_body) == 0:
                raise SoapFault("Sender", ["ter:WellFormed"], "empty SOAP body")
            req = soap_body[0]
            ns, _, name = req.tag[1:].partition("}") if req.tag.startswith("{") else ("", "", req.tag)
            fn = self.handlers.get((ns, name))
            if fn is None:
                log.info("unsupported operation %s (%s)", name, ns)
                raise not_supported("%s is not supported by this gateway" % name)
            if self.auth and name not in PRE_AUTH:
                self.auth.check(header)
            log.debug("%s", name)
            out = fn(req, base_url)
            return 200, envelope(out)
        except SoapFault as f:
            return f.status, envelope(fault_xml(f))
        except Exception:
            log.exception("internal error")
            return 500, envelope(fault_xml(SoapFault("Receiver", ["ter:Action"], "internal error")))

    # ---- shared data ---------------------------------------------------

    def info(self):
        """Firmware version, hostname and MAC from the control port, with config fallbacks."""
        with self._info_lock:
            now = time.monotonic()
            ttl = 600 if self._info and self._info.get("_live") else 60
            if self._info is None or now - self._info_time > ttl:
                live = {}
                if self.control is not None:
                    try:
                        live = self.control.query(["fw.version", "sys.hostname", "net.mac"])
                    except ControlError as e:
                        log.warning("device info: %s", e)
                mac = live.get("net.mac") or self.cam.get("mac") or ""
                self._info = {
                    "_live": bool(live),
                    "firmware": live.get("fw.version") or self.cam.get("firmware_version") or "unknown",
                    "hostname": live.get("sys.hostname") or self.cam.get("hostname") or "openlsc",
                    "mac": mac,
                    "serial": self.cam.get("serial_number") or mac.replace(":", "").upper() or "unknown",
                }
                self._info_time = now
            return dict(self._info)

    def scopes(self):
        name = quote(self.gw.get("name"), safe="")
        hw = quote(self.cam.get("model"), safe="")
        out = [
            "onvif://www.onvif.org/type/video_encoder",
            "onvif://www.onvif.org/type/ptz",
            "onvif://www.onvif.org/type/Network_Video_Transmitter",
            "onvif://www.onvif.org/Profile/Streaming",
            "onvif://www.onvif.org/Profile/S",
            "onvif://www.onvif.org/name/" + name,
            "onvif://www.onvif.org/hardware/" + hw,
        ]
        if self.gw.get("location"):
            out.append("onvif://www.onvif.org/location/" + quote(self.gw.get("location"), safe=""))
        return out

    def check_profile(self, req, name="ProfileToken"):
        tok = text_of(req, name)
        if tok != PROFILE:
            raise SoapFault("Sender", ["ter:InvalidArgVal", "ter:NoProfile"], "no such profile: %s" % tok)

    # ---- XML fragments -------------------------------------------------

    def vs_xml(self, tag):
        c = self.cam
        return ('<%s token="%s"><tt:Framerate>%s</tt:Framerate><tt:Resolution><tt:Width>%d</tt:Width>'
                '<tt:Height>%d</tt:Height></tt:Resolution></%s>'
                % (tag, VS, c.getint("fps"), c.getint("width"), c.getint("height"), tag))

    def vsc_xml(self, tag):
        c = self.cam
        return ('<%s token="%s"><tt:Name>VideoSourceConfig</tt:Name><tt:UseCount>1</tt:UseCount>'
                '<tt:SourceToken>%s</tt:SourceToken><tt:Bounds x="0" y="0" width="%d" height="%d"/></%s>'
                % (tag, VSC, VS, c.getint("width"), c.getint("height"), tag))

    def vec_xml(self, tag):
        c = self.cam
        return (
            '<%s token="%s"><tt:Name>MainStream</tt:Name><tt:UseCount>1</tt:UseCount>'
            "<tt:Encoding>H264</tt:Encoding>"
            "<tt:Resolution><tt:Width>%d</tt:Width><tt:Height>%d</tt:Height></tt:Resolution>"
            "<tt:Quality>5</tt:Quality>"
            "<tt:RateControl><tt:FrameRateLimit>%d</tt:FrameRateLimit><tt:EncodingInterval>1</tt:EncodingInterval>"
            "<tt:BitrateLimit>%d</tt:BitrateLimit></tt:RateControl>"
            "<tt:H264><tt:GovLength>%d</tt:GovLength><tt:H264Profile>Main</tt:H264Profile></tt:H264>"
            "<tt:Multicast><tt:Address><tt:Type>IPv4</tt:Type><tt:IPv4Address>0.0.0.0</tt:IPv4Address></tt:Address>"
            "<tt:Port>0</tt:Port><tt:TTL>0</tt:TTL><tt:AutoStart>false</tt:AutoStart></tt:Multicast>"
            "<tt:SessionTimeout>PT60S</tt:SessionTimeout></%s>"
            % (tag, VEC, c.getint("width"), c.getint("height"), c.getint("fps"), c.getint("bitrate_kbps"),
               c.getint("gov_length"), tag))

    def ptz_cfg_xml(self, tag):
        p = self.cp["ptz"]
        return (
            '<%s token="%s"><tt:Name>PTZ</tt:Name><tt:UseCount>1</tt:UseCount>'
            "<tt:NodeToken>%s</tt:NodeToken>"
            "<tt:DefaultRelativePanTiltTranslationSpace>%s</tt:DefaultRelativePanTiltTranslationSpace>"
            "<tt:DefaultContinuousPanTiltVelocitySpace>%s</tt:DefaultContinuousPanTiltVelocitySpace>"
            '<tt:DefaultPTZSpeed><tt:PanTilt x="1" y="1" space="%s"/></tt:DefaultPTZSpeed>'
            "<tt:DefaultPTZTimeout>%s</tt:DefaultPTZTimeout>"
            "<tt:PanTiltLimits><tt:Range><tt:URI>%s</tt:URI>"
            "<tt:XRange><tt:Min>-1</tt:Min><tt:Max>1</tt:Max></tt:XRange>"
            "<tt:YRange><tt:Min>-1</tt:Min><tt:Max>1</tt:Max></tt:YRange></tt:Range></tt:PanTiltLimits>"
            "</%s>"
            % (tag, PTZ_CFG, PTZ_NODE, SPACE_TRANS, SPACE_VEL, SPACE_SPEED,
               fmt_duration(p.getfloat("default_timeout")), SPACE_POS, tag))

    @staticmethod
    def spaces_xml():
        rng = "<tt:XRange><tt:Min>-1</tt:Min><tt:Max>1</tt:Max></tt:XRange><tt:YRange><tt:Min>-1</tt:Min><tt:Max>1</tt:Max></tt:YRange>"
        return (
            "<tt:RelativePanTiltTranslationSpace><tt:URI>%s</tt:URI>%s</tt:RelativePanTiltTranslationSpace>"
            "<tt:ContinuousPanTiltVelocitySpace><tt:URI>%s</tt:URI>%s</tt:ContinuousPanTiltVelocitySpace>"
            "<tt:PanTiltSpeedSpace><tt:URI>%s</tt:URI><tt:XRange><tt:Min>0</tt:Min><tt:Max>1</tt:Max></tt:XRange>"
            "</tt:PanTiltSpeedSpace>" % (SPACE_TRANS, rng, SPACE_VEL, rng, SPACE_SPEED))

    def node_xml(self, tag):
        return ('<%s token="%s" FixedHomePosition="false"><tt:Name>PTZ</tt:Name>'
                "<tt:SupportedPTZSpaces>%s</tt:SupportedPTZSpaces>"
                "<tt:MaximumNumberOfPresets>0</tt:MaximumNumberOfPresets>"
                "<tt:HomeSupported>false</tt:HomeSupported></%s>" % (tag, PTZ_NODE, self.spaces_xml(), tag))

    def profile_xml(self, tag):
        return ('<%s token="%s" fixed="true"><tt:Name>MainStream</tt:Name>%s%s%s</%s>'
                % (tag, PROFILE, self.vsc_xml("tt:VideoSourceConfiguration"),
                   self.vec_xml("tt:VideoEncoderConfiguration"), self.ptz_cfg_xml("tt:PTZConfiguration"), tag))

    @staticmethod
    def media_uri(uri):
        return ("<trt:MediaUri><tt:Uri>%s</tt:Uri><tt:InvalidAfterConnect>false</tt:InvalidAfterConnect>"
                "<tt:InvalidAfterReboot>false</tt:InvalidAfterReboot><tt:Timeout>PT0S</tt:Timeout></trt:MediaUri>"
                % escape(uri))

    @staticmethod
    def device_caps():
        return ('<tds:Capabilities><tds:Network IPFilter="false" ZeroConfiguration="false" IPVersion6="false" '
                'DynDNS="false" Dot11Configuration="false" HostnameFromDHCP="false" NTP="0"/>'
                '<tds:Security TLS1.0="false" TLS1.1="false" TLS1.2="false" OnboardKeyGeneration="false" '
                'AccessPolicyConfig="false" DefaultAccessPolicy="false" Dot1X="false" RemoteUserHandling="false" '
                'X.509Token="false" SAMLToken="false" KerberosToken="false" UsernameToken="true" '
                'HttpDigest="false" RELToken="false"/>'
                '<tds:System DiscoveryResolve="false" DiscoveryBye="true" RemoteDiscovery="false" '
                'SystemBackup="false" SystemLogging="false" FirmwareUpgrade="false" HttpFirmwareUpgrade="false" '
                'HttpSystemBackup="false" HttpSystemLogging="false" HttpSupportInformation="false"/>'
                "</tds:Capabilities>")

    def media_caps(self):
        return ('<trt:Capabilities SnapshotUri="%s" Rotation="false" VideoSourceMode="false" OSD="false">'
                '<trt:ProfileCapabilities MaximumNumberOfProfiles="1"/>'
                '<trt:StreamingCapabilities RTPMulticast="false" RTP_TCP="true" RTP_RTSP_TCP="true" '
                'NonAggregateControl="false"/></trt:Capabilities>'
                % ("true" if self.cam.get("snapshot_uri") else "false"))

    @staticmethod
    def ptz_caps():
        return ('<tptz:Capabilities EFlip="false" Reverse="false" GetCompatibleConfigurations="false" '
                'MoveStatus="true" StatusPosition="true"/>')

    # ---- Device service ------------------------------------------------

    def device_GetDeviceInformation(self, req, base):
        i = self.info()
        return ("<tds:GetDeviceInformationResponse><tds:Manufacturer>%s</tds:Manufacturer><tds:Model>%s</tds:Model>"
                "<tds:FirmwareVersion>%s</tds:FirmwareVersion><tds:SerialNumber>%s</tds:SerialNumber>"
                "<tds:HardwareId>%s</tds:HardwareId></tds:GetDeviceInformationResponse>"
                % tuple(escape(v) for v in (self.cam.get("manufacturer"), self.cam.get("model"), i["firmware"],
                                            i["serial"], self.cam.get("hardware_id"))))

    def device_GetSystemDateAndTime(self, req, base):
        now = datetime.datetime.now(datetime.timezone.utc)
        tz = self.gw.get("timezone") or ""
        loc = now.astimezone() if tz else now

        def dt(tag, d):
            return ("<tt:%s><tt:Time><tt:Hour>%d</tt:Hour><tt:Minute>%d</tt:Minute><tt:Second>%d</tt:Second></tt:Time>"
                    "<tt:Date><tt:Year>%d</tt:Year><tt:Month>%d</tt:Month><tt:Day>%d</tt:Day></tt:Date></tt:%s>"
                    % (tag, d.hour, d.minute, d.second, d.year, d.month, d.day, tag))

        return ("<tds:GetSystemDateAndTimeResponse><tds:SystemDateAndTime><tt:DateTimeType>NTP</tt:DateTimeType>"
                "<tt:DaylightSavings>%s</tt:DaylightSavings><tt:TimeZone><tt:TZ>%s</tt:TZ></tt:TimeZone>%s%s"
                "</tds:SystemDateAndTime></tds:GetSystemDateAndTimeResponse>"
                % ("true" if tz and time.localtime().tm_isdst > 0 else "false", escape(tz or "UTC0"),
                   dt("UTCDateTime", now), dt("LocalDateTime", loc)))

    def device_GetCapabilities(self, req, base):
        cats = {(c.text or "").strip() for c in children(req, "Category")} or {"All"}
        parts = []
        if cats & {"All", "Device"}:
            parts.append(
                "<tt:Device><tt:XAddr>%s%s</tt:XAddr>"
                '<tt:Network><tt:IPFilter>false</tt:IPFilter><tt:ZeroConfiguration>false</tt:ZeroConfiguration>'
                "<tt:IPVersion6>false</tt:IPVersion6><tt:DynDNS>false</tt:DynDNS></tt:Network>"
                "<tt:System><tt:DiscoveryResolve>false</tt:DiscoveryResolve><tt:DiscoveryBye>true</tt:DiscoveryBye>"
                "<tt:RemoteDiscovery>false</tt:RemoteDiscovery><tt:SystemBackup>false</tt:SystemBackup>"
                "<tt:SystemLogging>false</tt:SystemLogging><tt:FirmwareUpgrade>false</tt:FirmwareUpgrade>"
                "<tt:SupportedVersions><tt:Major>2</tt:Major><tt:Minor>0</tt:Minor></tt:SupportedVersions></tt:System>"
                "<tt:Security><tt:TLS1.1>false</tt:TLS1.1><tt:TLS1.2>false</tt:TLS1.2>"
                "<tt:OnboardKeyGeneration>false</tt:OnboardKeyGeneration><tt:AccessPolicyConfig>false</tt:AccessPolicyConfig>"
                "<tt:X.509Token>false</tt:X.509Token><tt:SAMLToken>false</tt:SAMLToken>"
                "<tt:KerberosToken>false</tt:KerberosToken><tt:RELToken>false</tt:RELToken></tt:Security>"
                "</tt:Device>" % (escape(base), PATHS[NS_TDS]))
        if cats & {"All", "Media"}:
            parts.append("<tt:Media><tt:XAddr>%s%s</tt:XAddr><tt:StreamingCapabilities>"
                         "<tt:RTPMulticast>false</tt:RTPMulticast><tt:RTP_TCP>true</tt:RTP_TCP>"
                         "<tt:RTP_RTSP_TCP>true</tt:RTP_RTSP_TCP></tt:StreamingCapabilities></tt:Media>"
                         % (escape(base), PATHS[NS_TRT]))
        if cats & {"All", "PTZ"}:
            parts.append("<tt:PTZ><tt:XAddr>%s%s</tt:XAddr></tt:PTZ>" % (escape(base), PATHS[NS_TPTZ]))
        if not parts:
            raise SoapFault("Receiver", ["ter:ActionNotSupported", "ter:NoSuchService"],
                            "capability category not supported")
        return "<tds:GetCapabilitiesResponse><tds:Capabilities>%s</tds:Capabilities></tds:GetCapabilitiesResponse>" % "".join(parts)

    def device_GetServices(self, req, base):
        inc = as_bool(text_of(req, "IncludeCapability"), False)
        out = []
        for ns, major, minor, caps in ((NS_TDS, 2, 0, self.device_caps()), (NS_TRT, 2, 0, self.media_caps()),
                                       (NS_TPTZ, 2, 0, self.ptz_caps())):
            out.append("<tds:Service><tds:Namespace>%s</tds:Namespace><tds:XAddr>%s%s</tds:XAddr>%s"
                       "<tds:Version><tt:Major>%d</tt:Major><tt:Minor>%d</tt:Minor></tds:Version></tds:Service>"
                       % (ns, escape(base), PATHS[ns], "<tds:Capabilities>%s</tds:Capabilities>" % caps if inc else "",
                          major, minor))
        return "<tds:GetServicesResponse>%s</tds:GetServicesResponse>" % "".join(out)

    def device_GetServiceCapabilities(self, req, base):
        return "<tds:GetServiceCapabilitiesResponse>%s</tds:GetServiceCapabilitiesResponse>" % self.device_caps()

    def device_GetScopes(self, req, base):
        return "<tds:GetScopesResponse>%s</tds:GetScopesResponse>" % "".join(
            "<tds:Scopes><tt:ScopeDef>Fixed</tt:ScopeDef><tt:ScopeItem>%s</tt:ScopeItem></tds:Scopes>" % escape(s)
            for s in self.scopes())

    def device_GetHostname(self, req, base):
        return ("<tds:GetHostnameResponse><tds:HostnameInformation><tt:FromDHCP>false</tt:FromDHCP>"
                "<tt:Name>%s</tt:Name></tds:HostnameInformation></tds:GetHostnameResponse>" % escape(self.info()["hostname"]))

    def device_GetNetworkInterfaces(self, req, base):
        i = self.info()
        host = self.cam.get("host") or ""
        try:
            addr = str(ipaddress.IPv4Address(host))
        except ValueError:
            addr = "0.0.0.0"
        hw = ""
        if i["mac"]:
            hw = "<tt:HwAddress>%s</tt:HwAddress>" % escape(i["mac"].upper())
        return ('<tds:GetNetworkInterfacesResponse><tds:NetworkInterfaces token="eth0"><tt:Enabled>true</tt:Enabled>'
                "<tt:Info><tt:Name>wlan0</tt:Name>%s<tt:MTU>1500</tt:MTU></tt:Info>"
                "<tt:IPv4><tt:Enabled>true</tt:Enabled><tt:Config><tt:Manual><tt:Address>%s</tt:Address>"
                "<tt:PrefixLength>24</tt:PrefixLength></tt:Manual><tt:DHCP>false</tt:DHCP></tt:Config></tt:IPv4>"
                "</tds:NetworkInterfaces></tds:GetNetworkInterfacesResponse>" % (hw, addr))

    def device_GetWsdlUrl(self, req, base):
        return "<tds:GetWsdlUrlResponse><tds:WsdlUrl>http://www.onvif.org/</tds:WsdlUrl></tds:GetWsdlUrlResponse>"

    def device_GetDiscoveryMode(self, req, base):
        mode = "Discoverable" if self.cp.getboolean("discovery", "enabled") else "NonDiscoverable"
        return "<tds:GetDiscoveryModeResponse><tds:DiscoveryMode>%s</tds:DiscoveryMode></tds:GetDiscoveryModeResponse>" % mode

    def device_GetEndpointReference(self, req, base):
        return ("<tds:GetEndpointReferenceResponse><tds:GUID>urn:uuid:%s</tds:GUID></tds:GetEndpointReferenceResponse>"
                % self.uuid)

    # ---- Media service -------------------------------------------------

    def media_GetServiceCapabilities(self, req, base):
        return "<trt:GetServiceCapabilitiesResponse>%s</trt:GetServiceCapabilitiesResponse>" % self.media_caps()

    def media_GetProfiles(self, req, base):
        return "<trt:GetProfilesResponse>%s</trt:GetProfilesResponse>" % self.profile_xml("trt:Profiles")

    def media_GetProfile(self, req, base):
        self.check_profile(req)
        return "<trt:GetProfileResponse>%s</trt:GetProfileResponse>" % self.profile_xml("trt:Profile")

    def media_GetVideoSources(self, req, base):
        return "<trt:GetVideoSourcesResponse>%s</trt:GetVideoSourcesResponse>" % self.vs_xml("trt:VideoSources")

    def media_GetVideoSourceConfigurations(self, req, base):
        return ("<trt:GetVideoSourceConfigurationsResponse>%s</trt:GetVideoSourceConfigurationsResponse>"
                % self.vsc_xml("trt:Configurations"))

    def media_GetVideoSourceConfiguration(self, req, base):
        if text_of(req, "ConfigurationToken") != VSC:
            raise SoapFault("Sender", ["ter:InvalidArgVal", "ter:NoConfig"], "no such configuration")
        return ("<trt:GetVideoSourceConfigurationResponse>%s</trt:GetVideoSourceConfigurationResponse>"
                % self.vsc_xml("trt:Configuration"))

    def media_GetVideoEncoderConfigurations(self, req, base):
        return ("<trt:GetVideoEncoderConfigurationsResponse>%s</trt:GetVideoEncoderConfigurationsResponse>"
                % self.vec_xml("trt:Configurations"))

    def media_GetVideoEncoderConfiguration(self, req, base):
        if text_of(req, "ConfigurationToken") != VEC:
            raise SoapFault("Sender", ["ter:InvalidArgVal", "ter:NoConfig"], "no such configuration")
        return ("<trt:GetVideoEncoderConfigurationResponse>%s</trt:GetVideoEncoderConfigurationResponse>"
                % self.vec_xml("trt:Configuration"))

    def media_GetStreamUri(self, req, base):
        self.check_profile(req)
        proto = text_of(child(child(req, "StreamSetup"), "Transport"), "Protocol") or "RTSP"
        if proto.upper() not in ("RTSP", "TCP", "UDP"):
            raise SoapFault("Sender", ["ter:InvalidArgVal", "ter:InvalidStreamSetup"],
                            "only RTSP streaming is available")
        uri = self.cam.get("rtsp_uri")
        if not uri:
            raise SoapFault("Receiver", ["ter:Action"], "no stream URI configured")
        return "<trt:GetStreamUriResponse>%s</trt:GetStreamUriResponse>" % self.media_uri(uri)

    def media_GetSnapshotUri(self, req, base):
        self.check_profile(req)
        uri = self.cam.get("snapshot_uri")
        if not uri:
            raise not_supported("no snapshot URI configured")
        return "<trt:GetSnapshotUriResponse>%s</trt:GetSnapshotUriResponse>" % self.media_uri(uri)

    # ---- PTZ service ---------------------------------------------------

    def ptz_GetServiceCapabilities(self, req, base):
        return "<tptz:GetServiceCapabilitiesResponse>%s</tptz:GetServiceCapabilitiesResponse>" % self.ptz_caps()

    def ptz_GetNodes(self, req, base):
        return "<tptz:GetNodesResponse>%s</tptz:GetNodesResponse>" % self.node_xml("tptz:PTZNode")

    def ptz_GetNode(self, req, base):
        if text_of(req, "NodeToken") != PTZ_NODE:
            raise SoapFault("Sender", ["ter:InvalidArgVal", "ter:NoEntity"], "no such PTZ node")
        return "<tptz:GetNodeResponse>%s</tptz:GetNodeResponse>" % self.node_xml("tptz:PTZNode")

    def ptz_GetConfigurations(self, req, base):
        return "<tptz:GetConfigurationsResponse>%s</tptz:GetConfigurationsResponse>" % self.ptz_cfg_xml(
            "tptz:PTZConfiguration")

    def ptz_GetConfiguration(self, req, base):
        if text_of(req, "PTZConfigurationToken") != PTZ_CFG:
            raise SoapFault("Sender", ["ter:InvalidArgVal", "ter:NoConfig"], "no such PTZ configuration")
        return "<tptz:GetConfigurationResponse>%s</tptz:GetConfigurationResponse>" % self.ptz_cfg_xml(
            "tptz:PTZConfiguration")

    def ptz_GetConfigurationOptions(self, req, base):
        if text_of(req, "ConfigurationToken") != PTZ_CFG:
            raise SoapFault("Sender", ["ter:InvalidArgVal", "ter:NoConfig"], "no such PTZ configuration")
        return ("<tptz:GetConfigurationOptionsResponse><tptz:PTZConfigurationOptions><tt:Spaces>%s</tt:Spaces>"
                "<tt:PTZTimeout><tt:Min>PT1S</tt:Min><tt:Max>%s</tt:Max></tt:PTZTimeout>"
                "</tptz:PTZConfigurationOptions></tptz:GetConfigurationOptionsResponse>"
                % (self.spaces_xml(), fmt_duration(self.cp["ptz"].getfloat("max_timeout"))))

    def ptz_GetPresets(self, req, base):
        self.check_profile(req)
        return "<tptz:GetPresetsResponse/>"

    def ptz_GetStatus(self, req, base):
        self.check_profile(req)
        st = self.ptz.status()
        moving = self.ptz.is_moving() or st["state"] in ("moving", "calibrating")
        if st["state"] is None and not self.ptz.is_moving():
            move = "UNKNOWN"
        else:
            move = "MOVING" if moving else "IDLE"
        pos = ""
        if st["x"] is not None:
            pos = '<tt:Position><tt:PanTilt x="%s" y="%s" space="%s"/></tt:Position>' % (
                num(st["x"]), num(st["y"]), SPACE_POS)
        err = "<tt:Error>%s</tt:Error>" % escape(st["error"]) if st["error"] else ""
        utc = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
        return ("<tptz:GetStatusResponse><tptz:PTZStatus>%s<tt:MoveStatus><tt:PanTilt>%s</tt:PanTilt></tt:MoveStatus>"
                "%s<tt:UtcTime>%s</tt:UtcTime></tptz:PTZStatus></tptz:GetStatusResponse>" % (pos, move, err, utc))

    @staticmethod
    def _vector(el, space_ok):
        pt = child(el, "PanTilt")
        if pt is None:
            return None
        space = pt.get("space")
        if space and space not in space_ok:
            raise SoapFault("Sender", ["ter:InvalidArgVal", "ter:SpaceNotSupported"], "space not supported: %s" % space)
        try:
            return float(pt.get("x", "0")), float(pt.get("y", "0"))
        except ValueError:
            raise SoapFault("Sender", ["ter:InvalidArgVal"], "invalid PanTilt vector")

    def _mqtt(self, fn, *args):
        try:
            return fn(*args)
        except (MqttError, OSError) as e:
            log.warning("PTZ command failed: %s", e)
            raise SoapFault("Receiver", ["ter:Action"], "camera control (MQTT) not reachable")

    def ptz_ContinuousMove(self, req, base):
        self.check_profile(req)
        vel = self._vector(child(req, "Velocity"), (SPACE_VEL,))
        timeout = parse_duration(text_of(req, "Timeout"))
        if vel is not None:
            log.info("ContinuousMove x=%s y=%s timeout=%s", num(vel[0]), num(vel[1]), timeout)
            self._mqtt(self.ptz.continuous_move, vel[0], vel[1], timeout)
        return "<tptz:ContinuousMoveResponse/>"

    def ptz_RelativeMove(self, req, base):
        self.check_profile(req)
        tr = self._vector(child(req, "Translation"), (SPACE_TRANS,))
        if tr is not None:
            n = self._mqtt(self.ptz.relative_move, tr[0], tr[1])
            log.info("RelativeMove x=%s y=%s -> %d nudges", num(tr[0]), num(tr[1]), n)
        return "<tptz:RelativeMoveResponse/>"

    def ptz_Stop(self, req, base):
        self.check_profile(req)
        if as_bool(text_of(req, "PanTilt"), True):
            log.info("Stop")
            self._mqtt(self.ptz.stop)
        return "<tptz:StopResponse/>"


def envelope(body):
    return ('<?xml version="1.0" encoding="UTF-8"?>'
            '<s:Envelope xmlns:s="%s" xmlns:tds="%s" xmlns:trt="%s" xmlns:tptz="%s" xmlns:tt="%s" xmlns:ter="%s">'
            "<s:Body>%s</s:Body></s:Envelope>"
            % (NS_SOAP12, NS_TDS, NS_TRT, NS_TPTZ, NS_TT, NS_TER, body)).encode("utf-8")


# ---------------------------------------------------------------------------
# HTTP


class SoapHandler(BaseHTTPRequestHandler):
    server_version = "openlsc-onvif-gw/" + __version__
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        log.debug("%s %s", self.client_address[0], fmt % args)

    def _send(self, status, body, ctype):
        self.send_response(status)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        self._send(200, b"OpenLSC ONVIF gateway: send SOAP requests with POST\n", "text/plain; charset=utf-8")

    def do_POST(self):
        try:
            n = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            n = -1
        if n < 0 or n > MAX_BODY:
            self.close_connection = True
            self._send(413, b"request too large\n", "text/plain")
            return
        body = self.rfile.read(n)
        status, out = self.server.onvif.handle(body, self.base_url())
        self._send(status, out, "application/soap+xml; charset=utf-8")

    def base_url(self):
        host = self.headers.get("Host", "")
        if not host or not re.match(r"^[A-Za-z0-9.\-]+(:\d+)?$|^\[[0-9A-Fa-f:.]+\](:\d+)?$", host):
            host = "%s:%d" % (self.server.advertise_host(), self.server.server_address[1])
        return "http://" + host


class GatewayHTTPServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True


# ---------------------------------------------------------------------------
# wiring


class Gateway:
    def __init__(self, cp):
        self.cp = cp
        cam = cp["camera"]
        gw = cp["gateway"]
        self.uuid = gw.get("uuid") or str(uuid.uuid5(uuid.NAMESPACE_URL, "openlsc-onvif-gateway:%s:%s" % (
            cam.get("host"), gw.get("http_port"))))
        self.control = ControlClient(cam.get("host"), cam.getint("control_port"),
                                     cam.getfloat("control_timeout")) if cam.get("host") else None
        mq = cp["mqtt"]
        self.mqtt = None
        if mq.get("host"):
            self.mqtt = MqttClient(mq.get("host"), mq.getint("port"), mq.get("username"), mq.get("password"),
                                   mq.get("client_id") or "openlsc-onvif-gw-" + uuid.uuid4().hex[:6],
                                   mq.getint("keepalive"))
        self.ptz = PtzController(ptz_settings(cp), self._publish, self.control or _NoControl())
        self.service = OnvifService(cp, self.ptz, self.control, self.uuid)
        self.httpd = None
        self.discovery = None
        self._thread = None

    def _publish(self, topic, payload):
        if self.mqtt is None:
            raise MqttError("no MQTT broker configured")
        if not self.cp.get("mqtt", "base_topic") and any(
                "{base}" in self.cp.get("ptz", k) for k in ("move_topic", "topic_up", "topic_down", "topic_left",
                                                             "topic_right", "stop_topic")):
            raise MqttError("mqtt.base_topic is not set")
        self.mqtt.publish(topic, payload)

    def advertise_host(self):
        return self.cp.get("gateway", "advertise_host") or local_ip_towards()

    @property
    def http_port(self):
        return self.httpd.server_address[1]

    def start(self):
        gw = self.cp["gateway"]
        self.httpd = GatewayHTTPServer((gw.get("bind"), gw.getint("http_port")), SoapHandler)
        self.httpd.onvif = self.service
        self.httpd.advertise_host = self.advertise_host
        self._thread = threading.Thread(target=self.httpd.serve_forever, name="http", daemon=True)
        self._thread.start()
        log.info("ONVIF services on http://%s:%d/onvif/device_service", gw.get("bind"), self.http_port)
        if self.mqtt:
            self.mqtt.start()
        d = self.cp["discovery"]
        if d.getboolean("enabled"):
            hello = None
            if d.getboolean("hello") and d.get("hello_address"):
                h, _, p = d.get("hello_address").rpartition(":")
                hello = (h, int(p))
            adv = gw.get("advertise_host")

            def xaddrs(ip):
                return "http://%s:%d%s" % (adv or ip, self.http_port, PATHS[NS_TDS])

            self.discovery = DiscoveryService(self.uuid, self.service.scopes(), xaddrs, d.get("bind"), d.getint("port"),
                                              d.getboolean("multicast"), hello, d.get("interface_ip") or None)
            self.discovery.start()

    def stop(self):
        if self.discovery:
            self.discovery.stop()
            self.discovery = None
        if self.ptz.is_moving():
            try:
                self.ptz.stop()
            except Exception as e:
                log.warning("stop on exit failed: %s", e)
        self.ptz.cancel()
        if self.httpd:
            self.httpd.shutdown()
            self.httpd.server_close()
            self.httpd = None
        if self.mqtt:
            self.mqtt.close()


class _NoControl:
    def query(self, keys):
        raise ControlError("no camera host configured")


def main(argv=None):
    ap = argparse.ArgumentParser(description="ONVIF gateway (Profile S subset + PTZ) for an OpenLSC camera")
    ap.add_argument("-c", "--config", help="INI configuration file")
    ap.add_argument("--bind", help="HTTP bind address")
    ap.add_argument("--http-port", type=int, help="HTTP port (default 8000)")
    ap.add_argument("--advertise-host", help="host/IP put in discovery XAddrs")
    ap.add_argument("--camera-host", help="camera address (control port 8091)")
    ap.add_argument("--rtsp-uri", help="stream URI returned by GetStreamUri")
    ap.add_argument("--snapshot-uri", help="URI returned by GetSnapshotUri")
    ap.add_argument("--mqtt-host", help="MQTT broker host")
    ap.add_argument("--mqtt-port", type=int, help="MQTT broker port")
    ap.add_argument("--mqtt-user", help="MQTT user name (set the password in the file or ONVIF_GW_MQTT_PASSWORD)")
    ap.add_argument("--base-topic", help="camera MQTT base topic, e.g. openlsc/openlsc-0000")
    ap.add_argument("--no-discovery", action="store_true", help="disable WS-Discovery")
    ap.add_argument("--log-level", help="DEBUG, INFO, WARNING, ERROR")
    ap.add_argument("--print-config", action="store_true", help="print the effective config (secrets hidden) and exit")
    ap.add_argument("--version", action="version", version=__version__)
    a = ap.parse_args(argv)

    overrides = {
        ("gateway", "bind"): a.bind, ("gateway", "http_port"): a.http_port,
        ("gateway", "advertise_host"): a.advertise_host, ("gateway", "log_level"): a.log_level,
        ("camera", "host"): a.camera_host, ("camera", "rtsp_uri"): a.rtsp_uri, ("camera", "snapshot_uri"): a.snapshot_uri,
        ("mqtt", "host"): a.mqtt_host, ("mqtt", "port"): a.mqtt_port, ("mqtt", "username"): a.mqtt_user,
        ("mqtt", "base_topic"): a.base_topic, ("discovery", "enabled"): "false" if a.no_discovery else None,
    }
    try:
        cp = load_config(a.config, overrides)
        ptz_settings(cp)
    except (OSError, configparser.Error, ValueError) as e:
        print("config error: %s" % e, file=sys.stderr)
        return 2
    if a.print_config:
        print(redacted(cp))
        return 0
    logging.basicConfig(level=getattr(logging, cp.get("gateway", "log_level").upper(), logging.INFO),
                        format="%(levelname)s %(name)s: %(message)s")
    if not cp.get("camera", "rtsp_uri"):
        log.warning("camera.rtsp_uri is not set: GetStreamUri will fail")
    gw = Gateway(cp)
    done = threading.Event()
    signal.signal(signal.SIGTERM, lambda *_: done.set())
    signal.signal(signal.SIGINT, lambda *_: done.set())
    try:
        gw.start()
    except OSError as e:
        log.error("cannot start: %s", e)
        return 1
    done.wait()
    log.info("stopping")
    gw.stop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
