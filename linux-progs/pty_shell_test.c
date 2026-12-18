/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* Regression for the PTY-attached WnShellUX loop used by wnka-term.
 *
 * Drives SYS_WNKA_SHELL exactly like wnka-term does: a PTY master in the
 * parent, a child whose stdio is the slave and which enters the in-kernel
 * shell.  Two programs are launched from that shell; the shell must survive
 * each program's exit and keep answering on the same PTY.  BusyBox vi is then
 * started and stopped with Ctrl+C, which must unwind only that foreground
 * program.  The final `exit` must turn the child into a reapable zombie. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef TIOCGPTN
#define TIOCGPTN 0x80045430UL
#endif
#ifndef TIOCSPTLCK
#define TIOCSPTLCK 0x40045431UL
#endif
#ifndef SYS_WNKA_SHELL
#define SYS_WNKA_SHELL 1104
#endif

static int read_more(int fd, char* log, size_t capacity, size_t* used) {
    if (*used + 256 >= capacity) return 0;
    ssize_t got = read(fd, log + *used, capacity - *used - 1);
    if (got > 0) {
        *used += (size_t)got;
        log[*used] = '\0';
        return 1;
    }
    return 0;
}

static int wait_for(int fd, const char* needle, size_t from, char* log,
                    size_t capacity, size_t* used, int tries) {
    for (int i = 0; i < tries; ++i) {
        while (read_more(fd, log, capacity, used)) {
            if (strstr(log + from, needle) != NULL) return 1;
        }
        if (strstr(log + from, needle) != NULL) return 1;
        usleep(5000);
    }
    return 0;
}

static int send(int fd, const char* text) {
    size_t len = strlen(text);
    return write(fd, text, len) == (ssize_t)len;
}

static int send_byte(int fd, char byte) {
    return write(fd, &byte, 1) == 1;
}

int main(void) {
    int master = open("/dev/ptmx", O_RDWR | O_NONBLOCK);
    if (master < 0) {
        printf("PTY-SHELL-TEST-FAIL open ptmx errno=%d\n", errno);
        return 1;
    }
    unsigned int number = 0;
    int unlock = 0;
    if (ioctl(master, TIOCGPTN, &number) != 0 ||
        ioctl(master, TIOCSPTLCK, &unlock) != 0) {
        printf("PTY-SHELL-TEST-FAIL pty ioctl errno=%d\n", errno);
        return 1;
    }
    char slave_path[32];
    snprintf(slave_path, sizeof(slave_path), "/dev/pts/%u", number);

    int sync_pipe[2];
    if (pipe(sync_pipe) != 0) return 1;
    pid_t child = fork();
    if (child < 0) return 1;
    if (child == 0) {
        close(sync_pipe[0]);
        close(master);
        int slave = open(slave_path, O_RDWR);
        if (slave < 0) _exit(2);
        if (dup2(slave, 0) < 0 || dup2(slave, 1) < 0 || dup2(slave, 2) < 0)
            _exit(3);
        if (slave > 2) close(slave);
        char ready = 'R';
        (void)write(sync_pipe[1], &ready, 1);
        (void)syscall(SYS_WNKA_SHELL, 0, 1);
        _exit(4);
    }
    close(sync_pipe[1]);
    char ready = 0;
    if (read(sync_pipe[0], &ready, 1) != 1 || ready != 'R') {
        printf("PTY-SHELL-TEST-FAIL child setup\n");
        return 1;
    }
    close(sync_pipe[0]);

    char log[8192];
    size_t used = 0;
    log[0] = '\0';
    if (!wait_for(master, "WnShellUX 0.01", 0, log, sizeof(log), &used, 2000)) {
        printf("PTY-SHELL-TEST-FAIL banner\n");
        return 1;
    }
    const char* command = "run /bin/linux-hello\n";
    if (!send(master, command)) {
        printf("PTY-SHELL-TEST-FAIL write command errno=%d\n", errno);
        return 1;
    }
    size_t first_status = used;
    if (!wait_for(master, "exited with status 0", first_status, log,
                  sizeof(log), &used, 2000)) {
        printf("PTY-SHELL-TEST-FAIL shell died after first program\n");
        printf("PTY-SHELL-OUTPUT %s\n", log);
        return 1;
    }
    size_t second_status = used;
    if (!send(master, command)) {
        printf("PTY-SHELL-TEST-FAIL write second command errno=%d\n", errno);
        return 1;
    }
    if (!wait_for(master, "exited with status 0", second_status, log,
                  sizeof(log), &used, 6000)) {
        printf("PTY-SHELL-TEST-FAIL shell did not survive second program\n");
        printf("PTY-SHELL-OUTPUT %s\n", log);
        return 1;
    }
    /* BusyBox vi is the foreground program from the user's failing report.
     * Ctrl+C must stop it, not the terminal or the window manager outside
     * this PTY.  The shell must return to its prompt afterwards. */
    while (read_more(master, log, sizeof(log), &used)) { }
    size_t vi_start = used;
    if (!send(master, "vi /mnt/pty-ctrlc-test.txt\n")) {
        printf("PTY-SHELL-TEST-FAIL write vi command errno=%d\n", errno);
        return 1;
    }
    /* The shell prints its own clear sequence before launching vi, so wait for
     * vi's alternate-screen entry instead of the shell's ESC [2J. */
    if (!wait_for(master, "\033[?1049h", vi_start, log, sizeof(log), &used,
                  4000)) {
        printf("PTY-SHELL-TEST-FAIL vi did not start\n");
        printf("PTY-SHELL-OUTPUT %s\n", log + vi_start);
        return 1;
    }
    /* The shell emits its own ESC [2J ESC [H before launching vi.  Start the
     * post-vi clear search after vi's alternate-screen entry so only the
     * unwind's clear counts. */
    size_t vi_screen = used;
    if (!send_byte(master, 0x03)) {
        printf("PTY-SHELL-TEST-FAIL write ctrl-c errno=%d\n", errno);
        return 1;
    }
    if (!wait_for(master, "exited with status", vi_start, log, sizeof(log),
                  &used, 6000)) {
        printf("PTY-SHELL-TEST-FAIL ctrl-c did not stop vi\n");
        printf("PTY-SHELL-OUTPUT %s\n", log + vi_start);
        return 1;
    }
    /* vi leaves the PTY in raw mode.  After its Ctrl+C unwind the shell must
     * restore canonical echo and clear the editor's stale screen; otherwise
     * typed commands are invisible and the old ~ column stays on screen. */
    if (!wait_for(master, "\033[2J\033[H", vi_screen, log, sizeof(log),
                  &used, 4000)) {
        printf("PTY-SHELL-TEST-FAIL terminal was not cleared after vi\n");
        printf("PTY-SHELL-OUTPUT %s\n", log + vi_screen);
        return 1;
    }
    printf("PTY-SHELL-TEST-CLEAR-OK\n");
    if (!send(master, "echo-ok")) {
        printf("PTY-SHELL-TEST-FAIL write echo marker errno=%d\n", errno);
        return 1;
    }
    if (!wait_for(master, "echo-ok", used, log, sizeof(log), &used, 4000)) {
        printf("PTY-SHELL-TEST-FAIL input echo missing after vi Ctrl+C\n");
        printf("PTY-SHELL-OUTPUT %s\n", log + vi_screen);
        return 1;
    }
    printf("PTY-SHELL-TEST-ECHO-OK\n");
    if (!send_byte(master, 0x15)) { /* VKILL: discard the marker line */
        printf("PTY-SHELL-TEST-FAIL write kill errno=%d\n", errno);
        return 1;
    }
    if (!send(master, "exit\n")) {
        printf("PTY-SHELL-TEST-FAIL write exit errno=%d\n", errno);
        return 1;
    }
    int status = 0;
    int reaped = 0;
    for (int i = 0; i < 4000; ++i) {
        pid_t got = waitpid(child, &status, WNOHANG);
        if (got == child) { reaped = 1; break; }
        while (read_more(master, log, sizeof(log), &used)) { }
        usleep(5000);
    }
    close(master);
    printf("PTY-SHELL-TEST-TAIL %s\n", log + (used > 400 ? used - 400 : 0));
    printf("PTY-SHELL-TEST-RESULT reaped=%d status=%d\n", reaped, status);
    return reaped && status == 0 ? 0 : 1;
}
