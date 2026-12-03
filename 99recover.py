#!/usr/bin/env python3
"""
99recover.py — stop the DOOM session and restore the phone to normal.

Kills phdoom, the pulse-freeze loop (wakes mphone), and the phsndd
supervisor. With --full also restarts the media server and mphone via their
init scripts (use this if audio stayed wedged after a bad session).

NEVER kill restart_mgr, and never leave mphone dead — the watchdog reboots
the phone within ~60 s. This script only ever SIGCONTs mphone. phdoom blocks
SIGTERM (DispmanX client lib), so every kill escalates to SIGKILL.

Usage: python3 99recover.py [--full]
"""

import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import helpers.phone as ph  # noqa: E402
import helpers.device as dv  # noqa: E402

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--target", default=None, help="phone IP (default: $PHONE_IP)")
    ap.add_argument("--device", choices=["auto", "7841", "8845"], default=None,
                    help="phone model (default: $PHONE_DEVICE or autodetect)")
    ap.add_argument("--full", action="store_true",
                    help="also restart ms + mphone via /etc/init.d (takes ~30 s)")
    a = ap.parse_args()

    if a.target:
        ph.TARGET = a.target
    ph.ensure(ph.TARGET, "no phone IP: --target or export PHONE_IP")
    ph.ensure(ph.alive(), "backdoor not alive")
    prof = dv.resolve(a.device, ph.TARGET)

    if prof["audio"] == "none":
        # CP-8845: phdoom is a DispmanX overlay — killing it restores the UI.
        # Nothing else was ever paused or restarted.
        ph.banner("Stopping DOOM session")
        print(ph.pcmd(
            "kill $(pidof phdoom) 2>/dev/null; sleep 1; "
            "kill -9 $(pidof phdoom) 2>/dev/null; sleep 1; "
            "echo stopped: phdoom=$(pidof phdoom)").strip())
        print("\nPhone UI should be back. To play again: 02rundoom.py")
        return

    ph.banner("Stopping DOOM session")
    print(ph.pcmd(
        "kill $(pidof phdoom) 2>/dev/null; "
        "kill -9 $(pidof phdoom) 2>/dev/null; "
        "kill $(ps | grep '[p]ulse.sh' | awk '{print $1}') 2>/dev/null; "
        "kill $(ps | grep 'while true' | grep phsndd | awk '{print $1}') 2>/dev/null; "
        "kill $(pidof phsndd) 2>/dev/null; "
        "kill -CONT $(pidof mphone) 2>/dev/null; "
        "sleep 1; echo stopped: phdoom=$(pidof phdoom) phsndd=$(pidof phsndd); "
        "mphone=$(grep ^State /proc/$(pidof mphone)/status | awk '{print $2}')"
    ).strip())

    if a.full:
        ph.banner("Full media/UI restart (~30 s)")
        print(ph.pcmd("/etc/init.d/ms.sh restart; sleep 2; /etc/init.d/mphone.sh restart; "
                      "sleep 20; echo ms=$(pidof ms) mphone=$(pidof mphone)", timeout=60).strip())

    print("\nPhone UI should be back. Panel flicker gone. To play again: 02rundoom.py")


if __name__ == "__main__":
    main()
