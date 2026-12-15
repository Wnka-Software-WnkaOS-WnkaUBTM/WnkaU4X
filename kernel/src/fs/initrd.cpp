/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "fs/initrd.h"
#include "core/string.h"
#include "core/format.h"
#include "core/log.h"

namespace initrd {

namespace {

constexpr usize HEADER_SIZE = 512;
constexpr usize NAME_SIZE = 100;
constexpr usize PREFIX_SIZE = 155;
constexpr usize NAME_BUFFER_SIZE = NAME_SIZE + PREFIX_SIZE + 2;

struct Archive {
    const u8* addr = nullptr;
    usize size = 0;
};

Archive g_primary;
Archive g_extra;

bool is_zero_block(const u8* block) {
    for (usize i = 0; i < HEADER_SIZE; ++i) {
        if (block[i] != 0) return false;
    }
    return true;
}

// USTAR numeric fields are NUL/space-terminated octal ASCII.
bool read_octal(const u8* block, usize offset, usize length, usize& value) {
    const usize end = offset + length;
    usize i = offset;
    while (i < end && (block[i] == ' ' || block[i] == '\0')) ++i;

    usize result = 0;
    bool any = false;
    for (; i < end; ++i) {
        u8 c = block[i];
        if (c == '\0' || c == ' ') break;
        if (c < '0' || c > '7') return false;
        result = (result << 3) + static_cast<usize>(c - '0');
        any = true;
    }
    if (!any) return false;
    value = result;
    return true;
}

bool checksum_ok(const u8* block) {
    usize stored = 0;
    if (!read_octal(block, 148, 8, stored)) return false;

    usize sum = 0;
    for (usize i = 0; i < HEADER_SIZE; ++i) {
        sum += (i >= 148 && i < 156) ? static_cast<u8>(' ') : block[i];
    }
    return sum == stored;
}

bool header_valid(const u8* block) {
    if (memcmp(block + 257, "ustar", 5) != 0) return false;
    return checksum_ok(block);
}

bool is_regular(const u8* block) {
    const u8 type = block[156];
    return type == '0' || type == '\0';
}

bool is_directory(const u8* block) {
    return block[156] == '5';
}

usize data_size(const u8* block) {
    usize size = 0;
    if (!read_octal(block, 124, 12, size)) return 0;
    return size;
}

void build_name(const u8* block, char* out, usize capacity) {
    usize pos = 0;

    usize prefix_len = 0;
    while (prefix_len < PREFIX_SIZE && block[345 + prefix_len] != 0) ++prefix_len;
    if (prefix_len != 0 && prefix_len + 2 < capacity) {
        memcpy(out, block + 345, prefix_len);
        pos = prefix_len;
        out[pos++] = '/';
    }

    usize name_len = 0;
    while (name_len < NAME_SIZE && block[name_len] != 0 && pos + 1 < capacity) {
        out[pos++] = static_cast<char>(block[name_len]);
        ++name_len;
    }
    out[pos] = '\0';
}

// Returns the next header offset, or g_size at the end of the archive.
usize next_offset(const Archive& archive, usize offset) {
    const usize size = archive.size;
    usize payload = data_size(archive.addr + offset);
    usize padded = ((payload + HEADER_SIZE - 1) / HEADER_SIZE) * HEADER_SIZE;
    if (padded < payload) return size; // overflow
    usize next = offset + HEADER_SIZE + padded;
    if (next <= offset || next > size) return size;
    return next;
}

struct FindContext {
    const char* target;
    FileEntry entry;
    char name[NAME_BUFFER_SIZE];
    bool found;
};

bool find_visitor(const FileEntry& file, void* context) {
    auto* ctx = static_cast<FindContext*>(context);
    if (strcmp(file.name, ctx->target) != 0) return true;

    usize len = strlen(file.name);
    if (len >= sizeof(ctx->name)) len = sizeof(ctx->name) - 1;
    memcpy(ctx->name, file.name, len);
    ctx->name[len] = '\0';

    ctx->entry.name = ctx->name;
    ctx->entry.size = file.size;
    ctx->entry.data = file.data;
    ctx->entry.is_directory = file.is_directory;
    ctx->found = true;
    return false;
}

void init_archive(Archive& archive, const u8* addr, usize size) {
    archive.addr = addr;
    archive.size = size;
    if (archive.addr == nullptr || archive.size < HEADER_SIZE) {
        archive.addr = nullptr;
        archive.size = 0;
        return;
    }
    if (!header_valid(archive.addr)) {
        archive.addr = nullptr;
        archive.size = 0;
    }
}

bool for_each_archive(const Archive& archive, FileVisitor visitor,
                      void* context) {
    if (archive.addr == nullptr || archive.size < HEADER_SIZE ||
        visitor == nullptr) {
        return false;
    }

    usize offset = 0;
    while (offset + HEADER_SIZE <= archive.size) {
        const u8* header = archive.addr + offset;
        if (is_zero_block(header)) return true;
        if (!header_valid(header)) return false;

        if (is_regular(header) || is_directory(header)) {
            const bool directory = is_directory(header);
            const usize size = directory ? 0 : data_size(header);
            const usize data_offset = offset + HEADER_SIZE;
            if (data_offset + size > archive.size) return false;

            char name[NAME_BUFFER_SIZE];
            build_name(header, name, sizeof(name));
            if (name[0] != '\0') {
                FileEntry entry{name, size,
                                directory ? nullptr : archive.addr + data_offset,
                                directory};
                if (!visitor(entry, context)) return true;
            }
        }

        const usize next = next_offset(archive, offset);
        if (next == archive.size) return true;
        offset = next;
    }
    return true;
}

} // namespace

void init(const u8* initrd_addr, usize initrd_size) {
    init_archive(g_primary, initrd_addr, initrd_size);
}

void init_extra(const u8* initrd_addr, usize initrd_size) {
    init_archive(g_extra, initrd_addr, initrd_size);
}

bool for_each(FileVisitor visitor, void* context) {
    return for_each_archive(g_primary, visitor, context);
}

bool for_each_extra(FileVisitor visitor, void* context) {
    return for_each_archive(g_extra, visitor, context);
}

FileEntry* find_file(const char* filename) {
    if (filename == nullptr) return nullptr;

    static FindContext context;
    context.target = filename;
    context.entry = FileEntry{nullptr, 0, nullptr, false};
    context.name[0] = '\0';
    context.found = false;

    if (!for_each(find_visitor, &context) || !context.found) return nullptr;
    return &context.entry;
}

void print_file_info(const FileEntry* file) {
    if (file == nullptr) {
        log::printf("File not found.\n");
        return;
    }

    log::printf("Name: %s\n", file->name);
    log::printf("Type: %s\n", file->is_directory ? "directory" : "file");
    if (!file->is_directory) {
        log::printf("Size: %llu bytes\n", static_cast<unsigned long long>(file->size));
    }
}

} // namespace initrd
