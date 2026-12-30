/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#ifndef WNK_X11_XLIB_H
#define WNK_X11_XLIB_H

/* Minimal Xlib-compatible surface for WnkaOS LSSFWO programs.
 *
 * This is intentionally a small subset of the real X11 headers: enough for
 * a statically linked Linux program to open a display, create and map a
 * window, draw with a graphics context and flush.  The implementation behind
 * it (linux-progs/x11/libx11_wnka.c) is a real X11 client: it connects to the
 * userspace X server over an AF_UNIX stream socket and speaks the X11 wire
 * protocol. */
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int Bool;
typedef unsigned long XID;
typedef XID Window;
typedef XID Drawable;
typedef XID GC;
typedef XID Colormap;
typedef unsigned long Pixel;
typedef unsigned char KeyCode;

#define False 0
#define True 1
#define None 0L
#define Expose 12
#define ZPixmap 2
#define KeyPress 2
#define KeyRelease 3
#define ButtonPress 4
#define ButtonRelease 5
#define MotionNotify 6
#define MapNotify 19
#define MapRequest 20
#define ConfigureNotify 22
#define ConfigureRequest 23

#define GrabModeSync 0
#define GrabModeAsync 1
#define AnyModifier (1u << 15)
#define AnyButton 0
#define Button1 1
#define Button2 2
#define Button3 3

#define ShiftMask   (1u << 0)
#define LockMask    (1u << 1)
#define ControlMask (1u << 2)
#define Mod1Mask    (1u << 3)
#define Mod2Mask    (1u << 4)
#define Mod3Mask    (1u << 5)
#define Mod4Mask    (1u << 6)
#define Mod5Mask    (1u << 7)

#define KeyPressMask          (1u << 0)
#define KeyReleaseMask        (1u << 1)
#define ButtonPressMask       (1u << 2)
#define ButtonReleaseMask     (1u << 3)
#define PointerMotionMask     (1u << 6)
#define ExposureMask          (1u << 15)
#define StructureNotifyMask   (1u << 17)
#define SubstructureNotifyMask (1u << 19)
#define SubstructureRedirectMask (1u << 20)
#define FocusChangeMask       (1u << 21)
#define PropertyChangeMask    (1u << 22)

#define IsUnmapped 0
#define IsUnviewable 1
#define IsViewable 2

/* Real Xlib exposes these as macros over DefaultScreen/RootWindow.  The
 * WnkaOS server has a single screen, so they resolve to the default root. */
#define DefaultScreen(dpy) 0
#define DefaultRootWindow(dpy) XDefaultRootWindow(dpy)
#define RootWindow(dpy, screen) XDefaultRootWindow(dpy)

typedef unsigned long KeySym;
typedef unsigned long Time;

#define XK_BackSpace 0xff08UL
#define XK_Tab       0xff09UL
#define XK_Return    0xff0dUL
#define XK_Escape    0xff1bUL
#define XK_F1        0xffbeUL
#define XK_F2        0xffbfUL
#define XK_F3        0xffc0UL
#define XK_F4        0xffc1UL
#define XK_F5        0xffc2UL
#define XK_F6        0xffc3UL
#define XK_F7        0xffc4UL
#define XK_F8        0xffc5UL
#define XK_F9        0xffc6UL
#define XK_F10       0xffc7UL
#define XK_F11       0xffc8UL
#define XK_F12       0xffc9UL

typedef struct _XDisplay Display;
typedef struct _XImage XImage;
typedef struct { int unused; } Visual;
typedef struct { int unused; } Screen;

typedef struct {
    int type;
    unsigned long serial;
    Bool send_event;
    Display *display;
    Window window;
} XAnyEvent;

typedef struct {
    int type;
    unsigned long serial;
    Bool send_event;
    Display *display;
    Window window;
    Window root;
    Window subwindow;
    Time time;
    int x;
    int y;
    int x_root;
    int y_root;
    unsigned int state;
    unsigned int keycode;
    Bool same_screen;
} XKeyEvent;

typedef struct {
    int type;
    unsigned long serial;
    Bool send_event;
    Display *display;
    Window window;
    int x;
    int y;
    int width;
    int height;
    int count;
} XExposeEvent;

typedef struct {
    int type;
    unsigned long serial;
    Bool send_event;
    Display *display;
    Window window;
    Window root;
    Window subwindow;
    Time time;
    int x;
    int y;
    int x_root;
    int y_root;
    unsigned int state;
    unsigned int button;
    Bool same_screen;
} XButtonEvent;

typedef struct {
    int type;
    unsigned long serial;
    Bool send_event;
    Display *display;
    Window window;
    Window root;
    Window subwindow;
    Time time;
    int x;
    int y;
    int x_root;
    int y_root;
    unsigned int state;
    char is_hint;
    Bool same_screen;
} XMotionEvent;

typedef struct {
    int type;
    unsigned long serial;
    Bool send_event;
    Display *display;
    Window parent;
    Window window;
} XMapRequestEvent;

typedef struct {
    int type;
    unsigned long serial;
    Bool send_event;
    Display *display;
    Window parent;
    Window window;
    int x;
    int y;
    int width;
    int height;
    int border_width;
    Window above;
    int detail;
    unsigned long value_mask;
} XConfigureRequestEvent;

typedef struct {
    int x;
    int y;
    int width;
    int height;
    int border_width;
    int depth;
    Visual *visual;
    Window root;
    int class;
    int bit_gravity;
    int win_gravity;
    int backing_store;
    unsigned long backing_planes;
    unsigned long backing_pixel;
    Bool save_under;
    Colormap colormap;
    Bool map_installed;
    int map_state;
    long all_event_masks;
    long your_event_mask;
    long do_not_propagate_mask;
    Bool override_redirect;
    Screen *screen;
} XWindowAttributes;

typedef union {
    int type;
    XAnyEvent xany;
    XKeyEvent xkey;
    XExposeEvent xexpose;
    XButtonEvent xbutton;
    XMotionEvent xmotion;
    XMapRequestEvent xmaprequest;
    XConfigureRequestEvent xconfigurerequest;
    long pad[24];
} XEvent;

/* Local image layout: 32-bit packed pixels in the framebuffer's native byte
 * order.  `owns_data` is a shim extension used by XDestroyImage(). */
struct _XImage {
    int width;
    int height;
    int xoffset;
    int format;
    char *data;
    int byte_order;
    int bitmap_unit;
    int bitmap_bit_order;
    int bitmap_pad;
    int depth;
    int bytes_per_line;
    int bits_per_pixel;
    unsigned long red_mask;
    unsigned long green_mask;
    unsigned long blue_mask;
    void *obdata;
    int owns_data;
};

typedef struct {
    unsigned long foreground;
    unsigned long background;
    int function;
} XGCValues;

#define GCForeground (1UL << 0)
#define GCBackground (1UL << 1)

Display *XOpenDisplay(const char *display_name);
int XCloseDisplay(Display *display);

int XDisplayWidth(Display *display, int screen_number);
int XDisplayHeight(Display *display, int screen_number);
int XDefaultDepth(Display *display, int screen_number);
unsigned long XWhitePixel(Display *display, int screen_number);
unsigned long XBlackPixel(Display *display, int screen_number);

Window XDefaultRootWindow(Display *display);
Window XRootWindow(Display *display, int screen_number);
Window XCreateSimpleWindow(Display *display, Window parent, int x, int y,
                           unsigned int width, unsigned int height,
                           unsigned int border_width,
                           unsigned long background,
                           unsigned long border);
int XMapWindow(Display *display, Window window);
int XUnmapWindow(Display *display, Window window);
int XDestroyWindow(Display *display, Window window);

GC XCreateGC(Display *display, Drawable drawable, unsigned long valuemask,
             const XGCValues *values);
int XFreeGC(Display *display, GC gc);
int XSetForeground(Display *display, GC gc, unsigned long foreground);
int XSetBackground(Display *display, GC gc, unsigned long background);

int XFillRectangle(Display *display, Drawable drawable, GC gc,
                   int x, int y, unsigned int width, unsigned int height);
int XDrawRectangle(Display *display, Drawable drawable, GC gc,
                   int x, int y, unsigned int width, unsigned int height);
int XDrawLine(Display *display, Drawable drawable, GC gc,
              int x1, int y1, int x2, int y2);
int XDrawString(Display *display, Drawable drawable, GC gc,
                int x, int y, const char *string, int length);
int XWnkDrawText8(Display *display, Drawable drawable, GC gc,
                  int x, int y, const char *string, int length);
int XConnectionNumber(Display *display);
int XWnkSetWindowTitle(Display *display, Window window, const char *title);
/* WnkaOS shim extension: mark a window override_redirect so the compositor
 * draws it without a title bar/frame (used for panels, menus and dialogs). */
int XWnkSetOverrideRedirect(Display *display, Window window,
                            Bool override_redirect);

int XMoveWindow(Display *display, Window window, int x, int y);
int XMoveResizeWindow(Display *display, Window window, int x, int y,
                      unsigned int width, unsigned int height);
int XResizeWindow(Display *display, Window window,
                  unsigned int width, unsigned int height);
int XRaiseWindow(Display *display, Window window);
int XLowerWindow(Display *display, Window window);
int XMapRaised(Display *display, Window window);
int XSelectInput(Display *display, Window window, long event_mask);
int XGrabKey(Display *display, int keycode, unsigned int modifiers,
             Window grab_window, Bool owner_events, int pointer_mode,
             int keyboard_mode);
int XUngrabKey(Display *display, int keycode, unsigned int modifiers,
               Window grab_window);
int XGrabButton(Display *display, unsigned int button, unsigned int modifiers,
                Window grab_window, Bool owner_events, unsigned int event_mask,
                int pointer_mode, int keyboard_mode, Window confine_to,
                unsigned long cursor);
int XUngrabButton(Display *display, unsigned int button,
                  unsigned int modifiers, Window grab_window);
int XGetWindowAttributes(Display *display, Window window,
                         XWindowAttributes *attributes);
KeySym XStringToKeysym(const char *name);
KeyCode XKeysymToKeycode(Display *display, KeySym keysym);
int XClearWindow(Display *display, Window window);
int XClearArea(Display *display, Window window, int x, int y,
               unsigned int width, unsigned int height, Bool exposures);

XImage *XCreateImage(Display *display, Visual *visual, unsigned int depth,
                     int format, int xoffset, char *data,
                     unsigned int width, unsigned int height,
                     int bitmap_pad, int bytes_per_line);
int XDestroyImage(XImage *image);
XImage *XGetImage(Display *display, Drawable drawable, int x, int y,
                  unsigned int width, unsigned int height,
                  unsigned long plane_mask, int format);
int XPutImage(Display *display, Drawable drawable, GC gc, XImage *image,
              int src_x, int src_y, int dest_x, int dest_y,
              unsigned int width, unsigned int height);
int XCopyArea(Display *display, Drawable src, Drawable dest, GC gc,
              int src_x, int src_y, unsigned int width, unsigned int height,
              int dest_x, int dest_y);

int XFlush(Display *display);
int XSync(Display *display, Bool discard);
int XPending(Display *display);
int XNextEvent(Display *display, XEvent *event_return);
int XLookupString(XKeyEvent *event_struct, char *buffer_return,
                  int bytes_buffer, KeySym *keysym_return, void *status_in_out);

/* WnkaOS shim extension, not part of X11: read back the logical 0x00RRGGBB
 * value stored in the framebuffer.  The demo uses it to prove that its
 * drawing really reached the GOP surface. */
int XWnkReadPixel(Display *display, Drawable drawable,
                  int x, int y, unsigned long *pixel);

/* WnkaOS shim extension: block until stdin delivers a graphics close key.
 * `key` receives 0x1b (Ctrl+Esc/Escape) or 0x03 (Ctrl+C). */
int XWnkWaitForClose(Display *display, int *key);

/* WnkaOS shim extension: read a framebuffer pixel in absolute screen
 * coordinates. Unlike XWnkReadPixel it also works after XCloseDisplay(), so a
 * client can prove the console repainted its window pixels on exit. */
int XWnkReadScreenPixel(Display *display, int x, int y, unsigned long *pixel);

#ifdef __cplusplus
}
#endif

#endif /* WNK_X11_XLIB_H */
