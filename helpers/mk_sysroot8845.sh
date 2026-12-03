#!/bin/sh
# mk_sysroot8845.sh — build the link sysroot for CP-8845 binaries from the
# binwalk-extracted rootfs squashfs.
#
#   ./helpers/mk_sysroot8845.sh /path/to/_rootfs8845_*.sbn.extracted/squashfs-root [out]
#
# The sysroot only needs the runtime libs (libc 2.13, libm, libdispmanx,
# libvchiq, libvcos, ...); headers come from the cross container and start
# code is our own start8845.S, so no crt objects are copied.
# Default out: ./sysroot8845 (gitignored).
set -e
SRC=${1:?usage: mk_sysroot8845.sh <squashfs-root> [out]}
OUT=${2:-$(dirname "$0")/../sysroot8845}
[ -f "$SRC/lib/libc.so.6" ] || { echo "not a squashfs-root (no lib/libc.so.6): $SRC"; exit 1; }
mkdir -p "$OUT/usr"
cp -a "$SRC/lib" "$OUT/lib"
cp -a "$SRC/usr/lib" "$OUT/usr/lib"
echo "[+] sysroot ready: $OUT ($(du -sh "$OUT" | cut -f1))"
