/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/*
 * LSSFWO (Linux Sub-System For WnkaOS) system fetch utility.
 *
 * Static glibc only: no dynamic linker, no sockets and no X11.  Every value
 * comes from a syscall or a virtual file implemented by the kernel, so the
 * program stays inside the supported Linux ABI.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>

#define CYAN  "\033[1;36m"
#define GREEN "\033[1;32m"
#define BLUE  "\033[1;34m"
#define RESET "\033[0m"

#define FIELD_COUNT 14
#define FIELD_WIDTH 256

// Reads "key=value" (/etc/os-release) or "key: value" (/proc) files.
// Surrounding quotes and the trailing newline are removed.
static void read_key(const char* path, const char* key,
                     char* out, size_t out_size) {
    out[0] = '\0';
    FILE* file = fopen(path, "r");
    if (file == NULL) return;

    char line[512];
    const size_t key_length = strlen(key);
    while (fgets(line, sizeof(line), file) != NULL) {
        if (strncmp(line, key, key_length) != 0) continue;
        const char* value = line + key_length;
        while (*value == ' ' || *value == '\t') ++value;
        if (*value != ':' && *value != '=') continue;
        ++value;
        while (*value == ' ' || *value == '\t') ++value;

        size_t length = strlen(value);
        while (length != 0 && (value[length - 1] == '\n' ||
                               value[length - 1] == '\r')) {
            --length;
        }
        if (length >= 2 && value[0] == '"' && value[length - 1] == '"') {
            ++value;
            length -= 2;
        }
        if (length >= out_size) length = out_size - 1;
        memcpy(out, value, length);
        out[length] = '\0';
        break;
    }
    fclose(file);
}

static int cpu_count(void) {
    FILE* file = fopen("/proc/cpuinfo", "r");
    if (file == NULL) return 1;
    char line[256];
    int count = 0;
    while (fgets(line, sizeof(line), file) != NULL) {
        if (strncmp(line, "processor", 9) == 0) ++count;
    }
    fclose(file);
    return count == 0 ? 1 : count;
}

static void format_uptime(long seconds, char* out, size_t out_size) {
    const long days = seconds / 86400;
    seconds %= 86400;
    const long hours = seconds / 3600;
    seconds %= 3600;
    const long minutes = seconds / 60;
    seconds %= 60;

    if (days != 0) {
        snprintf(out, out_size, "%ldd %ldh %ldm", days, hours, minutes);
    } else if (hours != 0) {
        snprintf(out, out_size, "%ldh %ldm", hours, minutes);
    } else {
        snprintf(out, out_size, "%ldm %lds", minutes, seconds);
    }
}

static void format_bar(char* out, size_t out_size,
                       unsigned long used, unsigned long total, int width) {
    char bar[32];
    int filled = 0;
    unsigned long percent = 0;
    if (total != 0) {
        filled = (int)(used * (unsigned long)width / total);
        percent = used * 100ul / total;
    }
    if (filled > width) filled = width;
    if (width > (int)sizeof(bar) - 1) width = (int)sizeof(bar) - 1;

    bar[0] = '[';
    for (int i = 0; i < width; ++i) bar[1 + i] = i < filled ? '#' : '.';
    bar[1 + width] = ']';
    bar[2 + width] = '\0';
    snprintf(out, out_size, "%s %lu%%", bar, percent);
}

int main(void) {
    struct utsname uts;
    if (uname(&uts) != 0) {
        memset(&uts, 0, sizeof(uts));
        snprintf(uts.sysname, sizeof(uts.sysname), "Unknown");
        snprintf(uts.release, sizeof(uts.release), "0");
        snprintf(uts.machine, sizeof(uts.machine), "unknown");
    }

    char host[64];
    if (gethostname(host, sizeof(host)) != 0) {
        snprintf(host, sizeof(host), "%.63s", uts.nodename);
    }
    host[sizeof(host) - 1] = '\0';

    char os[128], build[64], stage[64], cpu[96], uptime[48], memory[48];
    read_key("/etc/os-release", "PRETTY_NAME", os, sizeof(os));
    if (os[0] == '\0') {
        snprintf(os, sizeof(os), "WnkaU4X (build) ppav (pre-pre-alpha-version)");
    }
    read_key("/etc/os-release", "BUILD_ID", build, sizeof(build));
    if (build[0] == '\0') snprintf(build, sizeof(build), "ppav");
    read_key("/etc/os-release", "VERSION_STAGE", stage, sizeof(stage));
    if (stage[0] == '\0') snprintf(stage, sizeof(stage), "pre-pre-alpha-version");
    read_key("/proc/cpuinfo", "model name", cpu, sizeof(cpu));
    if (cpu[0] == '\0') snprintf(cpu, sizeof(cpu), "%.63s CPU", uts.machine);

    struct sysinfo info;
    memset(&info, 0, sizeof(info));
    sysinfo(&info);
    format_uptime((long)info.uptime, uptime, sizeof(uptime));

    const unsigned long total_mb =
        (unsigned long)(info.totalram / (1024ul * 1024ul));
    const unsigned long free_mb =
        (unsigned long)(info.freeram / (1024ul * 1024ul));
    const unsigned long used_mb = total_mb > free_mb ? total_mb - free_mb : 0;
    format_bar(memory, sizeof(memory), used_mb, total_mb, 12);

    struct winsize window;
    unsigned columns = 0, rows = 0;
    if (ioctl(1, TIOCGWINSZ, &window) == 0) {
        columns = window.ws_col;
        rows = window.ws_row;
    }

    const char* user = getenv("USER");
    if (user == NULL) user = "wnka";
    const char* shell = getenv("SHELL");
    if (shell == NULL) shell = "wnka shell";

    static char lines[FIELD_COUNT][FIELD_WIDTH];
    snprintf(lines[0],  FIELD_WIDTH, GREEN "User      :" RESET " %.31s", user);
    snprintf(lines[1],  FIELD_WIDTH, GREEN "Host      :" RESET " %s", host);
    snprintf(lines[2],  FIELD_WIDTH, BLUE  "OS        :" RESET " %s", os);
    snprintf(lines[3],  FIELD_WIDTH, BLUE  "Build     :" RESET " %.63s", build);
    snprintf(lines[4],  FIELD_WIDTH, BLUE  "Stage     :" RESET " %.63s", stage);
    snprintf(lines[5],  FIELD_WIDTH, BLUE  "Bootloader:" RESET " WnkaUBTM");
    snprintf(lines[6],  FIELD_WIDTH, BLUE  "Arch      :" RESET " %.63s", uts.machine);
    snprintf(lines[7],  FIELD_WIDTH, BLUE  "Kernel    :" RESET " %s %.63s",
             uts.sysname, uts.release);
    snprintf(lines[8],  FIELD_WIDTH, BLUE  "Uptime    :" RESET " %s", uptime);
    snprintf(lines[9],  FIELD_WIDTH, BLUE  "CPU       :" RESET " %s", cpu);
    snprintf(lines[10], FIELD_WIDTH, BLUE  "Cores     :" RESET " %d", cpu_count());
    snprintf(lines[11], FIELD_WIDTH, BLUE  "Memory    :" RESET " %s %lu/%lu MiB",
             memory, used_mb, total_mb);
    snprintf(lines[12], FIELD_WIDTH, BLUE  "Shell     :" RESET " %.63s", shell);
    if (columns != 0 && rows != 0) {
        snprintf(lines[13], FIELD_WIDTH, BLUE "Terminal  :" RESET " %ux%u",
                 columns, rows);
    } else {
        snprintf(lines[13], FIELD_WIDTH, BLUE "Terminal  :" RESET " unknown");
    }

    // Compact WnkaUBTM/WnkaU4X logo on the left, field column on the right.
    static const char* const logo[] = {
        "  +------------------+",
        "  |  $ f e t c h     |",
        "  +------------------+",
        "  |  > _             |",
        "  |                  |",
        "  +------------------+",
        "    __      __       ",
        "   /  \\    /  \\      ",
        "  /    \\  /    \\     ",
        " /  /\\  \\/  /\\  \\    ",
        "/  /  \\    /  \\  \\   ",
        "\\  \\  /    \\  /  /   ",
        " \\  \\/  /\\  \\/  /    ",
        "  \\______/          ",
    };
    const int logo_count = (int)(sizeof(logo) / sizeof(logo[0]));

    for (int i = 0; i < FIELD_COUNT; ++i) {
        if (i < logo_count) {
            printf(CYAN "%-20s" RESET, logo[i]);
        } else {
            printf(CYAN "%-20s" RESET, "");
        }
        printf("  %s\n", lines[i]);
    }
    return 0;
}
