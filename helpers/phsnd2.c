// phsnd2: send framed+paced audio to a unix socket.
// usage: phsnd2 SOCK FILE FRAME_BYTES DELAY_MS
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>

int main(int argc, char **argv)
{
    int fd, n, frame, delay;
    unsigned char *buf;
    char resp[256];
    struct sockaddr_un sa;
    FILE *f;

    if (argc < 5) { fprintf(stderr, "usage: phsnd2 SOCK FILE FRAME DELAYMS\n"); return 2; }
    frame = atoi(argv[3]);
    delay = atoi(argv[4]);
    buf = malloc(frame);
    f = fopen(argv[2], "rb");
    if (!f) { perror("open"); return 1; }
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    strncpy(sa.sun_path, argv[1], sizeof(sa.sun_path) - 1);
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("connect"); return 1; }
    {
        const char *cap = getenv("CAPFILE");
        int cfd = cap ? open(cap, O_WRONLY | O_CREAT | O_TRUNC, 0644) : -1;
        while ((n = fread(buf, 1, frame, f)) > 0)
        {
            if (write(fd, buf, n) < 0) { perror("write"); break; }
            if (cfd >= 0) { int w = 0; while (w < n) { int k = write(cfd, buf + w, n - w); if (k <= 0) break; w += k; } }
            usleep(delay * 1000);
            recv(fd, resp, sizeof(resp), MSG_DONTWAIT); // drain if any
        }
        if (cfd >= 0) close(cfd);
    }
    usleep(delay * 2000);
    close(fd);
    fprintf(stderr, "sent %s in %d-byte frames, %d ms pacing\n", argv[2], frame, delay);
    return 0;
}
