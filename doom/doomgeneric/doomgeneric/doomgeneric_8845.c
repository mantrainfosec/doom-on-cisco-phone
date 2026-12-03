// doomgeneric backend for the Cisco CP-8845 IP phone (SIP firmware).
//
// Video:  engine renders 320x200 palette indices (CMAP256) -> XRGB32 via a
//         256-entry LUT -> one DispmanX resource (format 15, 320x200, pitch
//         w*4) on display 0, scaled by the VC4 hardware to the 800x480
//         panel. The element sits on a layer ABOVE the Java UI, so the phone
//         keeps running underneath. /dev/fb0 is deliberately NOT used: the fb
//         surface is covered by the UI's own dispmanx element (verified:
//         writing fb0 is invisible). See docs/CP8845.md.
//         WHY FORMAT 15: the -testrect dot probe pinned it — format 15 (the
//         same one the stock `screenshot` tool uses) is 32bpp XRGB8888
//         (0xAARRGGBB) and displays pixel-exact with pitch w*4. Format 5 is
//         NOT 32bpp ARGB on this BSP (renders sheared garbage and can wedge
//         the VC for all clients).
// Input:  /dev/input/event0 = "kona-keypad", STANDARD evdev 16-byte records
//         (u32 tv_sec, u32 tv_usec, u16 type, u16 code, u32 value) — unlike
//         the 7841's custom 4-byte keypad records. The Java app reads the
//         same node; evdev broadcasts, both readers coexist.
// Sound:  none yet (dummy i_sound) — ALSA plan in docs/CP8845.md §3.
//
// usage: phdoom -iwad /tmp/doom1.wad [-fps N] [-layer N] [-dev PATH]
//               [-info] [-keys] [-testrect SEC] [-maxframes N]

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <sys/time.h>
#include <signal.h>
#include <sys/ioctl.h>
#ifndef EVIOCGRAB
#define EVIOCGRAB 0x40044590 /* _IOW('E', 0x90, int) */
#endif
#include <sys/types.h>

#include "doomgeneric.h"
#include "doomkeys.h"
#include "vc_dispmanx_min.h"
#include "i_video.h" // struct color colors[256], palette_changed (CMAP256)

#define DOOM_W 320
#define DOOM_H 200
#define OUT_W  800
#define OUT_H  480
#define FMT15  15   // 32bpp, low byte = red (0xAABBGGRR); see build_lut()

static int kbd = -1, fps = 20, maxframes = 0, layer = 10;
int phone_sound_wanted = 1;  // -nosound mutes (i_phonesound_alsa.c)
extern void phone_SoundAdjustVolume(int delta);
extern void I_ShutdownSound(void);   // restores ALSA mixer + reaps aplay
static int nf_cnt = 0;
static uint32_t frame_ms;

// dispmanx state
static DISPMANX_DISPLAY_HANDLE_T disp = -1;
static DISPMANX_RESOURCE_HANDLE_T res = -1;
static DISPMANX_ELEMENT_HANDLE_T elem = -1;
static uint32_t *fb;             // 320x200 BGRA staging
static uint32_t lut[256];
static VC_RECT_T full_src;       // {0,0,320,200} raw px for write_data

static uint64_t now_ms(void)
{
    // gettimeofday, not clock_gettime: the container's glibc 2.41 headers
    // redirect clock_gettime to __clock_gettime64 (64-bit time_t transition)
    // which the phone's glibc 2.13 does not have.
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

// ---- key ring (same shape as the 7841 backend) ----
#define KQ 64
static unsigned char qkey[KQ];
static unsigned char qpr[KQ];
static int qh, qt;

static void push_one(int k, int pressed)
{
    int nt = (qt + 1) % KQ;
    if (nt == qh) return; // drop on overflow
    qkey[qt] = (unsigned char)k;
    qpr[qt] = (unsigned char)pressed;
    qt = nt;
}

// kona-keypad keycodes — CAPTURED LIVE on the device (phdoom -keys):
// dial 1..9 -> codes 1..9, * -> 10, # -> 11, 0 -> 254, Back -> 251,
// Menu -> 16, nav pad up/down/left/right -> 29/30/31/32,
// Select -> 17, Fire button -> 250.
// Controls: nav pad or 2/5/4/6 move, 1/3/7/9 strafe, Fire or * shoot,
// Select use/enter, 0 run, Back/Menu Esc.
static int map_key(int code)
{
    switch (code) {
    case 2:  case 29: return KEY_UPARROW;    // dial 2 / nav up   forward
    case 5:  case 30: return KEY_DOWNARROW;  // dial 5 / nav down backward
    case 4:  case 31: return KEY_LEFTARROW;  // dial 4 / nav lt   turn left
    case 6:  case 32: return KEY_RIGHTARROW; // dial 6 / nav rt   turn right
    case 7:  return KEY_HOME;       // dial 7   fwd + left
    case 9:  return KEY_PGDN;       // dial 9   back + right
    case 1:  return KEY_END;        // dial 1   back + left
    case 3:  return KEY_PGUP;       // dial 3   fwd + right
    case 10: return KEY_FIRE;       // dial '*'     fire
    case 250: return KEY_FIRE;      // Fire button
    case 254: return KEY_RSHIFT;    // dial 0     run
    case 251: return KEY_ESCAPE;    // Back
    case 16: return KEY_ESCAPE;     // Menu
    default: return 0;
    }
}

static uint8_t key_phys_down[256];

static void push_key(int code, int pressed)
{
    if (code < 0 || code >= 256) return;
    if (code == 17) { // Select: USE in-game, ENTER in menus (like 7841's '#')
        if (pressed == (int)key_phys_down[17]) return;
        key_phys_down[17] = (uint8_t)pressed;
        push_one(KEY_USE, pressed);
        push_one(KEY_ENTER, pressed);
        return;
    }
    int k = map_key(code);
    if (!k) return;
    if (pressed == (int)key_phys_down[code]) return; // dedupe auto-repeat
    key_phys_down[code] = (uint8_t)pressed;
    push_one(k, pressed);
}

// ---- dispmanx ----
static int dm_init(void)
{
    uint32_t inst = 0, conn = 0, aw = 0;
    int r;

    vcos_init();
    if ((r = vchi_initialise(&inst)) != 0) {
        fprintf(stderr, "vchi_initialise -> %d\n", r);
        return -1;
    }
    if ((r = vchi_connect(0, 0, inst)) != 0) {
        fprintf(stderr, "vchi_connect -> %d\n", r);
        return -1;
    }
    if ((r = vc_vchi_dispmanx_init(inst, &conn, 1)) != 0) {
        fprintf(stderr, "vc_vchi_dispmanx_init -> %d\n", r);
        return -1;
    }
    disp = vc_dispmanx_display_open(0);
    if (disp < 0) { fprintf(stderr, "display_open failed\n"); return -1; }
    res = vc_dispmanx_resource_create(FMT15, DOOM_W, DOOM_H, &aw);
    if (res < 0) { fprintf(stderr, "resource_create failed\n"); return -1; }
    vc_dispmanx_rect_set(&full_src, 0, 0, DOOM_W, DOOM_H);
    fprintf(stderr, "phdoom8845: dispmanx up\n");
    return 0;
}

static void dm_show_element(void)
{
    DISPMANX_UPDATE_HANDLE_T u = vc_dispmanx_update_start(0);
    VC_RECT_T dst, src16;
    DISPMANX_ALPHA_T alpha;
    vc_dispmanx_rect_set(&dst, 0, 0, OUT_W, OUT_H);
    // src_rect is 16.16 fixed-point (verified against libkhronos.so, the
    // device's own EGL impl, which shifts w/h left 16; dest_rect stays raw px)
    vc_dispmanx_rect_set(&src16, 0, 0, DOOM_W << 16, DOOM_H << 16);
    memset(&alpha, 0, sizeof alpha);
    alpha.type = DISPMANX_FLAGS_ALPHA_FIXED_ALL_PIXELS;
    alpha.opacity = 255;
    elem = vc_dispmanx_element_add(u, disp, layer, &dst, res, &src16,
                                   DISPMANX_NO_ROTATE, &alpha, 0, 0);
    vc_dispmanx_update_submit_sync(u);
    fprintf(stderr, "phdoom8845: element on layer %d -> %dx%d\n", layer, OUT_W, OUT_H);
}

static void dm_cleanup(void)
{
    if (elem >= 0) {
        DISPMANX_UPDATE_HANDLE_T u = vc_dispmanx_update_start(0);
        vc_dispmanx_element_remove(u, elem);
        vc_dispmanx_update_submit_sync(u);
        elem = -1;
    }
    if (res >= 0) { vc_dispmanx_resource_delete(res); res = -1; }
    if (fb) { free(fb); fb = NULL; }
    if (disp >= 0) { vc_dispmanx_display_close(disp); disp = -1; }
    vc_dispmanx_stop();
}

static void on_signal(int sig)
{
    (void)sig;
    dm_cleanup();
    I_ShutdownSound();
    _exit(0);
}

// ---- doomgeneric API ----
extern boolean palette_changed; // set by i_video.c when PLAYPAL loads

static void build_lut(void)
{
    int i;
    // Format 15 words are interpreted with the LOW byte as red on this
    // panel (verified on device: XRGB-order LUT showed red<->blue swapped).
    // So store 0xFF<<24 | b<<16 | g<<8 | r.
    for (i = 0; i < 256; i++)
        lut[i] = 0xFF000000u | ((uint32_t)colors[i].b << 16) |
                 ((uint32_t)colors[i].g << 8) | (uint32_t)colors[i].r;
}

void DG_Init(void)
{
    setbuf(stderr, NULL);
    if (dm_init() != 0) exit(1);
    fb = calloc(DOOM_W * DOOM_H, 4);
    if (!fb) { perror("fb"); exit(1); }
    kbd = open("/dev/input/event0", O_RDONLY | O_NONBLOCK);
    if (kbd < 0) perror("open event0 (no input)");
    else { // exclusive grab: the Java UI must not react to game key presses
        int grab = 1;
        if (ioctl(kbd, EVIOCGRAB, &grab) < 0) perror("EVIOCGRAB");
    }
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    frame_ms = fps > 0 ? 1000 / fps : 0;
}

void DG_DrawFrame(void)
{
    const uint8_t *src = (const uint8_t *)DG_ScreenBuffer;
    uint64_t start = now_ms();
    int i;

    if (palette_changed) { build_lut(); palette_changed = false; }
    for (i = 0; i < DOOM_W * DOOM_H; i++)
        fb[i] = lut[src[i]];
    vc_dispmanx_resource_write_data(res, FMT15, DOOM_W * 4, fb, &full_src);
    nf_cnt++;
    if (maxframes && nf_cnt >= maxframes) {
        fprintf(stderr, "phdoom8845: %d frames done\n", nf_cnt);
        dm_cleanup();
        I_ShutdownSound();
        exit(0);
    }
    if (frame_ms) {
        uint64_t el = now_ms() - start;
        if (el < frame_ms) DG_SleepMs((uint32_t)(frame_ms - el));
    }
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
    // standard evdev: struct input_event on 32-bit ARM = 16 bytes
    struct { uint32_t s, us; uint16_t type, code; int32_t value; } ev;
    ssize_t n;

    while (kbd >= 0 && (n = read(kbd, &ev, sizeof ev)) == (ssize_t)sizeof ev) {
        if (ev.type == 1) { // EV_KEY
            if (ev.value == 1 && (ev.code == 20 || ev.code == 21))
                phone_SoundAdjustVolume(ev.code == 20 ? 8 : -8); // vol rocker
            else
                push_key(ev.code, ev.value != 0);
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

// ---- utility modes ----
static const char *dev_path = "/dev/input/event0";

static int info_mode(void)
{
    DISPMANX_MODEINFO_T info;
    int r;
    if (dm_init() != 0) return 1;
    r = vc_dispmanx_display_get_info(disp, &info);
    printf("display 0: get_info=%d %dx%d\n", r, info.width, info.height);
    dm_cleanup();
    return 0;
}

static int keys_mode(void)
{
    struct { uint32_t s, us; uint16_t type, code; int32_t value; } ev;
    kbd = open(dev_path, O_RDONLY);
    if (kbd < 0) { perror(dev_path); return 1; }
    { int grab = 1; if (ioctl(kbd, EVIOCGRAB, &grab) < 0) perror("EVIOCGRAB"); }
    printf("reading %s (standard evdev); press keys, Ctrl-C to stop\n", dev_path);
    for (;;) {
        ssize_t n = read(kbd, &ev, sizeof ev);
        if (n != (ssize_t)sizeof ev) { if (n < 0 && errno == EINTR) break; usleep(20000); continue; }
        if (ev.type == 1 || ev.type == 4)
            printf("type=%d code=%-5d value=%d\n", ev.type, ev.code, ev.value);
        fflush(stdout);
    }
    return 0;
}

// -testrect SEC: mapping probe through the real render path. Pattern P(x,y)
// on the 320x200 source: cyan block TL, white dot at (200..220, 20..40),
// yellow block BR. On the 800x480 screen the dot must land at ~(525,72).
static int testrect_mode(int sec)
{
    int x, y;
    if (dm_init() != 0) return 1;
    fb = calloc(DOOM_W * DOOM_H, 4);
    if (!fb) { perror("fb"); return 1; }
    for (y = 0; y < DOOM_H; y++)
        for (x = 0; x < DOOM_W; x++) {
            uint32_t c = 0xFF808080;
            if (x < 40 && y < 40) c = 0xFF00FFFF;                         // cyan TL
            if (x >= 200 && x < 220 && y >= 20 && y < 40) c = 0xFFFFFFFF; // dot
            if (x >= 280 && y >= 160) c = 0xFFFFFF00;                     // yellow BR
            fb[y * DOOM_W + x] = c;
        }
    vc_dispmanx_resource_write_data(res, FMT15, DOOM_W * 4, fb, &full_src);
    dm_show_element();
    fprintf(stderr, "testrect: dot probe (cyan TL, white dot src(210,30), yellow BR) for %d s\n", sec);
    sleep(sec);
    dm_cleanup();
    return 0;
}

int main(int argc, char **argv)
{
    int i;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-fps") && i + 1 < argc) fps = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-maxframes") && i + 1 < argc)
            maxframes = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-layer") && i + 1 < argc)
            layer = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-dev") && i + 1 < argc)
            dev_path = argv[++i];
        else if (!strcmp(argv[i], "-info")) return info_mode();
        else if (!strcmp(argv[i], "-keys")) return keys_mode();
        else if (!strcmp(argv[i], "-nosound")) phone_sound_wanted = 0;
        else if (!strcmp(argv[i], "-testrect"))
            return testrect_mode(i + 1 < argc ? atoi(argv[++i]) : 3);
    }
    doomgeneric_Create(argc, argv);
    dm_show_element();   // after Create so the palette is loaded first
    for (;;)
        doomgeneric_Tick();
    return 0;
}
