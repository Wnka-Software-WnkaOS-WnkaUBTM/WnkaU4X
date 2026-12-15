/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#define RTC_RD_TIME 0x80247009
#define LSSFWO_TCGETS2 0x802c542a

struct linux_termios2 {
    unsigned int c_iflag, c_oflag, c_cflag, c_lflag;
    unsigned char c_line;
    unsigned char c_cc[19];
    unsigned int c_ispeed, c_ospeed;
};

struct rtc_time {
    int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year;
    int tm_wday, tm_yday, tm_isdst;
};

static int all_ok = 1;

static void report(const char* name, int pass) {
    printf("%s: %s\n", name, pass ? "ok" : "FAIL");
    if (!pass) all_ok = 0;
}

int main(void) {
    char buffer[32];

    int fd = open("/dev/null", O_WRONLY);
    report("dev-null-open", fd >= 0);
    if (fd >= 0) {
        report("dev-null-write", write(fd, "x", 1) == 1);
        close(fd);
    }

    fd = open("/dev/null", O_RDONLY);
    report("dev-null-read", fd >= 0 && read(fd, buffer, sizeof(buffer)) == 0);
    if (fd >= 0) {
        report("dev-null-isatty-false", isatty(fd) == 0);
        close(fd);
    }

    fd = open("/dev/zero", O_RDONLY);
    report("dev-zero-open", fd >= 0);
    if (fd >= 0) {
        memset(buffer, 0xaa, sizeof(buffer));
        const ssize_t count = read(fd, buffer, 16);
        int zeros = count == 16;
        for (int i = 0; i < 16; ++i) {
            if (buffer[i] != 0) zeros = 0;
        }
        report("dev-zero-read", zeros);
        close(fd);
    }

    fd = open("/dev/zero", O_WRONLY);
    report("dev-zero-write-discard", fd >= 0 && write(fd, "abc", 3) == 3);
    if (fd >= 0) close(fd);

    fd = open("/dev/urandom", O_RDONLY);
    report("dev-urandom-open", fd >= 0);
    if (fd >= 0) {
        unsigned char random_bytes[16];
        const ssize_t count = read(fd, random_bytes, sizeof(random_bytes));
        int nonzero = 0;
        for (unsigned i = 0; i < sizeof(random_bytes); ++i) {
            if (random_bytes[i] != 0) nonzero = 1;
        }
        report("dev-urandom-read", count == (ssize_t)sizeof(random_bytes) && nonzero);
        close(fd);
    }

    fd = open("/dev/tty", O_RDWR);
    report("dev-tty-open", fd >= 0);
    if (fd >= 0) {
        struct termios current, original;
        struct linux_termios2 raw_termios;
        report("dev-tty-isatty", isatty(fd) == 1);
        memset(&raw_termios, 0, sizeof(raw_termios));
        report("dev-tty-tcgets2",
               ioctl(fd, LSSFWO_TCGETS2, &raw_termios) == 0 &&
               raw_termios.c_ispeed == 38400);
        report("dev-tty-tcgetattr", tcgetattr(fd, &original) == 0);
        current = original;
        current.c_lflag &= ~ICANON;
        report("dev-tty-tcsetattr", tcsetattr(fd, TCSANOW, &current) == 0);
        report("dev-tty-termios-roundtrip",
               tcgetattr(fd, &current) == 0 && (current.c_lflag & ICANON) == 0);
        tcsetattr(fd, TCSANOW, &original);
        report("dev-tty-write", write(fd, "DEVTTY-OK\n", 10) == 10);
        close(fd);
    }

    fd = open("/dev/rtc", O_RDONLY);
    report("dev-rtc-open", fd >= 0);
    if (fd >= 0) {
        const ssize_t count = read(fd, buffer, sizeof(buffer) - 1);
        if (count > 0) buffer[count] = '\0';
        report("dev-rtc-read", count > 0 && buffer[4] == '-');
        printf("RTC: %s", count > 0 ? buffer : "(unavailable)\n");

        struct rtc_time time;
        memset(&time, 0, sizeof(time));
        const int result = ioctl(fd, RTC_RD_TIME, &time);
        report("dev-rtc-ioctl", result == 0 && time.tm_year >= 100);
        if (result == 0) {
            printf("RTC-IOCTL: %04d-%02d-%02d %02d:%02d:%02d\n",
                   1900 + time.tm_year, 1 + time.tm_mon, time.tm_mday,
                   time.tm_hour, time.tm_min, time.tm_sec);
        }
        close(fd);
    }

    printf(all_ok ? "DEVTEST-OK\n" : "DEVTEST-FAIL\n");
    return all_ok ? 0 : 1;
}
