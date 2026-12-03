//
// i_phonesound_alsa.c — sound module for the Cisco CP-8845 (SIP).
//
// Same DMX voice mixer as the 7841 module (i_phonesound.c), but the sink is
// different: the 8845 has no ms ExtPlay, and ms itself holds the
// main-speaker PCM (hw:0,2). The free device is aux-speaker1 (hw:0,3), which
// becomes audible once its DSP routing enum is set:
//   numid 30/31 'aux-speaker1-mono-left/right Select' -> 1 (handsfree-spkr)
// (verified live: 880 Hz beeps heard clearly through the speakerphone).
// Mixer volume numid 32/33 (0..63 dB-ish) is lowered to SND_MIX_VOL at init
// and restored to its factory 63 on shutdown; the Select enums go back to
// None (0) so ms keeps the audio tree as it found it.
//
// Sink process: aplay -q -D hw:0,3 -f S16_LE -r 16000 -c 1 -t raw -
// reading our pipe. Silent unless phone_sound_wanted != 0 (default on;
// -nosound disables).
//

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <math.h>
#include <stdint.h>
#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <signal.h>
#include <sys/wait.h>

#include "i_sound.h"
#include "w_wad.h"
#include "z_zone.h"

extern int phone_sound_wanted; // set by -nosound in doomgeneric_8845.c
#define MUSIC_GAIN 1024 // OPL bed gain (8x); dbopl peaks ~6% FS per note
extern int phone_opl_ncb(void);
extern void phone_opl_render(int16_t *mono, int nsamples); // opl_shim.c

#define SND_DEV      "hw:0,3"
#define SND_SEL_L    30            // aux-speaker1-mono-left Select
#define SND_SEL_R    31
#define SND_VOL_L    32            // aux-speaker1-mono-left Playback Volume
#define SND_VOL_R    33
#define SND_SEL_VAL  1             // handsfree-spkr
#define SND_MIX_VOL  48            // ~ -15 dB during play (factory 63)

#define NUM_VOICES 12
#define SFX_RATE   11025
#define DEV_RATE   16000
#define FRAME_SAMP 320              // 20 ms @ 16 kHz
#define FRAME_BYTES (FRAME_SAMP * 2)    // mono S16
#define FRAME_MS   20

typedef struct
{
    int16_t *pcm;
    int len;
} sfxdata_t;

typedef struct
{
    int16_t *data;
    int len;
    unsigned pos;      // 16.16 fixed point into data
    int vol;           // 0..127
    int sepl, sepr;    // 0..127
    int active;
    int handle;
} voice_t;

static voice_t voices[NUM_VOICES];
static pthread_mutex_t vlock = PTHREAD_MUTEX_INITIALIZER;
static int sndfd = -1, mix_running = 0, hnd_ctr = 0;
static pid_t aplay_pid = -1;
static pthread_t mixer_tid;
static unsigned long st_frames = 0, st_slow = 0, st_late = 0;
static volatile int master_gain = 127; // master volume 0..127

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void amixer(int numid, int val)
{
    char cmd[96];
    snprintf(cmd, sizeof(cmd),
             "amixer -c 0 cset numid=%d %d >/dev/null 2>&1", numid, val);
    system(cmd);
}

static void *mixer_thread(void *arg)
{
    unsigned char buf[FRAME_BYTES];
    int16_t *mix = (int16_t *)buf;
    unsigned step = (unsigned)(((long long)SFX_RATE << 16) / DEV_RATE);
    uint64_t next; int v, i;

    (void)arg;
    {
        struct sched_param sp;
        sp.sched_priority = 10;
        if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) != 0)
            nice(-15);
    }
    next = now_ms();
    while (mix_running)
    {
        uint64_t t0 = now_ms();
        memset(buf, 0, sizeof(buf));
        pthread_mutex_lock(&vlock);
        for (v = 0; v < NUM_VOICES; v++)
        {
            voice_t *vc = &voices[v];
            if (!vc->active)
                continue;
            for (i = 0; i < FRAME_SAMP; i++)
            {
                unsigned idx = vc->pos >> 16;
                int s, g, c;
                if ((int)idx >= vc->len)
                {
                    vc->active = 0;
                    break;
                }
                vc->pos += step;
                g = (vc->sepl + vc->sepr) / 2;
                s = vc->data[idx] * vc->vol / 127 * g / 127;
                c = s + mix[i];
                if (c > 32767) c = 32767;
                if (c < -32768) c = -32768;
                mix[i] = (int16_t)c;
            }
        }
        pthread_mutex_unlock(&vlock);
        {   // OPL music bed (silence when no song is playing)
            static int16_t mbuf[FRAME_SAMP];
            phone_opl_render(mbuf, FRAME_SAMP);
            for (i = 0; i < FRAME_SAMP; i++)
            {
                int c = mix[i] + mbuf[i] * MUSIC_GAIN / 128;
                if (c > 32767) c = 32767;
                if (c < -32768) c = -32768;
                mix[i] = (int16_t)c;
            }
        }
        if (master_gain != 127)
            for (i = 0; i < FRAME_SAMP; i++)
                mix[i] = (int16_t)(mix[i] * master_gain / 127);

        {   // one 640-byte frame per write, absolute 20 ms pacing
            int off = 0;
            while (off < FRAME_BYTES)
            {
                int n = write(sndfd, buf + off, FRAME_BYTES - off);
                if (n <= 0)
                {
                    if (errno == EINTR) continue;
                    if (errno == EAGAIN || errno == EWOULDBLOCK)
                    {   // aplay buffer full: wait for drain, keep stream
                        struct pollfd pfd;
                        pfd.fd = sndfd; pfd.events = POLLOUT;
                        if (poll(&pfd, 1, 500) > 0) continue;
                    }
                    if (errno != EPIPE)
                        perror("phonesound: sink write");
                    mix_running = 0;      // aplay gone or wedged > 0.5 s
                    break;
                }
                off += n;
            }
        }
        {
            long el;
            st_frames++;
            if (now_ms() - t0 > 20) st_slow++;
            next += FRAME_MS;
            el = (long)(next - now_ms());
            if (el > 0) usleep((unsigned)(el * 1000));
            else { next = now_ms(); st_late++; }
            if ((st_frames % 500) == 0)
                fprintf(stderr, "phonesound: frames=%lu slow=%lu late=%lu\n",
                        st_frames, st_slow, st_late);
        }
    }
    return NULL;
}

static int phone_GetSfxLumpNum(sfxinfo_t *sfx);
void phone_SoundAdjustVolume(int delta)
{
    int g = master_gain + delta;
    if (g < 0) g = 0;
    if (g > 127) g = 127;
    master_gain = g;
    fprintf(stderr, "phonesound: volume %d/127\n", g);
}


static sfxdata_t *load_sfx(sfxinfo_t *sfx)
{
    sfxdata_t *d;
    byte *raw;
    int lump, len, i;

    if (sfx->driver_data)
        return (sfxdata_t *)sfx->driver_data;
    // Do NOT trust sfx->lumpnum: this port leaves it 0 (= PLAYPAL) unless we
    // resolve it ourselves, which made every sfx play the palette as audio.
    lump = phone_GetSfxLumpNum(sfx);
    if (lump < 0)
        return NULL;
    len = W_LumpLength(lump) - 8; // 2-byte format + 2-byte rate + 4 pad
    if (len <= 0)
        return NULL;
    raw = W_CacheLumpNum(lump, PU_STATIC);
    d = (sfxdata_t *)malloc(sizeof(sfxdata_t));
    d->pcm = (int16_t *)malloc((size_t)len * 2);
    for (i = 0; i < len; i++)
        d->pcm[i] = (int16_t)((raw[8 + i] - 128) << 8);
    d->len = len;
    W_ReleaseLumpNum(lump);
    sfx->driver_data = d;
    return d;
}

static int start_aplay(void)
{
    int fds[2];
    pid_t pid;

    if (pipe(fds) < 0) { perror("phonesound: pipe"); return -1; }
    pid = fork();
    if (pid < 0) { perror("phonesound: fork"); close(fds[0]); close(fds[1]); return -1; }
    if (pid == 0)
    {
        close(fds[1]);
        dup2(fds[0], 0);
        close(fds[0]);
        execl("/usr/bin/aplay", "aplay", "-q", "-D", SND_DEV,
              "-f", "S16_LE", "-r", "16000", "-c", "1", "-t", "raw", "-",
              (char *)NULL);
        _exit(127);
    }
    close(fds[0]);
    sndfd = fds[1];
    aplay_pid = pid;
    usleep(600 * 1000);   // let aplay + the HAL bring the stream up
    if (waitpid(pid, NULL, WNOHANG) == pid)
    {   // aplay died immediately (bad device/format)
        fprintf(stderr, "phonesound: aplay exited immediately\n");
        close(sndfd); sndfd = -1; aplay_pid = -1;
        return -1;
    }
    return 0;
}

static boolean phone_Init(boolean use_sfx_prefix)
{
    (void)use_sfx_prefix;
    if (!phone_sound_wanted)
        return false;
    signal(SIGPIPE, SIG_IGN);   // aplay death must not kill the game
    amixer(SND_SEL_L, SND_SEL_VAL);
    amixer(SND_SEL_R, SND_SEL_VAL);
    amixer(SND_VOL_L, SND_MIX_VOL);
    amixer(SND_VOL_R, SND_MIX_VOL);
    if (start_aplay() != 0)
    {
        amixer(SND_SEL_L, 0);
        amixer(SND_SEL_R, 0);
        return false;
    }
    mix_running = 1;
    pthread_create(&mixer_tid, NULL, mixer_thread, NULL);
    fprintf(stderr, "phonesound: %s @ %d Hz mono (aplay pid %d)\n",
            SND_DEV, DEV_RATE, (int)aplay_pid);
    {   // startup self-test blip through our own mixer
        static int16_t blip[2756]; // 0.25 s @ 11025
        int i;
        for (i = 0; i < 2756; i++)
            blip[i] = (int16_t)(6000.0 * sin(2.0 * 3.14159265 * 880.0 * i / SFX_RATE));
        pthread_mutex_lock(&vlock);
        voices[0].data = blip; voices[0].len = 2756; voices[0].pos = 0;
        voices[0].vol = 127; voices[0].sepl = voices[0].sepr = 127;
        voices[0].active = 1; voices[0].handle = ++hnd_ctr;
        pthread_mutex_unlock(&vlock);
    }
    return true;
}

static void phone_Shutdown(void)
{
    if (mix_running)
    {
        mix_running = 0;
        pthread_join(mixer_tid, NULL);
    }
    if (sndfd >= 0)
        close(sndfd);          // aplay sees EOF, drains and exits
    sndfd = -1;
    if (aplay_pid > 0)
    {
        int st, tries = 20;    // grace ~2 s, then kill
        while (tries-- > 0 && waitpid(aplay_pid, &st, WNOHANG) == 0)
            usleep(100 * 1000);
        if (tries < 0) { kill(aplay_pid, SIGTERM); waitpid(aplay_pid, &st, 0); }
        aplay_pid = -1;
    }
    amixer(SND_VOL_L, 63);
    amixer(SND_VOL_R, 63);
    amixer(SND_SEL_L, 0);
    amixer(SND_SEL_R, 0);
}

static int phone_GetSfxLumpNum(sfxinfo_t *sfx)
{
    char name[9];
    snprintf(name, sizeof(name), "DS%s", sfx->name);
    return W_CheckNumForName(name);
}

static void phone_Update(void)
{
}

static void phone_UpdateSoundParams(int handle, int vol, int sep)
{
    int v;
    pthread_mutex_lock(&vlock);
    for (v = 0; v < NUM_VOICES; v++)
        if (voices[v].active && voices[v].handle == handle)
        {
            voices[v].vol = vol;
            if (sep == 128 || sep < 0 || sep > 127)
                voices[v].sepl = voices[v].sepr = 127;
            else
            {
                voices[v].sepl = 127 - sep;
                voices[v].sepr = sep;
            }
            break;
        }
    pthread_mutex_unlock(&vlock);
}

static int phone_StartSound(sfxinfo_t *sfx, int channel, int vol, int sep)
{
    sfxdata_t *d = load_sfx(sfx);
    voice_t *v = NULL;
    int i;

    (void)channel;
    if (!d)
        return -1;
    pthread_mutex_lock(&vlock);
    for (i = 0; i < NUM_VOICES; i++)
        if (!voices[i].active) { v = &voices[i]; break; }
    if (!v) // steal oldest
    {
        v = &voices[0];
        for (i = 1; i < NUM_VOICES; i++)
            if (voices[i].handle < v->handle) v = &voices[i];
    }
    v->data = d->pcm;
    v->len = d->len;
    v->pos = 0;
    v->vol = vol;
    if (sep == 128 || sep < 0 || sep > 127)
        v->sepl = v->sepr = 127;
    else
    {
        v->sepl = 127 - sep;
        v->sepr = sep;
    }
    v->active = 1;
    v->handle = ++hnd_ctr;
    pthread_mutex_unlock(&vlock);
    return v->handle;
}

static void phone_StopSound(int handle)
{
    int v;
    pthread_mutex_lock(&vlock);
    for (v = 0; v < NUM_VOICES; v++)
        if (voices[v].active && voices[v].handle == handle)
            voices[v].active = 0;
    pthread_mutex_unlock(&vlock);
}

static boolean phone_SoundIsPlaying(int handle)
{
    int v;
    boolean r = false;
    pthread_mutex_lock(&vlock);
    for (v = 0; v < NUM_VOICES; v++)
        if (voices[v].active && voices[v].handle == handle) { r = true; break; }
    pthread_mutex_unlock(&vlock);
    return r;
}

static void phone_CacheSounds(sfxinfo_t *sounds, int num)
{
    int i;
    for (i = 0; i < num; i++)
        load_sfx(&sounds[i]);
}

static snddevice_t phone_sound_devices[] =
{
    SNDDEVICE_SB,
};

sound_module_t phone_sound_module =
{
    phone_sound_devices,
    arrlen(phone_sound_devices),
    phone_Init,
    phone_Shutdown,
    phone_GetSfxLumpNum,
    phone_Update,
    phone_UpdateSoundParams,
    phone_StartSound,
    phone_StopSound,
    phone_SoundIsPlaying,
    phone_CacheSounds,
};

