/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* Kernel pty regression.
 *
 * Opens /dev/ptmx, unlocks the matching /dev/pts/N, forks a child that runs
 * /pty-echo on the slave side, then drives the master exactly like a terminal:
 * writes a line and verifies the echoed characters, the ONLCR output
 * translation and the canonical line delivered to the child. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef TIOCGPTN
#define TIOCGPTN 0x80045430UL
#endif
#ifndef TIOCSPTLCK
#define TIOCSPTLCK 0x40045431UL
#endif
#ifndef TIOCSWINSZ
#define TIOCSWINSZ 0x5414UL
#endif
#ifndef TIOCGWINSZ
#define TIOCGWINSZ 0x5413UL
#endif

struct winsize_compat {
    unsigned short row;
    unsigned short col;
    unsigned short xpixel;
    unsigned short ypixel;
};

static int wait_for(int fd, const char *needle, char *log, size_t capacity,
                    size_t *used) {
    for (int tries = 0; tries < 2000; ++tries) {
        if (*used + 256 < capacity) {
            ssize_t got = read(fd, log + *used, capacity - *used - 1);
            if (got > 0) {
                *used += (size_t)got;
                log[*used] = '\0';
                if (strstr(log, needle) != NULL) return 1;
                continue;
            }
            if (got < 0 && errno != EAGAIN && errno != EWOULDBLOCK &&
                errno != EINTR) {
                return 0;
            }
        }
        usleep(1000);
    }
    return 0;
}

int main(void) {
    int master = open("/dev/ptmx", O_RDWR | O_NONBLOCK);
    if (master < 0) {
        printf("PTY-TEST-FAIL open ptmx errno=%d\n", errno);
        return 1;
    }

    unsigned int number = 0;
    if (ioctl(master, TIOCGPTN, &number) != 0) {
        printf("PTY-TEST-FAIL TIOCGPTN errno=%d\n", errno);
        return 1;
    }
    int unlock = 0;
    if (ioctl(master, TIOCSPTLCK, &unlock) != 0) {
        printf("PTY-TEST-FAIL unlock errno=%d\n", errno);
        return 1;
    }

    char slave_path[32];
    snprintf(slave_path, sizeof(slave_path), "/dev/pts/%u", number);

    int sync_pipe[2];
    if (pipe(sync_pipe) != 0) {
        printf("PTY-TEST-FAIL pipe errno=%d\n", errno);
        return 1;
    }

    pid_t child = fork();
    if (child < 0) {
        printf("PTY-TEST-FAIL fork errno=%d\n", errno);
        return 1;
    }
    if (child == 0) {
        close(sync_pipe[0]);
        close(master);
        int slave = open(slave_path, O_RDWR);
        if (slave < 0) _exit(2);
        struct winsize_compat size;
        memset(&size, 0, sizeof(size));
        size.row = 33;
        size.col = 101;
        (void)ioctl(slave, TIOCSWINSZ, &size);
        if (dup2(slave, 0) < 0 || dup2(slave, 1) < 0 || dup2(slave, 2) < 0) {
            _exit(3);
        }
        if (slave > 2) close(slave);
        char ready = 'R';
        (void)write(sync_pipe[1], &ready, 1);
        close(sync_pipe[1]);
        execl("/pty-echo", "pty-echo", (char *)NULL);
        _exit(4);
    }

    close(sync_pipe[1]);
    char ready = 0;
    if (read(sync_pipe[0], &ready, 1) != 1 || ready != 'R') {
        printf("PTY-TEST-FAIL child never opened slave\n");
        return 1;
    }
    close(sync_pipe[0]);

    char output[2048];
    size_t used = 0;
    output[0] = '\0';

    /* Wait until pty-echo has started and printed its banner.  Writing before
     * the child reaches fgets() is legal, but waiting here removes scheduler
     * timing from the test. */
    if (!wait_for(master, "PTY-CHILD-READY", output, sizeof(output), &used)) {
        printf("PTY-TEST-FAIL child never announced ready\n");
        printf("PTY-OUTPUT %s\n", output);
        return 1;
    }

    struct winsize_compat size;
    memset(&size, 0, sizeof(size));
    if (ioctl(master, TIOCGWINSZ, &size) != 0) {
        printf("PTY-TEST-FAIL TIOCGWINSZ errno=%d\n", errno);
        return 1;
    }
    if (size.row != 33 || size.col != 101) {
        printf("PTY-TEST-FAIL shared winsize %ux%u\n", (unsigned)size.col,
               (unsigned)size.row);
        return 1;
    }
    /* Master and slave share one winsize: changing it here is what the child
     * will observe after its next read. */
    memset(&size, 0, sizeof(size));
    size.row = 41;
    size.col = 123;
    if (ioctl(master, TIOCSWINSZ, &size) != 0) {
        printf("PTY-TEST-FAIL TIOCSWINSZ errno=%d\n", errno);
        return 1;
    }

    const char *line = "hello pty\n";
    if (write(master, line, strlen(line)) != (ssize_t)strlen(line)) {
        printf("PTY-TEST-FAIL write master errno=%d\n", errno);
        return 1;
    }

    int ok = 1;
    int status = 0;
    int reaped = 0;

    /* Collect output while the child runs and wait for it to exit.  Reading
     * until exit is deterministic: READY, echo, GOT and WINSZ may arrive in
     * one or several scheduler slices and in any observable order. */
    for (int tries = 0; tries < 5000; ++tries) {
        if (used + 256 < sizeof(output)) {
            ssize_t got = read(master, output + used,
                               sizeof(output) - used - 1);
            if (got > 0) {
                used += (size_t)got;
                output[used] = '\0';
                continue;
            }
        }
        pid_t waited = waitpid(child, &status, WNOHANG);
        if (waited == child) {
            reaped = 1;
            break;
        }
        if (waited < 0 && errno != EINTR) break;
        usleep(1000);
    }

    if (!reaped) {
        printf("PTY-TEST-FAIL child did not finish\n");
        (void)kill(child, SIGKILL);
        (void)waitpid(child, &status, 0);
        ok = 0;
    } else if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        printf("PTY-TEST-FAIL child status=%d\n", status);
        ok = 0;
    }

    /* Drain anything the child wrote just before exiting, so it cannot be
     * mistaken for a missing hang-up. */
    for (int tries = 0; tries < 1000; ++tries) {
        if (used + 256 >= sizeof(output)) break;
        ssize_t drained = read(master, output + used,
                               sizeof(output) - used - 1);
        if (drained > 0) {
            used += (size_t)drained;
            output[used] = '\0';
            continue;
        }
        if (drained < 0 && (errno == EAGAIN || errno == EWOULDBLOCK ||
                            errno == EINTR)) {
            usleep(1000);
            continue;
        }
        break;
    }

    if (ok) {
        if (strstr(output, "PTY-CHILD-GOT hello pty") == NULL) {
            printf("PTY-TEST-FAIL no child output\n");
            ok = 0;
        } else if (strstr(output, "PTY-CHILD-WINSZ 123x41") == NULL) {
            printf("PTY-TEST-FAIL child winsize\n");
            ok = 0;
        } else if (strstr(output, "hello pty\r\n") == NULL) {
            /* Echo proves the line went through the canonical discipline with
             * ONLCR: the terminal sees CR before LF. */
            printf("PTY-TEST-FAIL missing echo\n");
            ok = 0;
        }
    }

    if (!ok) {
        printf("PTY-OUTPUT %s\n", output);
    }

    /* Once the slave side is gone the master must report hang-up. */
    struct pollfd hangup_fd;
    hangup_fd.fd = master;
    hangup_fd.events = POLLIN;
    hangup_fd.revents = 0;
    int hangup_ready = poll(&hangup_fd, 1, 1000);
    char sink[8];
    ssize_t hangup_read = read(master, sink, sizeof(sink));
    if (hangup_ready <= 0 ||
        (hangup_fd.revents & (POLLIN | POLLHUP | POLLERR)) == 0 ||
        (hangup_read >= 0 && hangup_read != 0)) {
        printf("PTY-TEST-FAIL hangup ready=%d revents=0x%x read=%d errno=%d\n",
               hangup_ready, (unsigned)hangup_fd.revents, (int)hangup_read,
               errno);
        ok = 0;
    }

    close(master);

    if (!ok) {
        printf("PTY-OUTPUT %s\n", output);
        return 1;
    }
    printf("PTY-TEST-PASS pty=%u path=%s\n", number, slave_path);
    return 0;
}
