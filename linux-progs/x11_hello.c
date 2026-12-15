/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* First static Linux graphical client for WnkaOS.
 *
 * It uses only the small Xlib subset provided by linux-progs/x11/libx11_wnka.c.
 * The program opens a display through the userspace X server (X11 wire
 * protocol over AF_UNIX), maps real windows on the composited GOP surface,
 * draws a framed panel with text and reads several pixels back through
 * GetImage to prove the server actually rendered them. */
#include <X11/Xlib.h>

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int expect_pixel(Display *display, Drawable drawable,
                        int x, int y, unsigned long expected,
                        const char *name) {
    unsigned long actual = 0;
    if (!XWnkReadPixel(display, drawable, x, y, &actual) || actual != expected) {
        printf("X11-PIXEL-FAIL %s expected=%06lx actual=%06lx\n",
               name, expected, actual);
        return 0;
    }
    return 1;
}

static int expect_screen_pixel(Display *display, int x, int y,
                               unsigned long expected, const char *name) {
    unsigned long actual = 0;
    if (!XWnkReadScreenPixel(display, x, y, &actual) || actual != expected) {
        printf("X11-PIXEL-FAIL %s expected=%06lx actual=%06lx\n",
               name, expected, actual);
        return 0;
    }
    return 1;
}

static int fail_client(Display *display, GC gc) {
    XFreeGC(display, gc);
    XCloseDisplay(display);
    return 1;
}

int main(void) {
    /* Start from the default console palette.  Leaving graphics mode clears
     * the text screen with the current background, so this makes the restored
     * pixel below deterministic. */
    static const char reset[] = "\033[0m";
    if (write(1, reset, sizeof(reset) - 1) != (ssize_t)(sizeof(reset) - 1)) {
        printf("X11-RESET-FAIL\n");
        return 1;
    }

    Display *display = XOpenDisplay(NULL);
    if (display == NULL) {
        printf("X11-OPEN-FAIL\n");
        return 1;
    }

    const int width = XDisplayWidth(display, 0);
    const int height = XDisplayHeight(display, 0);
    const int depth = XDefaultDepth(display, 0);
    if (width < 640 || height < 400 || depth != 32) {
        printf("X11-SHIM-FAIL display=%dx%d depth=%d\n", width, height, depth);
        XCloseDisplay(display);
        return 1;
    }
    printf("X11-SHIM-OK display=%dx%d depth=%d\n", width, height, depth);

    const Window root = XDefaultRootWindow(display);
    const Window window = XCreateSimpleWindow(display, root,
                                               80, 60, 640, 360, 2,
                                               0x101820UL, 0x2a7fffUL);
    if (root == None || window == None) {
        printf("X11-MAP-FAIL\n");
        XCloseDisplay(display);
        return 1;
    }
    (void)XWnkSetWindowTitle(display, window, "X11 HELLO");
    if (!XMapWindow(display, window)) {
        printf("X11-MAP-FAIL\n");
        XCloseDisplay(display);
        return 1;
    }
    printf("X11-WINDOW-MAPPED window=%lu geometry=80,60,640,360\n", window);
    const GC gc = XCreateGC(display, window, 0, NULL);
    if (gc == None) {
        printf("X11-GC-FAIL\n");
        XCloseDisplay(display);
        return 1;
    }

    const char *title = "X11 ON WKERNELU4X";
    const char *subtitle = "FIRST LINUX GRAPHICS PROGRAM";
    int ok = 1;
    ok &= XSetForeground(display, gc, 0x1a3a6aUL);
    ok &= XFillRectangle(display, window, gc, 24, 24, 592, 312);
    ok &= XSetForeground(display, gc, 0xffd166UL);
    ok &= XDrawRectangle(display, window, gc, 10, 10, 620, 340);
    ok &= XSetForeground(display, gc, 0x7ee787UL);
    ok &= XDrawString(display, window, gc, 40, 60, title, (int)strlen(title));
    ok &= XSetForeground(display, gc, 0xffffffUL);
    ok &= XDrawString(display, window, gc, 40, 100, subtitle,
                      (int)strlen(subtitle));
    ok &= XSetForeground(display, gc, 0x61afefUL);
    ok &= XDrawLine(display, window, gc, 40, 260, 600, 260);
    ok &= XFlush(display);
    ok &= XSync(display, False);
    if (!ok) {
        printf("X11-DRAW-FAIL\n");
        XFreeGC(display, gc);
        XCloseDisplay(display);
        return 1;
    }
    printf("X11-DRAW-OK title=%s glyphs=%zu\n", title, strlen(subtitle));

    ok &= expect_pixel(display, window, 100, 100, 0x1a3a6aUL, "fill");
    ok &= expect_screen_pixel(display, 79, 100, 0x2a7fffUL, "border");
    ok &= expect_pixel(display, window, 300, 10, 0xffd166UL, "rectangle");
    ok &= expect_pixel(display, window, 40, 60, 0x7ee787UL, "text");
    ok &= expect_pixel(display, window, 300, 260, 0x61afefUL, "line");
    if (!ok) {
        printf("X11-HELLO-FAIL\n");
        XFreeGC(display, gc);
        XCloseDisplay(display);
        return 1;
    }

    printf("X11-PIXEL-OK fill=1a3a6a border=2a7fff text=7ee787\n");

    /* A second window overlaps the first one. It has its own offscreen buffer
     * and a higher z-order, so XFlush must composite it over the lower window. */
    const Window top = XCreateSimpleWindow(display, window, 340, 160,
                                            260, 120, 3,
                                            0x2b1f3aUL, 0xff7a7aUL);
    if (top == None || !XMapRaised(display, top)) {
        printf("X11-TOP-WINDOW-FAIL\n");
        return fail_client(display, gc);
    }
    if (!XSetForeground(display, gc, 0x3a2b5aUL) ||
        !XFillRectangle(display, top, gc, 10, 10, 240, 100) ||
        !XSetForeground(display, gc, 0xffd166UL) ||
        !XDrawString(display, top, gc, 20, 30, "TOP WINDOW", 10) ||
        !XFlush(display)) {
        printf("X11-TOP-DRAW-FAIL\n");
        return fail_client(display, gc);
    }
    if (!expect_pixel(display, top, 100, 60, 0x3a2b5aUL, "top-buffer") ||
        !expect_screen_pixel(display, 520, 280, 0x3a2b5aUL, "top-visible") ||
        !expect_screen_pixel(display, 480, 260, 0x3a2b5aUL, "top-overlay")) {
        printf("X11-ZORDER-FAIL\n");
        return fail_client(display, gc);
    }
    printf("X11-ZORDER-OK top=3a2b5a\n");
    printf("X11-OVERLAY-OK hidden=3a2b5a\n");

    int expose_seen = 0;
    while (XPending(display) > 0) {
        XEvent event;
        if (XNextEvent(display, &event) != 0) break;
        if (event.type == Expose && event.xexpose.window == top) {
            expose_seen = 1;
            break;
        }
    }
    if (!expose_seen) {
        printf("X11-EXPOSE-FAIL\n");
        return fail_client(display, gc);
    }
    printf("X11-EXPOSE-OK window=%lu\n", top);

    /* Drawing into the lower window must not reach the screen until XFlush. */
    if (!expect_screen_pixel(display, 380, 210, 0x1a3a6aUL, "buffer-before") ||
        !XSetForeground(display, gc, 0xff0000UL) ||
        !XFillRectangle(display, window, gc, 280, 140, 40, 20)) {
        printf("X11-BUFFER-FAIL\n");
        return fail_client(display, gc);
    }
    if (!expect_screen_pixel(display, 380, 210, 0x1a3a6aUL, "buffer-hidden")) {
        printf("X11-BUFFER-FAIL\n");
        return fail_client(display, gc);
    }
    if (!XFlush(display) ||
        !expect_screen_pixel(display, 380, 210, 0xff0000UL, "buffer-visible")) {
        printf("X11-BUFFER-FAIL\n");
        return fail_client(display, gc);
    }
    printf("X11-BUFFER-OK hidden=1a3a6a visible=ff0000\n");

    if (!XCopyArea(display, window, top, gc, 300, 150, 20, 10, 120, 80) ||
        !XFlush(display) ||
        !expect_pixel(display, top, 120, 80, 0xff0000UL, "copy")) {
        printf("X11-COPY-FAIL\n");
        return fail_client(display, gc);
    }
    printf("X11-COPY-OK pixel=ff0000\n");

    XImage *image = XGetImage(display, window, 300, 150, 20, 10,
                              ~0UL, ZPixmap);
    if (image == NULL || image->width != 20 || image->height != 10 ||
        image->bits_per_pixel != 32 || image->data == NULL) {
        printf("X11-IMAGE-FAIL\n");
        return fail_client(display, gc);
    }
    printf("X11-IMAGE-OK get=20x10\n");
    const int put_ok = XPutImage(display, top, gc, image,
                                 0, 0, 140, 80, 20, 10);
    XDestroyImage(image);
    if (!put_ok || !XFlush(display) ||
        !expect_pixel(display, top, 140, 80, 0xff0000UL, "put")) {
        printf("X11-PUTIMAGE-FAIL\n");
        return fail_client(display, gc);
    }
    printf("X11-PUTIMAGE-OK pixel=ff0000\n");

    /* Clearing, stacking, moving and resizing all go through the same
     * offscreen buffers and z-ordered publication path. */
    if (!XClearArea(display, top, 140, 80, 20, 10, True) ||
        !XFlush(display) ||
        !expect_pixel(display, top, 140, 80, 0x2b1f3aUL, "clear-area")) {
        printf("X11-CLEAR-FAIL\n");
        return fail_client(display, gc);
    }
    printf("X11-CLEAR-OK pixel=2b1f3a\n");

    if (!XLowerWindow(display, top) || !XFlush(display) ||
        !expect_screen_pixel(display, 480, 260, 0x1a3a6aUL, "lower")) {
        printf("X11-LOWER-FAIL\n");
        return fail_client(display, gc);
    }
    printf("X11-LOWER-OK hidden=1a3a6a\n");

    if (!XRaiseWindow(display, top) || !XFlush(display) ||
        !expect_screen_pixel(display, 480, 260, 0x3a2b5aUL, "raise")) {
        printf("X11-RAISE-FAIL\n");
        return fail_client(display, gc);
    }
    printf("X11-RAISE-OK shown=3a2b5a\n");

    if (!XMoveWindow(display, top, 500, 300) || !XFlush(display) ||
        !expect_screen_pixel(display, 480, 260, 0x1a3a6aUL, "moved-away") ||
        !expect_screen_pixel(display, 620, 380, 0x3a2b5aUL, "moved-here")) {
        printf("X11-MOVE-FAIL\n");
        return fail_client(display, gc);
    }
    printf("X11-MOVE-OK from=420,220 to=580,360\n");

    if (!XResizeWindow(display, top, 100, 60) || !XFlush(display) ||
        !expect_screen_pixel(display, 690, 380, 0x1a3a6aUL, "resized-away") ||
        !expect_screen_pixel(display, 620, 380, 0x3a2b5aUL, "resized-here")) {
        printf("X11-RESIZE-FAIL\n");
        return fail_client(display, gc);
    }
    printf("X11-RESIZE-OK 100x60\n");

    /* The console cursor is placed on top of the window. A working graphics
     * mode keeps that glyph in the shadow buffer, so the visible pixel stays
     * exactly as the client drew it. */
    static const char probe[] = "\033[5;11HX";
    ok &= expect_pixel(display, window, 0, 4, 0x101820UL, "probe-before");
    if (write(1, probe, sizeof(probe) - 1) != (ssize_t)(sizeof(probe) - 1)) {
        ok = 0;
    }
    ok &= expect_pixel(display, window, 0, 4, 0x101820UL, "console-blocked");
    if (!ok) {
        printf("X11-CONSOLE-BLOCKED-FAIL\n");
        XFreeGC(display, gc);
        XCloseDisplay(display);
        return 1;
    }
    printf("X11-CONSOLE-BLOCKED-OK cursor=5,11\n");

    /* Keyboard events are ordinary tty bytes turned into X KeyPress events by
     * the shim.  Q followed by Enter proves XPending/XNextEvent/XLookupString. */
    printf("X11-INPUT-READY press Q then ENTER\n");
    fflush(stdout);
    int saw_q = 0;
    int saw_return = 0;
    for (int i = 0; i < 16 && !saw_return; ++i) {
        XEvent event;
        if (XNextEvent(display, &event) != 0) break;
        if (event.type != KeyPress) continue;

        char text[8];
        KeySym sym = 0;
        const int length = XLookupString(&event.xkey, text, sizeof(text),
                                         &sym, NULL);
        if (length > 0 && text[0] == 'q') {
            saw_q = 1;
            const int pending = XPending(display);
            if (pending < 1) {
                printf("X11-PENDING-FAIL count=%d\n", pending);
                saw_q = -1;
                break;
            }
            printf("X11-PENDING-OK count=%d\n", pending);
            printf("X11-INPUT-OK key=q lookup=q\n");
            fflush(stdout);
        }
        if (sym == XK_Return ||
            (length > 0 && (text[0] == '\r' || text[0] == '\n'))) {
            saw_return = 1;
        }
    }
    if (saw_q != 1 || !saw_return) {
        printf("X11-INPUT-FAIL q=%d return=%d\n", saw_q, saw_return);
        XFreeGC(display, gc);
        XCloseDisplay(display);
        return 1;
    }
    printf("X11-INPUT-RETURN-OK\n");
    fflush(stdout);

    printf("X11-WAITING-FOR-CLOSE press Ctrl+Esc or Ctrl+C\n");
    fflush(stdout);
    int key = 0;
    if (!XWnkWaitForClose(display, &key)) {
        printf("X11-CLOSE-FAIL\n");
        XFreeGC(display, gc);
        XCloseDisplay(display);
        return 1;
    }
    printf("X11-CLOSE-KEY key=%s\n", key == 0x1B ? "ctrl-esc" : "ctrl-c");
    fflush(stdout);

    XFreeGC(display, gc);
    XCloseDisplay(display);

    unsigned long restored = 0;
    if (!XWnkReadScreenPixel(display, 80, 64, &restored) ||
        restored != 0x000000UL) {
        printf("X11-CONSOLE-RESTORE-FAIL pixel=%06lx\n", restored);
        return 1;
    }
    printf("X11-CONSOLE-RESTORED-OK pixel=%06lx\n", restored);
    printf("X11-HELLO-OK first Linux graphical program\n");
    return 0;
}
