#!/usr/bin/env python3
"""
01installdoom.py — build phdoom + helpers and install everything on the phone.

Builds (all in podman, nothing installed on the host):
  * phdoom          — DOOM (doomgeneric/Chocolate Doom + phone backend) via
                      the armv5-build image (see helpers/Containerfile.armv5)
  * phsndd, phsnd2  — audio sink daemons (same image)
  * Go tools        — phwrite/phtelnet/phshot/phkeys via the golang image
                      (skip with --prebuilt-go; binaries ship in helpers/bin)

Then serves them over HTTP and pushes to the phone's /tmp (md5-verified,
.new + mv so running binaries are never overwritten in place).

Usage: python3 01installdoom.py [--skip-build] [--prebuilt-go]
"""

import argparse
import os
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import helpers.phone as ph  # noqa: E402
import helpers.device as dv  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
DOOM_SRC = os.path.join(HERE, "doom", "doomgeneric", "doomgeneric")
SYSROOT8845 = os.path.join(HERE, "sysroot8845")
GOTOOLS = os.path.join(HERE, "helpers", "gotools")
PREBUILT = os.path.join(HERE, "helpers", "bin")
STAGE = os.path.join(HERE, "stage")


def run(cmd, **kw):
    print("  $ " + " ".join(cmd))
    r = subprocess.run(cmd, **kw)
    ph.ensure(r.returncode == 0, "command failed: " + " ".join(cmd))


def _rm_stale_phdoom():
    # Both device Makefiles link to the same phdoom path; without removing a
    # binary built by the other Makefile, make sees a fresh target and skips
    # the relink — pushing the wrong device's build.
    try:
        os.remove(os.path.join(DOOM_SRC, "phdoom"))
    except FileNotFoundError:
        pass


def build_phdoom():
    ph.banner("Building phdoom (podman armv5-build)")
    _rm_stale_phdoom()
    run(["podman", "run", "--rm", "-v", DOOM_SRC + ":/src:z", "-w", "/src",
         "localhost/armv5-build", "make", "-f", "Makefile.phone"])
    shutil.copy(os.path.join(DOOM_SRC, "phdoom"), STAGE)


def build_c_helpers():
    ph.banner("Building phsndd / phsnd2 (podman armv5-build)")
    for src in ("phsndd.c", "phsnd2.c"):
        out = src[:-2]
        run(["podman", "run", "--rm", "-v", os.path.join(HERE, "helpers") + ":/src:z",
             "-w", "/src", "localhost/armv5-build",
             "arm-linux-gnueabi-gcc", "-O2", "-static", "-o", out, src])
        shutil.copy(os.path.join(HERE, "helpers", out), STAGE)

def build_go_tools():
    ph.banner("Building Go tools (podman golang)")
    run(["podman", "run", "--rm", "-v", GOTOOLS + ":/src:z", "-w", "/src",
         "-e", "GOOS=linux", "-e", "GOARCH=arm", "-e", "GOARM=5", "-e", "CGO_ENABLED=0",
         "golang", "sh", "-c",
         "mkdir -p bin && for t in phwrite phtelnet phshot phkeys; do "
         "go build -trimpath -ldflags '-s -w' -o bin/$t ./$t; done"])
    for t in ("phwrite", "phtelnet", "phshot", "phkeys"):
        shutil.copy(os.path.join(GOTOOLS, "bin", t), STAGE)


def copy_prebuilt():
    ph.banner("Using prebuilt ARM binaries")
    for f in os.listdir(PREBUILT):
        shutil.copy(os.path.join(PREBUILT, f), STAGE)


def build_phdoom8845(stage):
    ph.banner("Building phdoom (podman armv7-build + device sysroot)")
    ph.ensure(os.path.isdir(SYSROOT8845),
              "sysroot8845/ missing — run helpers/mk_sysroot8845.sh first")
    _rm_stale_phdoom()
    run(["podman", "run", "--rm", "-v", DOOM_SRC + ":/src:z",
         "-v", SYSROOT8845 + ":/sysroot:z", "-w", "/src",
         "localhost/armv7-build", "make", "-f", "Makefile.phone8845"])
    shutil.copy(os.path.join(DOOM_SRC, "phdoom"), stage)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--target", default=None, help="phone IP (default: $PHONE_IP)")
    ap.add_argument("--lhost", default=None,
                    help="host IP reachable from the phone (default: $PHONE_LHOST)")
    ap.add_argument("--device", choices=["auto", "7841", "8845"], default=None,
                    help="phone model (default: $PHONE_DEVICE or autodetect)")
    ap.add_argument("--skip-build", action="store_true",
                    help="skip all builds, push prebuilt helpers/bin binaries")
    ap.add_argument("--prebuilt-go", action="store_true",
                    help="use shipped Go binaries instead of building them")
    a = ap.parse_args()

    if a.target:
        ph.TARGET = a.target
    if a.lhost:
        ph.LHOST = a.lhost
    ph.ensure(ph.TARGET, "no phone IP: --target or export PHONE_IP")
    ph.ensure(ph.LHOST, "no host IP: --lhost or export PHONE_LHOST")
    ph.ensure(ph.alive(), "backdoor not alive — run 00exploit.py first")
    prof = dv.resolve(a.device, ph.TARGET)
    stage = os.path.join(STAGE, "8845" if prof["arch"] == "armv7" else "7841")
    os.makedirs(stage, exist_ok=True)

    if prof["arch"] == "armv7":
        # CP-8845: armv7 build against the device sysroot; no audio daemons,
        # no Go tools, no pulse.sh (DispmanX overlay coexists with the UI).
        if not a.skip_build:
            build_phdoom8845(stage)
        else:
            shutil.copy(os.path.join(DOOM_SRC, "phdoom"), stage)
        shutil.copy(os.path.join(HERE, "doom", "doom1.wad"), stage)
        ph.banner("Pushing to phone (md5-verified)")
        ok = ph.push(os.path.join(stage, "phdoom"), "/tmp/phdoom", stage)
        ok &= ph.push_big(os.path.join(stage, "doom1.wad"), "/tmp/doom1.wad", stage)
        mus_dir = os.path.join(HERE, "doom", "music")
        if os.path.isdir(mus_dir):
            ph.pcmd("mkdir -p /tmp/music")
            for fn in sorted(os.listdir(mus_dir)):
                if fn.endswith((".mus", ".adp")):
                    ok &= ph.push_big(os.path.join(mus_dir, fn), "/tmp/music/" + fn, mus_dir)
        ph.banner("Done")
        print("Next: python3 02rundoom.py --device 8845")
        return

    os.makedirs(STAGE, exist_ok=True)
    if a.skip_build:
        copy_prebuilt()
    else:
        build_phdoom()
        build_c_helpers()
        if a.prebuilt_go:
            copy_prebuilt()
        else:
            build_go_tools()

    # doom1.wad (shareware, freely redistributable) + phone-side scripts
    shutil.copy(os.path.join(HERE, "doom", "doom1.wad"), STAGE)
    shutil.copy(os.path.join(HERE, "helpers", "pulse.sh"), STAGE)

    ph.banner("Pushing to phone (md5-verified)")
    pushes = [
        ("phdoom", "/tmp/phdoom"),
        ("doom1.wad", "/tmp/doom1.wad"),
        ("phsndd", "/tmp/phsndd"),
        ("phwrite", "/tmp/phwrite"),
        ("pulse.sh", "/tmp/pulse.sh"),
    ]
    if os.path.exists(os.path.join(STAGE, "phsnd2")):
        pushes.append(("phsnd2", "/tmp/phsnd2"))
    ok = True
    for name, remote in pushes:
        local = os.path.join(STAGE, name)
        if not os.path.exists(local):
            print("  %-14s SKIP (not built)" % name)
            continue
        ok &= ph.push(local, remote, STAGE)
    mus_dir = os.path.join(HERE, "doom", "music")
    mus16_dir = os.path.join(HERE, "doom", "music16")
    if os.path.isdir(mus_dir) and os.path.isdir(mus16_dir):
        ph.pcmd("mkdir -p /tmp/music")
        for fn in sorted(os.listdir(mus_dir)):
            if fn.endswith(".mus"):
                ok &= ph.push(os.path.join(mus_dir, fn), "/tmp/music/" + fn, mus_dir)
        for fn in sorted(os.listdir(mus16_dir)):
            if fn.endswith(".adp"):
                ok &= ph.push(os.path.join(mus16_dir, fn), "/tmp/music/" + fn, mus16_dir)
    ph.ensure(ok, "some pushes failed — re-run")

    ph.banner("Done")
    print("Next: python3 02rundoom.py")


if __name__ == "__main__":
    main()
