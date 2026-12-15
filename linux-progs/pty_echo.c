/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* Child side of the pty regression: stdin/stdout/stderr are the slave side of
 * /dev/pts/N.  It proves canonical line input, echo and output translation. */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#ifndef TIOCGWINSZ
#define TIOCGWINSZ 0x5413
#endif

int main(void) {
    printf("PTY-CHILD-READY\n");
    fflush(stdout);
    /* Give the parent time to publish the new winsize and queue the test
     * line; otherwise this test depends on cross-CPU scheduling order. */
    usleep(20000);

    char line[128];
    if (fgets(line, sizeof(line), stdin) == NULL) {
        printf("PTY-CHILD-NO-INPUT\n");
        fflush(stdout);
        return 1;
    }
    size_t length = strlen(line);
    while (length > 0 &&
           (line[length - 1] == '\n' || line[length - 1] == '\r')) {
        line[--length] = '\0';
    }
    printf("PTY-CHILD-GOT %s\n", line);
    fflush(stdout);

    /* Terminal size must survive the ioctl round trip. */
    struct {
        unsigned short row, col, xpixel, ypixel;
    } size;
    memset(&size, 0, sizeof(size));
    if (ioctl(1, TIOCGWINSZ, &size) == 0) {
        printf("PTY-CHILD-WINSZ %ux%u\n", (unsigned)size.col,
               (unsigned)size.row);
        fflush(stdout);
    } else {
        printf("PTY-CHILD-WINSZ-FAIL errno=%d\n", errno);
        fflush(stdout);
    }
    return 0;
}
