#!/bin/sh
# build_tools.sh — rebuild every phone-side tool with podman (no host installs).
#
#   podman build -t localhost/armv5-build -f helpers/Containerfile.armv5 .   # once
#   ./helpers/build_tools.sh
#
# Outputs land in helpers/bin/ (prebuilt copies shipped in the repo get
# overwritten). 01installdoom.py does all of this inline; this script is the
# standalone recipe.
set -e
cd "$(dirname "$0")/.."

echo "[*] C daemons (armv5-build)"
for src in phsndd phsnd2; do
    podman run --rm -v "$PWD/helpers":/src:z -w /src localhost/armv5-build \
        arm-linux-gnueabi-gcc -O2 -static -o "$src" "$src.c"
    cp "helpers/$src" helpers/bin/
done

echo "[*] Go tools (golang image, ARMv5 soft-float)"
podman run --rm -v "$PWD/helpers/gotools":/src:z -w /src \
    -e GOOS=linux -e GOARCH=arm -e GOARM=5 -e CGO_ENABLED=0 \
    golang sh -c 'mkdir -p bin && for t in phwrite phtelnet phshot phkeys; do
        go build -trimpath -ldflags "-s -w" -o bin/$t ./$t; done'
cp helpers/gotools/bin/* helpers/bin/

echo "[*] phdoom (armv5-build, Makefile.phone)"
podman run --rm -v "$PWD/doom/doomgeneric/doomgeneric":/src:z -w /src \
    localhost/armv5-build make -f Makefile.phone
cp doom/doomgeneric/doomgeneric/phdoom helpers/bin/

echo "[+] done — binaries in helpers/bin/"
