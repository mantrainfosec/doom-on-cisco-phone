#!/usr/bin/env python3
"""
rendermusic.py — host-side GM music renderer for the phone build.

Pipeline per D_* lump in the WAD:
  MUS (from WAD) -> mus2mid_cli (repo's own mus2mid.c) -> .mid
  .mid -> FluidSynth (offline render via ctypes) + GM soundfont
          -> 22050 Hz mono s16 WAV

Output dir (default /tmp/phmusic): <TRACK>.mus (identity index pushed to the
phone so it can map RegisterSong bytes -> track) and <TRACK>.wav (the bed).

  python3 helpers/rendermusic.py [wad] [outdir]
"""
import os, struct, subprocess, sys, wave
from ctypes import c_void_p, c_int, c_char_p, create_string_buffer

WAD = sys.argv[1] if len(sys.argv) > 1 else 'doom/doom1.wad'
OUT = sys.argv[2] if len(sys.argv) > 2 else '/tmp/phmusic'
SF2 = os.environ.get('SF2', '/usr/share/sounds/sf2/TimGM6mb.sf2')
RATE = int(os.environ.get('RATE', 22050))
CLI = 'helpers/debug/mus2mid_cli'
MAXSEC = 420

def lumps(path):
    with open(path, 'rb') as f:
        ident, n, off = struct.unpack('<4s2i', f.read(12))
        f.seek(off)
        d = f.read(n * 16)
        out = []
        for i in range(n):
            pos, size = struct.unpack_from('<2i', d, i * 16)
            name = d[i*16+8:i*16+16].split(b'\0')[0].decode('latin1')
            if name.startswith('D_'):
                f.seek(pos)
                out.append((name, f.read(size)))
        return out

def make_synth():
    import fluidsynth
    fl = fluidsynth._fl
    fl.new_fluid_player.restype = c_void_p
    fl.new_fluid_player.argtypes = [c_void_p]
    fl.fluid_player_add.restype = c_int
    fl.fluid_player_add.argtypes = [c_void_p, c_char_p]
    fl.fluid_player_play.restype = c_int
    fl.fluid_player_play.argtypes = [c_void_p]
    fl.fluid_player_get_status.restype = c_int
    fl.fluid_player_get_status.argtypes = [c_void_p]
    fl.fluid_synth_sfload.restype = c_int
    fl.fluid_synth_sfload.argtypes = [c_void_p, c_char_p, c_int]
    fl.fluid_synth_write_s16.restype = c_int
    fl.fluid_synth_write_s16.argtypes = [c_void_p, c_int, c_void_p, c_int, c_int,
                                         c_void_p, c_int, c_int]
    fs = fluidsynth.Synth(gain=0.6, samplerate=RATE)
    if fl.fluid_synth_sfload(fs.synth, SF2.encode(), 1) == -1:
        raise RuntimeError('soundfont load failed: ' + SF2)
    return fl, fs

def parse_mid(midpath):
    """Parse a (type-0) MID into absolute-tick events."""
    d = open(midpath, 'rb').read()
    hlen = struct.unpack('>I', d[4:8])[0]
    ntrk = struct.unpack('>H', d[10:12])[0]
    div = struct.unpack('>H', d[12:14])[0]
    if div & 0x8000:
        raise RuntimeError('SMPTE division')
    i = 8 + hlen
    events = []
    for _ in range(ntrk):
        assert d[i:i+4] == b'MTrk'
        end = i + 8 + struct.unpack('>I', d[i+4:i+8])[0]
        i += 8
        tick = 0; running = 0
        while i < end:
            delta = 0
            while True:
                b = d[i]; i += 1
                delta = (delta << 7) | (b & 0x7F)
                if not b & 0x80: break
            tick += delta
            st = d[i]
            if st & 0x80: running = st; i += 1
            else: st = running
            if st == 0xFF:
                mt = d[i]; ln = d[i+1]; i += 2
                if mt == 0x51:
                    events.append((tick, ('tempo', int.from_bytes(d[i:i+3], 'big'))))
                i += ln
            elif st in (0xF0, 0xF7):
                ln = d[i]; i += 1 + ln
            else:
                hi = st & 0xF0; ch = st & 0x0F
                if hi in (0x80, 0x90, 0xA0, 0xB0, 0xE0):
                    a, b2 = d[i], d[i+1]; i += 2
                    if hi == 0x90 and b2 > 0: events.append((tick, ('on', ch, a, b2)))
                    elif hi == 0x80 or (hi == 0x90 and b2 == 0): events.append((tick, ('off', ch, a)))
                    elif hi == 0xB0: events.append((tick, ('cc', ch, a, b2)))
                    elif hi == 0xE0: events.append((tick, ('pb', ch, (b2 << 7) | a)))
                elif hi == 0xC0:
                    events.append((tick, ('pg', ch, d[i]))); i += 1
                elif hi == 0xD0:
                    i += 1
                else:
                    raise RuntimeError('bad status %#x' % st)
        i = end
    events.sort(key=lambda e: e[0])
    return div, events

def render_mid(fl, fs, midpath, wavpath):
    """Render a MID offline: events are applied on the render clock (the
    fluid_player thread is wall-clock driven and stretches otherwise)."""
    import numpy as np
    synth = fs.synth
    for fn, na in (('fluid_synth_noteon', 4), ('fluid_synth_noteoff', 3),
                   ('fluid_synth_cc', 4), ('fluid_synth_program_change', 3),
                   ('fluid_synth_pitch_bend', 3)):
        getattr(fl, fn).argtypes = [c_void_p] + [c_int] * (na - 1)
    div, events = parse_mid(midpath)
    # tick -> sample positions (tempo metas rebase the slope)
    spt = 500000.0 / div * RATE / 1e6
    base = 0.0; last = 0; timed = []
    for tick, ev in events:
        if ev[0] == 'tempo':
            base += (tick - last) * spt; last = tick
            spt = ev[1] / div * RATE / 1e6
        else:
            timed.append((base + (tick - last) * spt, ev))
    CHUNK = 4096
    lb = create_string_buffer(CHUNK * 2)
    rb = create_string_buffer(CHUNK * 2)
    frames = []
    pos = 0.0
    def render_to(target):
        nonlocal pos
        while pos < target:
            n = min(CHUNK, int(target - pos) + 1)
            fl.fluid_synth_write_s16(synth, n, lb, 0, 1, rb, 0, 1)
            l = np.frombuffer(lb.raw[:n*2], dtype='<i2').astype(np.int32)
            r = np.frombuffer(rb.raw[:n*2], dtype='<i2').astype(np.int32)
            frames.append(((l + r) // 2).astype('<i2'))
            pos += n
    for target, ev in timed:
        render_to(target)
        k = ev[0]
        if k == 'on':    fl.fluid_synth_noteon(synth, ev[1], ev[2], ev[3])
        elif k == 'off': fl.fluid_synth_noteoff(synth, ev[1], ev[2])
        elif k == 'cc':  fl.fluid_synth_cc(synth, ev[1], ev[2], ev[3])
        elif k == 'pg':  fl.fluid_synth_program_change(synth, ev[1], ev[2])
        elif k == 'pb':  fl.fluid_synth_pitch_bend(synth, ev[1], ev[2])
    render_to(min(timed[-1][0] + 2 * RATE, MAXSEC * RATE))
    data = np.concatenate(frames)
    # trim trailing silence (keep 3 s tail) — MUS tails are long decays
    nz = np.nonzero(np.abs(data) > 500)[0]
    if len(nz):
        data = data[:min(len(data), int(nz[-1]) + 3 * RATE)]
    # loudness-normalize to rms 6000 with tanh soft-limit at 24000 so the
    # phone can play the bed at unity; headroom left for ADPCM overshoot + sfx
    x = data.astype(np.float64)
    r = np.sqrt((x**2).mean()) + 1e-9
    x = x * (6000.0 / r)
    x = 24000.0 * np.tanh(x / 24000.0)
    data = x.astype('<i2')
    w = wave.open(wavpath, 'wb')
    w.setnchannels(1); w.setsampwidth(2); w.setframerate(RATE)
    w.writeframes(data.tobytes())
    w.close()
    return len(data) // RATE

def main():
    os.makedirs(OUT, exist_ok=True)
    fl, fs = make_synth()
    total = 0
    for name, mus in lumps(WAD):
        base = os.path.join(OUT, name)
        with open(base + '.mus', 'wb') as f:
            f.write(mus)
        subprocess.run([CLI, base + '.mus', base + '.mid'], check=True,
                       stdout=subprocess.DEVNULL)
        secs = render_mid(fl, fs, base + '.mid', base + '.wav')
        subprocess.run(['ffmpeg', '-y', '-loglevel', 'error', '-i', base + '.wav',
                        '-c:a', 'adpcm_ima_wav', base + '.tmp.wav'], check=True)
        os.rename(base + '.tmp.wav', base + '.adp')
        sz = os.path.getsize(base + '.adp')
        total += sz
        print(f'  {name}: {secs}s {sz/1e6:.1f} MB')
    print(f'TOTAL: {total/1e6:.1f} MB in {OUT}')

if __name__ == '__main__':
    main()
