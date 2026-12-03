# DOOM on the Cisco CP-7841 — How It Was Done

Date: 2026-11-27. Result: **DOOM (shareware 1.9) runs and is playable** on the CP-7841 at
20 fps on the 264×160 4-level panel, driven from the dial keypad, coexisting with the live
phone app. Sources: `doom/doomgeneric/` (upstream `ozkl/doomgeneric` + our backend
`doomgeneric_phone.c` + `Makefile.phone`), WAD at `doom/doom1.wad`. Companion analysis:
`FINDINGS.md` (datasheet vs reality).

## 1. Architecture

```
 id Tech 1 renderer (doomgeneric, CMAP256)
   renders 320x200 palette indices -> DG_ScreenBuffer
        |
 doomgeneric_phone.c (our backend, ~300 lines)
   1. nearest-neighbour downscale 320x200 -> 264x160 (precomputed x/y maps)
   2. 4x4 Bayer ordered dither -> 4 panel levels (precomputed 16x256 table)
   3. u16 LE, grey in low byte (0x00=white .. 0xFF=black), origin bottom-right
   4. write into panel RAM: /dev/mem mmap(O_RDWR|O_SYNC) @ phys 0x461a0000, stride 528
   5. push: poll DMA-busy byte, then ioctl(/dev/fb0, 0x400450D7, 0)
   input: /dev/input/event0, 4-byte records (u16 code, u16 action 1=press 2=release 4=auto-repeat)
```

Frame cost: **2–24 ms** write+push on the ARM926. Sustained 20 fps verified, no panel wedge.

## 2. The black screen — root cause and fix

Symptom: panel stayed solid black (later solid white) although frames were being pushed and
`/dev/mem` dumps proved the writes landed.

Root cause: **dither table built before the palette existed.** The luminance→level table was
built in `DG_Init()`, which runs *before* `D_DoomMain()` loads PLAYPAL. `colors[]` was all
zeros, so every palette index mapped to the same level → uniform screen. The engine exposes
`palette_changed` (set by `i_video.c` when the palette loads); the fix is to (re)build the
table on that flag inside `DG_DrawFrame()`:

```c
if (palette_changed) { build_qtab(); palette_changed = false; }
```

Debug path that pinned it: added `-dumpframe N` to the backend, pulled the raw 320×200 index
buffer off the phone, rendered it host-side with PLAYPAL extracted from the WAD — the engine
output was rich (244 distinct indices) while the panel was uniform ⇒ fault was in our
conversion, not the engine or the panel.

Secondary confusion resolved along the way:
- Panel RAM dumps taken *after* a test run showed mphone's UI, not our frame — mphone
  re-pushes its own screen ~1×/s and overwrites. Dumps must be taken while phdoom is running.
- Dumps taken exactly on a frame boundary caught half-written frames (bottom rows new, top
  rows old). Sample mid-interval.
- busybox `sleep` rejects fractional seconds < 1 (`sleep 0.3` → error, script continues).

## 3. Panel facts (measured, supersedes some HANDOFF.md phrasing)

- fb0 `virtual_size` = 396×162 (NT7553E native) but `read()` returns **85536 B** = 528×162;
  the DMA source format is 264 px/row × 162 rows × u16 (grey in low byte, hi byte 0).
- Panel RAM is fixed at phys **0x461a0000**; mmap it `O_RDWR|O_SYNC` (without O_SYNC writes
  sit in the writeback cache).
- Push ioctl `0x400450D7` once per frame. **The "≥1 s or wedge" rule is wrong**: the wedge
  came from pushing while the DMA was busy. Gate on the busy byte instead:
  `u32 state = pread(/dev/mem, phys 0x4057e640); busy = pread_byte(state-0x80000000+0x9d)`.
  With gating, 20 fps (50 ms period) ran indefinitely, clean.
- 4 grey levels via this DMA path (0x00/0x55/0xAA/0xFF). The NT7553E itself is a 32-level
  5bpp driver (see FINDINGS.md) — the quantization is the coprocessor's, so more levels may
  be reachable later via the chip palette (R30h–R3Fh).

## 4. mphone coexistence — pulse-freeze for a flicker-free panel

- **`/dev/watchdog` is held exclusively by `restart_mgr`** (`EBUSY` on open) — we
  cannot feed it ourselves. **Killing `restart_mgr` reboots the phone in ~60 s.**
  Never kill it.
- `restart_mgr` also runs a **mphone liveness monitor**: if mphone is killed *or
  frozen* (SIGSTOP) it stops answering the heartbeat, and the monitor restarts
  mphone within a couple of minutes — which steals `/dev/fb0` and freezes DOOM.
  So a plain `kill -STOP $(pidof mphone)` gives a clean screen for only ~2 min.
- **Solution: pulse-freeze** (`tools/pulse.sh`, §7.3). Keep mphone in T (stopped)
  so it can't repaint, but `SIGCONT` it for 0.3 s every 15 s so the monitor sees
  it alive. Result: flicker drops from ~100 ms/1 s to a tiny blip every 15 s, and
  mphone (and DOOM) survive indefinitely. This is the recommended setup.
- mphone dims the **backlight** on idle and never sees our passively-read key
  presses. phdoom re-asserts `ioctl(/dev/fb0, 0x4004460B, 1)` every 10 s.

## 5. Input — the phone sends its own keycodes, not evdev KEY_*

Captured live with `phdoom -keys` (dial 1–9 → codes 1–9, dial 0 → 0, `*` → 10, `#` → 11,
Settings → 16, menu key → 250). Current map (user's layout):

| Key | Code | Doom action |
|---|---|---|
| 2 | 2 | forward |
| 5 | 5 | backward |
| 4 / 6 | 4/6 | turn left / right |
| 7 / 9 | 7/9 | fwd+left / back+right |
| 1 / 3 | 1/3 | back+left / fwd+right |
| `*` | 10 | fire |
| `#` | 11 | use/open **and** menu select (sends KEY_USE + KEY_ENTER; each inert outside its context — menus ignore USE, game ignores ENTER) |
| 0 | 0 | run |
| Settings / menu key | 16 / 250 | menu (Esc) |

**Hold-to-move:** holding a key emits `press(1)` → a stream of `repeat(4)` →
`release(2)`. Treating `repeat` as a release (the original bug) made the character
stop while held. Fix: `pressed = (act==1 || act==4)`, and dedupe per-code so only
real press/release edges reach the game (`key_phys_down[]` in `doomgeneric_phone.c`).
Volume keys are codes 20=up / 21=down (not the standard 114/115).

## 6. Build & run

```sh
# build (host, podman only)
cd ~/CiscoDoom/doom/doomgeneric/doomgeneric
podman run --rm -v "$PWD":/src:z -w /src localhost/armv5-build make -f Makefile.phone
# serve + push (phone)
cd ~/CiscoDoom/doom && python3 -m http.server 8878 --bind "$PHONE_LHOST" &
/tmp/pcmd "curl -so /tmp/phdoom.new http://$PHONE_LHOST:8878/phdoom && mv -f /tmp/phdoom.new /tmp/phdoom && chmod +x /tmp/phdoom"
/tmp/pcmd "curl -so /tmp/doom1.wad.new http://$PHONE_LHOST:8878/doom1.wad && mv -f /tmp/doom1.wad.new /tmp/doom1.wad"
# play (phone; 6-min session)
/tmp/pcmd 'cd /tmp && ( /tmp/phdoom -iwad /tmp/doom1.wad -fps 20 -maxframes 7200 >/tmp/play.log 2>&1 & )'
```

Flags: `-fps N` (push cap, default 5), `-maxframes N` (auto-exit), `-gain F` (contrast,
default 1.0 = original), `-inv` (invert polarity), `-sound` (enable ALSA sound output —
off by default), `-dumpframe N` (debug: dump engine buffer to /tmp/frame.raw),
`-keys` (keycode capture), `-wdog` (feed /dev/watchdog if ever free).

## 7. Sound — what works (verified on device)

**The phone's audio is owned by `ms` (DSPG media server, `/usr/sbin/ms`).** Raw ALSA
writes to any PCM device stay silent: the CSS (codec routing matrix) is armed only by
`ms`, and `ms` monopolises `controlC0` (`amixer` hangs). Everything audio therefore goes
through `ms`. It exposes two usable inputs:

### 7.1 ExtPlay socket — the path for arbitrary/streamed audio

`ms` listens on the Unix socket **`/tmp/audioSender`**. The first bytes received make it
start an OMX sink component, switch the CSS to the speaker (`omx_setSinkAudioPathWithVolume
path=7 vol=7`) and consume the stream at **exactly 32 000 B/s**.

**Format (proven):** headerless raw PCM — **signed 16-bit little-endian, mono, 16 000 Hz**.
No negotiation, no size-mismatch errors at 640-byte frames.

Verified clean playback (user-confirmed):
* Sunrise melody data (Sunrise.rwb with its 2 KB header stripped) streamed via `phsnd2`
  at 640 B/20 ms → "near if not perfect" pitch match with the native file-player sound.
* DOOM `DSPISTOL` converted to this format → clean gunshots, **even while DOOM was
  rendering** (game load does not disturb the sink).

Tool: `phsnd2 /tmp/audioSender FILE FRAME_BYTES DELAY_MS` — paced framed writer
(640/20 = the native rate). Source: `tools/phsnd2.c`.

**Sink bring-up latency:** the sink takes ~100 ms to start on first data; clips shorter
than ~1 s get swallowed entirely. Prepend ≥1 s of silence to short samples.

**SFX conversion recipe** (DOOM WAD → sink format):

```python
lump = wad_lump('DSPISTOL')          # byte[0:2]=fmt 3, [2:4]=rate 11025, samples from [8:]
step = (11025 << 16) // 16000        # 16.16 fixed-point sample-and-hold resampler
out  = [pack('<h', (raw[i >> 16] - 128) << 8) ...]   # 8-bit unsigned → S16 @ 16 kHz mono
```

### 7.2 File-player sessions — the phone's native ringtone path

`phring` (links the phone's `libms.so`; source `tools/phring.c`, build recipe in git
history) drives: `ms_connectIPC()` → `ms_createFilePlayerSession(uri, "audio/raw",
cadence, loop, isRinger)` → `ms_startSession(id)` → `ms_stopSession(id)`.

* Plays the phone's own ringtones from `/usr/mbin/data/rt/` perfectly (Ring7.raw,
  Sunrise.rwb). `Sunrise.rwb` = 2 KB header + plain 16 k mono S16 — i.e. the same PCM
  as §7.1 behind a thin container.
* **Whitelist:** only the ~30 configured ringtone filenames pass ms's `filter`
  (anything else — other paths, new names, FIFOs — fails with
  `allocateFileplayerSession error, filter` / `start=-2`). Not usable for arbitrary
  game audio without writing to flash, which is off-limits.
* **Lifecycle is sacred:** always `stop` before exit; leaked sessions wedge ms's audio
  until `ms` restart.

### 7.3 Recovery & operations

* `ms` audio state wedged → `/etc/init.d/ms.sh restart` (then restart `mphone` too:
  `/etc/init.d/mphone.sh restart`, else the UI app goes unresponsive).
* **Watchdog:** `restart_mgr` feeds the hardware watchdog. Killing it (or leaving
  mphone dead) reboots the phone within ~1 min. Never kill `restart_mgr`/`mphone`.
* **Panel flicker fix (pulse-freeze):** mphone repaints `/dev/fb0` ~once/sec
  (~100 ms over DOOM's frames). A plain `kill -STOP` freezes it but trips
  `restart_mgr`'s mphone liveness monitor, which restarts mphone in a couple of
  minutes and kills DOOM. Instead run `tools/pulse.sh` on the phone: it keeps
  mphone in T (stopped) but wakes it 0.3 s every 15 s so the monitor sees it
  alive. Flicker drops to a tiny blip every 15 s; mphone survives indefinitely.
  Start it detached: `( sh /tmp/pulse.sh >/tmp/pulse.log 2>&1 & )`. Tunables via
  env `INTERVAL` (s) and `US` (CONT window, µs). Restore UI: `kill -CONT $(pidof mphone)`.
* Phone reboot wipes `/tmp`: re-arm backdoor, re-push `phdoom`, `doom1.wad`,
  `phsndd`, `phring`, `phsnd2`, tones. Re-arm log capture:
  `kill $(pidof syslogd); syslogd -O /tmp/msglog3 -l 8 -s 2048`.
* Pushing a new binary over a **running** one with `curl -o` silently fails (ETXTBSY) —
  always download to `X.new`, verify md5, `mv -f` into place.
* Volume-key preview chain (reference for clean audio): mphone →
  `ms_createFilePlayerSession URI=file://token/chirp1.raw contentType=audio/raw
  isRinger=1` → `dm_openRinger` → `omx_startSinkPlayout`. `chirp1`/`chirp2` are
  embedded objects in the `ms` binary (480/800 B @ 0xc9df0/0xc9ad0), not files.

### 7.4 Game integration — the pipeline and the one real bug

**Pipeline (working):** phdoom mixer thread (mixes ≤12 voices → 16 k mono S16,
640-byte frames, absolute 20 ms pacing, SCHED_FIFO) → writes to
`/tmp/doommix.fifo` → **`phsndd`** (standalone daemon, `tools/phsndd.c`) reads the
FIFO and streams `/tmp/audioSender` with phsnd2-proven pacing, inserting silence
on FIFO underrun so the sink stream never breaks or misaligns. Start order:
`phsndd` first, then `phdoom ... -sound`.

**The bug that caused all the distortion:** `load_sfx()` trusted `sfx->lumpnum`,
which this Chocolate Doom port leaves at **0 — and lump 0 is PLAYPAL**. Every sfx
was playing the color palette as PCM ("screaming", pitchy, stretched) regardless
of output format/pacing/transport. Fix: always resolve the lump by name
(`W_CheckNumForName("DS"+name)`). Diagnosed by dumping the voice bytes the game
actually loaded and matching them against the WAD lumps.

**Debug tooling that worked:** `CAPFILE=` env tee on `phsnd2`/`phsndd` captures the
exact bytes reaching the sink; pull captures with
`curl -T file http://$PHONE_LHOST:8881/name` (host uploadd service).

## 8. Known issues / next steps

- `phshot` BMP path still assumes 792 B/row RGB565 (broken; see FINDINGS.md §5.3).
- Menu/HUD text is small at 264×160; a zoomed no-HUD render is the fallback if readability
  stays a problem.
- Sound: working (§7.4), incl. volume keys (phone sends evdev codes 20=up,
  21=down — not the standard 114/115) driving the mixer's master gain, 16 steps.
  Optional later: music (OPL stub), `phsndd` auto-restart supervision.

### 7.5 Music (OPL via dbopl) — the high-pitch bug and its three causes

Music path: `i_oplmusic.c` (MUS→MID→OPL regs) → `opl_shim.c` (virtual-clock
callbacks, dbopl render @48k, box-decimated 3:1 to 16k) → mixer bed.
Symptom after the dbopl switch: constant high buzz, no music. Three stacked bugs:

1. `voice_operators[]` in `i_oplmusic.c` was transposed wrong when reshaped to
   `[2][9]` — carriers got the wrong operators, so the chip played near-silence.
   Correct pairs (dbopl `OpOffsetTable`): (0,1)(2,3)(4,5)(8,9)(10,11)(12,13)
   (16,17)(18,19)(20,21).
2. `dbopl_glue.cpp` read `Handler::Generate` output as interleaved stereo, but
   in OPL2 mode `GenerateBlock2` writes **mono** — the upper half of the buffer
   was uninitialized stack, which is what actually made the buzz (constant
   500 Hz comb, autocorr@lag32 = 0.998). Branch on `chip.opl3Active`.
3. The glue's `>>16` scale assumed ~1e7 int32 (Nuked-style); dbopl's tables
   peak ~4084/note, so `>>16` zeroed the music. `>>1` is right.

Also fixed: mixer writes to the FIFO raised SIGPIPE when `phsndd` restarted
(default action killed phdoom ~6 s in) — `signal(SIGPIPE, SIG_IGN)` in
`phone_Init()`. Verified on device: bed autocorr@lag32 0.998→0.18, band energy
spread 20 Hz–8 kHz, RMS follows the song. Debug method: host harness linking
the same music sources renders the exact mixer bed; `CAPFILE=` on `phsndd`
captures the live stream.

### 7.6 Music (GM bed)

The ExtPlay sink is fixed at 16 kHz mono (`ms` has no 22050/44100 paths), so
the GM route renders the same FluidSynth pipeline as the CP-8845 (§3 of
`docs/CP8845.md`) at `RATE=16000` — no resampling in the mixer, and the
speaker's own roll-off hides the 8 kHz bandwidth limit. `helpers/rendermusic.py`
with `RATE=16000` writes `doom/music16/*.adp`; `01installdoom.py` pushes
those plus the `doom/music/*.mus` index to `/tmp/music/`. The bed code in
`i_phonesound.c` (ADPCM decode + hooks, same design as the 8845) falls back
to the OPL2 engine for tracks not in the index.
