/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "editor/editor.h"
#include "arch/arch.h"
#include "console/console.h"
#include "console/serial.h"
#include "core/error.h"
#include "core/log.h"
#include "core/string.h"
#include "fs/vfs.h"

namespace {

constexpr usize MAX_LINES = 512;
constexpr usize LINE_CAP = 240;
constexpr usize PATH_CAP = 256;

char g_path[PATH_CAP] = "untitled.txt";
char g_lines[MAX_LINES][LINE_CAP] = {};
usize g_count = 1;
usize g_cx = 0;
usize g_cy = 0;
usize g_top = 0;
bool g_dirty = false;
bool g_saved_once = false;
char g_note[128] = "";

void copy_path(const char* path) {
    if (path == nullptr || *path == '\0') return;
    usize len = strlen(path);
    if (len >= PATH_CAP) len = PATH_CAP - 1;
    memcpy(g_path, path, len);
    g_path[len] = '\0';
}

void note(const char* text) {
    usize len = strlen(text);
    if (len >= sizeof(g_note)) len = sizeof(g_note) - 1;
    memcpy(g_note, text, len);
    g_note[len] = '\0';
}

void load_file(const char* path) {
    copy_path(path);
    g_count = 1;
    g_lines[0][0] = '\0';
    g_cx = 0;
    g_cy = 0;
    g_top = 0;
    g_dirty = false;
    g_saved_once = false;

    vfs::Node* node = vfs::resolve(path);
    if (node == nullptr || node->type != vfs::NodeType::File ||
        node->data == nullptr) {
        note("New file - Ctrl+S to save");
        return;
    }

    usize line = 0;
    usize column = 0;
    for (usize i = 0; i < node->size; ++i) {
        const char c = static_cast<char>(node->data[i]);
        if (c == '\r') continue;
        if (c == '\n') {
            g_lines[line][column] = '\0';
            if (line + 1 < MAX_LINES) {
                ++line;
                column = 0;
            }
            continue;
        }
        if (column + 1 < LINE_CAP) g_lines[line][column++] = c;
    }
    g_lines[line][column] = '\0';
    g_count = line + 1;
    note("Loaded file");
}

bool save_file() {
    usize total = 0;
    for (usize i = 0; i < g_count; ++i) {
        total += strlen(g_lines[i]) + 1;
    }
    char* buffer = new char[total + 1];
    if (buffer == nullptr) {
        note("Save failed: out of memory");
        return false;
    }
    usize pos = 0;
    for (usize i = 0; i < g_count; ++i) {
        const usize len = strlen(g_lines[i]);
        memcpy(buffer + pos, g_lines[i], len);
        pos += len;
        buffer[pos++] = '\n';
    }
    buffer[pos] = '\0';

    vfs::clear_error();
    const bool ok = vfs::write_file(g_path, buffer, pos, false);
    delete[] buffer;
    if (ok) {
        g_dirty = false;
        g_saved_once = true;
        note("Saved");
    } else {
        const u32 code = vfs::last_error();
        char message[96];
        usize n = 0;
        const char* prefix = "Save failed: ";
        while (*prefix != '\0' && n + 1 < sizeof(message)) {
            message[n++] = *prefix++;
        }
        if (code != error::OK) {
            const char* text = error::text(code);
            while (*text != '\0' && n + 1 < sizeof(message)) {
                message[n++] = *text++;
            }
        } else {
            const char* fallback = "VFS error";
            while (*fallback != '\0' && n + 1 < sizeof(message)) {
                message[n++] = *fallback++;
            }
        }
        message[n] = '\0';
        note(message);
    }
    return ok;
}

void clamp_cursor() {
    if (g_cy >= g_count) g_cy = g_count - 1;
    const usize len = strlen(g_lines[g_cy]);
    if (g_cx > len) g_cx = len;
}

void insert_char(char c) {
    const usize len = strlen(g_lines[g_cy]);
    if (len + 1 >= LINE_CAP) {
        note("Line is full");
        return;
    }
    for (usize i = len; i > g_cx; --i) {
        g_lines[g_cy][i] = g_lines[g_cy][i - 1];
    }
    g_lines[g_cy][g_cx++] = c;
    g_lines[g_cy][len + 1] = '\0';
    g_dirty = true;
}

void delete_char() {
    const usize len = strlen(g_lines[g_cy]);
    if (g_cx >= len) return;
    for (usize i = g_cx; i < len; ++i) {
        g_lines[g_cy][i] = g_lines[g_cy][i + 1];
    }
    g_lines[g_cy][len - 1] = '\0';
    g_dirty = true;
}

void backspace() {
    if (g_cx > 0) {
        --g_cx;
        delete_char();
        return;
    }
    if (g_cy == 0) return;
    const usize prev_len = strlen(g_lines[g_cy - 1]);
    const usize cur_len = strlen(g_lines[g_cy]);
    if (prev_len + cur_len >= LINE_CAP) {
        note("Line is full");
        return;
    }
    memcpy(g_lines[g_cy - 1] + prev_len, g_lines[g_cy], cur_len + 1);
    for (usize i = g_cy; i + 1 < g_count; ++i) {
        memcpy(g_lines[i], g_lines[i + 1], LINE_CAP);
    }
    --g_count;
    --g_cy;
    g_cx = prev_len;
    g_dirty = true;
}

void insert_newline() {
    if (g_count >= MAX_LINES) {
        note("Too many lines");
        return;
    }
    const usize len = strlen(g_lines[g_cy]);
    for (usize i = g_count; i > g_cy + 1; --i) {
        memcpy(g_lines[i], g_lines[i - 1], LINE_CAP);
    }
    ++g_count;
    const usize tail = len - g_cx;
    memcpy(g_lines[g_cy + 1], g_lines[g_cy] + g_cx, tail);
    g_lines[g_cy + 1][tail] = '\0';
    g_lines[g_cy][g_cx] = '\0';
    ++g_cy;
    g_cx = 0;
    g_dirty = true;
}

void move_line(i32 delta) {
    i64 target = static_cast<i64>(g_cy) + static_cast<i64>(delta);
    if (target < 0) target = 0;
    if (target >= static_cast<i64>(g_count)) target = static_cast<i64>(g_count) - 1;
    g_cy = static_cast<usize>(target);
    clamp_cursor();
}

void pad_to(u32 used, u32 width) {
    while (used < width) {
        log::printf(" ");
        ++used;
    }
}

void redraw() {
    const u32 rows = console::rows();
    const u32 cols = console::columns();
    const u32 view = rows > 4 ? rows - 3 : 5;

    if (g_cy < g_top) g_top = g_cy;
    if (g_cy >= g_top + view) g_top = g_cy - view + 1;
    clamp_cursor();

    log::printf("\033[2J\033[H");

    console::set_color(0x00000000, 0x00C0C0C0);
    log::printf(" WU4X Edit - %s%s ", g_path, g_dirty ? "*" : "");
    u32 header_used = 12 + static_cast<u32>(strlen(g_path)) +
                      (g_dirty ? 1u : 0u);
    pad_to(header_used, cols);
    log::printf("\n");

    console::set_color(0x00C0C0C0, 0x00000000);
    for (u32 r = 0; r < view; ++r) {
        const usize index = g_top + r;
        if (index < g_count) {
            log::printf("%4u | %s", static_cast<unsigned>(index + 1),
                        g_lines[index]);
            u32 used = 6 + static_cast<u32>(strlen(g_lines[index]));
            pad_to(used, cols);
        } else {
            log::printf("    | ~");
            pad_to(7, cols);
        }
        log::printf("\n");
    }

    console::set_color(0x00FFFFFF, 0x00000080);
    log::printf(" Line %u/%u  Col %u  %s ",
                static_cast<unsigned>(g_cy + 1),
                static_cast<unsigned>(g_count),
                static_cast<unsigned>(g_cx + 1),
                g_dirty ? "MODIFIED" : "saved");
    pad_to(38, cols);
    log::printf("\n");

    console::set_color(0x00000000, 0x00C0C0C0);
    if (g_note[0] != '\0') {
        log::printf(" %s", g_note);
        pad_to(static_cast<u32>(strlen(g_note)) + 1, cols);
    } else {
        log::printf(" ^S Save  ^Q Quit  ^X Save+Quit  Arrows Move  Enter Newline  Del Delete  BS Backspace ");
        pad_to(93, cols);
    }
    log::printf("\n");

    // Console cursor: ANSI is 1-based.  Header is row 1, text rows start at 2.
    log::printf("\033[%u;%uH", static_cast<unsigned>(2 + (g_cy - g_top)),
                static_cast<unsigned>(7 + g_cx));
    console::set_color(0x00C0C0C0, 0x00000000);
    console::flush();
}

} // namespace

namespace editor {

bool run(const char* path) {
    load_file(path);
    redraw();

    int escape_state = 0;
    u32 escape_param = 0;

    for (;;) {
        int input = keyboard::getchar();
        if (input < 0) input = serial::try_getc();
        if (input < 0) {
            asm volatile("hlt" : : : "memory");
            continue;
        }
        g_note[0] = '\0';
        const char c = static_cast<char>(input);
        const u8 byte = static_cast<u8>(c);

        if (escape_state == 1) {
            escape_state = (c == '[') ? 2 : 0;
            continue;
        }
        if (escape_state == 2) {
            if (c >= '0' && c <= '9') {
                escape_param = escape_param * 10 + static_cast<u32>(c - '0');
                continue;
            }
            escape_state = 0;
            switch (c) {
                case 'A': move_line(-1); break;
                case 'B': move_line(1); break;
                case 'C':
                    if (g_cx < strlen(g_lines[g_cy])) ++g_cx;
                    break;
                case 'D':
                    if (g_cx > 0) --g_cx;
                    break;
                case 'H': g_cx = 0; break;
                case 'F': g_cx = strlen(g_lines[g_cy]); break;
                case '~':
                    switch (escape_param) {
                        case 1: g_cx = 0; break;                 // Home
                        case 4: g_cx = strlen(g_lines[g_cy]); break; // End
                        case 3: delete_char(); break;            // Delete
                        case 5: move_line(-10); break;           // PageUp
                        case 6: move_line(10); break;            // PageDown
                        default: break;
                    }
                    break;
                default: break;
            }
            escape_param = 0;
            redraw();
            continue;
        }
        if (byte == 0x1B) {
            escape_state = 1;
            escape_param = 0;
            continue;
        }

        // The PS/2 driver reports the letter key plus Ctrl state (rather
        // than a control byte), so check both forms here.
        const bool ctrl = keyboard::ctrl_down();
        bool exit_editor = false;

        switch (byte) {
            case '\r':
            case '\n':
                insert_newline();
                break;
            case '\b':
            case 0x7F:
                backspace();
                break;
            case 0x13: // Ctrl+S from a serial terminal
                save_file();
                break;
            case 0x11: // Ctrl+Q
                if (!g_dirty) exit_editor = true;
                else note("Unsaved changes - Ctrl+X to save and quit");
                break;
            case 0x18: // Ctrl+X
                save_file();
                exit_editor = true;
                break;
            case 0x01: // Ctrl+A
                g_cx = 0;
                break;
            case 0x05: // Ctrl+E
                g_cx = strlen(g_lines[g_cy]);
                break;
            case 0x0B: // Ctrl+K - delete to end of line
                while (g_cx < strlen(g_lines[g_cy])) delete_char();
                break;
            case '\t':
                insert_char(' ');
                insert_char(' ');
                insert_char(' ');
                insert_char(' ');
                break;
            default:
                if (ctrl && byte >= 'a' && byte <= 'z') {
                    switch (byte) {
                        case 's': save_file(); break;
                        case 'q':
                            if (!g_dirty) exit_editor = true;
                            else note("Unsaved changes - Ctrl+X to save and quit");
                            break;
                        case 'x':
                            save_file();
                            exit_editor = true;
                            break;
                        case 'a': g_cx = 0; break;
                        case 'e': g_cx = strlen(g_lines[g_cy]); break;
                        case 'k':
                            while (g_cx < strlen(g_lines[g_cy])) delete_char();
                            break;
                        default: insert_char(c); break;
                    }
                } else if (byte >= 0x20 && byte < 0x7F) {
                    insert_char(c);
                }
                break;
        }
        if (exit_editor) {
            console::set_color(0x00C0C0C0, 0x00000000);
            console::flush();
            return g_saved_once;
        }
        redraw();
    }
}

} // namespace editor