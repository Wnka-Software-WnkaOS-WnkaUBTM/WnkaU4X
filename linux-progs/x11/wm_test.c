/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* tinywm integration client for WnkaOS.
 *
 * Starts /tinywm, maps one large window under the pointer's initial position
 * (the display server starts the pointer in the middle of the screen) and
 * polls its geometry until tinywm drags it.  The QEMU harness drives the PS/2
 * mouse through the monitor socket; a successful drag prints WM-TEST-MOVE-OK.
 * The program then waits for tinywm to exit (Ctrl+Q) before closing its own
 * display connection, so the server restores text mode cleanly. */
#include <X11/Xlib.h>

#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

int main(void) {
    Display *dpy = XOpenDisplay(0);
    if (dpy == 0) {
        printf("WM-TEST-FAIL display\n");
        return 1;
    }
    Window root = DefaultRootWindow(dpy);

    pid_t wm = fork();
    if (wm < 0) {
        printf("WM-TEST-FAIL fork\n");
        return 1;
    }
    if (wm == 0) {
        execl("/bin/tinywm", "tinywm", (char *)0);
        execl("/tinywm", "tinywm", (char *)0);
        _exit(127);
    }
    usleep(500000);

    Window window = XCreateSimpleWindow(dpy, root, 320, 200, 640, 400, 4,
                                        0x002244aa, 0x00ffaa00);
    if (window == None) {
        printf("WM-TEST-FAIL create\n");
        return 1;
    }
    XWnkSetWindowTitle(dpy, window, "WM TEST");
    XMapWindow(dpy, window);
    XSync(dpy, False);
    printf("WM-TEST-WINDOW window=%lu x=320 y=200 w=640 h=400\n",
           (unsigned long)window);
    fflush(stdout);

    int moved = 0;
    int start_x = 0, start_y = 0, end_x = 0, end_y = 0, end_w = 0, end_h = 0;
    for (int attempt = 0; attempt < 750; ++attempt) {
        XWindowAttributes attributes;
        if (!XGetWindowAttributes(dpy, window, &attributes)) break;
        if (!moved) {
            start_x = 320;
            start_y = 200;
        }
        if (attributes.x != 320 || attributes.y != 200) {
            moved = 1;
            end_x = attributes.x;
            end_y = attributes.y;
            end_w = attributes.width;
            end_h = attributes.height;
            break;
        }
        usleep(20000);
        XSync(dpy, False);
    }
    if (moved) {
        printf("WM-TEST-MOVE-OK from=%d,%d to=%d,%d size=%dx%d\n",
               start_x, start_y, end_x, end_y, end_w, end_h);
    } else {
        printf("WM-TEST-MOVE-TIMEOUT\n");
    }
    fflush(stdout);

    (void)waitpid(wm, 0, 0);
    XCloseDisplay(dpy);
    return 0;
}
