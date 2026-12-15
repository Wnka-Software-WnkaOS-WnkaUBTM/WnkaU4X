/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include <stdio.h>

int main(void) {
    char version[256];
    FILE *version_file = fopen("/proc/version", "r");
    if (version_file) {
        if (fgets(version, sizeof(version), version_file)) {
            printf("Kernel: %s", version);
        }
        fclose(version_file);
    }

    double uptime_sec = 0.0;
    FILE *uptime_file = fopen("/proc/uptime", "r");
    if (uptime_file) {
        if (fscanf(uptime_file, "%lf", &uptime_sec) == 1) {
            int total = (int)uptime_sec;
            int hours = total / 3600;
            int minutes = (total % 3600) / 60;
            int seconds = total % 60;
            printf("Uptime: %02d:%02d:%02d\n", hours, minutes, seconds);
        }
        fclose(uptime_file);
    }

    return 0;
}
