#!/bin/sh
# build_harness.sh — build the host-side music debug harness.
#
# Compiles the phone music stack natively (x86) with tiny engine stubs and
# renders a song to raw PCM so you can analyze the mixer bed without a phone:
#
#   ./helpers/debug/build_harness.sh
#   ./helpers/debug/musicharness doom/doom1.wad D_E1M1 /tmp/bed.raw 20
#   python3 - <<'EOF'
#   import numpy as np
#   d = np.fromfile('/tmp/bed.raw', dtype='<i2').astype(float)
#   x = d - d.mean(); ac = np.correlate(x[:16000], x[:16000], 'full')[15999:]
#   print("buzz metric (autocorr @ lag 32):", round(ac[32]/ac[0], 3))
#   EOF
# A buzz metric near 1.0 means a constant artifact tone (see docs/DOOM.md
# §7.5); real music sits well below that (~0.1-0.7 depending on the segment).
set -e
cd "$(dirname "$0")/../.."
SRC=doom/doomgeneric/doomgeneric
OUT=helpers/debug
mkdir -p $OUT/obj
for f in $OUT/musicharness.c $SRC/i_oplmusic.c $SRC/midifile.c $SRC/mus2mid.c \
         $SRC/memio.c $SRC/opl_shim.c; do
    gcc -O1 -DNORMALUNIX -DLINUX -I$SRC -fno-strict-aliasing -c "$f" \
        -o "$OUT/obj/$(basename ${f%.*}).o"
done
g++ -O1 -DNORMALUNIX -DLINUX -I$SRC -c $SRC/dbopl.cpp -o $OUT/obj/dbopl.o
g++ -O1 -DNORMALUNIX -DLINUX -I$SRC -c $SRC/dbopl_glue.cpp -o $OUT/obj/dbopl_glue.o
g++ -o $OUT/musicharness $OUT/obj/*.o -lpthread -lm
echo "[+] $OUT/musicharness built"
