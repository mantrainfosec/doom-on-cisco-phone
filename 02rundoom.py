#!/usr/bin/env python3
"""
02rundoom.py — start the audio sink, freeze mphone's repaint, light the panel,
launch DOOM, and report status.

What it does on the phone (all idempotent):
  1. backlight on            (phwrite -bl 1; phdoom re-asserts it every 10 s)
  2. phsndd supervisor       (streams /tmp/doommix.fifo -> ms ExtPlay sink,
                              auto-restarts; phdoom survives its restarts)
  3. pulse-freeze mphone     (helpers/pulse.sh: keeps mphone SIGSTOP'd so it
                              can't repaint over DOOM, waking it briefly on an
                              interval so restart_mgr's liveness monitor does
                              NOT restart it — a plain permanent SIGSTOP gets
                              mphone restarted in ~2 min, which steals /dev/fb0)
  4. phdoom -sound           (20 fps, dial-pad controls)

Usage: python3 02rundoom.py [--fps 20] [--maxframes N] [--no-sound]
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
    ap.add_argument("--fps", type=int, default=20)
    ap.add_argument("--maxframes", type=int, default=36000,
                    help="auto-exit after N frames (default 30 min @ 20 fps)")
    ap.add_argument("--no-sound", action="store_true")
    a = ap.parse_args()

    if a.target:
        ph.TARGET = a.target
    ph.ensure(ph.TARGET, "no phone IP: --target or export PHONE_IP")
    ph.ensure(ph.alive(), "backdoor not alive — run 00exploit.py first")
    prof = dv.resolve(a.device, ph.TARGET)

    if prof["audio"] == "none":
        # CP-8845: DispmanX overlay above the Java UI — no freeze, no audio
        # daemon (sound deferred; see docs/CP8845.md). Just light the panel
        # and launch.
        ph.banner("Backlight")
        print(ph.pcmd("echo 200 > /sys/class/backlight/pwm-backlight/brightness; "
                      "cat /sys/class/backlight/pwm-backlight/brightness").strip())
        ph.banner("Starting phdoom")
        ph.pcmd("kill $(pidof phdoom) 2>/dev/null; kill -9 $(pidof phdoom) 2>/dev/null; sleep 1")
        ph.pcmd(
            "( /tmp/phdoom -iwad /tmp/doom1.wad -fps %d -maxframes %d >/tmp/play.log 2>&1 & )"
            % (a.fps, a.maxframes))
        time.sleep(6)
        pid = ph.pcmd("pidof phdoom").strip()
        ph.ensure(pid, "phdoom died — /tmp/play.log:\n" + ph.pcmd("tail -20 /tmp/play.log"))
        print("  phdoom pid:", pid)
        print("\n--- /tmp/play.log ---")
        print(ph.pcmd("tail -6 /tmp/play.log").strip())
        print("\nControls (dial pad): 2 fwd | 5 back | 4/6 turn | 1/3/7/9 strafe | "
              "* fire | Select use/enter | 0 run | Menu/Back = Esc")
        print("Stop: python3 99recover.py")
        return

    ph.banner("Backlight")
    print(ph.pcmd("/tmp/phwrite -bl 1").strip() or "  on (ioctl 0x4004460B)")

    ph.banner("Audio sink (phsndd + supervisor)")
    out = ph.pcmd(
        "pidof phsndd >/dev/null && echo RUNNING || "
        "( sh -c 'while true; do /tmp/phsndd >>/tmp/phsndd.log 2>&1; sleep 1; "
        "done' </dev/null >/dev/null 2>&1 & ) ; sleep 1; pidof phsndd"
    )
    print("  phsndd pid:", out.strip())

    ph.banner("mphone pulse-freeze")
    out = ph.pcmd(
        "ps | grep '[p]ulse.sh' >/dev/null && echo RUNNING || "
        "( sh /tmp/pulse.sh >/tmp/pulse.log 2>&1 & ) ; sleep 1; ps | grep '[p]ulse.sh' | head -1"
    )
    print("  pulse.sh:", out.strip() or "started")

    ph.banner("Starting phdoom")
    ph.pcmd("kill $(pidof phdoom) 2>/dev/null; kill -9 $(pidof phdoom) 2>/dev/null; sleep 1")
    sound = "" if a.no_sound else "-sound "
    ph.pcmd(
        "( /tmp/phdoom -iwad /tmp/doom1.wad -fps %d -maxframes %d %s>/tmp/play.log 2>&1 & )"
        % (a.fps, a.maxframes, sound)
    )
    time.sleep(6)
    pid = ph.pcmd("pidof phdoom").strip()
    ph.ensure(pid, "phdoom died — /tmp/play.log:\n" + ph.pcmd("tail -20 /tmp/play.log"))
    print("  phdoom pid:", pid)
    print("\n--- /tmp/play.log ---")
    print(ph.pcmd("tail -6 /tmp/play.log").strip())
    print("\nControls (dial pad): 2 fwd | 5 back | 4/6 turn | 1/3/7/9 strafe | "
          "* fire | # use/enter | 0 run | Settings/menu = Esc")
    print("Volume keys adjust master gain. Stop: python3 99recover.py")


if __name__ == "__main__":
    main()
