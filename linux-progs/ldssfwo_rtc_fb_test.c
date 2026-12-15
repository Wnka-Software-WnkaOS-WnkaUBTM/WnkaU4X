/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/*
 * LSSFWO regression test for the LDSSFWO Linux RTC and framebuffer ports.
 *
 * RTC: drivers/rtc/rtc-cmos.c subset with the Linux rtc_time ABI.
 * FB:  Linux /dev/fb0 semantics using the existing GOP framebuffer.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/rtc.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

static int failures;

static void report(const char* name, int ok) {
    printf("%s: %s\n", name, ok ? "ok" : "FAIL");
    if (!ok) ++failures;
}

int main(void) {
    const int rtc_fd = open("/dev/ldssfwo2", O_RDONLY);
    report("ldssfwo-rtc-open", rtc_fd >= 0);
    if (rtc_fd >= 0) {
        struct rtc_time tm;
        memset(&tm, 0, sizeof(tm));
        const int ioctl_result = ioctl(rtc_fd, RTC_RD_TIME, &tm);
        const int year = tm.tm_year + 1900;
        report("ldssfwo-rtc-read-time",
               ioctl_result == 0 && year >= 2000 && year <= 2100 &&
               tm.tm_mon >= 0 && tm.tm_mon <= 11 && tm.tm_mday >= 1 &&
               tm.tm_mday <= 31 && tm.tm_hour >= 0 && tm.tm_hour <= 23 &&
               tm.tm_min >= 0 && tm.tm_min <= 59 && tm.tm_sec >= 0 &&
               tm.tm_sec <= 59 && tm.tm_wday >= 0 && tm.tm_wday <= 6);

        unsigned int seconds = 0;
        report("ldssfwo-rtc-read-epoch",
               read(rtc_fd, &seconds, sizeof(seconds)) == 4 && seconds != 0);

        errno = 0;
        report("ldssfwo-rtc-set-rejected",
               ioctl(rtc_fd, RTC_SET_TIME, &tm) == -1 &&
               errno == EINVAL);
        report("ldssfwo-rtc-close", close(rtc_fd) == 0);
    }

    const int fb_fd = open("/dev/fb0", O_RDWR);
    report("ldssfwo-fb-open", fb_fd >= 0);
    if (fb_fd >= 0) {
        struct fb_var_screeninfo var;
        memset(&var, 0, sizeof(var));
        report("ldssfwo-fb-var-info",
               ioctl(fb_fd, FBIOGET_VSCREENINFO, &var) == 0 &&
               var.xres >= 640 && var.yres >= 400 &&
               var.xres_virtual >= var.xres && var.bits_per_pixel == 32 &&
               var.red.length == 8 && var.green.length == 8 &&
               var.blue.length == 8);

        struct fb_fix_screeninfo fix;
        memset(&fix, 0, sizeof(fix));
        report("ldssfwo-fb-fix-info",
               ioctl(fb_fd, FBIOGET_FSCREENINFO, &fix) == 0 &&
               fix.smem_start != 0 && fix.smem_len != 0 &&
               fix.line_length >= var.xres * 4 &&
               strncmp(fix.id, "WNKA", 4) == 0);

        errno = 0;
        report("ldssfwo-fb-put-rejected",
               ioctl(fb_fd, FBIOPUT_VSCREENINFO, &var) == -1 &&
               errno == EINVAL);
        report("ldssfwo-fb-blank", ioctl(fb_fd, FBIOBLANK, 0) == 0);
        errno = 0;
        report("ldssfwo-fb-bad-ioctl",
               ioctl(fb_fd, 0x1234) == -1 && errno == ENOTTY);
        errno = 0;
        report("ldssfwo-fb-lseek-bad",
               lseek(fb_fd, 0, 999) == -1 && errno == EINVAL);

        unsigned char head[8];
        memset(head, 0, sizeof(head));
        report("ldssfwo-fb-read-write",
               lseek(fb_fd, 0, SEEK_SET) == 0 &&
               read(fb_fd, head, sizeof(head)) == 8 &&
               write(fb_fd, head, sizeof(head)) == 8);

        const off_t tail = (off_t)fix.smem_len - 4;
        unsigned char tail_bytes[8];
        memset(tail_bytes, 0, sizeof(tail_bytes));
        report("ldssfwo-fb-short-read",
               lseek(fb_fd, tail, SEEK_SET) == tail &&
               read(fb_fd, tail_bytes, sizeof(tail_bytes)) == 4 &&
               lseek(fb_fd, 0, SEEK_CUR) == (off_t)fix.smem_len);
        report("ldssfwo-fb-short-write",
               lseek(fb_fd, tail, SEEK_SET) == tail &&
               write(fb_fd, tail_bytes, sizeof(tail_bytes)) == 4 &&
               lseek(fb_fd, 0, SEEK_CUR) == (off_t)fix.smem_len);
        report("ldssfwo-fb-read-at-end",
               read(fb_fd, tail_bytes, sizeof(tail_bytes)) == 0);

        void* pixels = mmap(NULL, fix.smem_len, PROT_READ | PROT_WRITE,
                            MAP_SHARED, fb_fd, 0);
        report("ldssfwo-fb-mmap", pixels != MAP_FAILED);
        if (pixels != MAP_FAILED) {
            const size_t last =
                (size_t)fix.line_length * (var.yres - 1) +
                (size_t)(var.xres - 1) * 4;
            if (last + 4 <= fix.smem_len) {
                volatile uint32_t* pixel =
                    (volatile uint32_t*)((unsigned char*)pixels + last);
                const uint32_t original = *pixel;
                *pixel = 0x11223344u;
                const uint32_t written = *pixel;
                *pixel = original;
                const uint32_t restored = *pixel;
                report("ldssfwo-fb-mmap-pixel",
                       written == 0x11223344u && restored == original);
            } else {
                report("ldssfwo-fb-mmap-pixel", 0);
            }
            report("ldssfwo-fb-munmap", munmap(pixels, fix.smem_len) == 0);
        }
        report("ldssfwo-fb-close", close(fb_fd) == 0);
    }

    printf("LDSSFWO-RTC-FB-OK\n");
    return failures == 0 ? 0 : 1;
}
