#!/usr/bin/env python3
"""netboot-serve.py DIR [PORT] [ADDRESS]: the HTTP side of a network boot
(docs/netboot.md). Serves DIR (the netboot directory: GRUB loads the
kernel and initrd from it with root=(http,...); the live system fetches
rainyday.run's script from it) and keeps what is POSTed to /report/NAME as
DIR/reports/NAME-YYYYmmdd-HHMMSS.txt (NAME: letters, digits, - _ . :),
one line on stdout for each. PORT default 8069, ADDRESS default all."""
import datetime
import functools
import http.server
import os
import re
import sys


class Handler(http.server.SimpleHTTPRequestHandler):
    def do_POST(self):
        m = re.fullmatch(r"/report/([A-Za-z0-9_.:-]{1,64})", self.path)
        n = int(self.headers.get("Content-Length") or 0)
        if not m or n < 0 or n > 16 << 20:
            self.send_error(404 if not m else 413)
            return
        body = self.rfile.read(n)
        reports = os.path.join(self.directory, "reports")
        os.makedirs(reports, exist_ok=True)
        stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
        path = os.path.join(reports, "%s-%s.txt" % (m.group(1).replace(":", "-"), stamp))
        with open(path, "wb") as f:
            f.write(body)
        print("report %s from %s: %d bytes, %s" % (m.group(1), self.client_address[0], len(body), path), flush=True)
        self.send_response(200)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def log_message(self, fmt, *args):
        if self.command != "POST":
            print("%s %s" % (self.client_address[0], fmt % args), flush=True)


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    d = os.path.abspath(sys.argv[1])
    port = int(sys.argv[2]) if len(sys.argv) > 2 else 8069
    addr = sys.argv[3] if len(sys.argv) > 3 else ""
    srv = http.server.ThreadingHTTPServer((addr, port), functools.partial(Handler, directory=d))
    print("serving %s on %s:%d" % (d, addr or "*", port), flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
