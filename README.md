# DOOM on Cisco IP Phones (CP-7841 & CP-8845)

DOOM (shareware 1.9) running natively on two Cisco IP phones:

* **CP-7841** (MPP firmware) — ARM926EJ-S, 264×160 4-level grey LCD, dial-pad
  controls, OPL music + digitized SFX through the phone's media server.
* **CP-8845** (SIP firmware 11.7.1.17) — dual-Cortex-A9 BCM11140, 800×480
  color LCD via VideoCore IV DispmanX (overlay above the live Java UI, no
  freeze needed), dial-pad + nav-pad controls with exclusive key grab,
  digitized SFX + OPL music through the speakerphone (aux-speaker1 ALSA).

This repo packages the whole pipeline: unauthenticated root exploit →
cross-compiled game + tools → one-command run, plus the hard-won device
quirks encoded in every script.

Full technical writeups of *how it works* live in [`docs/DOOM.md`](docs/DOOM.md)
(7841 rendering, sound pipeline, music debugging) and [`docs/CP8845.md`](docs/CP8845.md)
(8845 recon + DispmanX bring-up); [`docs/FINDINGS.md`](docs/FINDINGS.md) covers
datasheet vs. reality. This README covers *how to reproduce it*.

## Disclosure & scope

This repo deliberately builds on two **publicly disclosed, patched**
vulnerabilities:

* **CVE-2023-20078** (7841 path) — unauthenticated root command injection in
  PRT file generation of Cisco 6800/7800/8800 MPP phones (CVSS 9.8, Cisco bug
  ID CSCwc78400). See the
  [IBM X-Force technical analysis](https://www.ibm.com/think/x-force/cve-2023-20078-technical-analysis)
  and advisory [cisco-sa-ip-phone-cmd-inj-KMFynVcP](https://www.cisco.com/c/en/us/support/docs/csa/cisco-sa-ip-phone-cmd-inj-KMFynVcP.html);
  fixed in Multiplatform Firmware 11.3(7)SR1. Targets **11.3(1)MPP**.
* **CVE-2021-1379** (8845 path) — CDP Port ID TLV stack overflow in
  cdpRcvParse of 68xx/78xx/88xx (advisory cisco-sa-ipphone-rce-dos-U2PsSkz3).
  The on-device ROP needs two ASLR bases leaked over the factory `debug`
  account (authorized engagement access), then `system()`s a telnetd which
  installs the same CGI backdoor. Targets **sip8845.65.11-7-1-17**.

Publishing these reveals nothing new. Use only on hardware you own in a lab
network. `doom1.wad` is the freely redistributable shareware WAD.

## Lab setup

* One of: CP-7841 on firmware `sip78xx.11-3-1MPP` (vulnerable to
  CVE-2023-20078), or CP-8845 on `sip8845.65.11-7-1-17` (vulnerable to
  CVE-2021-1379). Everything from step 01 onward is firmware-independent.
* Host interface on the same L2 as the phone, with an address the phone can
  reach back to (`sudo ip addr add <HOST_IP>/24 dev <iface>`). The 8845 CDP
  exploit additionally needs to *send raw frames out that interface*
  (`--iface eth0`, run as root).
* Host needs: `python3` (stdlib only for the steps), `podman`. The 8845 build
  needs the device sysroot once: `helpers/mk_sysroot8845.sh` (extracts
  libc/libdispmanx et al from the firmware image).

## Configuration

No lab addresses are baked into any script — everything comes from env vars
(or the `--target` / `--lhost` flags where available):

| var | meaning |
|---|---|
| `PHONE_IP` | the phone's address (required for every step) |
| `PHONE_LHOST` | your host's address, reachable from the phone — staging/receiver servers bind to it |
| `PHONE_DEVICE` | `7841` or `8845`; unset = autodetect (or use `--device`) |
| `PHONE_CGI_PORT` | root CGI backdoor port (default 8080) |
| `PHONE_HTTP_PORT` | host staging HTTP port (default 8878) |
| `PHONE_PUT_PORT` | one-shot pull receiver port (default 8882) |

```sh
export PHONE_IP=192.0.2.10 PHONE_LHOST=192.0.2.1   # RFC 5737 documentation addresses
```

## Steps

```sh
python3 00exploit.py        # root CGI backdoor (re-run after every phone reboot)
python3 01installdoom.py    # podman cross-builds + md5-verified push to /tmp
python3 02rundoom.py        # backlight + DOOM (7841: + audio sink + mphone freeze)
python3 03screenshot.py     # pull what the panel shows (PNG)
python3 99recover.py        # stop everything, restore the phone UI
```

The device is autodetected from the phone's web fingerprint; override with
`--device 7841|8845` or `PHONE_DEVICE=…`. The 8845 exploit needs
`--iface <lan-iface>` (and root for raw CDP frames); the phone must be fully
booted (~2 min after power-on, ssh :22 accepting).

Controls (dial pad): `2` fwd · `5` back · `4`/`6` turn · `1`/`3`/`7`/`9` strafe ·
`*` fire · `#`/Select use+enter · `0` run · menu/back key = Esc.
7841: volume keys set master gain. Sustained 20 fps verified on both.

### What each step does

| step | detail |
|---|---|
| `00exploit.py` | **7841:** CVE-2023-20078 PRT injection (tab-delimited payload fetches the installer over HTTP; genprt pipeline is throttled — expect 1–3 min). **8845:** CVE-2021-1379 CDP overflow (`helpers/cdp8845.py`): leaks cdp/libc bases via the factory debugsh session (pty, stdlib only), plants a ROP cell in the cdp process's thread-stack region, `system()`s a telnetd, then installs the backdoor through it. Both leave the same root CGI shell on `PHONE_CGI_PORT` (`/cgi-bin/x.cgi?<b64 command>`). Idempotent. |
| `01installdoom.py` | Builds `phdoom` for the target: 7841 = `armv5-build` container + `Makefile.phone` (static), plus audio daemons and Go tools; 8845 = `armv7-build` container + `Makefile.phone8845` (links against `sysroot8845/` = the phone's own libc 2.13 + libdispmanx). Serves over HTTP, pushes with `.new` + `mv` (ETXTBSY), md5-verifies; files >1 MB go gzipped in 600 KB parts (the phone's curl fails above ~1 MB). |
| `02rundoom.py` | **7841:** backlight ioctl; `phsndd` supervisor (mixer FIFO → `ms` ExtPlay); `pulse.sh` mphone freeze; `phdoom -sound`. **8845:** writes `/sys/class/backlight/pwm-backlight/brightness`, launches `phdoom` — the DispmanX overlay sits above the Java UI, so nothing is frozen; sound is self-contained (phdoom forks its own `aplay` sink, routes the DSP mixer, grabs the keypad). |
| `03screenshot.py` | **7841:** panel RAM (phys `0x461a0000`, 264×162×u16, grey low byte, 0x00=white, origin bottom-right) via `phwrite -dumpphys` + base64 readback. **8845:** stock `screenshot --enc=raw` (composited 800×480 BGRA) pulled via gzip + one-shot PUT receiver. Both → PNG. |
| `99recover.py` | **7841:** kills phdoom/pulse/phsndd, SIGCONTs mphone; `--full` restarts `ms` + `mphone`. **8845:** kills phdoom only — nothing else was touched. |

## Repo layout

```
00exploit.py  01installdoom.py  02rundoom.py  03screenshot.py  99recover.py
doom/
  doom1.wad                 shareware WAD (freely redistributable)
  doomgeneric/              upstream doomgeneric + our backends:
                            doomgeneric_phone.c  (7841 panel/input),
                            i_phonesound.c       (7841 mixer→FIFO),
                            i_oplmusic.c + opl_shim.c + dbopl* (OPL music),
                            doomgeneric_8845.c   (8845 DispmanX + evdev),
                            vc_dispmanx_min.h    (minimal DispmanX ABI),
                            i_phonesound_alsa.c  (8845 mixer→aplay sink + OPL bed),
                            start8845.S          (custom _start for glibc 2.13),
                            Makefile.phone / Makefile.phone8845
helpers/
  phone.py                  shared lib: pcmd(), md5-verified push (incl. >1 MB
                            chunked), pull_b64/pull_put, HTTP serving
  device.py                 device profile registry + autodetection
  cve-2023-20078.py         the public 7841 CVE exploit (00 wraps it)
  cdp8845.py                the 8845 CDP exploit + backdoor installer
  mk_sysroot8845.sh         builds sysroot8845/ from the extracted firmware
  pcmd                      POSIX twin of phone.pcmd for shell use
  phsndd.c phsnd2.c         7841 audio sink daemons (FIFO → ms ExtPlay)
  phring.c                  file-player session PoC vs libms.so (reference)
  gotools/                  phwrite (display/backlight/dump), phtelnet, phshot, phkeys
  bin/                      prebuilt ARMv5 static binaries (skip builds with --skip-build)
  pulse.sh                  mphone pulse-freeze loop (runs on the phone)
  uploadd.py                PUT receiver: phone → host file pulls
  phshot_recv.py            host listener for phshot POSTs
  Containerfile.armv5       the 7841 C cross-build image (build once)
  Containerfile.armv7       the 8845 C cross-build image (build once)
  build_tools.sh            standalone rebuild recipe for all tools
  debug/musicharness.c      host-side render of the exact mixer music bed
  debug/build_harness.sh    build + buzz-metric recipe
docs/
  DOOM.md                   full writeup: rendering, sound, music bug hunt
  CP8845.md                 8845 recon, DispmanX bring-up, sound + music
  FINDINGS.md               NT7553E datasheet vs. measured reality
```

## Device rules (encoded in the scripts — violating them reboots or bricks the session)

7841:
1. **Never kill `restart_mgr` or leave `mphone` dead** — the hardware watchdog
   reboots the phone in ~60 s. `SIGSTOP` mphone only via `pulse.sh`.
2. **Never write flash/MTD.** Everything lives in `/tmp` (tmpfs, wiped on every
   reboot → re-run `00exploit.py` then `01installdoom.py`).
3. `/dev/mem` reads above `0x47800000` **hang the SoC** (power-cycle).
4. The panel DMA push ioctl (`0x400450D7`) must be gated on the DMA-busy byte;
   hammering it wedges the panel coprocessor until reboot.
5. Audio belongs to `ms` (DSPG media server): raw ALSA writes are silent; all
   game audio goes through its ExtPlay socket at exactly 32000 B/s.
6. The phone's busybox lacks `od`/`strings`/`nohup`/fractional `sleep`; the CGI
   readback truncates ~100 KB per call (use `uploadd.py` for big pulls).

8845:
1. **Never create a DispmanX resource wider than ~200 px in ARGB8888, and
   never use formats 4/20/22/23** — they wedge the VideoCore for *all*
   clients (even `screenshot`) until reboot. Use format 15 (XRGB8888,
   pitch w×4) like the stock screenshot tool.
2. `/dev/fb0` is invisible (the Java UI composites over it) — the only way on
   screen is a DispmanX element on a high layer.
3. `/dev/watchdog` exists — never touch it. `/tmp` is tmpfs: re-push
   `phdoom` + `doom1.wad` after every reboot.
4. The device's curl fails on transfers >1 MB (RC=26) — gzip + chunk (built
   into `phone.push_big`). The stock `screenshot` tool returns 0 bytes while
   the VC is wedged — that's the symptom of rule 1, not a bug in the pull.
5. The exploit needs the phone FULLY booted (ssh :22 accepting, ~110 s).

## Rebuilding the containers

```sh
podman build -t localhost/armv5-build -f helpers/Containerfile.armv5 .
podman build -t localhost/armv7-build -f helpers/Containerfile.armv7 .
# 8845 sysroot (once): ./helpers/mk_sysroot8845.sh <path-to-extracted-rootfs>
# Go tools just use: docker.io/library/golang (GOOS=linux GOARCH=arm GOARM=5)
```

## Debugging the music without the phone

`helpers/debug/musicharness.c` links the same OPL stack natively and renders
the exact 16 kHz bed the mixer mixes; the buzz metric (autocorrelation at lag
32) distinguishes artifact tones from music — see `docs/DOOM.md` §7.5 for the
three stacked bugs this caught (transposed voice-operator table, mono/stereo
glue mismatch reading uninitialized stack, wrong output scale).

## Credits

Game engine: [ozkl/doomgeneric](https://github.com/ozkl/doomgeneric)
(Chocolate Doom core). OPL: DOSBox **dbopl**. Everything phone-side: this repo.
