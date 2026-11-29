#!/usr/bin/env python3
"""Host-side receiver for phshot. Listens on :8888, saves each POSTed screen
capture as shot_<timestamp>.bmp in --dir (default: current dir).

Usage:  PHONE_LHOST=<host-ip> python3 phshot_recv.py [--bind IP] [--port 8888]
Then on the phone:  /tmp/phshot -host <host-ip>:8888   (POSTs /dev/fb0 here)
"""
import argparse, datetime, http.server, os, cgi


class Handler(http.server.BaseHTTPRequestHandler):
    save_dir = "."

    def do_POST(self):
        form = cgi.FieldStorage(fp=self.rfile, headers=self.headers,
                                environ={"REQUEST_METHOD": "POST",
                                         "CONTENT_TYPE": self.headers.get("Content-Type", "")})
        item = form["uploadfile"] if "uploadfile" in form else None
        if item is None or not getattr(item, "filename", ""):
            self.send_response(400); self.end_headers(); return
        ts = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
        path = os.path.join(self.save_dir, f"shot_{ts}.bmp")
        with open(path, "wb") as f:
            f.write(item.file.read())
        print(f"[+] saved {path} ({os.path.getsize(path)} bytes)", flush=True)
        self.send_response(200); self.end_headers(); self.wfile.write(b"ok\n")

    def log_message(self, *a):
        pass


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bind", default=os.environ.get("PHONE_LHOST"),
                    help="host IP to bind (default: $PHONE_LHOST)")
    ap.add_argument("--port", type=int, default=8888)
    ap.add_argument("--dir", default=".")
    args = ap.parse_args()
    if not args.bind:
        raise SystemExit("[!] no host IP: --bind or export PHONE_LHOST")
    Handler.save_dir = args.dir
    srv = http.server.HTTPServer((args.bind, args.port), Handler)
    print(f"phshot receiver on {args.bind}:{args.port}, saving to {args.dir}", flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
