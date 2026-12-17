/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "arch/arch.h"
#include "arch/io.h"
#include "drivers/usb_hid.h"
#include "task/task.h"
#include "user/syscall.h"

namespace {

constexpr usize BUFFER_SIZE = 256;

volatile char g_buffer[BUFFER_SIZE];
volatile usize g_head = 0;
volatile usize g_tail = 0;

// HID has no interrupt path; poll it at most once per scheduler tick so the
// poll()/read() pair on stdin cannot enqueue the same report twice.
void poll_usb_keyboard() {
    static volatile u64 last_tick = ~0ULL;
    const u64 now = timer::ticks();
    if (now == last_tick) return;
    last_tick = now;
    usb::hid::poll_input();
}
bool g_shift = false;
bool g_caps = false;
bool g_num_led = true;
bool g_scroll_led = false;
bool g_extended = false;
bool g_ctrl = false;
bool g_alt = false;
bool g_ctrl_c_pending = false;

const char kScancodeMap[58] = {
    0, 27,
    '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=',
    '\b', '\t',
    'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']',
    '\n',
    0, // left ctrl
    'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    0, // left shift
    '\\',
    'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/',
    0, // right shift
    '*',
    0, // left alt
    ' ',
};

void push(char c) {
    usize next = (g_head + 1) % BUFFER_SIZE;
    if (next == g_tail) return; // drop when full
    g_buffer[g_head] = c;
    g_head = next;
}

char apply_modifiers(char c) {
    bool letter = (c >= 'a' && c <= 'z');
    bool upper = letter ? (g_caps != g_shift) : g_shift;
    if (letter) return upper ? static_cast<char>(c - 'a' + 'A') : c;
    if (!g_shift) return c;

    switch (c) {
        case '1': return '!';
        case '2': return '@';
        case '3': return '#';
        case '4': return '$';
        case '5': return '%';
        case '6': return '^';
        case '7': return '&';
        case '8': return '*';
        case '9': return '(';
        case '0': return ')';
        case '-': return '_';
        case '=': return '+';
        case '[': return '{';
        case ']': return '}';
        case '\\': return '|';
        case ';': return ':';
        case '\'': return '"';
        case '`': return '~';
        case ',': return '<';
        case '.': return '>';
        case '/': return '?';
        default: return c;
    }
}

} // namespace

namespace keyboard {

void init() {
    for (int i = 0; i < 32 && (inb(0x64) & 0x01) != 0; ++i) {
        (void)inb(0x60);
    }
    pic::unmask(1);
}

int getchar() {
    // WnShellUX inside TinyWM: the in-kernel shell reads its line discipline
    // from the PTY slave inherited from wnka-term instead of the console.
    if (__atomic_load_n(&syscall::g_shell_bridge_count, __ATOMIC_ACQUIRE) != 0) {
        task::Task* self = task::current();
        if (self != nullptr && self->shell_attached && self->shell_in_fd >= 0) {
            unsigned char byte = 0;
            const i64 got = syscall::kernel_fd_read(self->shell_in_fd, &byte, 1);
            if (got == 1) return static_cast<int>(byte);
            return -1;
        }
    }
    // USB HID reports are delivered by polling (there is no interrupt
    // endpoint IRQ path yet). Do it here so every consumer - login prompts,
    // the shell, TTY reads, user-space stdin and the editor - sees a USB
    // keyboard without an explicit `hid` command.
    poll_usb_keyboard();
    if (g_head == g_tail) return -1;
    char c = g_buffer[g_tail];
    g_tail = (g_tail + 1) % BUFFER_SIZE;
    return static_cast<int>(static_cast<u8>(c));
}

bool available() {
    // USB HID has no interrupt endpoint here: reports are only fetched by
    // polling.  getchar() already does this, but poll()/select() on stdin only
    // calls available().  Without this a real QEMU window's USB keyboard never
    // wakes the X server (serial input masked the bug in headless tests).
    poll_usb_keyboard();
    return g_head != g_tail;
}

bool check_ctrl_c() {
    bool pending = g_ctrl_c_pending;
    g_ctrl_c_pending = false;
    return pending;
}

bool ctrl_down() { return g_ctrl; }
bool shift_down() { return g_shift; }
bool alt_down() { return g_alt; }
bool num_lock_on() { return g_num_led; }
bool caps_lock_on() { return g_caps; }
bool scroll_lock_on() { return g_scroll_led; }

bool set_leds(bool num_lock, bool caps_lock, bool scroll_lock) {
    g_num_led = num_lock;
    g_caps = caps_lock;
    g_scroll_led = scroll_lock;

    const u8 bits = static_cast<u8>((scroll_lock ? 1u : 0u) |
                                    (num_lock ? 2u : 0u) |
                                    (caps_lock ? 4u : 0u));
    for (int i = 0; i < 100 && (inb(0x64) & 0x02u) != 0; ++i) io_wait();
    outb(0x64, 0xED);
    io_wait();
    outb(0x60, bits);
    io_wait();
    return true;
}

namespace { void handle_scancode(u8 scancode); }

void inject(u8 scancode) {
    // Shared with the PS/2 path so USB HID reports use the exact same
    // scancode state machine (modifiers, escapes, LEDs, Ctrl+C).
    handle_scancode(scancode);
}

void on_irq() {
    u8 scancode = inb(0x60);
    handle_scancode(scancode);
}

namespace {
void handle_scancode(u8 scancode) {

    bool release = (scancode & 0x80) != 0;
    u8 code = static_cast<u8>(scancode & 0x7F);

    if (scancode == 0xE0) {
        g_extended = true;
        return;
    }
    if (g_extended) {
        g_extended = false;
        if (code == 0x38) { // right alt
            g_alt = !release;
            return;
        }
        if (release) return;
        // Arrows and navigation keys are delivered as ANSI escape sequences
        // so the shell and the editor share one parser.
        switch (code) {
            case 0x48: push(0x1B); push('['); push('A'); return; // up
            case 0x50: push(0x1B); push('['); push('B'); return; // down
            case 0x4D: push(0x1B); push('['); push('C'); return; // right
            case 0x4B: push(0x1B); push('['); push('D'); return; // left
            case 0x47: push(0x1B); push('['); push('1'); push('~'); return;
            case 0x4F: push(0x1B); push('['); push('4'); push('~'); return;
            case 0x52: push(0x1B); push('['); push('2'); push('~'); return;
            case 0x53: push(0x1B); push('['); push('3'); push('~'); return;
            case 0x49: push(0x1B); push('['); push('5'); push('~'); return;
            case 0x51: push(0x1B); push('['); push('6'); push('~'); return;
            default: return;
        }
    }

    if (code == 0x1D) { // Control
        g_ctrl = !release;
        return;
    }
    if (code == 0x38) { // Alt
        g_alt = !release;
        return;
    }
    if (code == 0x2A || code == 0x36) {
        g_shift = !release;
        return;
    }
    if (code == 0x3A) {
        if (!release) set_leds(g_num_led, !g_caps, g_scroll_led);
        return;
    }
    if (release) return;

    // Function keys: F1..F10 -> ESC [ 11~..21~, F11/F12 -> 23~/24~.
    if (code >= 0x3B && code <= 0x44) {
        static const u8 fkey_number[10] = {11, 12, 13, 14, 15, 17, 18, 19, 20, 21};
        u8 number = fkey_number[code - 0x3B];
        char digits[3];
        u8 n = 0;
        do {
            digits[n++] = static_cast<char>('0' + (number % 10));
            number = static_cast<u8>(number / 10);
        } while (number != 0);
        push(0x1B);
        push('[');
        while (n > 0) push(digits[--n]);
        push('~');
        return;
    }
    if (code == 0x57 || code == 0x58) { // F11, F12
        push(0x1B);
        push('[');
        push('2');
        push(static_cast<char>('0' + (code == 0x57 ? 3 : 4)));
        push('~');
        return;
    }

    // Shift+Tab is sent as the xterm sequence ESC [ Z so clients can tell it
    // apart from a plain Tab (Win95-style reverse focus cycling).
    if (code == 0x0F && g_shift) {
        push(0x1B);
        push('[');
        push('Z');
        return;
    }

    // PS/2 set 1 scancode 0x56: Non-US backslash/pipe key (102-key layouts),
    // physically near Left Shift / Right Shift depending on layout.
    if (code == 0x56) {
        push(g_shift ? '|' : '\\');
        return;
    }

    if (code < sizeof(kScancodeMap)) {
        char c = kScancodeMap[code];
        if (c != 0) {
            char modulated = apply_modifiers(c);
            if (g_ctrl && (modulated == 'c' || modulated == 'C')) {
                // Inside TinyWM the byte belongs to the focused PTY: xserver
                // reads stdin and forwards it to wnka-term, whose attached
                // shell stops only the active program.  A global pending flag
                // here would let the timer kill xserver/TinyWM/wnka-term.
                if (__atomic_load_n(&syscall::g_shell_bridge_count,
                                    __ATOMIC_ACQUIRE) != 0) {
                    push(0x03);
                } else {
                    g_ctrl_c_pending = true;
                }
            } else {
                push(modulated);
            }
        }
    }
}

} // namespace

} // namespace keyboard
