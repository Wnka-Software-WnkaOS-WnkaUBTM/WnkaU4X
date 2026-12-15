/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */

#include "syscall.h"

namespace {

constexpr usize BUFFER_SIZE = 16384;
constexpr usize COMMAND_SIZE = 64;

char buffer[BUFFER_SIZE];
char command[COMMAND_SIZE];

usize length = 0;
usize command_length = 0;

bool modified = false;
bool command_mode = false;

char filename[256];

usize str_length(const char* s) {
    usize n = 0;
    while (s[n]) ++n;
    return n;
}

void print(const char* s) {
    syscall::write(1, s, str_length(s));
}

void put(char c) {
    syscall::write(1, &c, 1);
}

void clear() {
    length = 0;
    buffer[0] = '\0';
    modified = false;
}

bool save() {
    // O_WRONLY | O_CREAT
    i64 fd = syscall::open(filename, 0x41);

    if (fd < 0)
        return false;

    if (syscall::truncate(filename, 0) < 0) {
        syscall::close(fd);
        return false;
    }

    usize written = 0;

    while (written < length) {
        i64 n = syscall::write(
            fd,
            buffer + written,
            length - written
        );

        if (n <= 0) {
            syscall::close(fd);
            return false;
        }

        written += (usize)n;
    }

    syscall::close(fd);
    modified = false;

    return true;
}

bool load() {
    i64 fd = syscall::open(filename, 0);

    if (fd < 0)
        return false;

    clear();

    while (length < BUFFER_SIZE - 1) {
        i64 n = syscall::read(
            fd,
            buffer + length,
            BUFFER_SIZE - 1 - length
        );

        if (n <= 0)
            break;

        length += (usize)n;
    }

    buffer[length] = '\0';

    syscall::close(fd);
    return true;
}

void redraw() {
    print("\n\n========== Wnka Notepad ==========\n");

    syscall::write(1, buffer, length);
}

void process_command() {
    command[command_length] = '\0';

    if (command_length == 0)
        return;

    if (command[0] == 'w' && command[1] == '\0') {
        if (save())
            print("\n[Saved]\n");
        else
            print("\n[Save failed]\n");

        return;
    }

    if (command[0] == 'q' && command[1] == '\0') {
        if (modified) {
            print("\nUnsaved changes! Use :q!\n");
            return;
        }

        syscall::exit(0);
    }

    if (command[0] == 'w' &&
        command[1] == 'q' &&
        command[2] == '\0') {

        if (save())
            syscall::exit(0);

        print("\n[Save failed]\n");
        return;
    }

    if (command[0] == 'q' &&
        command[1] == '!' &&
        command[2] == '\0') {

        syscall::exit(0);
    }

    print("\nUnknown command\n");
}

} // namespace

extern "C" void _start() {
    print("hehe");
    while (true) {

    }
    print("================================\n");
    print("          Wnka Notepad\n");
    print("================================\n");
    print("Filename: ");

    usize name_length = 0;

    while (true) {
        i64 c = syscall::getchar();

        if (c < 0) {
            syscall::yield();
            continue;
        }

        if (c == '\n' || c == '\r')
            break;

        if (c == 8 || c == 127) {
            if (name_length > 0) {
                --name_length;
                put('\b');
                put(' ');
                put('\b');
            }
            continue;
        }

        if (c >= 32 && c <= 126 && name_length < 254) {
            filename[name_length++] = (char)c;
            put((char)c);
        }
    }

    filename[name_length] = '\0';

    if (name_length == 0) {
        print("\nInvalid filename!\n");
        syscall::exit(1);
    }

    print("\n");

    if (load())
        print("[File loaded]\n");
    else {
        clear();
        print("[New file]\n");
    }

    redraw();

    while (true) {
        i64 c = syscall::getchar();

        if (c < 0) {
            syscall::yield();
            continue;
        }

        if (command_mode) {
            if (c == '\n' || c == '\r') {
                process_command();
                command_length = 0;
                command_mode = false;
                redraw();
                continue;
            }

            if (c == 8 || c == 127) {
                if (command_length > 0) {
                    --command_length;
                    put('\b');
                    put(' ');
                    put('\b');
                }
                continue;
            }

            if (c >= 32 && c <= 126 &&
                command_length < COMMAND_SIZE - 1) {

                command[command_length++] = (char)c;
                put((char)c);
            }

            continue;
        }

        // Enter command mode
        if (c == ':') {
            command_mode = true;
            command_length = 0;
            put('\n');
            put(':');
            continue;
        }

        // Backspace
        if (c == 8 || c == 127) {
            if (length > 0) {
                --length;
                buffer[length] = '\0';
                modified = true;

                put('\b');
                put(' ');
                put('\b');
            }
            continue;
        }

        if (c == '\r')
            c = '\n';

        if ((c >= 32 && c <= 126) ||
            c == '\n' || c == '\t') {

            if (length < BUFFER_SIZE - 1) {
                buffer[length++] = (char)c;
                buffer[length] = '\0';
                modified = true;
                put((char)c);
            }
        }
    }
}
