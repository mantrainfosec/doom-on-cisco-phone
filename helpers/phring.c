/* phring: trigger ms file-player session. usage: phring URI [ct] */
#include <stdio.h>
#include <unistd.h>

extern int ms_connectIPC(void);
extern int ms_createFilePlayerSession(char *uri, char *contentType,
                                      int cadence, int loopCount, int isRinger);
extern int ms_startSession(int session);
extern int ms_startSession(int session);
extern int ms_stopSession(int session);
int main(int argc, char **argv)
{
    int rc;
    if (argc < 2) { fprintf(stderr, "usage: phring URI [ct]\n"); return 2; }
    rc = ms_connectIPC();
    printf("connect=%d\n", rc);
    fflush(stdout);
    rc = ms_createFilePlayerSession(argv[1],
        (argc > 2 ? argv[2] : "audio/raw"), 0, 1, 0);
    printf("create=%d\n", rc);
    fflush(stdout);
    printf("start=%d\n", ms_startSession(rc));
    sleep(8);
    printf("stop=%d\n", ms_stopSession(rc));
    return 0;
}
