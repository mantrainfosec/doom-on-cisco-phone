//
// Copyright(C) 2026 Phone DOOM project
//
// OPL shim: implements the opl.h API (see opl.h) using Nuked-OPL3 (opl3.c).
// There is no timer thread. The phone sound mixer calls phone_opl_render()
// once per audio frame; that advances a virtual microsecond clock, fires any
// due callbacks (which is how i_oplmusic.c schedules MIDI events), then asks
// Nuked-OPL3 to produce the samples. A recursive mutex serialises the game
// thread (PlaySong/StopSong/register writes) against the mixer thread.
//

#include <stdlib.h>
#include <string.h>
#include <pthread.h>

#include "opl.h"

/* dbopl_glue.cpp */
void phone_opl_emu_reset(unsigned rate);
void phone_opl_emu_write(int reg, int val);
void phone_opl_emu_gen(int16_t *mono, int n);

#define PHONE_OPL_RATE 48000   // internal render rate
#define PHONE_MIX_DEFAULT 16000 // default output rate (7841 sink); the
static int phone_mix_rate = PHONE_MIX_DEFAULT; // callback clock tracks this
// 8845 raises it to 48000 via phone_opl_set_mix_rate()
#define MAX_CB         32      // i_oplmusic schedules ~1 callback per track
#define SUB_BLOCK      32      // samples per render sub-step (callback jitter)

typedef struct
{
    uint64_t dl;        // absolute deadline in virtual microseconds
    opl_callback_t cb;
    void *data;
    int used;
} cb_t;

static unsigned rate = PHONE_OPL_RATE;
static uint64_t vt_us;
static cb_t cbs[MAX_CB];
static int ncb;
static int paused;
static pthread_mutex_t mtx;
static int inited;

void OPL_Lock(void)   { if (inited) pthread_mutex_lock(&mtx); }
void OPL_Unlock(void) { if (inited) pthread_mutex_unlock(&mtx); }

opl_init_result_t OPL_Init(unsigned int port_base)
{
    pthread_mutexattr_t at;
    (void) port_base;
    pthread_mutexattr_init(&at);
    pthread_mutexattr_settype(&at, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&mtx, &at);
    pthread_mutexattr_destroy(&at);
    inited = 1;
    phone_opl_emu_reset(rate);
    vt_us = 0;
    ncb = 0;
    memset(cbs, 0, sizeof(cbs));
    return OPL_INIT_OPL2;
}

void OPL_Shutdown(void)
{
    OPL_ClearCallbacks();
    if (inited) { pthread_mutex_destroy(&mtx); inited = 0; }
}

// The mixer owns the real rate (16000); ignore the caller's request so the
// chip's envelope/timer math matches the rate we actually render at.
void OPL_SetSampleRate(unsigned int r) { (void) r; }

void OPL_WriteRegister(int reg, int value)
{
    pthread_mutex_lock(&mtx);
    phone_opl_emu_write(reg, value);
    pthread_mutex_unlock(&mtx);
}

void OPL_WritePort(opl_port_t port, unsigned int value)
{
    static unsigned latch;
    if (port == OPL_REGISTER_PORT)
        latch = value;
    else
        OPL_WriteRegister((int) latch, (int) value);
}

void OPL_InitRegisters(int opl3)
{
    int r;
    for (r = OPL_REGS_LEVEL; r <= OPL_REGS_LEVEL + OPL_NUM_OPERATORS; ++r)
        OPL_WriteRegister(r, 0x3f);
    for (r = OPL_REGS_ATTACK; r <= OPL_REGS_WAVEFORM + OPL_NUM_OPERATORS; ++r)
        OPL_WriteRegister(r, 0x00);
    for (r = 1; r < OPL_REGS_LEVEL; ++r)
        OPL_WriteRegister(r, 0x00);
    OPL_WriteRegister(OPL_REG_TIMER_CTRL, 0x60);
    OPL_WriteRegister(OPL_REG_TIMER_CTRL, 0x80);
    OPL_WriteRegister(OPL_REG_WAVEFORM_ENABLE, 0x20);
    OPL_WriteRegister(OPL_REG_FM_MODE, 0x40);
    if (opl3)
        OPL_WriteRegister(OPL_REG_NEW, 0x01);
}

void OPL_SetCallback(uint64_t us, opl_callback_t callback, void *data)
{
    int i, slot = -1;
    pthread_mutex_lock(&mtx);
    for (i = 0; i < MAX_CB; i++)
        if (!cbs[i].used) { slot = i; break; }
    if (slot < 0)   // full: evict the latest deadline
    {
        slot = 0;
        for (i = 1; i < MAX_CB; i++)
            if (cbs[i].dl > cbs[slot].dl) slot = i;
    }
    else
        ncb++;
    cbs[slot].dl = vt_us + us;
    cbs[slot].cb = callback;
    cbs[slot].data = data;
    cbs[slot].used = 1;
    pthread_mutex_unlock(&mtx);
}

void OPL_AdjustCallbacks(float factor)
{
    int i;
    pthread_mutex_lock(&mtx);
    for (i = 0; i < MAX_CB; i++)
        if (cbs[i].used && cbs[i].dl > vt_us)
            cbs[i].dl = vt_us + (uint64_t) ((double) (cbs[i].dl - vt_us) * factor);
    pthread_mutex_unlock(&mtx);
}

void OPL_ClearCallbacks(void)
{
    pthread_mutex_lock(&mtx);
    memset(cbs, 0, sizeof(cbs));
    ncb = 0;
    pthread_mutex_unlock(&mtx);
}

void OPL_SetPaused(int p) { paused = p; }

int phone_opl_active(void) { return ncb > 0 && !paused; }
int phone_opl_ncb(void) { return ncb; }
void phone_opl_set_mix_rate(int rate)
{
    if (rate == 16000 || rate == 48000) phone_mix_rate = rate;
}

void phone_opl_render(int16_t *mono, int nsamples)
{
    if (!inited || ncb <= 0 || paused)
    {
        memset(mono, 0, (size_t) nsamples * sizeof(int16_t));
        return;
    }
    while (nsamples > 0)
    {
        int s = nsamples > SUB_BLOCK ? SUB_BLOCK : nsamples;
        int i, best;
        vt_us += (uint64_t) s * 1000000ULL / (unsigned) phone_mix_rate;

        // Fire every callback whose deadline has passed (callbacks re-arm
        // themselves via OPL_SetCallback; they lock the mutex internally).
        for (;;)
        {
            opl_callback_t cb; void *d;
            pthread_mutex_lock(&mtx);
            best = -1;
            for (i = 0; i < MAX_CB; i++)
                if (cbs[i].used && (best < 0 || cbs[i].dl < cbs[best].dl))
                    best = i;
            if (best < 0 || cbs[best].dl > vt_us)
            {
                pthread_mutex_unlock(&mtx);
                break;
            }
            cb = cbs[best].cb; d = cbs[best].data;
            cbs[best].used = 0; ncb--;
            pthread_mutex_unlock(&mtx);
            cb(d);
        }
        {   // render at PHONE_OPL_RATE and decimate to the mix rate. The
            // 3:1 box average anti-aliases FM harmonics that would fold into
            // the 16k output; at a 48k sink no decimation is needed and the
            // music keeps its full bandwidth.
            static int16_t hi[SUB_BLOCK * 3];
            int decim = (int)(PHONE_OPL_RATE / (unsigned) phone_mix_rate);
            pthread_mutex_lock(&mtx);
            phone_opl_emu_gen(hi, s * decim);
            pthread_mutex_unlock(&mtx);
            if (decim <= 1)
                for (i = 0; i < s; i++) mono[i] = hi[i];
            else
                for (i = 0; i < s; i++)
                {
                    int acc = 0, j;
                    for (j = 0; j < decim; j++) acc += hi[decim * i + j];
                    mono[i] = (int16_t)(acc / decim);
                }
        }
        mono += s;
        nsamples -= s;
    }
}
