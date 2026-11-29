// doomgeneric backend for the Cisco CP-7841 IP phone.
//
// Video:  engine renders 320x200 palette indices (CMAP256) -> nearest-neighbour
//         downscale to 264x160 -> 4x4 Bayer dither to the panel's 4 grey levels
//         -> u16 little-endian (grey in low byte, 0x00=white) written directly
//         into panel RAM at phys 0x461a0000 (stride 528 B) via /dev/mem O_SYNC,
//         then one push ioctl 0x400450D7 on /dev/fb0, gated on the kernel's
//         DMA-pending byte so we never push while the coprocessor is busy.
// Input:  /dev/input/event0 sends 4-byte records (u16 code, u16 action:
//         1=press 2=release). Codes are standard evdev KEY_* values.
// Safety: -fps caps the push rate (start low!); -wdog additionally feeds
//         /dev/watchdog from the frame loop (off by default).
//
// usage: phdoom -iwad /tmp/doom1.wad [-fps N] [-wdog] [-keys]

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/ioctl.h>

#include "doomgeneric.h"
#include "doomkeys.h"
#include "doomtype.h"
#include "i_video.h" // struct color colors[256], palette_changed (CMAP256)

#define PANEL_PHYS      0x461a0000u
#define PANEL_LEN       85536
#define OUT_W           264
#define OUT_H           160
#define PANEL_U16_STRIDE 264 // 528 bytes
#define PUSH_IOCTL      0x400450d7u
#define BL_IOCTL        0x4004460Bu
#define KSTATE_PTR      0x4057e640u // phys slot holding the kernel state ptr
#define KPTR_TO_PHYS    0x80000000u
#define DMA_PENDING_OFF 0x9d

// Phone keypad keycodes (captured live): dial 1-9 -> 1..9, dial 0 -> 0,
// * -> 10, # -> 11, Settings -> 16.

static int memfd = -1, fbfd = -1, kbd = -1, wdfd = -1;
static volatile uint16_t *panel = NULL;
static int fps = 5, want_wdog = 0, maxframes = 0, dumpframe = 0;
static int nf_cnt = 0;
static uint32_t frame_ms;
static uint64_t last_frame_ms = 0, last_wdog_ms = 0;

static uint8_t qtab[16][256];   // bayer cell x palette idx -> panel grey byte
static int sxmap[OUT_W], symap[OUT_H];

// ---- key ring ----
#define KQ 64
static unsigned char qkey[KQ];
static unsigned char qpr[KQ];
static int qh, qt;

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int map_key(int code)
{
    switch (code) {
    case 2:  return KEY_UPARROW;    // forward
    case 5:  return KEY_DOWNARROW;  // backward
    case 4:  return KEY_LEFTARROW;  // turn left
    case 6:  return KEY_RIGHTARROW; // turn right
    case 7:  return KEY_HOME;       // forward + turn left
    case 9:  return KEY_PGDN;       // backward + turn right
    case 1:  return KEY_END;        // backward + turn left
    case 3:  return KEY_PGUP;       // forward + turn right
    case 10: return KEY_FIRE;       // * key
    case 11: return KEY_USE;        // # key: open/use/menu select
    case 0:  return KEY_RSHIFT;     // run
    case 16: return KEY_ESCAPE;     // Settings key = menu
    case 250: return KEY_ESCAPE;    // dedicated menu key
    default: return 0;
    }
}

static void push_one(int k, int pressed)
{
    int nt = (qt + 1) % KQ;
    if (nt == qh) return; // drop on overflow
    qkey[qt] = (unsigned char)k;
    qpr[qt] = (unsigned char)pressed;
    qt = nt;
}

static uint8_t key_phys_down[256]; // per evdev code, for auto-repeat dedup

static void push_key(int code, int pressed)
{
    if (code == 11) { // '#': USE in-game, ENTER in menus (each inert outside)
        if (pressed == (int)key_phys_down[11]) return;
        key_phys_down[11] = (uint8_t)pressed;
        push_one(KEY_USE, pressed);
        push_one(KEY_ENTER, pressed);
        return;
    }
    int k = map_key(code);
    if (!k) return;
    if (pressed == (int)key_phys_down[code]) return; // ignore auto-repeat edges
    key_phys_down[code] = (uint8_t)pressed;
    push_one(k, pressed);
}

// ---- DMA handshake ----
static int dma_busy(void)
{
    uint32_t sp;
    uint8_t b;
    if (pread(memfd, &sp, 4, (off_t)KSTATE_PTR) != 4) return 0;
    if (sp < KPTR_TO_PHYS) return 0;
    if (pread(memfd, &b, 1, (off_t)(sp - KPTR_TO_PHYS + DMA_PENDING_OFF)) != 1)
        return 0;
    return b & 1;
}

static void push_frame(void)
{
    int waited = 0;
    while (dma_busy() && waited < 500) { usleep(2000); waited += 2; }
    ioctl(fbfd, PUSH_IOCTL, 0);
}

// ---- doomgeneric API ----
extern boolean palette_changed; // set by i_video.c when PLAYPAL loads

static double cgain = 1.0; // contrast gain around mid-grey
int phone_sound_wanted = 0; // -sound: enable ALSA output (i_phonesound.c)
extern void phone_SoundAdjustVolume(int delta); // i_phonesound.c
static int cinv = 0;       // 1 = invert panel polarity

static void build_qtab(void)
{
    static const uint8_t bayer16[16] =
        { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
    int b, i;
    for (b = 0; b < 16; b++) {
        double off = (bayer16[b] / 15.0 - 0.5) * 85.0;
        for (i = 0; i < 256; i++) {
            double t = 255.0 -
                (colors[i].r * 77 + colors[i].g * 151 + colors[i].b * 28) / 256.0;
            t = (t - 127.5) * cgain + 127.5;
            if (t < 0) t = 0;
            if (t > 255) t = 255;
            int d = (int)((t - off + 42.5) / 85.0);
            if (d < 0) d = 0;
            if (d > 3) d = 3;
            if (cinv) d = 3 - d;
            qtab[b][i] = (uint8_t)(d * 0x55);
        }
    }
}

void DG_Init(void)
{
    int i;

    setbuf(stderr, NULL);
    memfd = open("/dev/mem", O_RDWR | O_SYNC);
    if (memfd < 0) { perror("open /dev/mem"); exit(1); }
    panel = mmap(NULL, PANEL_LEN, PROT_READ | PROT_WRITE,
                 MAP_SHARED, memfd, PANEL_PHYS);
    if (panel == MAP_FAILED) { perror("mmap panel"); exit(1); }
    fbfd = open("/dev/fb0", O_RDWR);
    if (fbfd < 0) { perror("open /dev/fb0"); exit(1); }
    kbd = open("/dev/input/event0", O_RDONLY | O_NONBLOCK);
    if (kbd < 0) perror("open event0 (no input)");
    if (want_wdog) {
        wdfd = open("/dev/watchdog", O_WRONLY);
        if (wdfd < 0) perror("open /dev/watchdog (continuing without)");
    }

    for (i = 0; i < OUT_W; i++) sxmap[i] = (OUT_W - 1 - i) * 320 / OUT_W;
    for (i = 0; i < OUT_H; i++) symap[i] = (OUT_H - 1 - i) * 200 / OUT_H;
    frame_ms = fps > 0 ? 1000 / fps : 0;
    fprintf(stderr, "phdoom: panel %p fps=%d wdog=%d\n", (void *)panel, fps, wdfd >= 0);
}

void DG_DrawFrame(void)
{
    const uint8_t *src = (const uint8_t *)DG_ScreenBuffer;
    uint64_t start = now_ms();
    int py, px;

    if (palette_changed) { build_qtab(); palette_changed = false; }
    nf_cnt++;
    if (dumpframe && nf_cnt == dumpframe) {
        int fd = open("/tmp/frame.raw", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {
            ssize_t wr = write(fd, DG_ScreenBuffer, 320 * 200);
            (void)wr;
            close(fd);
            fprintf(stderr, "phdoom: dumped frame %d\n", nf_cnt);
        }
    }

    for (py = 0; py < OUT_H; py++) {
        const uint8_t *row = src + symap[py] * 320;
        volatile uint16_t *dst = panel + py * PANEL_U16_STRIDE;
        int bb = (py & 3) * 4;
        for (px = 0; px < OUT_W; px++)
            dst[px] = qtab[bb + (px & 3)][row[sxmap[px]]];
    }
    push_frame();
    {
        uint64_t w = now_ms() - start;
        if (nf_cnt == 1 || nf_cnt % 10 == 0)
            fprintf(stderr, "phdoom: frame %d write+push=%llums\n", nf_cnt,
                    (unsigned long long)w);
        if (maxframes && nf_cnt >= maxframes) {
            fprintf(stderr, "phdoom: %d frames done\n", nf_cnt);
            exit(0);
        }
    }

    {
        static uint64_t last_bl_ms = 0;
        if (start - last_bl_ms > 10000) {
            ioctl(fbfd, BL_IOCTL, 1);   // keep backlight on (mphone dims on idle)
            last_bl_ms = start;
        }
    }
    if (wdfd >= 0 && start - last_wdog_ms > 20000) {
        ssize_t n = write(wdfd, "1", 1);
        (void)n;
        last_wdog_ms = start;
    }
    if (frame_ms) {
        uint64_t el = now_ms() - start;
        if (el < frame_ms) DG_SleepMs((uint32_t)(frame_ms - el));
    }
    last_frame_ms = start;
}

void DG_SleepMs(uint32_t ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

uint32_t DG_GetTicksMs(void)
{
    return (uint32_t)now_ms();
}

int DG_GetKey(int *pressed, unsigned char *key)
{
    static uint8_t rb[4];
    static int rn = 0;
    uint8_t buf[64];
    ssize_t n;
    int i;

    if (kbd >= 0) {
        while ((n = read(kbd, buf, sizeof buf)) > 0) {
            for (i = 0; i < n; i++) {
                rb[rn++] = buf[i];
                if (rn == 4) {
                    uint16_t code = rb[0] | (rb[1] << 8);
                    int act = rb[2] | (rb[3] << 8);
                    if (code == 20 || code == 21)
                    {   // volume keys (captured live: 20=up, 21=down):
                        // DOOM master volume, mphone is frozen
                        if (act == 1)
                            phone_SoundAdjustVolume(code == 20 ? 8 : -8);
                    }
                    else
                        push_key(code, act == 1 || act == 4);
                    rn = 0;
                }
            }
        }
    }
    if (qh == qt) return 0;
    *key = qkey[qh];
    *pressed = qpr[qh];
    qh = (qh + 1) % KQ;
    return 1;
}

void DG_SetWindowTitle(const char *title)
{
    (void)title;
}

// -keys: raw capture mode (like phkeys) to discover unmapped codes
static int keys_mode(void)
{
    uint8_t rec[4];
    kbd = open("/dev/input/event0", O_RDONLY);
    if (kbd < 0) { perror("event0"); return 1; }
    printf("press keys, Ctrl-C to stop\n");
    for (;;) {
        ssize_t n = read(kbd, rec, 4);
        if (n != 4) break;
        printf("code=%-5d act=%d\n", rec[0] | (rec[1] << 8), rec[2] | (rec[3] << 8));
        fflush(stdout);
        usleep(100000);
    }
    return 0;
}

int main(int argc, char **argv)
{
    int i;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-fps") && i + 1 < argc) fps = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-wdog")) want_wdog = 1;
        else if (!strcmp(argv[i], "-maxframes") && i + 1 < argc)
            maxframes = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-dumpframe") && i + 1 < argc)
            dumpframe = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-gain") && i + 1 < argc)
            cgain = atof(argv[++i]);
        else if (!strcmp(argv[i], "-inv")) cinv = 1;
        else if (!strcmp(argv[i], "-sound")) phone_sound_wanted = 1;
        else if (!strcmp(argv[i], "-keys")) return keys_mode();
    }
    doomgeneric_Create(argc, argv);
    for (;;)
        doomgeneric_Tick();
    return 0;
}
