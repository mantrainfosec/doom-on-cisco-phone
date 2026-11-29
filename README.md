# DOOM on a Cisco IP Phone (CP-7841)

DOOM (shareware 1.9) running natively on a **Cisco IP Phone 7841** — ARM926EJ-S,
264×160 4-level grey LCD, dial-pad controls, OPL music + digitized SFX through
the phone's media server, coexisting with the live phone app. This repo packages
the whole pipeline: unauthenticated root exploit → cross-compiled game + tools →
one-command run, plus the hard-won device quirks encoded in every script.

Full technical writeups of *how it works* live in [`docs/DOOM.md`](docs/DOOM.md)
(rendering, sound pipeline, music debugging) and [`docs/FINDINGS.md`](docs/FINDINGS.md)
(datasheet vs. reality). This README covers *how to reproduce it*.

## Disclosure & scope

This repo deliberately builds on **CVE-2023-20078** — the unauthenticated root
command injection in PRT file generation of Cisco 6800/7800/8800 MPP phones
(CVSS 9.8, Cisco bug ID CSCwc78400). It is released here precisely *because*
the vulnerability has already been **disclosed publicly in depth** — see the
[IBM X-Force technical analysis](https://www.ibm.com/think/x-force/cve-2023-20078-technical-analysis)
and Cisco advisory [cisco-sa-ip-phone-cmd-inj-KMFynVcP](https://www.cisco.com/c/en/us/support/docs/csa/cisco-sa-ip-phone-cmd-inj-KMFynVcP.html)
— and **patched** (fixed in Multiplatform Firmware 11.3(7)SR1): publishing this
exploit reveals nothing new. This release targets firmware **11.3(1)MPP**; the
game and tooling would most likely work against the latest **12.0.8** as well,
but 12.0.8 has the RCE bug patched, so `00exploit.py` only works on the older
build. Use it only on hardware you own in a lab network. `doom1.wad` is the
freely redistributable shareware WAD.

## Lab setup

* Phone on a lab LAN port, factory config, firmware `sip78xx.11-3-1MPP`
  (vulnerable to CVE-2023-20078; fixed in 11.3(7)SR1). Everything from step 01
  onward is firmware-independent and works on 12.0.8 given any root shell there.
* Host interface on the same L2 as the phone, with an address the phone can
  reach back to (`sudo ip addr add <HOST_IP>/24 dev <iface>`).
* Host needs: `python3` (stdlib only for the steps), `podman`.

## Configuration

No lab addresses are baked into any script — everything comes from env vars
(or the `--target` / `--lhost` flags where available):

| var | meaning |
|---|---|
| `PHONE_IP` | the phone's address (required for every step) |
| `PHONE_LHOST` | your host's address, reachable from the phone — staging/receiver servers bind to it |
| `PHONE_CGI_PORT` | root CGI backdoor port (default 8080) |
| `PHONE_HTTP_PORT` | host staging HTTP port (default 8878) |

```sh
export PHONE_IP=192.0.2.10 PHONE_LHOST=192.0.2.1   # RFC 5737 documentation addresses
```

## Steps

```sh
python3 00exploit.py        # root CGI backdoor (re-run after every phone reboot)
python3 01installdoom.py    # podman cross-builds + md5-verified push to /tmp
python3 02rundoom.py        # backlight, mphone freeze, audio sink, DOOM
python3 03screenshot.py     # pull what the panel shows (PNG)
python3 99recover.py        # stop everything, restore the phone UI (--full: ms too)
```

Controls (dial pad): `2` fwd · `5` back · `4`/`6` turn · `1`/`3`/`7`/`9` strafe ·
`*` fire · `#` use/menu-select · `0` run · Settings/menu key = Esc.
Volume keys set master gain. Sustained 20 fps verified.

### What each step does

| step | detail |
|---|---|
| `00exploit.py` | **CVE-2023-20078** (public, patched — see *Disclosure & scope*): the free-form *GPP A* provisioning field is expanded as a `$A` macro into the *PRT Name* filename, which `genprt.sh` interpolates unquoted into a shell command → root command injection. Some firmware builds sanitize the PRT name (strip spaces, truncate ~64 B) — the payload is therefore **tab-delimited** (tabs survive and are valid shell whitespace) and fetches the installer over plain HTTP instead of embedding it. Leaves a root CGI shell on `PHONE_CGI_PORT` (default 8080; `/cgi-bin/x.cgi?<b64 command>`); success is detected by the backdoor answering. The on-device genprt pipeline is throttled — expect 1–3 min. Idempotent. |
| `01installdoom.py` | Builds `phdoom` (doomgeneric + our `doomgeneric_phone.c` backend, `Makefile.phone`) and the C daemons in the `armv5-build` container, Go tools in the `golang` container (`--prebuilt-go` to skip), then serves them over HTTP and pushes to the phone with `.new` + `mv` (overwriting a running binary in place fails silently — ETXTBSY) and md5-verifies every file. |
| `02rundoom.py` | Backlight on (`ioctl 0x4004460B`); starts the `phsndd` supervisor (mixer FIFO → `ms` ExtPlay socket `/tmp/audioSender`, 16 kHz S16 mono — raw ALSA stays silent because only `ms` arms the codec); starts `pulse.sh` (keeps `mphone` SIGSTOP'd so it can't repaint over DOOM but wakes it briefly so `restart_mgr`'s liveness monitor doesn't restart it — a permanent freeze gets mphone restarted in ~2 min); launches `phdoom -sound`. |
| `03screenshot.py` | Dumps panel RAM (phys `0x461a0000`, 264×162×u16, grey in low byte, **0x00 = white**, origin bottom-right) via `phwrite -dumpphys` + base64 readback → PNG. |
| `99recover.py` | Kills phdoom/pulse/phsndd, SIGCONTs mphone; `--full` restarts `ms` + `mphone` via init scripts if audio is wedged. |

## Repo layout

```
00exploit.py  01installdoom.py  02rundoom.py  03screenshot.py  99recover.py
doom/
  doom1.wad                 shareware WAD (freely redistributable)
  doomgeneric/              upstream doomgeneric + our backend:
                            doomgeneric_phone.c (panel/input), i_phonesound.c
                            (mixer→FIFO), i_oplmusic.c + opl_shim.c + dbopl*
                            (OPL music), Makefile.phone
helpers/
  phone.py                  shared lib: pcmd(), md5-verified push, HTTP serving
  cve-2023-20078.py         the public CVE exploit (00 wraps it)
  pcmd                      POSIX twin of phone.pcmd for shell use
  phsndd.c phsnd2.c         audio sink daemons (FIFO → ms ExtPlay)
  phring.c                  file-player session PoC vs libms.so (reference)
  gotools/                  phwrite (display/backlight/dump), phtelnet, phshot, phkeys
  bin/                      prebuilt ARMv5 static binaries (skip builds with --skip-build)
  pulse.sh                  mphone pulse-freeze loop (runs on the phone)
  uploadd.py                PUT receiver: phone → host file pulls
  phshot_recv.py            host listener for phshot POSTs
  Containerfile.armv5       the C cross-build image (build once)
  build_tools.sh            standalone rebuild recipe for all tools
  debug/musicharness.c      host-side render of the exact mixer music bed
  debug/build_harness.sh    build + buzz-metric recipe
docs/
  DOOM.md                   full writeup: rendering, sound, music bug hunt
  FINDINGS.md               NT7553E datasheet vs. measured reality
```

## Device rules (encoded in the scripts — violating them reboots or bricks the session)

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

## Rebuilding the containers

```sh
podman build -t localhost/armv5-build -f helpers/Containerfile.armv5 .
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
