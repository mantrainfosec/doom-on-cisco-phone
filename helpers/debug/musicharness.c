/*
 * musicharness.c — host-side (x86) harness that renders the EXACT music bed
 * phdoom feeds to the phone mixer, without the phone.
 *
 * Links the same music stack (i_oplmusic.c, midifile.c, mus2mid.c, opl_shim.c,
 * dbopl.cpp) and drives it the way i_phonesound.c's mixer thread does:
 * Init -> RegisterSong(WAD lump) -> PlaySong -> phone_opl_render() in 320-sample
 * frames. Output: raw S16LE mono 16 kHz. Debugged the "constant high tone"
 * (see docs/DOOM.md §7.5) with this: FFT the output, check autocorrelation at
 * lag 32 (buzz metric ~1.0 = artifact, ~0.2 = music).
 *
 * Build + run: see helpers/debug/build_harness.sh
 * Usage: ./musicharness doom1.wad D_E1M1 out.raw 20
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "doomtype.h"
#include "z_zone.h"
#include "i_system.h"
#include "m_misc.h"
#include "w_wad.h"
#include "i_sound.h"

extern music_module_t music_opl_module;
void phone_opl_render(int16_t *mono, int nsamples);

int snd_samplerate = 16000;

/* ---- engine stubs ---- */
void I_Error(char *msg, ...)
{
    va_list a; va_start(a, msg);
    fprintf(stderr, "I_Error: "); vfprintf(stderr, msg, a);
    fprintf(stderr, "\n"); exit(1);
}
char *M_TempFile(char *f)
{ char *p = (char*)malloc(64); strcpy(p, "/tmp/mh_"); strcat(p, f); return p; }
boolean M_WriteFile(char *name, void *src, int len)
{
    FILE *f = fopen(name, "wb"); if (!f) return false;
    fwrite(src, 1, len, f); fclose(f); return true;
}
int M_remove(const char *p) { return remove(p); }
int M_snprintf(char *buf, size_t sz, const char *fmt, ...)
{ va_list a; va_start(a, fmt); int r = vsnprintf(buf, sz, fmt, a); va_end(a); return r; }
boolean M_StringConcat(char *dest, const char *src, size_t dest_size)
{ strncat(dest, src, dest_size - strlen(dest) - 1); return true; }
void *Z_Malloc(int size, int tag, void *fg) { (void)tag; (void)fg; return malloc(size); }
void Z_Free(void *p) { free(p); }
void *Z_Realloc(void *p, int s) { return realloc(p, s); }

/* ---- mini WAD reader (lumps by name) ---- */
static byte *wad; static int wadn; static int wadoff;
static byte *wad_lump(const char *name, int *len)
{
    int i;
    for (i = 0; i < wadn; i++)
    {
        int o, s; char nm[9];
        o = *(int *)(wad + wadoff + i * 16 + 0);
        s = *(int *)(wad + wadoff + i * 16 + 4);
        memcpy(nm, wad + wadoff + i * 16 + 8, 8); nm[8] = 0;
        if (!strncasecmp(nm, name, strlen(name)))
        {
            *len = s;
            return wad + o;
        }
    }
    return NULL;
}
void *W_CacheLumpName(char *name, int tag)
{
    int len; byte *l = wad_lump(name, &len);
    (void)tag;
    if (!l) fprintf(stderr, "W_CacheLumpName(%s) -> NULL\n", name);
    return l;
}
void W_ReleaseLumpName(char *name) { (void)name; }

int main(int argc, char **argv)
{
    const char *wadpath = argc > 1 ? argv[1] : "doom1.wad";
    const char *lump = argc > 2 ? argv[2] : "D_E1M1";
    const char *outfile = argc > 3 ? argv[3] : "music_bed.raw";
    int secs = argc > 4 ? atoi(argv[4]) : 20;
    FILE *f; long len; byte *mus; int mlen; void *h;

    f = fopen(wadpath, "rb");
    if (!f) { perror(wadpath); return 2; }
    fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET);
    wad = malloc(len);
    if (fread(wad, 1, len, f) != (size_t)len) return 2;
    fclose(f);
    wadn = *(int *)(wad + 4); wadoff = *(int *)(wad + 8);

    mus = wad_lump(lump, &mlen);
    if (!mus) { fprintf(stderr, "lump %s not in %s\n", lump, wadpath); return 2; }

    if (!music_opl_module.Init()) { fprintf(stderr, "InitMusic failed\n"); return 3; }
    h = music_opl_module.RegisterSong(mus, mlen);
    if (!h) { fprintf(stderr, "RegisterSong failed\n"); return 4; }
    music_opl_module.SetMusicVolume(127);
    music_opl_module.PlaySong(h, 1);

    f = fopen(outfile, "wb");
    {
        int16_t b[320]; int fr;
        for (fr = 0; fr < secs * 50; fr++)
        {
            phone_opl_render(b, 320);
            fwrite(b, 2, 320, f);
        }
    }
    fclose(f);
    fprintf(stderr, "wrote %s (%d s of %s bed)\n", outfile, secs, lump);
    return 0;
}
