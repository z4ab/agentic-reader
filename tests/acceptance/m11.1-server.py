#!/usr/bin/env python3
"""Local HTTP server for the M11.1 acceptance run.

usage: m11.1-server.py <port> <pdf> <log>

Serves <pdf> at /notes.pdf and /sample.pdf and /loose.pdf, a web page at
/page.html, a non-PDF at /slides.pptx, and at /slow.pdf half of <pdf> before
hanging, so the download stays running until it is cancelled. /private.pdf asks
for a login. Every request path is appended to <log>. Anything else is a 404.
"""
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

port, pdf_path, log_path = int(sys.argv[1]), sys.argv[2], sys.argv[3]
with open(pdf_path, "rb") as f:
    PDF = f.read()
PAGE = b"<!DOCTYPE html><html><body>Sign in to view this file</body></html>"
SLIDES = b"PK\x03\x04 pretend slides"


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        with open(log_path, "a") as log:
            log.write(self.path + "\n")
        if self.path in ("/notes.pdf", "/sample.pdf", "/loose.pdf"):
            self.reply(200, "application/pdf", PDF)
        elif self.path == "/page.html":
            self.reply(200, "text/html", PAGE)
        elif self.path == "/slides.pptx":
            self.reply(200, "application/octet-stream", SLIDES)
        elif self.path == "/private.pdf":
            self.send_response(401)
            self.send_header("WWW-Authenticate", 'Basic realm="course"')
            self.send_header("Content-Length", "0")
            self.end_headers()
        elif self.path == "/slow.pdf":
            self.send_response(200)
            self.send_header("Content-Length", str(len(PDF)))
            self.end_headers()
            self.wfile.write(PDF[: len(PDF) // 2])
            self.wfile.flush()
            time.sleep(600)
        else:
            self.reply(404, "text/plain", b"not found")

    def reply(self, status, content_type, body):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


ThreadingHTTPServer.daemon_threads = True
ThreadingHTTPServer(("127.0.0.1", port), Handler).serve_forever()
