/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "syscall.h"

namespace {

usize slen(const char* text) {
    usize n = 0;
    while (text[n] != '\0') ++n;
    return n;
}

void print(const char* text) {
    syscall::write(1, text, slen(text));
}

void print_number(long value) {
    char digits[32];
    usize count = 0;
    bool negative = value < 0;
    unsigned long magnitude =
        negative ? static_cast<unsigned long>(-value)
                 : static_cast<unsigned long>(value);
    do {
        digits[count++] = static_cast<char>('0' + magnitude % 10);
        magnitude /= 10;
    } while (magnitude != 0);
    if (negative) print("-");
    char out[32];
    usize out_count = 0;
    while (count != 0) out[out_count++] = digits[--count];
    syscall::write(1, out, out_count);
}

} // namespace

extern "C" void _start() {
    print("\n[systest] pid=");
    print_number(syscall::getpid());
    print(" ticks=");
    print_number(static_cast<long>(syscall::ticks()));
    print(" ms\n");

    // Directory creation and relative paths.
    syscall::mkdir("/mnt/systest");
    if (syscall::chdir("/mnt/systest") != 0) {
        print("[systest] chdir failed\n");
        syscall::exit(1);
    }
    char cwd[128];
    const long cwd_length = syscall::getcwd(cwd, sizeof(cwd));
    print("[systest] cwd=");
    if (cwd_length >= 0) print(cwd);
    else print("<error>");
    print("\n");

    // Create, write, seek and read back a file.
    const int fd = syscall::open("note.txt", syscall::O_CREAT | syscall::O_RDWR | syscall::O_TRUNC);
    if (fd < 0) {
        print("[systest] open failed\n");
        syscall::exit(2);
    }
    const char* message = "hello from ring 3\n";
    const long written = syscall::write(fd, message, slen(message));
    print("[systest] wrote=");
    print_number(written);
    print("\n");

    syscall::lseek(fd, 0, syscall::SEEK_SET);
    char buffer[64];
    const long got = syscall::read(fd, buffer, sizeof(buffer) - 1);
    if (got > 0) {
        buffer[got] = '\0';
        print("[systest] read='");
        print(buffer);
        print("'\n");
    }
    syscall::close(fd);

    // stat before and after truncation.
    syscall::Stat info;
    if (syscall::stat("note.txt", &info) == 0) {
        print("[systest] stat size=");
        print_number(static_cast<long>(info.size));
        print(info.type == syscall::S_IFDIR ? " dir\n" : " file\n");
    }
    syscall::truncate("note.txt", 5);
    if (syscall::stat("note.txt", &info) == 0) {
        print("[systest] truncated size=");
        print_number(static_cast<long>(info.size));
        print("\n");
    }

    // List the parent directory through a directory descriptor.
    const int dir = syscall::open("..", syscall::O_RDONLY | syscall::O_DIRECTORY);
    if (dir >= 0) {
        print("[systest] entries:");
        syscall::Dirent entry;
        while (syscall::readdir(dir, &entry) == 1) {
            print(" ");
            print(entry.name);
            print(entry.type == syscall::DT_DIR ? "/" : "");
        }
        print("\n");
        syscall::close(dir);
    }

    syscall::unlink("note.txt");

    // Error paths: a missing file and a read from a write-only descriptor.
    if (syscall::open("/no/such/file", syscall::O_RDONLY) < 0) {
        print("[systest] missing file -> -1\n");
    }
    const int ro = syscall::open("ro.txt", syscall::O_CREAT | syscall::O_WRONLY |
                                               syscall::O_TRUNC);
    if (ro >= 0) {
        if (syscall::read(ro, buffer, 4) < 0) {
            print("[systest] read on O_WRONLY -> -1\n");
        }
        syscall::close(ro);
        syscall::unlink("ro.txt");
    }

    syscall::chdir("/");
    syscall::rmdir("/mnt/systest");

    const int key = syscall::getchar();
    print("[systest] getchar=");
    print_number(key);
    print("\n");

    print("[systest] done\n");
    syscall::exit(42);
}
