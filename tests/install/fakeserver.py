# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech. B-Line, built on Niluthon's Xenithium; Apache-2.0 (see LICENSE, NOTICE).
# A fake file server for the host tests: bound to 127.0.0.1 only, https with a throw-away self-signed certificate
# (clients trust it through SSL_CERT_FILE), honours Range, and can misbehave on purpose. Imported by
# test-prebuilt.py and test-fetch.py; it is test support, never run by the product.
import http.server
import os
import ssl
import subprocess
import threading


def make_cert(directory):
    """-> (cert, key) for 127.0.0.1, valid two days; needs the openssl command."""
    cert, key = os.path.join(directory, "cert.pem"), os.path.join(directory, "key.pem")
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", "/CN=127.0.0.1",
                    "-addext", "subjectAltName=IP:127.0.0.1", "-keyout", key, "-out", cert],
                   check=True, capture_output=True)
    return cert, key


class Server:
    """files: {"/path": bytes}. Knobs (all optional, set before or during a test):
       cut_once  {"/path": n}   the first answer for that path sends n body bytes and closes the connection
       status    {"/path": code} answer that code with no body
       redirect  {"/path": url}  answer 302 to that URL
       ignore_range  set of paths that always answer 200 with the full body
       extra     {"/path": n}   send n more bytes than Content-Length announces' body would hold (oversize body)
       log       list of (path, range header, authorization header present)"""

    def __init__(self, files, cert=None, key=None):
        self.files, self.cut_once, self.status, self.redirect = dict(files), {}, {}, {}
        self.ignore_range, self.extra, self.log = set(), {}, []
        outer = self

        class H(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *a):
                pass

            def do_GET(self):
                path = self.path.split("?")[0]
                outer.log.append((path, self.headers.get("Range"), "Authorization" in self.headers))
                if path in outer.redirect:
                    self.send_response(302)
                    self.send_header("Location", outer.redirect[path])
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                if path in outer.status:
                    self.send_response(outer.status[path])
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                if path not in outer.files:
                    self.send_response(404)
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                body, start, code = outer.files[path], 0, 200
                rng = self.headers.get("Range")
                if rng and path not in outer.ignore_range and rng.startswith("bytes="):
                    start = int(rng[6:].split("-")[0])
                    if start >= len(body):
                        self.send_response(416)
                        self.send_header("Content-Range", "bytes */%d" % len(body))
                        self.send_header("Content-Length", "0")
                        self.end_headers()
                        return
                    code = 206
                part = body[start:]
                self.send_response(code)
                if code == 206:
                    self.send_header("Content-Range", "bytes %d-%d/%d" % (start, len(body) - 1, len(body)))
                self.send_header("Content-Length", str(len(part) + outer.extra.get(path, 0)))
                self.end_headers()
                cut = outer.cut_once.pop(path, None)
                try:
                    if cut is not None:
                        self.wfile.write(part[:cut])
                        self.wfile.flush()
                        self.close_connection = True
                        return
                    self.wfile.write(part + b"x" * outer.extra.get(path, 0))
                except (BrokenPipeError, ConnectionResetError, ssl.SSLError):
                    pass

        self.httpd = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
        self.tls = bool(cert)
        if cert:
            ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            ctx.load_cert_chain(cert, key)
            self.httpd.socket = ctx.wrap_socket(self.httpd.socket, server_side=True)
        self.port = self.httpd.server_address[1]
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)

    @property
    def base(self):
        return "%s://127.0.0.1:%d" % ("https" if self.tls else "http", self.port)

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, *a):
        self.httpd.shutdown()
        self.httpd.server_close()
