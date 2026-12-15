/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* WnkaOS X11 wire-protocol subset shared by the server and the Xlib client.
 *
 * This is a real X11 connection over an AF_UNIX stream socket: the client
 * sends the standard connection-setup block, then ordinary X11 requests
 * (CreateWindow, MapWindow, CreateGC, PolyFillRectangle, PutImage, ...), and
 * the server answers with standard replies and events.  Only the subset used
 * by the bundled client is implemented, but the framing, byte order, resource
 * ids and setup reply are the real protocol, not a private shim.
 *
 * The socket uses the abstract namespace so no filesystem is required:
 * "\0wnka-x0" plays the role of the usual /tmp/.X11-unix/X0 socket. */
#ifndef WNK_X11_PROTO_H
#define WNK_X11_PROTO_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>

#define WNK_X11_SOCKET_NAME "wnka-x0"
#define WNK_X11_VENDOR "WnkaOS X11"
#define WNK_X11_PROTOCOL_MAJOR 11
#define WNK_X11_PROTOCOL_MINOR 0

/* Server-owned resource range advertised in the setup reply.  Clients build
 * ids as base | (counter & mask), exactly like Xlib does. */
#define WNK_X11_RESOURCE_BASE 0x02000000u
#define WNK_X11_RESOURCE_MASK 0x001fffffu
#define WNK_X11_ROOT_ID 0x00000100u

/* Request opcodes (the subset we implement). */
enum {
    X11_CreateWindow = 1,
    X11_ChangeWindowAttributes = 2,
    X11_GetWindowAttributes = 3,
    X11_DestroyWindow = 4,
    X11_MapWindow = 8,
    X11_UnmapWindow = 10,
    X11_ConfigureWindow = 12,
    X11_GetGeometry = 14,
    X11_QueryTree = 15,
    X11_InternAtom = 16,
    X11_GetAtomName = 17,
    X11_GrabButton = 28,
    X11_UngrabButton = 29,
    X11_GrabKey = 33,
    X11_UngrabKey = 34,
    X11_AllowEvents = 35,
    X11_GrabServer = 36,
    X11_UngrabServer = 37,
    X11_QueryPointer = 38,
    X11_GetInputFocus = 43,
    X11_CreatePixmap = 53,
    X11_FreePixmap = 54,
    X11_CreateGC = 55,
    X11_ChangeGC = 56,
    X11_CopyGC = 57,
    X11_FreeGC = 60,
    X11_ClearArea = 61,
    X11_CopyArea = 62,
    X11_PolyPoint = 64,
    X11_PolyLine = 65,
    X11_PolySegment = 66,
    X11_PolyRectangle = 67,
    X11_PolyFillRectangle = 70,
    X11_PolyFillArc = 71,
    X11_PutImage = 72,
    X11_GetImage = 73,
    X11_ImageText8 = 76,
    X11_CreateColormap = 78,
    X11_FreeColormap = 79,
    X11_AllocColor = 84,
    /* WnkaOS extension: draw text with the built-in 8x16 VGA font.  Unlike
     * ImageText8 this keeps lowercase and cp866 Cyrillic glyphs. */
    X11_WnkImageText8 = 90,
    /* WnkaOS extension: set the title drawn by the built-in window frames. */
    X11_WnkSetTitle = 91,
    X11_QueryExtension = 98,
    X11_ListExtensions = 99,
    X11_NoOperation = 127
};

/* Event codes used by the subset. */
enum {
    X11_KeyPress = 2,
    X11_KeyRelease = 3,
    X11_ButtonPress = 4,
    X11_ButtonRelease = 5,
    X11_MotionNotify = 6,
    X11_Expose = 12,
    X11_CreateNotify = 16,
    X11_DestroyNotify = 17,
    X11_UnmapNotify = 18,
    X11_MapNotify = 19,
    X11_MapRequest = 20,
    X11_ReparentNotify = 21,
    X11_ConfigureNotify = 22,
    X11_ConfigureRequest = 23,
    X11_ClientMessage = 33
};

/* Event-mask bits used by the subset. */
enum {
    X11_KeyPressMask = 1u << 0,
    X11_KeyReleaseMask = 1u << 1,
    X11_ButtonPressMask = 1u << 2,
    X11_ButtonReleaseMask = 1u << 3,
    X11_EnterWindowMask = 1u << 4,
    X11_LeaveWindowMask = 1u << 5,
    X11_PointerMotionMask = 1u << 6,
    X11_Button1MotionMask = 1u << 8,
    X11_Button2MotionMask = 1u << 9,
    X11_Button3MotionMask = 1u << 10,
    X11_ExposureMask = 1u << 15,
    X11_StructureNotifyMask = 1u << 17,
    X11_SubstructureNotifyMask = 1u << 19,
    X11_SubstructureRedirectMask = 1u << 20,
    X11_FocusChangeMask = 1u << 21,
    X11_PropertyChangeMask = 1u << 22
};

#define X11_ANY_MODIFIER 0x8000u
#define X11_ANY_BUTTON 0u

/* Window attribute value-mask bits. */
enum {
    X11_CWBackPixmap = 1u << 0,
    X11_CWBackPixel = 1u << 1,
    X11_CWBorderPixmap = 1u << 2,
    X11_CWBorderPixel = 1u << 3,
    X11_CWOverrideRedirect = 1u << 9,
    X11_CWEventMask = 1u << 11
};

/* GC value-mask bits. */
enum {
    X11_GCFunction = 1u << 0,
    X11_GCPlaneMask = 1u << 1,
    X11_GCForeground = 1u << 2,
    X11_GCBackground = 1u << 3,
    X11_GCLineWidth = 1u << 4
};

/* ConfigureWindow value-mask bits. */
enum {
    X11_CWX = 1u << 0,
    X11_CWY = 1u << 1,
    X11_CWWidth = 1u << 2,
    X11_CWHeight = 1u << 3,
    X11_CWBorderWidth = 1u << 4,
    X11_CWSibling = 1u << 5,
    X11_CWStackMode = 1u << 6
};

enum { X11_StackAbove = 0, X11_StackBelow = 1 };

/* Kernel framebuffer ABI (SYS_FB_INFO / SYS_FB_MAP) used by both sides. */
#ifndef SYS_FB_INFO
#define SYS_FB_INFO 1000
#endif
#ifndef SYS_FB_MAP
#define SYS_FB_MAP 1001
#endif
#ifndef SYS_MOUSE_STATE
#define SYS_MOUSE_STATE 1002
#endif
#ifndef WNK_KDSETMODE
#define WNK_KDSETMODE 0x4B3Au
#endif
#define WNK_KD_TEXT 0u
#define WNK_KD_GRAPHICS 1u

#define WNK_PIXEL_RGB 0u
#define WNK_PIXEL_BGR 1u

typedef struct {
    uint64_t phys_base;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t pixel_format;
    uint64_t size_bytes;
} WnkFbInfo;

_Static_assert(sizeof(WnkFbInfo) == 32, "LSSFWO FB ABI layout changed");

/* Linux-ABI-neutral mouse snapshot returned by SYS_MOUSE_STATE (1002).
 * dx/dy are accumulated deltas since the previous read (dy positive is up);
 * buttons is a bitmask (1 left, 2 right, 4 middle) and packets is a
 * monotonically increasing diagnostic counter. */
typedef struct {
    int32_t dx;
    int32_t dy;
    uint32_t buttons;
    uint32_t packets;
} WnkMouseState;

_Static_assert(sizeof(WnkMouseState) == 16, "mouse ABI layout changed");

static inline unsigned wnk_get16(const unsigned char *p) {
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

static inline unsigned wnk_get32(const unsigned char *p) {
    return (unsigned)p[0] | ((unsigned)p[1] << 8) |
           ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}

static inline void wnk_put16(unsigned char *p, unsigned value) {
    p[0] = (unsigned char)(value & 0xffu);
    p[1] = (unsigned char)((value >> 8) & 0xffu);
}

static inline void wnk_put32(unsigned char *p, unsigned value) {
    p[0] = (unsigned char)(value & 0xffu);
    p[1] = (unsigned char)((value >> 8) & 0xffu);
    p[2] = (unsigned char)((value >> 16) & 0xffu);
    p[3] = (unsigned char)((value >> 24) & 0xffu);
}

static inline uint32_t wnk_pack_rgb(uint32_t format, unsigned long rgb) {
    rgb &= 0x00ffffffUL;
    if (format == WNK_PIXEL_RGB) {
        return ((uint32_t)(rgb & 0x000000ffUL) << 16) |
               (uint32_t)(rgb & 0x0000ff00UL) |
               ((uint32_t)(rgb & 0x00ff0000UL) >> 16);
    }
    return (uint32_t)rgb;
}

static inline unsigned long wnk_unpack_rgb(uint32_t format, uint32_t raw) {
    if (format == WNK_PIXEL_RGB) {
        return ((unsigned long)(raw & 0x000000ffu) << 16) |
               ((unsigned long)(raw & 0x0000ff00u)) |
               ((unsigned long)(raw & 0x00ff0000u) >> 16);
    }
    return (unsigned long)(raw & 0x00ffffffu);
}

/* Standard X keycode for a console byte.  Printable characters map to
 * keycode = byte + 8, so keysym = keycode - 8 recovers the ASCII value. */
static inline unsigned wnk_keycode_for(unsigned char byte) {
    switch (byte) {
        case 0x1b: return 9u;       /* Escape */
        case '\b': case 0x7f: return 22u;
        case '\t': return 23u;
        case '\n': case '\r': return 36u;
        case ' ': return 65u;
        default: break;
    }
    /* Control bytes are the letter keys with ControlMask, not their own
     * keycodes: Ctrl+R is keycode('r') with state 4. */
    if (byte >= 1u && byte <= 26u) {
        return (unsigned)(byte + ('a' - 1u)) + 8u;
    }
    return (unsigned)byte + 8u;
}

static inline unsigned wnk_state_for(unsigned char byte) {
    if (byte >= 'A' && byte <= 'Z') return 1u; /* ShiftMask */
    if (byte < 0x20 && byte != 0x1b && byte != '\t' && byte != '\n' &&
        byte != '\r' && byte != '\b') {
        return 4u; /* ControlMask */
    }
    return 0u;
}

/* Inverse of wnk_keycode_for(), used by the client to recover the original
 * console byte for the close-key extension. */
static inline unsigned char wnk_byte_for_keycode(unsigned keycode) {
    if (keycode == 9u) return 0x1b;
    if (keycode == 65u) return ' ';
    if (keycode == 36u) return '\r';
    if (keycode >= 8u) return (unsigned char)(keycode - 8u);
    return 0;
}

static inline socklen_t wnk_x11_address(struct sockaddr_un *address,
                                        const char *name) {
    memset(address, 0, sizeof(*address));
    address->sun_family = AF_UNIX;
    address->sun_path[0] = '\0';
    const size_t length = strlen(name);
    memcpy(address->sun_path + 1, name, length);
    return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + length);
}

#endif /* WNK_X11_PROTO_H */
