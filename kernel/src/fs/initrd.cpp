/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "fs/initrd.h"
#include "core/string.h"
#include "core/format.h"
#include "core/log.h"

namespace initrd {

namespace {

constexpr usize TAR_HEADER_SIZE = 512;
constexpr usize TAR_NAME_SIZE = 100;
constexpr usize TAR_PREFIX_SIZE = 155;
constexpr usize NAME_BUFFER_SIZE = TAR_NAME_SIZE + TAR_PREFIX_SIZE + 2;

enum class Format : u8 {
    None,
    Tar,
    Zip,
};

struct Archive {
    const u8* addr = nullptr;
    usize size = 0;
    Format format = Format::None;
};

Archive g_primary;
Archive g_extra;

inline u16 le16(const u8* p) {
    return static_cast<u16>(p[0]) | (static_cast<u16>(p[1]) << 8);
}

inline u32 le32(const u8* p) {
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
           (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}

bool is_zero_block(const u8* block) {
    for (usize i = 0; i < TAR_HEADER_SIZE; ++i) {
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

bool tar_checksum_ok(const u8* block) {
    usize stored = 0;
    if (!read_octal(block, 148, 8, stored)) return false;

    usize sum = 0;
    for (usize i = 0; i < TAR_HEADER_SIZE; ++i) {
        sum += (i >= 148 && i < 156) ? static_cast<u8>(' ') : block[i];
    }
    return sum == stored;
}

bool tar_header_valid(const u8* block) {
    if (memcmp(block + 257, "ustar", 5) != 0) return false;
    return tar_checksum_ok(block);
}

bool tar_is_regular(const u8* block) {
    const u8 type = block[156];
    return type == '0' || type == '\0';
}

bool tar_is_directory(const u8* block) {
    return block[156] == '5';
}

usize tar_data_size(const u8* block) {
    usize size = 0;
    if (!read_octal(block, 124, 12, size)) return 0;
    return size;
}

void tar_build_name(const u8* block, char* out, usize capacity) {
    usize pos = 0;

    usize prefix_len = 0;
    while (prefix_len < TAR_PREFIX_SIZE && block[345 + prefix_len] != 0) ++prefix_len;
    if (prefix_len != 0 && prefix_len + 2 < capacity) {
        memcpy(out, block + 345, prefix_len);
        pos = prefix_len;
        out[pos++] = '/';
    }

    usize name_len = 0;
    while (name_len < TAR_NAME_SIZE && block[name_len] != 0 && pos + 1 < capacity) {
        out[pos++] = static_cast<char>(block[name_len]);
        ++name_len;
    }
    out[pos] = '\0';
}

// Returns the next header offset, or archive.size at the end of the archive.
usize tar_next_offset(const Archive& archive, usize offset) {
    const usize size = archive.size;
    usize payload = tar_data_size(archive.addr + offset);
    usize padded = ((payload + TAR_HEADER_SIZE - 1) / TAR_HEADER_SIZE) * TAR_HEADER_SIZE;
    if (padded < payload) return size; // overflow
    usize next = offset + TAR_HEADER_SIZE + padded;
    if (next <= offset || next > size) return size;
    return next;
}

bool for_each_tar(const Archive& archive, FileVisitor visitor, void* context) {
    if (archive.addr == nullptr || archive.size < TAR_HEADER_SIZE ||
        visitor == nullptr) {
        return false;
    }

    usize offset = 0;
    while (offset + TAR_HEADER_SIZE <= archive.size) {
        const u8* header = archive.addr + offset;
        if (is_zero_block(header)) return true;
        if (!tar_header_valid(header)) return false;

        if (tar_is_regular(header) || tar_is_directory(header)) {
            const bool directory = tar_is_directory(header);
            const usize size = directory ? 0 : tar_data_size(header);
            const usize data_offset = offset + TAR_HEADER_SIZE;
            if (data_offset + size > archive.size) return false;

            char name[NAME_BUFFER_SIZE];
            tar_build_name(header, name, sizeof(name));
            if (name[0] != '\0') {
                FileEntry entry{name, size,
                                directory ? nullptr : archive.addr + data_offset,
                                directory};
                if (!visitor(entry, context)) return true;
            }
        }

        const usize next = tar_next_offset(archive, offset);
        if (next == archive.size) return true;
        offset = next;
    }
    return true;
}

// ---------------------------------------------------------------------------
// ZIP (Stored / method 0 only).  We parse the central directory for
// robustness and speed (compact metadata, no per-entry decompression).
// ---------------------------------------------------------------------------

constexpr u32 ZIP_SIG_LOCAL = 0x04034b50u;
constexpr u32 ZIP_SIG_CDIR  = 0x02014b50u;
constexpr u32 ZIP_SIG_EOCD  = 0x06054b50u;

bool zip_name_to_cstr(const u8* name, usize name_len, char* out, usize capacity) {
    if (capacity == 0) return false;
    usize n = name_len;
    if (n + 1 > capacity) n = capacity - 1;
    for (usize i = 0; i < n; ++i) {
        const u8 c = name[i];
        out[i] = (c == '\\') ? '/' : static_cast<char>(c);
    }
    out[n] = '\0';
    // Strip leading "./" or "/".
    // (normalization is also done by caller, but keep names clean here)
    return true;
}

bool find_zip_eocd(const Archive& archive, usize& cdir_offset, usize& cdir_size,
                   usize& entries) {
    if (archive.size < 22) return false;
    // EOCD is at least 22 bytes; comment may follow (max 65535). Search back.
    const usize max_back = archive.size < (22 + 65535) ? archive.size : (22 + 65535);
    for (usize back = 22; back <= max_back; ++back) {
        const usize pos = archive.size - back;
        if (le32(archive.addr + pos) != ZIP_SIG_EOCD) continue;
        // Basic sanity checks.
        const u16 disk = le16(archive.addr + pos + 4);
        const u16 disk_cd = le16(archive.addr + pos + 6);
        const u16 entries_disk = le16(archive.addr + pos + 10);
        const u16 total_entries = le16(archive.addr + pos + 12);
        const u32 size32 = le32(archive.addr + pos + 16);
        const u32 off32 = le32(archive.addr + pos + 16 + 4);
        if (disk != 0 || disk_cd != 0 || entries_disk != total_entries) {
            // ZIP64 or multi-disk not supported.
            continue;
        }
        if (static_cast<usize>(off32) + static_cast<usize>(size32) > archive.size) continue;
        cdir_offset = off32;
        cdir_size = size32;
        entries = total_entries;
        return true;
    }
    return false;
}

bool for_each_zip(const Archive& archive, FileVisitor visitor, void* context) {
    if (archive.addr == nullptr || archive.size < 22 || visitor == nullptr) {
        return false;
    }

    usize cdir_offset = 0;
    usize cdir_size = 0;
    usize entries = 0;
    if (!find_zip_eocd(archive, cdir_offset, cdir_size, entries)) {
        // Fallback: try sequential local headers (streaming / no EOCD found).
        usize offset = 0;
        while (offset + 30 <= archive.size) {
            if (le32(archive.addr + offset) != ZIP_SIG_LOCAL) break;
            const u8* lh = archive.addr + offset;
            const u16 flags = le16(lh + 6);
            const u16 method = le16(lh + 8);
            const u32 csize = le32(lh + 18);
            const u32 usize32 = le32(lh + 22);
            const u16 name_len = le16(lh + 26);
            const u16 extra_len = le16(lh + 28);
            const usize name_off = offset + 30;
            const usize data_off = name_off + static_cast<usize>(name_len) + static_cast<usize>(extra_len);
            if (data_off > archive.size) return false;
            if (name_off + name_len > archive.size) return false;

            // Data descriptor (bit 3) makes local sizes unreliable; stop fallback.
            if ((flags & 0x0008u) != 0) return false;
            if (method != 0 || csize != usize32) {
                log::printf("[initrd] zip: unsupported method %u (only Stored/0)\n",
                            static_cast<unsigned>(method));
                return false;
            }
            if (data_off + csize > archive.size) return false;

            char name[NAME_BUFFER_SIZE];
            zip_name_to_cstr(archive.addr + name_off, name_len, name, sizeof(name));
            const usize name_sl = strlen(name);
            const bool directory = (name_sl > 0 && name[name_sl - 1] == '/');
            if (name_sl > 0) {
                // Strip trailing slash for directories for consistency.
                if (directory) name[name_sl - 1] = '\0';
                if (name[0] != '\0') {
                    FileEntry entry{name, static_cast<usize>(usize32),
                                    directory ? nullptr : archive.addr + data_off,
                                    directory};
                    if (!visitor(entry, context)) return true;
                }
            }
            const usize next = data_off + static_cast<usize>(csize);
            if (next <= offset) return false;
            offset = next;
        }
        return offset > 0;
    }

    usize pos = cdir_offset;
    const usize end = cdir_offset + cdir_size;
    for (usize i = 0; i < entries && pos + 46 <= end && pos + 46 <= archive.size; ++i) {
        const u8* ch = archive.addr + pos;
        if (le32(ch) != ZIP_SIG_CDIR) return false;
        const u16 flags = le16(ch + 8);
        const u16 method = le16(ch + 10);
        const u32 csize = le32(ch + 20);
        const u32 usize32 = le32(ch + 24);
        const u16 name_len = le16(ch + 28);
        const u16 extra_len = le16(ch + 30);
        const u16 comment_len = le16(ch + 32);
        const u32 local_off = le32(ch + 42);
        const usize rec_size = 46u + static_cast<usize>(name_len) +
                               static_cast<usize>(extra_len) +
                               static_cast<usize>(comment_len);
        if (pos + rec_size > archive.size) return false;
        (void)flags;

        char name[NAME_BUFFER_SIZE];
        zip_name_to_cstr(ch + 46, name_len, name, sizeof(name));
        const usize name_sl = strlen(name);
        const bool directory = (name_sl > 0 && name[name_sl - 1] == '/');

        // Only Stored entries are supported.
        if (method != 0) {
            log::printf("[initrd] zip: '%s' uses method %u, only Stored(0) supported\n",
                        name, static_cast<unsigned>(method));
            return false;
        }
        if (csize != usize32) {
            log::printf("[initrd] zip: '%s' stored size mismatch\n", name);
            return false;
        }

        // Resolve data via local header (canonical source of data offset).
        if (static_cast<usize>(local_off) + 30 > archive.size) return false;
        const u8* lh = archive.addr + local_off;
        if (le32(lh) != ZIP_SIG_LOCAL) {
            log::printf("[initrd] zip: bad local header for '%s'\n", name);
            return false;
        }
        const u16 lh_name_len = le16(lh + 26);
        const u16 lh_extra_len = le16(lh + 28);
        const usize data_off = static_cast<usize>(local_off) + 30u +
                               static_cast<usize>(lh_name_len) +
                               static_cast<usize>(lh_extra_len);
        if (data_off + static_cast<usize>(csize) > archive.size) return false;

        if (name_sl > 0) {
            if (directory) name[name_sl - 1] = '\0';
            if (name[0] != '\0') {
                FileEntry entry{name, static_cast<usize>(usize32),
                                directory ? nullptr : archive.addr + data_off,
                                directory};
                if (!visitor(entry, context)) return true;
            }
        }

        pos += rec_size;
    }
    return true;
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

Format detect_format(const u8* addr, usize size) {
    if (addr == nullptr || size < 4) return Format::None;
    if (le32(addr) == ZIP_SIG_LOCAL) return Format::Zip;
    if (size >= TAR_HEADER_SIZE && tar_header_valid(addr)) return Format::Tar;
    // Also accept ZIP with EOCD-only search? (unlikely to not start with PK0304)
    // but some archives may start differently; check for EOCD presence.
    if (size >= 22) {
        const usize max_back = size < (22 + 65535) ? size : (22 + 65535);
        for (usize back = 22; back <= max_back; ++back) {
            if (le32(addr + size - back) == ZIP_SIG_EOCD) return Format::Zip;
        }
    }
    return Format::None;
}

void init_archive(Archive& archive, const u8* addr, usize size) {
    archive.addr = addr;
    archive.size = size;
    archive.format = detect_format(addr, size);
    if (archive.format == Format::None) {
        if (addr != nullptr && size != 0) {
            log::printf("[initrd] unknown archive format (%llu bytes)\n",
                        static_cast<unsigned long long>(size));
        }
        archive.addr = nullptr;
        archive.size = 0;
        return;
    }
    log::printf("[initrd] %s image: %llu bytes\n",
                archive.format == Format::Zip ? "ZIP(stored)" : "TAR(ustar)",
                static_cast<unsigned long long>(size));
}

bool for_each_archive(const Archive& archive, FileVisitor visitor,
                      void* context) {
    if (archive.addr == nullptr || visitor == nullptr) return false;
    switch (archive.format) {
        case Format::Tar: return for_each_tar(archive, visitor, context);
        case Format::Zip: return for_each_zip(archive, visitor, context);
        case Format::None: return false;
    }
    return false;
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
    log::printf("File: %s\n", file->name);
    log::printf("Size: %llu bytes\n", static_cast<unsigned long long>(file->size));
    log::printf("Type: %s\n", file->is_directory ? "directory" : "file");
}

} // namespace initrd
