//
// phsndd — standalone audio streamer for the Cisco CP-7841.
//
// Reads S16LE mono 16 kHz PCM from /tmp/doommix.fifo and streams it to ms's
// /tmp/audioSender ExtPlay socket with the pacing that has always sounded
// clean (640-byte frames every 20 ms = the sink's native 32000 B/s). Keeping
// the socket in its own process — phsnd2's proven shape — is the point: the
// game process never touches the sink directly.
//
// When the FIFO has no data (game quiet), silence is emitted so the sink
// stream never breaks; frames are always exactly 640 bytes so the 16-bit
// stream can never misalign.
//
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <signal.h>
#include <sys/stat.h>

#define MIXFIFO    "/tmp/doommix.fifo"
#define SND_SOCK   "/tmp/audioSender"
#define FRAME_BYTES 640
#define FRAME_MS    20

static int g_sf = -1;

// A killed streamer must leave the sink quiet: if we stop mid-stream the ExtPlay
// sink keeps replaying its last buffer as a tone until ms restarts. Flush a
// second of silence before dying so the sink drains into quiet.
static void onterm(int sig)
{
    static unsigned char z[FRAME_BYTES];
    int i;
    (void)sig;
    for (i = 0; i < 50 && g_sf >= 0; i++)
        if (write(g_sf, z, FRAME_BYTES) < 0)
            break;
    _exit(0);
}
static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int main(void)
{
    unsigned char buf[FRAME_BYTES];
    struct sockaddr_un sa;
    uint64_t next;
    int mf, sf, cfd = -1;
    const char *cap = getenv("CAPFILE");

    if (cap)
        cfd = open(cap, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (mkfifo(MIXFIFO, 0666) != 0 && errno != EEXIST)
    {
        perror("mkfifo");
        return 1;
    }
    // O_RDWR so a game disconnect never gives us EOF or blocks
    mf = open(MIXFIFO, O_RDWR | O_NONBLOCK);
    if (mf < 0)
    {
        perror("open fifo");
        return 1;
    }
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, SND_SOCK, sizeof(sa.sun_path) - 1);
    sf = socket(AF_UNIX, SOCK_STREAM, 0);
    if (sf < 0 || connect(sf, (struct sockaddr *)&sa, sizeof(sa)) < 0)
    {
        perror("connect audioSender");
        return 1;
    }
    // bring-up: one silent frame, then let ms finish starting the sink before
    // the full-rate stream begins
    memset(buf, 0, FRAME_BYTES);
    if (write(sf, buf, FRAME_BYTES) < 0)
        return 1;
    usleep(600 * 1000);
    g_sf = sf;
    signal(SIGTERM, onterm);
    signal(SIGINT, onterm);
    fprintf(stderr, "phsndd: streaming " SND_SOCK " (S16 mono 16k)\n");
    next = now_ms();
    for (;;)
    {
        int off = 0;
        while (off < FRAME_BYTES)
        {
            int n = read(mf, buf + off, FRAME_BYTES - off);
            if (n > 0)
            {
                off += n;
                continue;
            }
            if (n < 0 && errno == EINTR)
                continue;
            // no data right now: pad with silence, alignment preserved
            memset(buf + off, 0, FRAME_BYTES - off);
            break;
        }
        {
            int w = 0;
            while (w < FRAME_BYTES)
            {
                int n = write(sf, buf + w, FRAME_BYTES - w);
                if (n <= 0)
                {
                    if (n < 0 && errno == EINTR)
                        continue;
                    perror("write audioSender");
                    return 1;       // ms went away; supervisor restarts us
                }
                if (cfd >= 0)
                {   int k2 = 0;
                    while (k2 < n)
                    {   int k = write(cfd, buf + w + k2, n - k2);
                        if (k <= 0) break;
                        k2 += k;
                    }
                }
                w += n;
            }
        }
        next += FRAME_MS;
        {
            long el = (long)(next - now_ms());
            if (el > 0)
                usleep((unsigned)(el * 1000));
            else
                next = now_ms();    // fell behind: resync
        }
    }
    return 0;
}
