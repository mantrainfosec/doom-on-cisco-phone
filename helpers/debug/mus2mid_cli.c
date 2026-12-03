/*
 * mus2mid_cli.c — host tool: convert a DOOM MUS lump file to a type-0 MID.
 *
 *   ./mus2mid_cli in.mus out.mid
 *
 * Uses the exact mus2mid.c the phone build links (via helpers/debug objects).
 */
#include <stdio.h>
#include <stdlib.h>
#include "doomtype.h"
#include "memio.h"
#include "mus2mid.h"

/* memio.c uses the zone allocator; host stubs */
void *Z_Malloc(int size, int tag, void *fg) { (void)tag; (void)fg; return malloc(size); }
void Z_Free(void *p) { free(p); }
void *Z_Realloc(void *p, int s) { return realloc(p, s); }
int main(int argc, char **argv)
{
    FILE *f; long n; unsigned char *buf;
    MEMFILE *in, *out; void *ob; size_t ol;

    if (argc < 3) { fprintf(stderr, "usage: %s in.mus out.mid\n", argv[0]); return 2; }
    f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 2; }
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    buf = malloc(n);
    if (fread(buf, 1, n, f) != (size_t)n) return 2;
    fclose(f);

    in = mem_fopen_read(buf, n);
    out = mem_fopen_write();
    if (mus2mid(in, out)) { fprintf(stderr, "mus2mid failed\n"); return 1; }
    mem_get_buf(out, &ob, &ol);
    f = fopen(argv[2], "wb");
    if (!f) { perror(argv[2]); return 2; }
    fwrite(ob, 1, ol, f);
    fclose(f);
    fprintf(stderr, "%s -> %s (%zu bytes)\n", argv[1], argv[2], ol);
    return 0;
}
