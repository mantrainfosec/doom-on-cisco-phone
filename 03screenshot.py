#!/usr/bin/env python3
"""
03screenshot.py — grab what the phone's panel currently shows.

Dumps the panel framebuffer (phys 0x461a0000, 264x162x u16, grey in low byte,
0x00=white, origin bottom-right) via phwrite + base64 readback through the
CGI, and writes a PNG (or PGM if PIL is missing).

Usage: python3 03screenshot.py [out.png]
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import helpers.phone as ph  # noqa: E402

PHYS, SIZE, W, H = "461a0000", 85536, 264, 162


def main():
    import argparse
    ap = argparse.ArgumentParser()
    ap.add_argument("out", nargs="?", default="panel.png")
    ap.add_argument("--target", default=None, help="phone IP (default: $PHONE_IP)")
    a = ap.parse_args()
    out = a.out
    if a.target:
        ph.TARGET = a.target
    ph.ensure(ph.TARGET, "no phone IP: --target or export PHONE_IP")
    ph.ensure(ph.alive(), "backdoor not alive — run 00exploit.py first")
    raw = b""
    for attempt in range(3):
        ph.pcmd("/tmp/phwrite -dumpphys %s,%d >/dev/null 2>&1" % (PHYS, SIZE))
        raw = ph.pull_b64("/tmp/phys.raw")
        if len(raw) >= SIZE:
            break
    ph.ensure(len(raw) >= SIZE, "readback too small (%d B) — retry or check phwrite" % len(raw))

    # grey = low byte, row 0 is the BOTTOM of the panel -> flip vertically
    grey = bytes(raw[row * (W * 2) + x * 2] for row in range(H - 1, -1, -1) for x in range(W))
    try:
        from PIL import Image
        Image.frombytes("L", (W, H), grey).save(out)
        print("[+] wrote", out)
    except ImportError:
        pgm = out.rsplit(".", 1)[0] + ".pgm"
        with open(pgm, "wb") as f:
            f.write(b"P5\n%d %d\n255\n" % (W, H))
            f.write(grey)
        print("[+] wrote", pgm, "(PIL missing — PGM fallback)")


if __name__ == "__main__":
    main()
