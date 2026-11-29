#!/usr/bin/env python3
"""
uploadd.py — tiny PUT receiver so the phone can push files TO the host.

The CGI readback channel truncates around ~100 KB; for bigger pulls have the
phone curl -T the file here instead:

    host:  PHONE_LHOST=<host-ip> python3 helpers/uploadd.py   # binds <host-ip>:8881
    phone: curl -T /tmp/cap.raw http://<host-ip>:8881/cap.raw

Files land in --dir (default ./phonepull).
"""

import argparse
import http.server
import os


class Handler(http.server.BaseHTTPRequestHandler):
    dir = "phonepull"

    def do_PUT(self):
        n = int(self.headers.get("Content-Length", 0))
        data = self.rfile.read(n)
        name = os.path.basename(self.path.strip("/")) or "upload.bin"
        with open(os.path.join(self.dir, name), "wb") as f:
            f.write(data)
        print("[+] %s (%d bytes)" % (name, len(data)))
        self.send_response(200)
        self.end_headers()

    def log_message(self, *a):
        pass


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bind", default=os.environ.get("PHONE_LHOST"),
                    help="host IP to bind (default: $PHONE_LHOST)")
    ap.add_argument("--port", type=int, default=8881)
    ap.add_argument("--dir", default="phonepull")
    a = ap.parse_args()
    if not a.bind:
        raise SystemExit("[!] no host IP: --bind or export PHONE_LHOST")
    os.makedirs(a.dir, exist_ok=True)
    Handler.dir = a.dir
    print("[*] uploadd on http://%s:%d -> %s/" % (a.bind, a.port, a.dir))
    http.server.HTTPServer((a.bind, a.port), Handler).serve_forever()


if __name__ == "__main__":
    main()
