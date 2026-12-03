/*
 * phkeymap.c — dump the evdev scancode->keycode translation table of an input
 * device (default /dev/input/event0). The kona-keypad BSP driver populates
 * this table at probe time via setkeycode(), so it holds the authoritative
 * dial-pad keymap WITHOUT needing anyone to press a key.
 *
 * usage: phkeymap [dev]        # prints "scancode keycode" for mapped keys
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <linux/input.h>

int main(int argc, char **argv)
{
    const char *dev = argc > 1 ? argv[1] : "/dev/input/event0";
    int fd = open(dev, O_RDONLY);
    int sc, kc;
    struct input_id id;

    if (fd < 0) { perror(dev); return 1; }
    if (ioctl(fd, EVIOCGID, &id) == 0)
        fprintf(stderr, "%s: bustype=%04x vendor=%04x product=%04x\n",
                dev, id.bustype, id.vendor, id.product);
    for (sc = 0; sc < 512; sc++) {
        int pair[2] = { sc, -1 };
        if (ioctl(fd, EVIOCGKEYCODE, pair) == 0 && pair[1] != sc)
            printf("%d %d\n", sc, pair[1]);
    }
    close(fd);
    return 0;
}
