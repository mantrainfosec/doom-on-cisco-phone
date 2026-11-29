# Correlation Findings — NT7553E.pdf vs HANDOFF.md vs tools/ vs live device

Date: 2026-11-27. Method: static read of `NT7553E.pdf` (101 pp, Novatek Ver 3.0, 2008-11-14),
`HANDOFF.md`, all sources in `tools/`, `exploit/`, `host/`, plus **live read-only probes** on the
phone (backdoor was still armed at probe time). No device state was modified.

## 1. Sources compared

| Source | Role |
|---|---|
| `NT7553E.pdf` | Novatek NT7553E LCD controller/driver datasheet (the panel driver IC) |
| `HANDOFF.md` | operating knowledge doc ("verified live" claims) |
| `tools/*/main.go` | Go sources (phwrite, phshot, phkeys, phtelnet) |
| `bin/` | prebuilt ARM static binaries + `quad.pat` |
| `exploit/cve-2023-20078.py`, `host/pcmd`, `host/phshot_recv.py` | access + host helpers |
| live device (`$PHONE_IP`) | ground truth via `/tmp/pcmd` (read-only commands only) |

## 2. Key datasheet facts (with locations)

| Fact | Where |
|---|---|
| 396 SEG × 162 COM dot matrix, STN, **32-level grayscale** | p.1 title, p.2 Features, p.3 General Description |
| On-chip DDRAM = **162 × 396 × 5 bits** (320,760 bits = 40,095 B payload), organized **132 words × 162 rows × 16 bits** (42,768 B) | p.3, p.5 block diagram, §"Display Data RAM (DDRAM)" (p.23) |
| Each 16-bit DDRAM word = **3 pixels × 5 bits** + D5 dummy bit (must be 0); horizontal addr 00h–83h (132 words), vertical 00h–A1h (162 rows) | Table 8, Table 9 (p.23) |
| 5-bit pixel data indexes palette **PK0–PK31** (32 × 6-bit palette entries chosen from 52 possible levels); PWM dithering per segment | §Grayscale Palette (p.~29?), Table 13 (p.34), R30h–R3Fh instructions |
| **SGS** bit reverses segment shift direction (SGS=1 → SEG396 first); **CMS** bit reverses common shift (CMS=1 → COM162 first) | Pad Descriptions, SEG/COM (p.8) |
| **B/W** and **REV** bits flip normally-white/black polarity | §Display On/Off |
| Interfaces: 8/16-bit 8080/6800 parallel or 4-wire SPI; high-speed burst RAM write (4 words/64-bit) | p.2, §Microprocessor Interface, §High-Speed Burst |
| Duty 1/8–1/162, bias 1/2–1/13, 128-step contrast, window-address partial writes | p.2, §Window Address Function |
| **No 4-level native mode exists anywhere in the document** | (grep: no "4 gray" / 2bpp mode) |

## 3. Live device probe results (2026-11-27, read-only)

```
$ /tmp/pcmd 'echo alive'                       → alive            (backdoor armed)
$ cat /sys/class/graphics/fb0/virtual_size     → 396,162
$ cat /sys/class/graphics/fb0/name             → dspgfb
$ cat /sys/class/graphics/fb0/bits_per_pixel   → 1                (junk; xres/yres absent)
$ dd if=/dev/fb0 bs=131072 count=1             → 85536 bytes copied
$ grep -i fb /proc/iomem                       → 06b00000-06b01ffe : dspgfb   (8 KB reg window)
$ ls -la /tmp/phys.raw                         → 85536 bytes      (prior dumpphys of 0x461a0000)
$ grep State /proc/$(pidof mphone)/status      → S (sleeping)
$ free                                         → 120 MB total, ~49.7 MB free
$ cpuinfo                                      → ARMv5TEJ, swp half thumb fastmult edsp java
$ watchdog                                     → watchdog0 exists; sysfs exposes only dev/uevent
                                                 (no timeleft/status); /dev/watchdog = crw------- root
```

## 4. Correlation matrix

| Claim / fact | Datasheet | HANDOFF.md | tools/ source | Live device | Verdict |
|---|---|---|---|---|---|
| Panel driver identity | NT7553E | (implies via ioctl) | ioctl `0x400450D7` named **`NT7553E_DMA_update`** in `phwrite` | fb name `dspgfb` | **MATCH** |
| Row count 162 | 162 COM | buffer 162 rows (row 161 pad) | `h = 162` | `virtual_size` y=162 | **MATCH** |
| Column count | **396 SEG** | "**264**×160 visible", buffer 264 wide | `w = 396` (constants) but code writes stride 528 (264 model) | `virtual_size` x=**396**; `read()` returns **85536** = 528×162 | **CONFLICT** (see 5.2) |
| Framebuffer byte size | DDRAM 42,768 B (5bpp packed) | buffer **85536** = 264×162×2 | writes exactly 85536; header comment claims 128304 (396×162×2) | `read()` = **85536** | handoff & live agree; tool comment stale |
| Grey depth | **32 levels**, 5bpp, palette PK0–31 | "**native 4-level (2bpp)**", DMA quantizes to 4 | `ramp32` mode exists (32 stripes, step 8 = 5bpp steps) | (4-level observation is live-verified) | **CONFLICT in attribution** (see 5.1) |
| Pixel format in SoC RAM | n/a (chip sees 5bpp words) | u16 LE, grey in low byte, hi byte 0 | matches (`ramp32`/`uquad*` write low byte, hi=0) | — | MATCH (as DMA-source format) |
| Origin bottom-right (x=0 right, y=0 bottom) | achievable via SGS=1/CMS=1 | verified live | `ramp32` comment "x=0 is the RIGHT edge" | — | MATCH (config choice) |
| Inverted polarity (0x0000=white) | B/W / REV bits | verified live | code comments agree | — | MATCH (config choice) |
| Panel phys 0x461a0000, dd `bs=528` misaligns | n/a | yes (304 B skew note) | — | 0x461a0000 not divisible by 528 ✓ | consistent |
| Exploit / pcmd / phshot_recv descriptions | n/a | doc | code matches exactly (syslog field via `/admin/acisco.csc`, MAX_PARAM 63, TFTP octet server, busybox httpd CGI base64 query on :8080; `pcmd` byte-identical to doc snippet; receiver field `uploadfile` → `/upload` :8888) | backdoor live | MATCH |
| phtelnet (`-listen`/`-dial`, pty), phkeys (4-byte records, EVIOCGNAME) | n/a | doc | code matches | — | MATCH |

## 5. The three conflicts, analyzed

### 5.1 "Native 4-level (2bpp) LCD" — WRONG attribution
The NT7553E is a **32-level, 5bpp** driver (datasheet throughout; 5-bit data → PK0–PK31,
Table 13). There is no 4-level native mode. The observed 4-level quantization (level centers
low-byte ≈ 0x00/0x55/0xAA/0xFF, straddling values stripe) is therefore a property of the
**phone's panel-coprocessor DMA conversion or its palette configuration**, not of the glass.
Discriminating test already in the repo: `phwrite -mode ramp32` writes 32 stripes at step 8 —
exactly 5bpp steps. If the DMA passed 5bpp through, 32 distinct levels appear; the handoff's
4-level model predicts 4 banded levels + stripes.
**Implication:** grey depth is likely improvable (palette regs R30h–R3Fh are chip-side, reached
through the coprocessor; `/proc/coma-debug` exists). For any Doom-style renderer this is headroom,
not a hard limit.

### 5.2 Width: 396 (datasheet) vs 264 (handoff) vs 396 (fb0 sysfs)
Live facts: `virtual_size` = **396,162** (driver declares datasheet geometry) but `read()` of
`/dev/fb0` returns exactly **85536 B = 528 B/row × 162** (the 264-wide u16 model), and the
handoff's quad.pat test (264-stride image at 0x461a0000, no skew) confirms the DMA source is
528 B/row. Resolution: the phone drives **264 of the chip's 396 segments** (the chip supports
partial/window drive and shift reversal). The handoff's buffer model is correct **for the DMA
source**; its phrasing "the panel is 264×160" overstates — the panel hardware is 396×162-capable.
Note `bits_per_pixel` sysfs = 1 is junk (xres/yres files absent; the sysfs is a minimal stub).

### 5.3 Tool sources are stale against both docs
- `tools/phwrite/main.go`: header comment + constants say `w=396`, `fbLen=128304`
  ("396*2 bytes/row × 162"), but **every write path uses 85536 / stride 528** (`-in` requires
  ≥85536, mmap = 85536, `write(buf[:85536])`, `ramp32` hardcodes 528). Constants are a dead
  first hypothesis. `-w` default 396. `-dumpphys` help example says `79200` vs handoff's `85536`.
- `tools/phshot/main.go`: reads **792 B/row at offsets `(161−y)·792`** from a device that serves
  85536 B at 528 stride → rows ≥108 hit tolerated EOF (black), lower rows diagonally skewed;
  also decodes **RGB565** while the verified format is grey-in-low-byte. The handoff calls the
  phshot BMP pipeline "verified", but its geometry assumption is provably wrong against the live
  `read()` size. The handoff's own PNG path (`reshape(162,264,2)` on raw dumps) is the correct one.
- HANDOFF tool table omits modes present in source: `rot50`, `comb`, `h3`, `halvesh`, `g8gray`,
  `g8lines`, `g8ruler`, and the default `stripes|bands|gray`. `phkeys` prints numeric codes, not
  the "named codes" the doc claims.
- `host/phshot_recv.py` uses the `cgi` module (removed in Python 3.13) — works on current host,
  will break on a future host upgrade.

## 6. Arithmetic cross-checks

| Expression | Value | Note |
|---|---|---|
| 264 × 162 × 2 | 85,536 | handoff buffer ✓ = live `read()` size ✓ = `quad.pat` size ✓ |
| 396 × 162 × 2 | 128,304 | phwrite's stale `fbLen` |
| 396 × 162 × 5 bits | 320,760 b = 40,095 B | datasheet DDRAM payload |
| 132 × 162 × 2 B | 42,768 B | DDRAM as addressed (16-bit words) |
| 85,536 / 42,768 | 2.0 | SoC buffer is exactly 2× DDRAM bytes — coincidence, no 1:1 mapping implied |
| 85,536 / 162 | 528 B/row | = 264 u16 px ✓ |
| 0x461a0000 mod 528 | ≠ 0 | explains handoff's `dd bs=528` skew gotcha |

## 7. Open questions (not resolvable statically)

1. Is the 4-level quantization in the coprocessor DMA firmware or in the NT7553E palette config?
   (`ramp32` + panel observation discriminates; needs user eyes.)
2. Does the DMA read fb0's 85536 B buffer at 528 stride while `virtual_size` lies (396), or is
   0x461a0000 a separate fixed window? (quad.pat test suggests the former.)
3. Is the physical glass 396 or 264 segments wide (does the phone wire unused SEGs)?
4. Actual safe `DMA_update` push rate when gated by the busy byte at `state+0x9d` (the ≥1 s rule
   may be a conservative artifact of pushing while busy — critical for any animation use case).
5. phshot BMP output has not been visually validated against the live 528-stride geometry.

## 8. Recommended corrections

1. `HANDOFF.md`: reword "native 4-level (2bpp) LCD" → "coprocessor DMA quantizes to 4 levels;
   the NT7553E itself is a 32-level/5bpp driver (palette PK0–31) — grey depth may be improvable".
   Add the `virtual_size=396,162` vs `read()=85536` quirk. Add missing phwrite modes.
2. `tools/phwrite`: fix header comment + `w/fbLen` to the verified 264×162×2 model (or delete
   the dead constants); align `-dumpphys` help example to 85536.
3. `tools/phshot`: rewrite to stride 528 / 264×162 with grey-in-low-byte decode (or deprecate it
   in favor of the `-dumpphys` → host PNG path, which is already correct).
4. Keep `ramp32` as the designated grey-depth experiment for open question 1.
