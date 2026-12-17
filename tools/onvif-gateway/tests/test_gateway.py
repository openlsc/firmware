# SPDX-License-Identifier: MIT
# Copyright (c) 2026 OpenLSC contributors
"""Tests for the ONVIF gateway. Everything runs on 127.0.0.1 against local fakes:
a fake camera control port (8091 protocol) and a fake MQTT broker.

Run from tools/onvif-gateway/:  python3 -m unittest -v
"""

import base64
import datetime
import hashlib
import logging
import os
import re
import socket
import sys
import threading
import time
import unittest
import urllib.error
import urllib.request
import uuid
import xml.etree.ElementTree as ET

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

import mqtt_lite  # noqa: E402
import onvif_gateway as gw  # noqa: E402
from ptz_control import PtzController  # noqa: E402

NS = {
    "s": gw.NS_SOAP12, "tds": gw.NS_TDS, "trt": gw.NS_TRT, "tptz": gw.NS_TPTZ, "tt": gw.NS_TT,
    "wsa": "http://schemas.xmlsoap.org/ws/2004/08/addressing",
    "wsd": "http://schemas.xmlsoap.org/ws/2005/04/discovery",
}


def _close_listener(srv):
    try:
        srv.shutdown(socket.SHUT_RDWR)  # wakes the thread blocked in accept() on Linux
    except OSError:
        pass
    srv.close()


def setUpModule():
    logging.disable(logging.CRITICAL)


def tearDownModule():
    logging.disable(logging.NOTSET)


class FakeControl:
    """Fake camera control port: 'GET key' -> 'key=value', 'QUIT' closes."""

    def __init__(self, values):
        self.values = dict(values)
        self.connections = 0
        self.srv = socket.create_server(("127.0.0.1", 0))
        self.port = self.srv.getsockname()[1]
        threading.Thread(target=self._accept, daemon=True).start()

    def _accept(self):
        while True:
            try:
                c, _ = self.srv.accept()
            except OSError:
                return
            self.connections += 1
            threading.Thread(target=self._client, args=(c,), daemon=True).start()

    def _client(self, c):
        with c, c.makefile("rwb", buffering=0) as f:
            for line in f:
                parts = line.decode().split()
                if not parts:
                    continue
                if parts[0] == "QUIT":
                    f.write(b"OK bye\n")
                    return
                if parts[0] == "GET" and len(parts) > 1 and parts[1] in self.values:
                    f.write(("%s=%s\n" % (parts[1], self.values[parts[1]])).encode())
                else:
                    f.write(b"ERR unknown\n")

    def close(self):
        _close_listener(self.srv)


class FakeBroker:
    """Fake MQTT broker recording CONNECT and PUBLISH packets."""

    def __init__(self):
        self.connects = []
        self.publishes = []
        self.pings = 0
        self.clients = []
        self.cond = threading.Condition()
        self.srv = socket.create_server(("127.0.0.1", 0))
        self.port = self.srv.getsockname()[1]
        threading.Thread(target=self._accept, daemon=True).start()

    def _accept(self):
        while True:
            try:
                c, _ = self.srv.accept()
            except OSError:
                return
            self.clients.append(c)
            threading.Thread(target=self._client, args=(c,), daemon=True).start()

    def _client(self, c):
        try:
            while True:
                ptype, body = mqtt_lite.read_packet(c)
                kind = ptype & 0xF0
                if kind == mqtt_lite.CONNECT:
                    self._on_connect(body)
                    c.sendall(bytes([mqtt_lite.CONNACK, 2, 0, 0]))
                elif kind == mqtt_lite.PUBLISH:
                    n = int.from_bytes(body[:2], "big")
                    with self.cond:
                        self.publishes.append((body[2:2 + n].decode(), body[2 + n:].decode(), time.monotonic()))
                        self.cond.notify_all()
                elif kind == mqtt_lite.PINGREQ:
                    self.pings += 1
                    c.sendall(bytes([mqtt_lite.PINGRESP, 0]))
                elif kind == mqtt_lite.DISCONNECT:
                    return
        except (OSError, mqtt_lite.MqttError):
            pass
        finally:
            c.close()

    def _on_connect(self, body):
        def s(i):
            n = int.from_bytes(body[i:i + 2], "big")
            return body[i + 2:i + 2 + n].decode(), i + 2 + n

        proto, i = s(0)
        level, flags = body[i], body[i + 1]
        keepalive = int.from_bytes(body[i + 2:i + 4], "big")
        cid, i = s(i + 4)
        user = pw = None
        if flags & 0x80:
            user, i = s(i)
        if flags & 0x40:
            pw, i = s(i)
        with self.cond:
            self.connects.append(dict(proto=proto, level=level, keepalive=keepalive, client_id=cid, user=user, pw=pw))
            self.cond.notify_all()

    def wait_publishes(self, n, timeout=3.0):
        with self.cond:
            self.cond.wait_for(lambda: len(self.publishes) >= n, timeout)
            return list(self.publishes)

    def drop_clients(self):
        for c in self.clients:
            try:
                c.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
        self.clients = []

    def close(self):
        self.drop_clients()
        _close_listener(self.srv)


CAMERA_VALUES = {
    "ptz.pan": "1875", "ptz.tilt": "450", "ptz.state": "idle", "ptz.range": "20,3730,450,1580",
    "fw.version": "1.2.3-test", "sys.hostname": "openlsc-test", "net.mac": "02:00:00:00:0f:0f",
}


def soap(body, header=""):
    return ('<?xml version="1.0"?><s:Envelope xmlns:s="%s" xmlns:tds="%s" xmlns:trt="%s" xmlns:tptz="%s" '
            'xmlns:tt="%s"><s:Header>%s</s:Header><s:Body>%s</s:Body></s:Envelope>'
            % (gw.NS_SOAP12, gw.NS_TDS, gw.NS_TRT, gw.NS_TPTZ, gw.NS_TT, header, body)).encode()


def username_token(user, password, digest=True, nonce=None, created=None):
    nonce = nonce or os.urandom(16)
    created = created or datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%S.%fZ")
    if digest:
        pw = base64.b64encode(hashlib.sha1(nonce + created.encode() + password.encode()).digest()).decode()
        ptype = "PasswordDigest"
    else:
        pw, ptype = password, "PasswordText"
    return ('<wsse:Security xmlns:wsse="%s" xmlns:wsu="%s"><wsse:UsernameToken><wsse:Username>%s</wsse:Username>'
            '<wsse:Password Type="http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-username-token-profile-1.0#%s">'
            "%s</wsse:Password><wsse:Nonce>%s</wsse:Nonce><wsu:Created>%s</wsu:Created></wsse:UsernameToken>"
            "</wsse:Security>" % (gw.NS_WSSE, gw.NS_WSU, user, ptype, pw, base64.b64encode(nonce).decode(), created))


class GatewayTestBase(unittest.TestCase):
    auth = None
    extra = {}

    def setUp(self):
        self.control = FakeControl(CAMERA_VALUES)
        self.broker = FakeBroker()
        self.hello_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.hello_sock.bind(("127.0.0.1", 0))
        self.hello_sock.settimeout(2)
        o = {
            ("gateway", "bind"): "127.0.0.1", ("gateway", "http_port"): 0, ("gateway", "name"): "Test cam",
            ("camera", "host"): "127.0.0.1", ("camera", "control_port"): self.control.port,
            ("camera", "rtsp_uri"): "rtsp://192.0.2.20:8554/openlsc",
            ("mqtt", "host"): "127.0.0.1", ("mqtt", "port"): self.broker.port, ("mqtt", "username"): "gwuser",
            ("mqtt", "password"): "mqtt-secret", ("mqtt", "base_topic"): "openlsc/openlsc-test",
            ("ptz", "nudge_interval"): "0.1", ("ptz", "status_cache"): "0",
            ("discovery", "bind"): "127.0.0.1", ("discovery", "port"): 0, ("discovery", "multicast"): "false",
            ("discovery", "hello_address"): "127.0.0.1:%d" % self.hello_sock.getsockname()[1],
            ("gateway", "advertise_host"): "127.0.0.1",
        }
        if self.auth:
            o[("auth", "username")], o[("auth", "password")] = self.auth
        o.update(self.extra)
        self.gw = gw.Gateway(gw.load_config(None, o))
        self.gw.start()
        self.url = "http://127.0.0.1:%d" % self.gw.http_port

    def tearDown(self):
        self.gw.stop()
        self.control.close()
        self.broker.close()
        self.hello_sock.close()

    def call(self, body, header="", path="/onvif/device_service"):
        req = urllib.request.Request(self.url + path, data=soap(body, header),
                                     headers={"Content-Type": "application/soap+xml; charset=utf-8"})
        try:
            with urllib.request.urlopen(req, timeout=5) as r:
                return r.status, ET.fromstring(r.read())
        except urllib.error.HTTPError as e:
            with e:
                return e.code, ET.fromstring(e.read())

    def ok(self, body, header="", path="/onvif/device_service"):
        status, root = self.call(body, header, path)
        self.assertEqual(status, 200, ET.tostring(root)[:400])
        return root.find("s:Body", NS)[0]

    def fault_subcodes(self, root):
        return [v.text for v in root.iter("{%s}Value" % gw.NS_SOAP12)]


class DeviceMediaTests(GatewayTestBase):
    def test_device_information(self):
        r = self.ok("<tds:GetDeviceInformation/>")
        self.assertEqual(r.findtext("tds:Manufacturer", namespaces=NS), "OpenLSC")
        self.assertEqual(r.findtext("tds:FirmwareVersion", namespaces=NS), "1.2.3-test")
        self.assertEqual(r.findtext("tds:SerialNumber", namespaces=NS), "020000000F0F")

    def test_capabilities_and_services_use_host_header(self):
        r = self.ok("<tds:GetCapabilities><tds:Category>All</tds:Category></tds:GetCapabilities>")
        self.assertEqual(r.findtext(".//tt:PTZ/tt:XAddr", namespaces=NS), self.url + "/onvif/ptz_service")
        self.assertEqual(r.findtext(".//tt:Media/tt:XAddr", namespaces=NS), self.url + "/onvif/media_service")
        r = self.ok("<tds:GetServices><tds:IncludeCapability>false</tds:IncludeCapability></tds:GetServices>")
        self.assertEqual({s.findtext("tds:Namespace", namespaces=NS) for s in r},
                         {gw.NS_TDS, gw.NS_TRT, gw.NS_TPTZ})

    def test_misc_device_calls(self):
        r = self.ok("<tds:GetSystemDateAndTime/>")
        year = int(r.findtext(".//tt:UTCDateTime/tt:Date/tt:Year", namespaces=NS))
        self.assertEqual(year, datetime.datetime.now(datetime.timezone.utc).year)
        r = self.ok("<tds:GetHostname/>")
        self.assertEqual(r.findtext(".//tt:Name", namespaces=NS), "openlsc-test")
        r = self.ok("<tds:GetNetworkInterfaces/>")
        self.assertEqual(r.findtext(".//tt:HwAddress", namespaces=NS), "02:00:00:00:0F:0F")
        r = self.ok("<tds:GetScopes/>")
        items = [i.text for i in r.iter("{%s}ScopeItem" % gw.NS_TT)]
        self.assertIn("onvif://www.onvif.org/name/Test%20cam", items)
        self.assertIn("onvif://www.onvif.org/Profile/Streaming", items)

    def test_profiles(self):
        r = self.ok("<trt:GetProfiles/>", path="/onvif/media_service")
        profiles = r.findall("trt:Profiles", NS)
        self.assertEqual(len(profiles), 1)
        p = profiles[0]
        self.assertEqual(p.get("token"), gw.PROFILE)
        self.assertEqual(p.findtext("tt:VideoEncoderConfiguration/tt:Encoding", namespaces=NS), "H264")
        self.assertEqual(p.findtext("tt:VideoEncoderConfiguration/tt:Resolution/tt:Width", namespaces=NS), "2560")
        self.assertEqual(p.findtext("tt:PTZConfiguration/tt:DefaultContinuousPanTiltVelocitySpace", namespaces=NS),
                         gw.SPACE_VEL)
        self.ok("<trt:GetVideoSources/>", path="/onvif/media_service")
        self.ok("<trt:GetVideoSourceConfigurations/>", path="/onvif/media_service")
        r = self.ok("<trt:GetVideoEncoderConfigurations/>", path="/onvif/media_service")
        self.assertEqual(r.findtext(".//tt:RateControl/tt:FrameRateLimit", namespaces=NS), "15")

    def test_stream_uri(self):
        body = ("<trt:GetStreamUri><trt:StreamSetup><tt:Stream>RTP-Unicast</tt:Stream><tt:Transport>"
                "<tt:Protocol>RTSP</tt:Protocol></tt:Transport></trt:StreamSetup>"
                "<trt:ProfileToken>%s</trt:ProfileToken></trt:GetStreamUri>")
        r = self.ok(body % gw.PROFILE, path="/onvif/media_service")
        self.assertEqual(r.findtext("trt:MediaUri/tt:Uri", namespaces=NS), "rtsp://192.0.2.20:8554/openlsc")
        status, root = self.call(body % "nope", path="/onvif/media_service")
        self.assertEqual(status, 400)
        self.assertIn("ter:NoProfile", self.fault_subcodes(root))

    def test_snapshot_not_configured_and_unknown_action(self):
        status, root = self.call("<trt:GetSnapshotUri><trt:ProfileToken>%s</trt:ProfileToken></trt:GetSnapshotUri>"
                                 % gw.PROFILE, path="/onvif/media_service")
        self.assertEqual(status, 500)
        self.assertIn("ter:ActionNotSupported", self.fault_subcodes(root))
        status, root = self.call("<tds:SystemReboot/>")
        self.assertIn("ter:ActionNotSupported", self.fault_subcodes(root))

    def test_rejects_dtd(self):
        req = urllib.request.Request(self.url + "/onvif/device_service",
                                     data=b'<?xml version="1.0"?><!DOCTYPE x [<!ENTITY a "b">]><x>&a;</x>')
        with self.assertRaises(urllib.error.HTTPError) as cm:
            urllib.request.urlopen(req, timeout=5)
        cm.exception.close()
        self.assertEqual(cm.exception.code, 400)


class PtzTests(GatewayTestBase):
    def ptz(self, body):
        return self.ok(body, path="/onvif/ptz_service")

    def test_nodes_configs_presets(self):
        r = self.ptz("<tptz:GetNodes/>")
        self.assertEqual(r.find("tptz:PTZNode", NS).get("token"), gw.PTZ_NODE)
        r = self.ptz("<tptz:GetConfigurations/>")
        self.assertEqual(r.find("tptz:PTZConfiguration", NS).get("token"), gw.PTZ_CFG)
        self.ptz("<tptz:GetConfiguration><tptz:PTZConfigurationToken>%s</tptz:PTZConfigurationToken>"
                 "</tptz:GetConfiguration>" % gw.PTZ_CFG)
        r = self.ptz("<tptz:GetPresets><tptz:ProfileToken>%s</tptz:ProfileToken></tptz:GetPresets>" % gw.PROFILE)
        self.assertEqual(len(r), 0)

    def status(self):
        return self.ptz("<tptz:GetStatus><tptz:ProfileToken>%s</tptz:ProfileToken></tptz:GetStatus>" % gw.PROFILE)

    def test_status_maps_position(self):
        r = self.status()
        pt = r.find("tptz:PTZStatus/tt:Position/tt:PanTilt", NS)
        self.assertAlmostEqual(float(pt.get("x")), 0.0, places=3)
        self.assertAlmostEqual(float(pt.get("y")), 1.0, places=3)  # tilt_min is up
        self.assertEqual(r.findtext("tptz:PTZStatus/tt:MoveStatus/tt:PanTilt", namespaces=NS), "IDLE")
        self.control.values.update({"ptz.pan": "3730", "ptz.tilt": "1580", "ptz.state": "moving"})
        r = self.status()
        pt = r.find("tptz:PTZStatus/tt:Position/tt:PanTilt", NS)
        self.assertAlmostEqual(float(pt.get("x")), 1.0, places=3)
        self.assertAlmostEqual(float(pt.get("y")), -1.0, places=3)
        self.assertEqual(r.findtext("tptz:PTZStatus/tt:MoveStatus/tt:PanTilt", namespaces=NS), "MOVING")

    def test_status_without_control_port(self):
        self.control.close()
        r = self.status()
        self.assertIsNone(r.find("tptz:PTZStatus/tt:Position", NS))
        self.assertEqual(r.findtext("tptz:PTZStatus/tt:MoveStatus/tt:PanTilt", namespaces=NS), "UNKNOWN")
        self.assertTrue(r.findtext("tptz:PTZStatus/tt:Error", namespaces=NS))

    def move(self, x, y, timeout=""):
        to = "<tptz:Timeout>%s</tptz:Timeout>" % timeout if timeout else ""
        self.ptz('<tptz:ContinuousMove><tptz:ProfileToken>%s</tptz:ProfileToken><tptz:Velocity>'
                 '<tt:PanTilt x="%s" y="%s" space="%s"/></tptz:Velocity>%s</tptz:ContinuousMove>'
                 % (gw.PROFILE, x, y, gw.SPACE_VEL, to))

    def commands(self):
        """Published commands as direction names ('right', 'stop', ...), checking the per-entity layout."""
        out = []
        for topic, payload, _ in self.broker.publishes:
            m = re.match(r"^openlsc/openlsc-test/ptz_(up|down|left|right|stop)/set$", topic)
            self.assertIsNotNone(m, topic)
            self.assertEqual(payload, "PRESS")
            out.append(m.group(1))
        return out

    def test_continuous_move_then_stop(self):
        self.move(0.5, 0)
        time.sleep(0.35)
        self.ptz("<tptz:Stop><tptz:ProfileToken>%s</tptz:ProfileToken><tptz:PanTilt>true</tptz:PanTilt>"
                 "<tptz:Zoom>false</tptz:Zoom></tptz:Stop>" % gw.PROFILE)
        self.broker.wait_publishes(4)
        time.sleep(0.3)
        cmds = self.commands()
        self.assertGreaterEqual(cmds.count("right"), 3)
        self.assertEqual(cmds[-1], "stop")
        self.assertEqual(set(cmds[:-1]), {"right"})
        c = self.broker.connects[0]
        self.assertEqual((c["proto"], c["level"], c["user"], c["pw"]), ("MQTT", 4, "gwuser", "mqtt-secret"))

    def test_continuous_move_timeout_and_diagonal(self):
        self.move(-1, 1, "PT0.35S")
        time.sleep(0.8)
        cmds = self.commands()
        self.assertEqual(cmds[-1], "stop")
        self.assertEqual(cmds[:3], ["left", "up", "left"])
        n = len(cmds)
        time.sleep(0.3)
        self.assertEqual(len(self.broker.publishes), n)

    def test_relative_move(self):
        self.ptz('<tptz:RelativeMove><tptz:ProfileToken>%s</tptz:ProfileToken><tptz:Translation>'
                 '<tt:PanTilt x="0.1" y="-0.2" space="%s"/></tptz:Translation></tptz:RelativeMove>'
                 % (gw.PROFILE, gw.SPACE_TRANS))
        # pan: 0.1 * 3710 / 2 / 100 = 1.9 -> 2 nudges; tilt: 0.2 * 1130 / 2 / 100 = 1.1 -> 1 nudge
        pubs = self.broker.wait_publishes(3)
        time.sleep(0.3)
        self.assertEqual(self.commands(), ["right", "right", "down"])
        gaps = [b[2] - a[2] for a, b in zip(pubs, pubs[1:])]
        self.assertTrue(all(g >= 0.08 for g in gaps), gaps)

    def test_move_fault_when_broker_down(self):
        self.broker.close()
        self.gw.mqtt.close()
        status, root = self.call('<tptz:ContinuousMove><tptz:ProfileToken>%s</tptz:ProfileToken><tptz:Velocity>'
                                 '<tt:PanTilt x="1" y="0"/></tptz:Velocity></tptz:ContinuousMove>' % gw.PROFILE,
                                 path="/onvif/ptz_service")
        self.assertEqual(status, 500)


class SharedTopicLayoutTests(GatewayTestBase):
    """Alternative layout: one topic, the payload carries the direction."""
    extra = {
        ("ptz", "move_topic"): "{base}/ptz_move/set", ("ptz", "payload_up"): "up", ("ptz", "payload_down"): "down",
        ("ptz", "payload_left"): "left", ("ptz", "payload_right"): "right", ("ptz", "payload_stop"): "stop",
    }

    def test_continuous_move_then_stop(self):
        self.ok('<tptz:ContinuousMove><tptz:ProfileToken>%s</tptz:ProfileToken><tptz:Velocity>'
                '<tt:PanTilt x="0" y="-1"/></tptz:Velocity></tptz:ContinuousMove>' % gw.PROFILE,
                path="/onvif/ptz_service")
        time.sleep(0.15)
        self.ok("<tptz:Stop><tptz:ProfileToken>%s</tptz:ProfileToken></tptz:Stop>" % gw.PROFILE,
                path="/onvif/ptz_service")
        self.broker.wait_publishes(3)
        time.sleep(0.2)
        pubs = [(t, p) for t, p, _ in self.broker.publishes]
        self.assertEqual({t for t, _ in pubs}, {"openlsc/openlsc-test/ptz_move/set"})
        self.assertEqual([p for _, p in pubs], ["down", "down", "stop"])


class TopicSettingsTests(unittest.TestCase):
    def run_moves(self, overrides):
        o = {("mqtt", "base_topic"): "openlsc/cam", ("ptz", "nudge_interval"): "0.05"}
        o.update(overrides)
        sent = []
        ctl = PtzController(gw.ptz_settings(gw.load_config(None, o)), lambda t, p: sent.append((t, p)), None)
        ctl._range = (20, 3730, 450, 1580)
        ctl.relative_move(0, 0.1)
        ctl.stop()
        return sent

    def test_default_is_per_entity(self):
        self.assertEqual(self.run_moves({}), [("openlsc/cam/ptz_up/set", "PRESS"), ("openlsc/cam/ptz_stop/set", "PRESS")])

    def test_move_topic_overrides_all_topics(self):
        o = {("ptz", "move_topic"): "{base}/ptz_move/set", ("ptz", "payload_up"): "up", ("ptz", "payload_stop"): "stop"}
        self.assertEqual(self.run_moves(o), [("openlsc/cam/ptz_move/set", "up"), ("openlsc/cam/ptz_move/set", "stop")])


class MqttClientTests(unittest.TestCase):
    def setUp(self):
        self.broker = FakeBroker()

    def tearDown(self):
        self.broker.close()

    def test_keepalive_and_reconnect(self):
        c = mqtt_lite.MqttClient("127.0.0.1", self.broker.port, "u", "p", "cid", keepalive=5)
        c.start()
        try:
            deadline = time.monotonic() + 5
            while self.broker.pings == 0 and time.monotonic() < deadline:
                time.sleep(0.1)
            self.assertGreaterEqual(self.broker.pings, 1)
            self.broker.drop_clients()
            time.sleep(0.2)
            c.publish("a/b", "x")
            self.assertEqual(self.broker.wait_publishes(1)[0][:2], ("a/b", "x"))
            self.assertGreaterEqual(len(self.broker.connects), 2)
            self.assertNotIn("p", repr(c).replace("(", " ").split())
        finally:
            c.close()

    def test_remaining_length(self):
        for n, enc in ((0, b"\x00"), (127, b"\x7f"), (128, b"\x80\x01"), (16383, b"\xff\x7f"), (2097152, b"\x80\x80\x80\x01")):
            self.assertEqual(mqtt_lite.encode_remaining_length(n), enc)


class DiscoveryTests(GatewayTestBase):
    def probe(self, types="dn:NetworkVideoTransmitter"):
        mid = "urn:uuid:%s" % uuid.uuid4()
        msg = ('<?xml version="1.0"?><s:Envelope xmlns:s="%s" xmlns:a="%s" xmlns:d="%s" xmlns:dn="%s">'
               "<s:Header><a:MessageID>%s</a:MessageID><a:To>urn:schemas-xmlsoap-org:ws:2005:04:discovery</a:To>"
               "<a:Action>http://schemas.xmlsoap.org/ws/2005/04/discovery/Probe</a:Action></s:Header>"
               "<s:Body><d:Probe><d:Types>%s</d:Types></d:Probe></s:Body></s:Envelope>"
               % (gw.NS_SOAP12, NS["wsa"], NS["wsd"], "http://www.onvif.org/ver10/network/wsdl", mid, types))
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.settimeout(1)
        try:
            s.sendto(msg.encode(), ("127.0.0.1", self.gw.discovery.port))
            try:
                return mid, ET.fromstring(s.recv(65535))
            except socket.timeout:
                return mid, None
        finally:
            s.close()

    def test_hello_sent_at_start(self):
        root = ET.fromstring(self.hello_sock.recv(65535))
        self.assertIsNotNone(root.find(".//wsd:Hello", NS))
        self.assertIn("/onvif/device_service", root.findtext(".//wsd:XAddrs", namespaces=NS))

    def test_probe_match(self):
        mid, root = self.probe()
        self.assertIsNotNone(root)
        self.assertEqual(root.findtext("s:Header/wsa:RelatesTo", namespaces=NS), mid)
        m = root.find("s:Body/wsd:ProbeMatches/wsd:ProbeMatch", NS)
        self.assertEqual(m.findtext("wsd:XAddrs", namespaces=NS),
                         "http://127.0.0.1:%d/onvif/device_service" % self.gw.http_port)
        self.assertEqual(m.findtext("wsa:EndpointReference/wsa:Address", namespaces=NS), "urn:uuid:" + self.gw.uuid)
        self.assertIn("onvif://www.onvif.org/Profile/S", m.findtext("wsd:Scopes", namespaces=NS))

    def test_probe_other_type_ignored(self):
        _, root = self.probe("dn:SomethingElse")
        self.assertIsNone(root)


class AuthTests(GatewayTestBase):
    auth = ("admin", "s3cret")

    def test_pre_auth_allowed(self):
        self.ok("<tds:GetSystemDateAndTime/>")

    def test_missing_or_wrong_token_rejected(self):
        status, root = self.call("<tds:GetDeviceInformation/>")
        self.assertEqual(status, 400)
        self.assertIn("ter:NotAuthorized", self.fault_subcodes(root))
        status, root = self.call("<tds:GetDeviceInformation/>", username_token("admin", "wrong"))
        self.assertIn("ter:NotAuthorized", self.fault_subcodes(root))

    def test_digest_and_text(self):
        self.ok("<tds:GetDeviceInformation/>", username_token("admin", "s3cret"))
        self.ok("<tds:GetDeviceInformation/>", username_token("admin", "s3cret", digest=False))

    def test_digest_replay_and_stale(self):
        nonce = os.urandom(16)
        created = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
        hdr = username_token("admin", "s3cret", nonce=nonce, created=created)
        self.ok("<tds:GetDeviceInformation/>", hdr)
        status, _ = self.call("<tds:GetDeviceInformation/>", hdr)
        self.assertEqual(status, 400)
        old = (datetime.datetime.now(datetime.timezone.utc) - datetime.timedelta(hours=2)).strftime("%Y-%m-%dT%H:%M:%SZ")
        status, _ = self.call("<tds:GetDeviceInformation/>", username_token("admin", "s3cret", created=old))
        self.assertEqual(status, 400)

    def test_known_digest_vector(self):
        # nonce/created/password -> digest computed independently: base64(sha1(nonce + created + password))
        nonce = base64.b64encode(b"0123456789abcdef").decode()
        d = gw.UsernameTokenAuth.digest(nonce, "2026-01-01T00:00:00Z", "s3cret")
        expect = base64.b64encode(hashlib.sha1(b"0123456789abcdef2026-01-01T00:00:00Zs3cret").digest()).decode()
        self.assertEqual(d, expect)


class ConfigTests(unittest.TestCase):
    def test_example_config_loads_and_hides_secrets(self):
        here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
        cp = gw.load_config(os.path.join(here, "gateway.example.ini"))
        s = gw.ptz_settings(cp)
        self.assertTrue(s["topic_up"].endswith("/ptz_up/set"))
        self.assertEqual(s["payload_up"], "PRESS")
        self.assertNotIn("{base}", s["topic_stop"])
        cp.set("mqtt", "password", "hunter2")
        self.assertNotIn("hunter2", gw.redacted(cp))

    def test_duration(self):
        self.assertEqual(gw.parse_duration("PT5S"), 5)
        self.assertEqual(gw.parse_duration("PT1M0.5S"), 60.5)
        self.assertIsNone(gw.parse_duration(""))
        self.assertIsNone(gw.parse_duration("PT"))


if __name__ == "__main__":
    unittest.main()
