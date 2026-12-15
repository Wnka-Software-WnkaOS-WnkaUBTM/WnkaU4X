/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include <stdio.h>
#include <string.h>

int main() {
    char cmd[32];

    while (1) {
        printf("$ ");
        scanf("%31s", cmd);

        if (strcmp (cmd, "help") == 0) {
            printf("ver - version\n");
            printf("gay - gay\n");
        } else if (strcmp (cmd, "ver") == 0) {
            printf("Mini C-DOS to the teach C\n");
        } else if (strcmp (cmd, "gay") == 0) {
            printf("im gay\n");
        } else {
            printf("No command! Pleas enter 'help'\n");
        }
    }
}