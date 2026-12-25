# SPDX-License-Identifier: MIT
# Copyright (c) 2026 OpenLSC contributors
"""WS-Discovery (2005/04, as used by ONVIF) target service: answers Probe
with ProbeMatches and announces Hello/Bye. Standard library only."""

import io
import logging
import random
import socket
import struct
import threading
import uuid
import xml.etree.ElementTree as ET
from xml.sax.saxutils import escape

log = logging.getLogger("wsdiscovery")

MCAST_ADDR = "239.255.255.250"
MCAST_PORT = 3702

NS_SOAP = "http://www.w3.org/2003/05/soap-envelope"
NS_WSA = "http://schemas.xmlsoap.org/ws/2004/08/addressing"
NS_WSD = "http://schemas.xmlsoap.org/ws/2005/04/discovery"
NS_DN = "http://www.onvif.org/ver10/network/wsdl"
NS_TDS = "http://www.onvif.org/ver10/device/wsdl"

ANONYMOUS = NS_WSA + "/role/anonymous"
DISCOVERY_URN = "urn:schemas-xmlsoap-org:ws:2005:04:discovery"
OUR_TYPES = {(NS_DN, "NetworkVideoTransmitter"), (NS_TDS, "Device")}
TYPES_TEXT = "dn:NetworkVideoTransmitter tds:Device"


def _envelope(action, body, relates_to=None, to=DISCOVERY_URN, seq=None):
    hdr = [
        "<wsa:MessageID>urn:uuid:%s</wsa:MessageID>" % uuid.uuid4(),
        "<wsa:To>%s</wsa:To>" % escape(to),
        "<wsa:Action>%s/%s</wsa:Action>" % (NS_WSD, action),
    ]
    if relates_to:
        hdr.append("<wsa:RelatesTo>%s</wsa:RelatesTo>" % escape(relates_to))
    if seq:
        hdr.append('<wsd:AppSequence InstanceId="%d" MessageNumber="%d"/>' % seq)
    return (
        '<?xml version="1.0" encoding="UTF-8"?>'
        '<s:Envelope xmlns:s="%s" xmlns:wsa="%s" xmlns:wsd="%s" xmlns:dn="%s" xmlns:tds="%s">'
        "<s:Header>%s</s:Header><s:Body>%s</s:Body></s:Envelope>"
        % (NS_SOAP, NS_WSA, NS_WSD, NS_DN, NS_TDS, "".join(hdr), body)
    ).encode("utf-8")


def _local_ip_towards(addr):
    """Source address the kernel would use to reach addr (no packet is sent)."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect((addr, 9))
        return s.getsockname()[0]
    except OSError:
        return "127.0.0.1"
    finally:
        s.close()


def types_match(text, nsmap):
    """True if every QName of a wsd:Types list is one of our types.

    Prefixes are resolved with the namespace declarations of the message; an
    unknown prefix falls back to comparing the local name only.
    """
    for qn in text.split():
        prefix, _, local = qn.rpartition(":")
        ns = nsmap.get(prefix)
        if ns is not None:
            if (ns, local) not in OUR_TYPES:
                return False
        elif local not in {t[1] for t in OUR_TYPES}:
            return False
    return True


def parse_message(data):
    """Parse a datagram; return (root, {prefix: namespace}). Rejects DTDs."""
    if b"<!DOCTYPE" in data or b"<!ENTITY" in data:
        raise ValueError("DTD not allowed")
    nsmap = {}
    root = None
    for event, item in ET.iterparse(io.BytesIO(data), events=("start-ns", "end")):
        if event == "start-ns":
            nsmap.setdefault(item[0], item[1])
        else:
            root = item
    return root, nsmap


def scope_matches(requested, ours):
    """RFC 3986 prefix match on path segments (the WS-Discovery default rule)."""
    req = requested.rstrip("/")
    for s in ours:
        s2 = s.rstrip("/")
        if s2 == req or s2.startswith(req + "/"):
            return True
    return False


class DiscoveryService:
    """UDP responder. xaddrs_for(ip) returns the XAddrs string for a local IP."""

    def __init__(self, endpoint_uuid, scopes, xaddrs_for, bind="0.0.0.0", port=MCAST_PORT,
                 join_multicast=True, hello_target=(MCAST_ADDR, MCAST_PORT), interface_ip=None):
        self.endpoint = "urn:uuid:%s" % endpoint_uuid
        self.scopes = list(scopes)
        self.xaddrs_for = xaddrs_for
        self.bind = bind
        self.port = int(port)
        self.join_multicast = join_multicast
        self.hello_target = hello_target
        self.interface_ip = interface_ip
        self.instance_id = random.randint(1, 2 ** 31 - 1)
        self._msg_no = 0
        self._seen = []
        self._sock = None
        self._thread = None
        self._stop = threading.Event()

    def _seq(self):
        self._msg_no += 1
        return (self.instance_id, self._msg_no)

    def start(self):
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        if hasattr(socket, "SO_REUSEPORT"):
            try:
                s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
            except OSError:
                pass
        s.bind((self.bind, self.port))
        self.port = s.getsockname()[1]
        if self.join_multicast:
            iface = socket.inet_aton(self.interface_ip or "0.0.0.0")
            try:
                s.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP,
                             socket.inet_aton(MCAST_ADDR) + iface)
            except OSError as e:
                log.warning("cannot join %s: %s (only unicast probes will be answered)", MCAST_ADDR, e)
            s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, struct.pack("b", 1))
            if self.interface_ip:
                s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, iface)
        s.settimeout(0.5)
        self._sock = s
        self._thread = threading.Thread(target=self._loop, name="wsdiscovery", daemon=True)
        self._thread.start()
        log.info("WS-Discovery listening on %s:%d", self.bind, self.port)
        if self.hello_target:
            self.send_hello()

    def stop(self, bye=True):
        if self._sock is None:
            return
        if bye and self.hello_target:
            self._announce("Bye", with_xaddrs=False)
        self._stop.set()
        self._thread.join(timeout=2)
        self._sock.close()
        self._sock = None

    def _announce(self, action, with_xaddrs=True):
        host, port = self.hello_target
        body = "<wsa:EndpointReference><wsa:Address>%s</wsa:Address></wsa:EndpointReference>" % self.endpoint
        if with_xaddrs:
            ip = self.interface_ip or _local_ip_towards(host)
            body += ("<wsd:Types>%s</wsd:Types><wsd:Scopes>%s</wsd:Scopes><wsd:XAddrs>%s</wsd:XAddrs>"
                     % (TYPES_TEXT, escape(" ".join(self.scopes)), escape(self.xaddrs_for(ip))))
        body += "<wsd:MetadataVersion>1</wsd:MetadataVersion>"
        msg = _envelope(action, "<wsd:%s>%s</wsd:%s>" % (action, body, action), seq=self._seq())
        try:
            self._sock.sendto(msg, (host, port))
        except OSError as e:
            log.warning("cannot send %s: %s", action, e)

    def send_hello(self):
        self._announce("Hello")

    def build_probe_match(self, relates_to, local_ip):
        body = (
            "<wsd:ProbeMatches><wsd:ProbeMatch>"
            "<wsa:EndpointReference><wsa:Address>%s</wsa:Address></wsa:EndpointReference>"
            "<wsd:Types>%s</wsd:Types><wsd:Scopes>%s</wsd:Scopes><wsd:XAddrs>%s</wsd:XAddrs>"
            "<wsd:MetadataVersion>1</wsd:MetadataVersion>"
            "</wsd:ProbeMatch></wsd:ProbeMatches>"
            % (self.endpoint, TYPES_TEXT, escape(" ".join(self.scopes)), escape(self.xaddrs_for(local_ip)))
        )
        return _envelope("ProbeMatches", body, relates_to=relates_to, to=ANONYMOUS, seq=self._seq())

    def handle(self, data, addr):
        """Return the reply bytes for a datagram, or None."""
        try:
            root, nsmap = parse_message(data)
        except (ET.ParseError, ValueError):
            return None
        probe = root.find("{%s}Body/{%s}Probe" % (NS_SOAP, NS_WSD))
        if probe is None:
            return None
        msg_id = root.findtext("{%s}Header/{%s}MessageID" % (NS_SOAP, NS_WSA), "").strip()
        if msg_id:
            if msg_id in self._seen:
                return None
            self._seen = (self._seen + [msg_id])[-64:]
        types = probe.findtext("{%s}Types" % NS_WSD, "").strip()
        if types and not types_match(types, nsmap):
            return None
        scopes_el = probe.find("{%s}Scopes" % NS_WSD)
        if scopes_el is not None and (scopes_el.text or "").strip():
            for req in scopes_el.text.split():
                if not scope_matches(req, self.scopes):
                    return None
        return self.build_probe_match(msg_id or None, self.interface_ip or _local_ip_towards(addr[0]))

    def _loop(self):
        while not self._stop.is_set():
            try:
                data, addr = self._sock.recvfrom(65535)
            except socket.timeout:
                continue
            except OSError:
                if self._stop.is_set():
                    return
                continue
            reply = self.handle(data, addr)
            if reply:
                try:
                    self._sock.sendto(reply, addr)
                    log.debug("ProbeMatch sent to %s:%d", addr[0], addr[1])
                except OSError as e:
                    log.warning("cannot answer probe from %s: %s", addr[0], e)
