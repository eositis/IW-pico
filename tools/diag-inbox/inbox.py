#!/usr/bin/env python3
"""File diagnostic reports posted by iw-pico.

Stdlib only. HTTPS, one process. The bearer token is the sibling file
`token`, the same string the firmware build embeds. It only cuts down
stray posts. This is not a driver portal and it does not apply config.
"""

import argparse
import datetime
import json
import os
import secrets
import ssl
from http.server import BaseHTTPRequestHandler, HTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
TOKEN_PATH = os.path.join(HERE, "token")


def load_token():
    with open(TOKEN_PATH, "r", encoding="utf-8") as f:
        tok = f.read().strip()
    if not tok:
        raise SystemExit("token file is empty: %s" % TOKEN_PATH)
    return tok


def one_line(value):
    text = "" if value is None else str(value)
    return "".join(ch if ch >= " " and ch != "\t" else " " for ch in text)


def bearer_ok(header, token):
    prefix = "Bearer "
    if not header or not header.startswith(prefix):
        return False
    got = header[len(prefix):]
    if len(got) != len(token):
        return False
    return secrets.compare_digest(got, token)


class Handler(BaseHTTPRequestHandler):
    token = ""
    inbox = "inbox"

    def log_message(self, fmt, *args):
        # One line, no client address noise beyond what the format carries.
        sys_stderr = __import__("sys").stderr
        sys_stderr.write("%s\n" % (fmt % args))

    def _send(self, code, obj):
        data = json.dumps(obj, separators=(",", ":")).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        self._send(404, {"error": "not found"})

    def do_POST(self):
        path = self.path.split("?", 1)[0]
        if path != "/report":
            self._send(404, {"error": "not found"})
            return
        if not bearer_ok(self.headers.get("Authorization", ""), self.token):
            self._send(401, {"error": "unauthorized"})
            return
        try:
            n = int(self.headers.get("Content-Length", "0") or "0")
        except ValueError:
            n = -1
        if n <= 0 or n > 65536:
            self._send(400, {"error": "bad length"})
            return
        body = self.rfile.read(n)
        try:
            doc = json.loads(body.decode("utf-8"))
        except (UnicodeError, json.JSONDecodeError):
            self._send(400, {"error": "bad json"})
            return
        if not isinstance(doc, dict) or doc.get("schema") != 1:
            self._send(400, {"error": "schema"})
            return
        email = doc.get("email")
        if not isinstance(email, str) or not email.strip():
            self._send(400, {"error": "email"})
            return
        now = datetime.datetime.now(datetime.timezone.utc)
        day = now.strftime("%Y-%m-%d")
        ident = now.strftime("%H%M%S") + "-" + secrets.token_hex(4)
        folder = os.path.join(self.inbox, day)
        os.makedirs(folder, exist_ok=True)
        with open(os.path.join(folder, ident + ".json"), "wb") as f:
            f.write(body)
        printer = doc.get("printer")
        model = ""
        if isinstance(printer, dict):
            model = printer.get("model") or ""
        index = os.path.join(self.inbox, "index.txt")
        with open(index, "a", encoding="utf-8") as f:
            f.write("%s\t%s\t%s\t%s\n" % (
                now.strftime("%Y-%m-%dT%H:%M:%SZ"),
                one_line(email),
                one_line(doc.get("build", "")),
                one_line(model)))
        self._send(200, {"schema": 1, "id": ident})


def main():
    ap = argparse.ArgumentParser(description="iw-pico diagnostic inbox")
    ap.add_argument("--bind", default="0.0.0.0",
                    help="address to listen on (default 0.0.0.0)")
    ap.add_argument("--port", type=int, default=443)
    ap.add_argument("--cert", required=True, help="PEM certificate chain")
    ap.add_argument("--key", required=True, help="PEM private key")
    ap.add_argument("--inbox", default=os.path.join(HERE, "inbox"),
                    help="directory for filed reports")
    args = ap.parse_args()
    Handler.token = load_token()
    Handler.inbox = args.inbox
    os.makedirs(args.inbox, exist_ok=True)
    httpd = HTTPServer((args.bind, args.port), Handler)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(args.cert, args.key)
    httpd.socket = ctx.wrap_socket(httpd.socket, server_side=True)
    print("diag-inbox https://%s:%d/report -> %s" % (
        args.bind, args.port, args.inbox))
    httpd.serve_forever()


if __name__ == "__main__":
    main()
