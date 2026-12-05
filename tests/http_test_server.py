#!/usr/bin/env python3
"""Test HTTP server for openlsc_fetch_test.sh and openlsc_ota_indoor_test.sh: serves files from DIR on 127.0.0.1 and
writes the port it got to PORTFILE. Special paths:
  /redirect/NAME        302 to /NAME (relative Location)
  /redirect-abs/NAME    301 to http://127.0.0.1:PORT/NAME
  /redirect-https/NAME  301 to https://127.0.0.1/NAME
  /loop                 302 to /loop
  /short/NAME           Content-Length of NAME + 10, then NAME and close
  /nolength/NAME        NAME without a Content-Length
usage: http_test_server.py DIR PORTFILE"""
import http.server
import os
import sys

ROOT, PORTFILE = sys.argv[1], sys.argv[2]


class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.0"

    def log_message(self, *a):
        pass

    def redirect(self, code, loc):
        self.send_response(code)
        self.send_header("Location", loc)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def body(self, name):
        p = os.path.join(ROOT, os.path.basename(name))
        if not os.path.isfile(p):
            self.send_error(404)
            return None
        with open(p, "rb") as f:
            return f.read()

    def do_GET(self):
        port = self.server.server_address[1]
        path = self.path
        if path.startswith("/redirect/"):
            return self.redirect(302, "/" + path[len("/redirect/"):])
        if path.startswith("/redirect-abs/"):
            return self.redirect(301, "http://127.0.0.1:%d/%s" % (port, path[len("/redirect-abs/"):]))
        if path.startswith("/redirect-https/"):
            return self.redirect(301, "https://127.0.0.1/" + path[len("/redirect-https/"):])
        if path == "/loop":
            return self.redirect(302, "/loop")
        mode = None
        for m in ("short", "nolength"):
            if path.startswith("/%s/" % m):
                mode, path = m, path[len(m) + 1:]
        data = self.body(path)
        if data is None:
            return
        self.send_response(200)
        if mode == "short":
            self.send_header("Content-Length", str(len(data) + 10))
        elif mode != "nolength":
            self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
with open(PORTFILE + ".tmp", "w") as f:
    f.write(str(srv.server_address[1]))
os.rename(PORTFILE + ".tmp", PORTFILE)
srv.serve_forever()
