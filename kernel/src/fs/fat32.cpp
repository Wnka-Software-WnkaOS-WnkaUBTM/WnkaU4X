/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "fs/fat32.h"
#include "core/log.h"
#include "core/string.h"
#include "console/console.h"
#include "core/diskops.h"
#include "device/block.h"
#include "mm/mm.h"

#include <initializer_list>

namespace {

constexpr usize SECTOR = 512;          // supported sector size
constexpr u32 FAT32_EOC = 0x0FFFFFF8;  // end-of-chain marker
constexpr u32 FAT32_BAD = 0x0FFFFFF7;
constexpr u32 FAT32_FREE = 0;
constexpr usize MAX_SPC = 8;           // sectors per cluster limit

// FAT entry cache: one sector scratch buffer for the active volume.
alignas(8) u8 g_fat_buf[SECTOR];
u64 g_fat_buf_sector = static_cast<u64>(-1);

constexpr usize MAX_VOLUMES = 8;

// Per-volume state.  The low-level helpers below operate on the globals
// (g_block, g_spc, ...); bind() loads a volume into those globals and saves
// the previous one back, so several partitions can stay mounted at once.
struct Volume {
    usize block_index;
    u64 part_lba;
    u32 bps;
    u32 spc;
    u32 fats;
    u32 fatsz;
    u32 root_cluster;
    u32 total_clusters;
    u64 fat_lba;
    u64 data_lba;
    u32 free_hint;
    u8 fat_buf[SECTOR];
    u64 fat_buf_sector;
    vfs::Node* fat_root;
    vfs::Node* mount_point; // nullptr for a root mount
    bool used;
    bool root_mount;
    char path[vfs::NAME_CAPACITY]; // mount point path ("/" for a root mount)
    // Original state of the mount-point node (directory mounts only), so it
    // can be restored to its backing filesystem on umount.
    bool prev_backed;
    void* prev_volume;
    u32 prev_cluster;
    u32 prev_dir_cluster;
    u32 prev_dir_index;
};

Volume g_volumes[MAX_VOLUMES];
Volume* g_active = nullptr;
usize g_volume_count = 0;

usize g_block = 0;
bool g_mounted = false;

u64 g_part_lba = 0;   // first sector of the volume
u32 g_bps = 512;
u32 g_spc = 1;        // sectors per cluster
u32 g_fats = 2;
u32 g_fatsz = 0;      // sectors per FAT
u32 g_root_cluster = 2;
u32 g_total_clusters = 0;
u64 g_fat_lba = 0;
u64 g_data_lba = 0;
u32 g_free_hint = 2;

vfs::Node* g_fat_root = nullptr;
vfs::Node* g_mount_point = nullptr; // non-null when mounted at a directory

void store_volume(Volume* v) {
    if (v == nullptr) return;
    v->block_index = g_block;
    v->part_lba = g_part_lba;
    v->bps = g_bps;
    v->spc = g_spc;
    v->fats = g_fats;
    v->fatsz = g_fatsz;
    v->root_cluster = g_root_cluster;
    v->total_clusters = g_total_clusters;
    v->fat_lba = g_fat_lba;
    v->data_lba = g_data_lba;
    v->free_hint = g_free_hint;
    v->fat_buf_sector = g_fat_buf_sector;
    memcpy(v->fat_buf, g_fat_buf, sizeof(v->fat_buf));
    v->fat_root = g_fat_root;
    v->mount_point = g_mount_point;
}

void load_volume(Volume* v) {
    g_block = v->block_index;
    g_part_lba = v->part_lba;
    g_bps = v->bps;
    g_spc = v->spc;
    g_fats = v->fats;
    g_fatsz = v->fatsz;
    g_root_cluster = v->root_cluster;
    g_total_clusters = v->total_clusters;
    g_fat_lba = v->fat_lba;
    g_data_lba = v->data_lba;
    g_free_hint = v->free_hint;
    g_fat_buf_sector = v->fat_buf_sector;
    memcpy(g_fat_buf, v->fat_buf, sizeof(g_fat_buf));
    g_fat_root = v->fat_root;
    g_mount_point = v->mount_point;
    g_mounted = true;
}

// Makes `v` the active volume.  Passing nullptr unbinds the current one.
void bind(Volume* v) {
    if (g_active == v) return;
    if (g_active != nullptr) store_volume(g_active);
    g_active = v;
    if (v != nullptr) {
        load_volume(v);
    } else {
        g_mounted = false;
        g_fat_root = nullptr;
        g_mount_point = nullptr;
    }
}

Volume* volume_of(const vfs::Node* node) {
    if (node == nullptr) return nullptr;
    return static_cast<Volume*>(node->fs_volume);
}

Volume* allocate_volume() {
    for (usize i = 0; i < MAX_VOLUMES; ++i) {
        if (!g_volumes[i].used) {
            memset(&g_volumes[i], 0, sizeof(Volume));
            g_volumes[i].used = true;
            g_volumes[i].fat_buf_sector = static_cast<u64>(-1);
            ++g_volume_count;
            return &g_volumes[i];
        }
    }
    return nullptr;
}

void release_volume(Volume* v) {
    if (v == nullptr || !v->used) return;
    v->used = false;
    v->fat_root = nullptr;
    v->mount_point = nullptr;
    if (g_active == v) {
        g_active = nullptr;
        g_mounted = false;
        g_fat_root = nullptr;
        g_mount_point = nullptr;
    }
    if (g_volume_count != 0) --g_volume_count;
}

Volume* find_volume_by_path(const char* path) {
    if (path == nullptr || *path == '\0') return nullptr;
    for (usize i = 0; i < MAX_VOLUMES; ++i) {
        if (!g_volumes[i].used) continue;
        if (strcmp(g_volumes[i].path, path) == 0) return &g_volumes[i];
    }
    return nullptr;
}

Volume* find_root_volume() {
    for (usize i = 0; i < MAX_VOLUMES; ++i) {
        if (g_volumes[i].used && g_volumes[i].root_mount) return &g_volumes[i];
    }
    return nullptr;
}

Volume* find_volume_for_disk(u64 part_lba, usize block_index) {
    for (usize i = 0; i < MAX_VOLUMES; ++i) {
        if (!g_volumes[i].used) continue;
        if (g_volumes[i].part_lba == part_lba &&
            g_volumes[i].block_index == block_index) {
            return &g_volumes[i];
        }
    }
    return nullptr;
}


bool read_sectors(u64 lba, u32 count, void* buffer) {
    return block::read_device(g_block, g_part_lba + lba, count, buffer);
}

bool write_sectors(u64 lba, u32 count, const void* buffer) {
    return block::write_device(g_block, g_part_lba + lba, count, buffer);
}

u64 cluster_lba(u32 cluster) {
    return g_data_lba + static_cast<u64>(cluster - 2) * g_spc;
}

// FAT entry read/write with a one-sector scratch buffer.
u32 fat_entry(u32 cluster) {
    const u64 sector = static_cast<u64>(cluster) * 4 / SECTOR;
    if (g_fat_buf_sector != sector) {
        if (!read_sectors(g_fat_lba + sector, 1, g_fat_buf)) return FAT32_BAD;
        g_fat_buf_sector = sector;
    }
    u32 value;
    memcpy(&value, g_fat_buf + (cluster * 4) % SECTOR, sizeof(value));
    return value & 0x0FFFFFFFu;
}

bool fat_entry_write(u32 cluster, u32 value) {
    const u64 sector = static_cast<u64>(cluster) * 4 / SECTOR;
    if (g_fat_buf_sector != sector) {
        if (!read_sectors(g_fat_lba + sector, 1, g_fat_buf)) return false;
        g_fat_buf_sector = sector;
    }
    memcpy(g_fat_buf + (cluster * 4) % SECTOR, &value, sizeof(value));
    if (!write_sectors(g_fat_lba + sector, 1, g_fat_buf)) return false;
    // Mirror to the secondary FAT copies if present.
    for (u32 f = 1; f < g_fats; ++f) {
        write_sectors(g_fat_lba + static_cast<u64>(f) * g_fatsz + sector, 1, g_fat_buf);
    }
    return true;
}

u32 alloc_cluster() {
    const u32 max_cluster = g_total_clusters + 1;
    u32 start = g_free_hint;
    if (start < 2 || start > max_cluster) start = 2;
    for (u32 i = 0; i <= g_total_clusters; ++i) {
        u32 cluster = start + i;
        if (cluster > max_cluster) cluster = 2 + (cluster - max_cluster - 1);
        if (fat_entry(cluster) == FAT32_FREE) {
            g_free_hint = cluster + 1 > max_cluster ? 2 : cluster + 1;
            fat_entry_write(cluster, FAT32_EOC);
            return cluster;
        }
    }
    return 0;
}

bool chain_free(u32 start) {
    u32 cluster = start;
    while (cluster >= 2 && cluster < FAT32_EOC) {
        const u32 next = fat_entry(cluster);
        fat_entry_write(cluster, FAT32_FREE);
        if (next >= FAT32_BAD) break;
        cluster = next;
    }
    return true;
}

u8 lfn_checksum(const u8* name) {
    u8 sum = 0;
    for (usize i = 0; i < 11; ++i) {
        sum = static_cast<u8>(((sum & 1) << 7) + (sum >> 1) + name[i]);
    }
    return sum;
}

// Builds the 8.3 short name; returns false if the name cannot be expressed.
bool name_fits_83(const char* name, char (&short_name)[11]) {
    memset(short_name, ' ', 11);
    const char* dot = strchr(name, '.');
    const usize base_len = dot != nullptr ? static_cast<usize>(dot - name) : strlen(name);
    const usize ext_len = dot != nullptr ? strlen(dot + 1) : 0;
    if (base_len == 0 || base_len > 8 || ext_len > 3) return false;
    for (const char* p = name; *p != '\0'; ++p) {
        if (*p == '.') break;
        const bool ok = (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                        (*p >= '0' && *p <= '9') || (*p == '!') || (*p == '#') ||
                        (*p == '$') || (*p == '%') || (*p == '&') || (*p == '(') ||
                        (*p == ')') || (*p == '-') || (*p == '@') || (*p == '^') ||
                        (*p == '_') || (*p == '`') || (*p == '{') || (*p == '}') ||
                        (*p == '~');
        if (!ok) return false;
    }
    for (usize i = 0; i < base_len && i < 8; ++i) {
        const char c = name[i];
        short_name[i] = c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
    }
    for (usize i = 0; i < ext_len && i < 3; ++i) {
        const char c = dot[1 + i];
        short_name[8 + i] = c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
    }
    return true;
}

// Returns the last dot in a file name, or nullptr when there is none.
const char* last_dot(const char* name) {
    const char* dot = nullptr;
    for (const char* p = name; *p != '\0'; ++p) {
        if (*p == '.') dot = p;
    }
    return dot;
}

// Maps one character into the FAT short-name character set.
char short_name_char(char c) {
    if (c >= 'a' && c <= 'z') return static_cast<char>(c - 'a' + 'A');
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return c;
    switch (c) {
        case '!': case '#': case '$': case '%': case '&': case '\'':
        case '(': case ')': case '-': case '@': case '^': case '_':
        case '`': case '{': case '}': case '~':
            return c;
        default:
            return '_';
    }
}

// Builds an 11-byte 8.3 short name.  index == 0 uses the plain base name;
// index > 0 appends ~1..~99 and truncates the base so long names still get a
// unique, valid short entry.  The previous code left the field as eleven
// spaces whenever a name needed LFN, which made the volume invalid for other
// FAT drivers (including UEFI firmware).
void build_short_name(const char* name, u32 index, char (&out)[11]) {
    memset(out, ' ', 11);
    const char* dot = last_dot(name);
    const usize base_len = dot != nullptr ? static_cast<usize>(dot - name)
                                          : strlen(name);
    const usize ext_len = dot != nullptr ? strlen(dot + 1) : 0;

    char suffix[3];
    usize suffix_len = 0;
    if (index != 0) {
        suffix[0] = '~';
        if (index >= 10) {
            suffix[1] = static_cast<char>('0' + (index / 10) % 10);
            suffix[2] = static_cast<char>('0' + index % 10);
            suffix_len = 3;
        } else {
            suffix[1] = static_cast<char>('0' + index);
            suffix_len = 2;
        }
    }

    const usize keep = 8 - suffix_len;
    usize n = 0;
    for (usize i = 0; i < base_len && n < keep; ++i) {
        out[n++] = short_name_char(name[i]);
    }
    if (n == 0) {
        const char* fallback = "FILE";
        for (usize i = 0; fallback[i] != '\0' && n < keep; ++i) {
            out[n++] = fallback[i];
        }
    }
    for (usize i = 0; i < suffix_len; ++i) out[n + i] = suffix[i];
    for (usize i = 0; i < ext_len && i < 3; ++i) {
        out[8 + i] = short_name_char(dot[1 + i]);
    }
}

bool is_volume_label(const u8* entry);

// True when the directory already has an entry with this short name.
bool short_name_in_use(u32 start_cluster, const char (&short_name)[11]) {
    if (start_cluster < 2) return false;
    alignas(8) u8 buf[SECTOR * MAX_SPC];
    u32 cluster = start_cluster;
    while (cluster >= 2 && cluster < FAT32_EOC) {
        if (!read_sectors(cluster_lba(cluster), g_spc, buf)) return true;
        const u32 entries = g_spc * SECTOR / 32;
        for (u32 i = 0; i < entries; ++i) {
            const u8* entry = buf + i * 32;
            if (entry[0] == 0x00) return false;
            if (entry[0] == 0xE5) continue;
            if ((entry[11] & 0x3F) == 0x0F) continue;
            if (is_volume_label(entry)) continue;
            if (memcmp(entry, short_name, 11) == 0) return true;
        }
        cluster = fat_entry(cluster);
    }
    return false;
}

// Chooses a unique short name for `name` in `dir_cluster`.
bool assign_short_name(u32 dir_cluster, const char* name, char (&out)[11]) {
    build_short_name(name, 0, out);
    if (!short_name_in_use(dir_cluster, out)) return true;
    for (u32 index = 1; index < 100; ++index) {
        build_short_name(name, index, out);
        if (!short_name_in_use(dir_cluster, out)) return true;
    }
    return false;
}

bool is_volume_label(const u8* entry) {
    // Must be exactly ATTR_VOLUME_ID (0x08).  LFN entries also carry the
    // volume bit in their 0x0F attribute; treating them as labels skipped
    // every long name and exposed only the truncated 8.3 alias.
    return (entry[11] & 0x3F) == 0x08;
}

void decode_83(const u8* entry, char* out) {
    usize out_index = 0;
    for (usize i = 0; i < 8 && entry[i] != ' '; ++i) {
        out[out_index++] = static_cast<char>(entry[i]);
    }
    if (entry[8] != ' ') {
        out[out_index++] = '.';
        for (usize i = 8; i < 11 && entry[i] != ' '; ++i) {
            out[out_index++] = static_cast<char>(entry[i]);
        }
    }
    out[out_index] = '\0';
}

// FAT is case-insensitive: VFS lookup is case-sensitive, so all names from
// on-disk entries are lowercased when building the tree.
void lowercase(char* name) {
    for (char* p = name; *p != '\0'; ++p) {
        if (*p >= 'A' && *p <= 'Z') *p = static_cast<char>(*p - 'A' + 'a');
    }
}

struct DirEntryInfo {
    u32 cluster;     // first data cluster
    u32 size;
    u32 dir_cluster; // cluster holding the 8.3 entry
    u32 dir_index;   // index of the 8.3 entry in that directory
    char name[256];
    bool is_dir;
};

// Iterates the directory chain, decoding LFN and 8.3 entries. The callback
// receives each entry; returning false stops the iteration.
template <typename Callback>
bool for_each_dir_entry(u32 start_cluster, const Callback& callback) {
    if (start_cluster < 2) return false;

    alignas(8) u8 buf[SECTOR * MAX_SPC];

    char lfn_name[256];
    // Boolean, not a directory index: an LFN set may legitimately start at
    // entry 0.  Using zero as "no LFN" silently dropped long names whose
    // sequence started at the first directory entry (e.g. INSTALLED was
    // exposed as the truncated 8.3 name "installe").
    bool lfn_pending = false;

    u32 cluster = start_cluster;
    u32 entry_index = 0;
    while (cluster >= 2 && cluster < FAT32_EOC) {
        if (!read_sectors(cluster_lba(cluster), g_spc, buf)) return false;
        const u32 entries = g_spc * SECTOR / 32;

        for (u32 i = 0; i < entries; ++i, ++entry_index) {
            const u8* entry = buf + i * 32;
            if (entry[0] == 0x00) return true; // end of directory
            if (entry[0] == 0xE5) continue;    // deleted
            if (is_volume_label(entry)) continue;

            if ((entry[11] & 0x3F) == 0x0F) { // LFN part
                // Entries are stored highest sequence first and the last one
                // (sequence 1) carries the 0x40 flag.  Initialise on the first
                // part we see; resetting on 0x40 would discard every earlier
                // part and truncate long names to 13 characters.
                if (!lfn_pending) {
                    memset(lfn_name, 0, sizeof(lfn_name));
                    lfn_pending = true;
                }
                const u32 seq = entry[0] & 0x1F;
                if (seq == 0) {
                    lfn_pending = false;
                    continue;
                }
                for (u32 c = 0; c < 13; ++c) {
                    usize offset;
                    if (c < 5) offset = 1 + c * 2;
                    else if (c < 11) offset = 14 + (c - 5) * 2;
                    else offset = 28 + (c - 11) * 2;
                    const u16 wch = static_cast<u16>(entry[offset]) |
                                    (static_cast<u16>(entry[offset + 1]) << 8);
                    const u32 pos = (seq - 1) * 13 + c;
                    if (pos < sizeof(lfn_name) - 1) {
                        lfn_name[pos] = static_cast<char>(wch & 0xFF);
                    }
                    if (wch == 0x0000) break;
                }
                continue;
            }

            DirEntryInfo info;
            memset(&info, 0, sizeof(info));
            decode_83(entry, info.name);
            if (lfn_pending) {
                // Use the assembled long name.
                usize n = 0;
                while (n < sizeof(info.name) - 1 && lfn_name[n] != '\0') {
                    info.name[n] = lfn_name[n];
                    ++n;
                }
                info.name[n] = '\0';
            }
            const u32 clus_hi = static_cast<u32>(entry[20]) |
                                (static_cast<u32>(entry[21]) << 8);
            info.cluster = clus_hi << 16 |
                           static_cast<u32>(entry[26]) |
                           (static_cast<u32>(entry[27]) << 8);
            info.size = static_cast<u32>(entry[28]) |
                        (static_cast<u32>(entry[29]) << 8) |
                        (static_cast<u32>(entry[30]) << 16) |
                        (static_cast<u32>(entry[31]) << 24);
            info.dir_cluster = cluster;
            info.dir_index = entry_index; // index of the 8.3 entry
            info.is_dir = (entry[11] & 0x10) != 0;
            lfn_pending = false;

            if (!callback(info)) return true;
        }

        cluster = fat_entry(cluster);
    }
    return true;
}

// Reads a file into a heap buffer, following the cluster chain.
bool read_file_data(u32 first_cluster, u32 size, u8*& out_data, usize& out_size) {
    out_data = nullptr;
    out_size = size;
    if (size == 0) return true;

    auto* data = static_cast<u8*>(heap::kmalloc(size));
    if (data == nullptr) return false;

    const u32 cluster_bytes = g_bps * g_spc;
    alignas(8) u8 buf[SECTOR * MAX_SPC];
    u32 cluster = first_cluster;
    usize done = 0;
    while (done < size && cluster >= 2 && cluster < FAT32_EOC) {
        if (!read_sectors(cluster_lba(cluster), g_spc, buf)) {
            log::printf("[fat32] read: sector read failed at cluster %u\n",
                        static_cast<unsigned>(cluster));
            heap::kfree(data);
            return false;
        }
        const usize to_read = size - done > cluster_bytes ? cluster_bytes : size - done;
        memcpy(data + done, buf, to_read);
        done += to_read;
        cluster = fat_entry(cluster);
    }
    if (done < size) {
        log::printf("[fat32] read: chain ended early at cluster %u (%llu/%llu bytes)\n",
                    static_cast<unsigned>(cluster),
                    static_cast<unsigned long long>(done),
                    static_cast<unsigned long long>(size));
        heap::kfree(data);
        return false;
    }
    out_data = data;
    return true;
}

bool build_tree_recursive(u32 dir_cluster, vfs::Node* parent) {
    return for_each_dir_entry(dir_cluster, [&](const DirEntryInfo& entry) {
        DirEntryInfo info = entry;
        lowercase(info.name);
        if (info.is_dir) {
            if (strcmp(info.name, ".") == 0 || strcmp(info.name, "..") == 0) {
                return true;
            }
            vfs::Node* node = vfs::new_child_directory(parent, info.name);
            if (node == nullptr) return false;
            node->fs_backed = true;
            node->fs_volume = g_active;
            node->fs_cluster = info.cluster;
            node->fs_dir_cluster = info.dir_cluster;
            node->fs_dir_index = info.dir_index;
            return build_tree_recursive(info.cluster, node);
        }

        u8* data = nullptr;
        usize size = 0;
        if (!read_file_data(info.cluster, info.size, data, size)) return false;
        vfs::Node* node = vfs::new_child_file(parent, info.name, size, data);
        if (node == nullptr) {
            if (data != nullptr) heap::kfree(data);
            return false;
        }
        // The tree owns the heap buffer: this lets release_node() free it and
        // lets copy-on-write writes replace it without leaking the old data.
        node->storage = data;
        node->capacity = size;
        node->fs_backed = true;
        node->fs_volume = g_active;
        node->fs_cluster = info.cluster;
        node->fs_dir_cluster = info.dir_cluster;
        node->fs_dir_index = info.dir_index;
        return true;
    });
}

// Maps a linear directory entry index to (cluster, byte offset in cluster).
bool entry_location(u32 dir_cluster, u32 index, u32& cluster, u32& offset) {
    const u32 entries_per_cluster = g_spc * SECTOR / 32;
    u32 current = dir_cluster;
    u32 remaining = index;
    while (remaining >= entries_per_cluster) {
        if (current < 2 || current >= FAT32_EOC) return false;
        current = fat_entry(current);
        remaining -= entries_per_cluster;
    }
    if (current < 2 || current >= FAT32_EOC) return false;
    cluster = current;
    offset = remaining * 32;
    return true;
}

// Read-modify-write of a single 32-byte directory entry.
bool entry_write(u32 dir_cluster, u32 index, const u8 entry[32]) {
    u32 cluster;
    u32 offset;
    if (!entry_location(dir_cluster, index, cluster, offset)) return false;

    alignas(8) u8 buf[SECTOR];
    const u64 lba = cluster_lba(cluster) + offset / SECTOR;
    if (!read_sectors(lba, 1, buf)) return false;
    memcpy(buf + offset % SECTOR, entry, 32);
    return write_sectors(lba, 1, buf);
}

bool is_free_entry(u8 first_byte) {
    return first_byte == 0x00 || first_byte == 0xE5;
}

// Marks one directory entry (and the LFN entries directly before it) as
// deleted.  FAT marks deleted entries with the first byte 0xE5.
bool mark_entry_deleted(u32 dir_cluster, u32 index) {
    u32 cluster;
    u32 offset;
    if (!entry_location(dir_cluster, index, cluster, offset)) return false;

    alignas(8) u8 buf[SECTOR];
    u64 lba = cluster_lba(cluster) + offset / SECTOR;
    if (!read_sectors(lba, 1, buf)) return false;
    buf[offset % SECTOR] = 0xE5;
    if (!write_sectors(lba, 1, buf)) return false;

    // Walk backwards over the long-file-name entries belonging to this file.
    u32 i = index;
    while (i > 0) {
        --i;
        u32 lfn_cluster;
        u32 lfn_offset;
        if (!entry_location(dir_cluster, i, lfn_cluster, lfn_offset)) break;
        alignas(8) u8 sec[SECTOR];
        const u64 lfn_lba = cluster_lba(lfn_cluster) + lfn_offset / SECTOR;
        if (!read_sectors(lfn_lba, 1, sec)) break;
        u8* entry = sec + lfn_offset % SECTOR;
        if ((entry[11] & 0x3F) != 0x0F) break;
        entry[0] = 0xE5;
        if (!write_sectors(lfn_lba, 1, sec)) break;
    }
    return true;
}

} // namespace

namespace fat32 {

bool mounted() {
    for (usize i = 0; i < MAX_VOLUMES; ++i) {
        if (g_volumes[i].used) return true;
    }
    return false;
}

usize mount_count() {
    usize n = 0;
    for (usize i = 0; i < MAX_VOLUMES; ++i) {
        if (g_volumes[i].used) ++n;
    }
    return n;
}

bool mount_info(usize index, VolumeStats* out, char* path, usize path_capacity,
                bool* is_root) {
    usize seen = 0;
    for (usize i = 0; i < MAX_VOLUMES; ++i) {
        if (!g_volumes[i].used) continue;
        if (seen++ != index) continue;
        Volume* v = &g_volumes[i];
        bind(v);
        if (out != nullptr) {
            out->total_clusters = g_total_clusters;
            out->bytes_per_cluster = SECTOR * g_spc;
            out->volume_lba = g_part_lba;
            out->volume_sectors = static_cast<u64>(g_total_clusters) * g_spc;
            out->free_clusters = 0; // filled by stats_at when requested
        }
        if (path != nullptr && path_capacity != 0) {
            strncpy(path, v->path, path_capacity - 1);
            path[path_capacity - 1] = '\0';
        }
        if (is_root != nullptr) *is_root = v->root_mount;
        return true;
    }
    return false;
}

namespace {

bool unmount_volume(Volume* v) {
    if (v == nullptr || !v->used) return false;
    bind(v);
    if (v->mount_point != nullptr) {
        vfs::Node* mount_point = v->mount_point;
        const bool prev_backed = v->prev_backed;
        void* const prev_volume = v->prev_volume;
        const u32 prev_cluster = v->prev_cluster;
        const u32 prev_dir_cluster = v->prev_dir_cluster;
        const u32 prev_dir_index = v->prev_dir_index;
        v->mount_point = nullptr;
        v->fat_root = nullptr;
        release_volume(v);
        if (!vfs::detach_mount(mount_point)) return false;
        // The mount point is an ordinary directory of the parent volume
        // again: restore its directory entry and backing state.
        mount_point->fs_backed = prev_backed;
        mount_point->fs_volume = prev_volume;
        mount_point->fs_cluster = prev_cluster;
        mount_point->fs_dir_cluster = prev_dir_cluster;
        mount_point->fs_dir_index = prev_dir_index;
        return true;
    }

    // Root mount: path mounts live below the FAT tree, so drop them first.
    vfs::Node* old_root = v->fat_root;
    vfs::switch_root(vfs::default_root());
    vfs::set_root_backed(false);
    release_volume(v);
    // The FAT tree is no longer reachable; free its nodes and cached data.
    vfs::discard_tree(old_root);
    return true;
}

bool stats_active(VolumeStats* out) {
    if (out == nullptr || !g_mounted) return false;
    out->total_clusters = g_total_clusters;
    out->bytes_per_cluster = SECTOR * g_spc;
    out->volume_lba = g_part_lba;
    out->volume_sectors = static_cast<u64>(g_total_clusters) * g_spc;

    // Count free clusters by scanning the first FAT one sector at a time
    // (sequential reads keep the AHCI path happy).  Large volumes print a
    // percentage line, like mkfs does.
    u32 free_count = 0;
    alignas(8) u8 buf[SECTOR];
    const u64 fat_sectors = g_fatsz;
    const bool show_progress = fat_sectors > 64;
    u32 last_percent = 0;
    for (u64 s = 0; s < fat_sectors; ++s) {
        if (!read_sectors(g_fat_lba + s, 1, buf)) return false;
        if (show_progress) {
            const u32 percent =
                static_cast<u32>((s + 1) * 100 / fat_sectors);
            if (percent != last_percent) {
                last_percent = percent;
                log::printf("\r[fat32] df: scanning FAT %u%% (%llu/%llu)",
                            percent,
                            static_cast<unsigned long long>(s + 1),
                            static_cast<unsigned long long>(fat_sectors));
                console::flush();
            }
        }
        const u32 entries = SECTOR / 4;
        for (u32 e = 0; e < entries; ++e) {
            const u32 cluster = static_cast<u32>(s * entries + e);
            if (cluster < 2 || cluster >= g_total_clusters + 2) continue;
            u32 value;
            memcpy(&value, buf + e * 4, sizeof(value));
            if ((value & 0x0FFFFFFFu) == FAT32_FREE) ++free_count;
        }
    }
    if (show_progress) log::printf("\n");
    out->free_clusters = free_count;
    return true;
}

} // namespace

bool unmount_at(const char* path) {
    if (path == nullptr || *path == '\0') return false;
    Volume* v = find_volume_by_path(path);
    if (v == nullptr) {
        // Accept trailing slashes / relative forms by resolving the node.
        vfs::Node* node = vfs::resolve(path);
        for (usize i = 0; i < MAX_VOLUMES; ++i) {
            if (g_volumes[i].used && g_volumes[i].mount_point == node) {
                v = &g_volumes[i];
                break;
            }
        }
    }
    if (v == nullptr || v->root_mount) return false;
    return unmount_volume(v);
}

bool unmount() {
    bool any = false;
    // Directory mounts first, then the root mount (if any).
    for (usize i = 0; i < MAX_VOLUMES; ++i) {
        if (g_volumes[i].used && !g_volumes[i].root_mount) {
            if (unmount_volume(&g_volumes[i])) any = true;
        }
    }
    for (usize i = 0; i < MAX_VOLUMES; ++i) {
        if (g_volumes[i].used && g_volumes[i].root_mount) {
            if (unmount_volume(&g_volumes[i])) any = true;
        }
    }
    return any;
}

bool stats_at(const char* path, VolumeStats* out) {
    Volume* v = find_volume_by_path(path);
    if (v == nullptr) return false;
    bind(v);
    return stats_active(out);
}

bool stats(VolumeStats* out) {
    for (usize i = 0; i < MAX_VOLUMES; ++i) {
        if (!g_volumes[i].used) continue;
        bind(&g_volumes[i]);
        return stats_active(out);
    }
    return false;
}


vfs::Node* build_tree() {
    vfs::Node* root = vfs::new_root();
    if (root == nullptr) return nullptr;
    root->fs_backed = true;
    root->fs_volume = g_active;
    if (!build_tree_recursive(g_root_cluster, root)) {
        vfs::discard_tree(root);
        return nullptr;
    }
    return root;
}

bool sync_file_active(vfs::Node* node) {
    if (!g_mounted || node == nullptr || !node->fs_backed) return false;

    const u32 cluster_bytes = g_bps * g_spc;
    u32 clusters_needed = static_cast<u32>((node->size + cluster_bytes - 1) / cluster_bytes);
    if (node->fs_cluster == 0) {
        if (clusters_needed == 0) clusters_needed = 1;
        node->fs_cluster = alloc_cluster();
        if (node->fs_cluster == 0) return false;
    }

    alignas(8) u8 buf[SECTOR * MAX_SPC];
    u32 cluster = node->fs_cluster;
    usize done = 0;
    u32 remaining = clusters_needed;

    for (;;) {
        if (remaining > 0) {
            const usize to_write = node->size - done > cluster_bytes
                                       ? cluster_bytes
                                       : node->size - done;
            memset(buf, 0, sizeof(buf));
            if (to_write != 0) memcpy(buf, node->data + done, to_write);
            if (!write_sectors(cluster_lba(cluster), g_spc, buf)) return false;
            done += to_write;
            --remaining;
        }

        const u32 next = fat_entry(cluster);
        if (remaining == 0) {
            fat_entry_write(cluster, FAT32_EOC);
            if (next >= 2 && next < FAT32_EOC) chain_free(next);
            break;
        }
        if (next >= 2 && next < FAT32_EOC) {
            cluster = next;
            continue;
        }
        const u32 fresh = alloc_cluster();
        if (fresh == 0) return false;
        fat_entry_write(cluster, fresh);
        cluster = fresh;
    }

    // Update the 8.3 directory entry: first cluster and size.
    u32 entry_cluster;
    u32 offset;
    if (!entry_location(node->fs_dir_cluster, node->fs_dir_index, entry_cluster, offset)) {
        return false;
    }
    alignas(8) u8 sec[SECTOR];
    const u64 lba = cluster_lba(entry_cluster) + offset / SECTOR;
    if (!read_sectors(lba, 1, sec)) return false;
    u8* entry = sec + offset % SECTOR;
    entry[20] = static_cast<u8>((node->fs_cluster >> 16) & 0xFF); // fst clus hi
    entry[21] = static_cast<u8>((node->fs_cluster >> 24) & 0xFF);
    entry[26] = static_cast<u8>(node->fs_cluster & 0xFF);
    entry[27] = static_cast<u8>((node->fs_cluster >> 8) & 0xFF);
    entry[28] = static_cast<u8>(node->size & 0xFF);
    entry[29] = static_cast<u8>((node->size >> 8) & 0xFF);
    entry[30] = static_cast<u8>((node->size >> 16) & 0xFF);
    entry[31] = static_cast<u8>((node->size >> 24) & 0xFF);
    return write_sectors(lba, 1, sec);
}

bool create_directory_active(vfs::Node* node) {
    if (!g_mounted || node == nullptr || node->type != vfs::NodeType::Directory) return false;

    u32 parent_cluster = g_root_cluster;
    if (node->parent != nullptr && node->parent != g_fat_root) {
        parent_cluster = node->parent->fs_cluster == 0 ? g_root_cluster : node->parent->fs_cluster;
    }
    if (parent_cluster < 2) return false;

    char short_name[11];
    if (!assign_short_name(parent_cluster, node->name, short_name)) return false;
    char canonical[11];
    const bool short_ok =
        name_fits_83(node->name, canonical) &&
        memcmp(canonical, short_name, 11) == 0;
    u32 needed = 1;
    if (!short_ok) {
        needed = (strlen(node->name) + 12) / 13 + 1;
    }
    const u8 checksum = lfn_checksum(reinterpret_cast<const u8*>(short_name));

    alignas(8) u8 buf[SECTOR * MAX_SPC];
    u32 cluster = parent_cluster;
    u32 last_cluster = parent_cluster;
    u32 run = 0;
    u32 run_index = 0;
    u32 entry_index = 0;
    bool found = false;
    while (cluster >= 2 && cluster < FAT32_EOC && !found) {
        if (!read_sectors(cluster_lba(cluster), g_spc, buf)) return false;
        const u32 entries = g_spc * SECTOR / 32;
        for (u32 i = 0; i < entries; ++i, ++entry_index) {
            if (is_free_entry(buf[i * 32])) {
                if (run == 0) run_index = entry_index;
                ++run;
                if (run == needed) {
                    found = true;
                    break;
                }
            } else if (buf[i * 32] == 0x00) {
                found = true;
                break;
            } else {
                run = 0;
            }
        }
        if (!found) {
            last_cluster = cluster;
            cluster = fat_entry(cluster);
        }
    }
    u32 dir_target = parent_cluster;
    u32 index = run_index;
    if (!found) {
        const u32 fresh = alloc_cluster();
        if (fresh == 0) return false;
        if (last_cluster >= 2 && last_cluster < FAT32_EOC) {
            fat_entry_write(last_cluster, fresh);
        }
        fat_entry_write(fresh, FAT32_EOC);
        alignas(8) u8 zero[SECTOR * MAX_SPC];
        memset(zero, 0, sizeof(zero));
        if (!write_sectors(cluster_lba(fresh), g_spc, zero)) return false;
        dir_target = fresh;
        index = 0;
    }

    const u32 new_dir_cluster = alloc_cluster();
    if (new_dir_cluster == 0) return false;
    fat_entry_write(new_dir_cluster, FAT32_EOC);
    alignas(8) u8 dir_zero[SECTOR * MAX_SPC];
    memset(dir_zero, 0, sizeof(dir_zero));
    if (!write_sectors(cluster_lba(new_dir_cluster), g_spc, dir_zero)) return false;

    u8 dot_entry[32];
    u8 dotdot_entry[32];
    memset(dot_entry, 0, 32);
    memset(dotdot_entry, 0, 32);
    // FAT spec: '.' and '..' names are '.' plus spaces.
    dot_entry[0] = '.';
    memset(dot_entry + 1, ' ', 10);
    dot_entry[11] = 0x10;
    dot_entry[26] = static_cast<u8>(new_dir_cluster & 0xFF);
    dot_entry[27] = static_cast<u8>((new_dir_cluster >> 8) & 0xFF);
    dotdot_entry[0] = '.';
    dotdot_entry[1] = '.';
    memset(dotdot_entry + 2, ' ', 9);
    dotdot_entry[11] = 0x10;
    // dosfsck convention: '..' of a first-level directory points to 0
    // (root), not to the root's cluster number.
    const u32 parent_ref = parent_cluster == g_root_cluster ? 0 : parent_cluster;
    dotdot_entry[26] = static_cast<u8>(parent_ref & 0xFF);
    dotdot_entry[27] = static_cast<u8>((parent_ref >> 8) & 0xFF);
    if (!entry_write(new_dir_cluster, 0, dot_entry)) return false;
    if (!entry_write(new_dir_cluster, 1, dotdot_entry)) return false;

    u8 entry[32];
    if (!short_ok) {
        const usize name_len = strlen(node->name);
        const u32 lfn_count = needed - 1;
        for (u32 part = lfn_count; part >= 1; --part) {
            memset(entry, 0, 32);
            entry[0] = static_cast<u8>(part | (part == 1 ? 0x40 : 0x00));
            entry[11] = 0x0F;
            entry[13] = checksum;
            for (u32 c = 0; c < 13; ++c) {
                usize offset;
                if (c < 5) offset = 1 + c * 2;
                else if (c < 11) offset = 14 + (c - 5) * 2;
                else offset = 28 + (c - 11) * 2;
                const u32 name_pos = (part - 1) * 13 + c;
                u16 wch = 0xFFFF;
                if (name_pos < name_len) {
                    wch = static_cast<u16>(static_cast<u8>(node->name[name_pos]));
                } else if (name_pos == name_len) {
                    wch = 0x0000;
                }
                entry[offset] = static_cast<u8>(wch & 0xFF);
                entry[offset + 1] = static_cast<u8>(wch >> 8);
            }
            if (!entry_write(dir_target, index, entry)) return false;
            ++index;
        }
    }

    memset(entry, 0, 32);
    memcpy(entry, short_name, 11);
    entry[11] = 0x10; // directory
    entry[26] = static_cast<u8>(new_dir_cluster & 0xFF);
    entry[27] = static_cast<u8>((new_dir_cluster >> 8) & 0xFF);
    entry[28] = 0;
    entry[29] = 0;
    entry[30] = 0;
    entry[31] = 0;
    if (!entry_write(dir_target, index, entry)) return false;

    node->fs_cluster = new_dir_cluster;
    node->fs_dir_cluster = dir_target;
    node->fs_dir_index = index;
    node->size = 0;
    node->fs_backed = true;
    return true;
}

bool create_file_active(vfs::Node* node) {
    if (!g_mounted || node == nullptr) return false;

    // The parent directory: root, or a FAT-backed directory.
    u32 dir_cluster = g_root_cluster;
    if (node->parent != nullptr && node->parent != g_fat_root) {
        dir_cluster = node->parent->fs_cluster;
    }
    if (dir_cluster < 2) return false;

    // How many entries the name needs: LFN parts + one 8.3 entry.
    char short_name[11];
    if (!assign_short_name(dir_cluster, node->name, short_name)) return false;
    char canonical[11];
    const bool short_ok =
        name_fits_83(node->name, canonical) &&
        memcmp(canonical, short_name, 11) == 0;
    u32 needed = 1;
    if (!short_ok) {
        needed = (strlen(node->name) + 12) / 13 + 1;
    }
    const u8 checksum = lfn_checksum(reinterpret_cast<const u8*>(short_name));

    // Scan the directory chain for a run of free entries.
    alignas(8) u8 buf[SECTOR * MAX_SPC];
    u32 cluster = dir_cluster;
    u32 last_cluster = dir_cluster;
    u32 run = 0;
    u32 run_index = 0;
    u32 entry_index = 0;
    bool found = false;
    while (cluster >= 2 && cluster < FAT32_EOC && !found) {
        if (!read_sectors(cluster_lba(cluster), g_spc, buf)) return false;
        const u32 entries = g_spc * SECTOR / 32;
        for (u32 i = 0; i < entries; ++i, ++entry_index) {
            if (is_free_entry(buf[i * 32])) {
                if (run == 0) run_index = entry_index;
                ++run;
                if (run == needed) {
                    found = true;
                    break;
                }
            } else if (buf[i * 32] == 0x00) {
                // A 0x00 entry also terminates the search: the run starting
                // at run_index is free and everything after is unused.
                found = true;
                break;
            } else {
                run = 0;
            }
        }
        if (!found) {
            last_cluster = cluster;
            cluster = fat_entry(cluster);
        }
    }
    u32 dir_target = dir_cluster;
    u32 index = run_index;
    if (!found) {
        // Extend the directory with a fresh zeroed cluster and link it into the
        // FAT chain before the new entry is written. Without this, the directory
        // tree breaks once the current cluster is exhausted.
        const u32 fresh = alloc_cluster();
        if (fresh == 0) return false;
        log::printf("[fat32] create_file: directory cluster %u exhausted; linking %u -> %u\n",
                    static_cast<unsigned>(dir_cluster),
                    static_cast<unsigned>(cluster),
                    static_cast<unsigned>(fresh));
        if (last_cluster >= 2 && last_cluster < FAT32_EOC) {
            fat_entry_write(last_cluster, fresh);
        }
        fat_entry_write(fresh, FAT32_EOC);
        alignas(8) u8 zero[SECTOR * MAX_SPC];
        memset(zero, 0, sizeof(zero));
        if (!write_sectors(cluster_lba(fresh), g_spc, zero)) return false;
        cluster = fresh;
        run_index = entry_index;
    }

    // Directory entry layout: [LFN parts, last first with 0x40] [8.3].
    // When the directory has grown into a fresh cluster, that cluster becomes the
    // active directory for the new entry; otherwise we keep writing into the
    // original parent directory chain.
    u8 entry[32];
    if (!found && cluster >= 2 && cluster < FAT32_EOC) {
        dir_target = cluster;
        index = 0;
    }
    if (!short_ok) {
        const usize name_len = strlen(node->name);
        const u32 lfn_count = needed - 1;
        for (u32 part = lfn_count; part >= 1; --part) {
            memset(entry, 0, 32);
            entry[0] = static_cast<u8>(part | (part == 1 ? 0x40 : 0x00));
            entry[11] = 0x0F;
            entry[13] = checksum;
            for (u32 c = 0; c < 13; ++c) {
                usize offset;
                if (c < 5) offset = 1 + c * 2;
                else if (c < 11) offset = 14 + (c - 5) * 2;
                else offset = 28 + (c - 11) * 2;
                const u32 name_pos = (part - 1) * 13 + c;
                u16 wch = 0xFFFF;
                if (name_pos < name_len) {
                    wch = static_cast<u16>(static_cast<u8>(node->name[name_pos]));
                } else if (name_pos == name_len) {
                    wch = 0x0000;
                }
                entry[offset] = static_cast<u8>(wch & 0xFF);
                entry[offset + 1] = static_cast<u8>(wch >> 8);
            }
            if (!entry_write(dir_target, index, entry)) return false;
            ++index;
        }
    }

    memset(entry, 0, 32);
    memcpy(entry, short_name, 11);
    entry[11] = 0x20; // archive
    entry[26] = 0;    // zero-size file: no cluster yet
    entry[27] = 0;
    if (!entry_write(dir_target, index, entry)) return false;

    node->fs_dir_cluster = dir_target;
    node->fs_dir_index = index;
    node->fs_cluster = 0;
    // NOTE: node->size belongs to the VFS layer (write_file sets it before
    // the backing filesystem creates the entry; sync_file writes it back).
    node->fs_backed = true;
    return true;
}

bool remove_node_active(vfs::Node* node) {
    if (!g_mounted || node == nullptr) return false;
    if (!node->fs_backed) return true;

    // Delete the 8.3 entry and any preceding LFN entries first.  If this
    // fails the caller keeps the VFS node, so the tree and the disk stay in
    // sync.
    if (node->fs_dir_cluster >= 2 &&
        !mark_entry_deleted(node->fs_dir_cluster, node->fs_dir_index)) {
        return false;
    }
    if (node->fs_cluster >= 2) {
        if (!chain_free(node->fs_cluster)) return false;
    }

    node->fs_backed = false;
    node->fs_cluster = 0;
    node->fs_dir_cluster = 0;
    node->fs_dir_index = 0;
    return true;
}

bool sync_file(vfs::Node* node) {
    Volume* v = volume_of(node);
    if (v == nullptr || !v->used) return false;
    diskops::Guard diskop("fsync", 1);
    bind(v);
    const bool ok = sync_file_active(node);
    diskops::progress(1, 1);
    return ok;
}

bool create_directory(vfs::Node* node) {
    Volume* v = volume_of(node);
    if (v == nullptr || !v->used) return false;
    diskops::Guard diskop("mkdir", 1);
    bind(v);
    const bool ok = create_directory_active(node);
    if (ok) node->fs_volume = v;
    diskops::progress(1, 1);
    return ok;
}

bool create_file(vfs::Node* node) {
    Volume* v = volume_of(node);
    if (v == nullptr || !v->used) return false;
    diskops::Guard diskop("write", 1);
    bind(v);
    const bool ok = create_file_active(node);
    if (ok) node->fs_volume = v;
    diskops::progress(1, 1);
    return ok;
}

bool remove_node(vfs::Node* node) {
    Volume* v = volume_of(node);
    if (v == nullptr) {
        // A node without a volume cannot be on disk; nothing to delete.
        return true;
    }
    if (!v->used) return false;
    diskops::Guard diskop("remove", 1);
    bind(v);
    const bool ok = remove_node_active(node);
    if (ok) node->fs_volume = nullptr;
    diskops::progress(1, 1);
    return ok;
}

bool sync_all() {
    bool ok = true;
    // Flush active volume's buffered FAT sector to all FAT copies.
    if (g_mounted && g_fat_buf_sector != static_cast<u64>(-1)) {
        for (u32 f = 0; f < g_fats; ++f) {
            if (!write_sectors(g_fat_lba + static_cast<u64>(f) * g_fatsz + g_fat_buf_sector, 1, g_fat_buf)) {
                ok = false;
            }
        }
    }
    // Flush non-active mounted volumes.
    for (usize i = 0; i < MAX_VOLUMES; ++i) {
        Volume& v = g_volumes[i];
        if (!v.used) continue;
        if (g_active == &v) continue;
        if (v.fat_buf_sector == static_cast<u64>(-1)) continue;
        for (u32 f = 0; f < v.fats; ++f) {
            const u64 lba = v.fat_lba + static_cast<u64>(f) * v.fatsz + v.fat_buf_sector;
            if (!block::write_device(v.block_index, v.part_lba + lba, 1, v.fat_buf)) {
                ok = false;
            }
        }
    }
    return ok;
}

namespace {
// FAT32 partition in the MBR (types 0x0B/0x0C), or a GPT basic-data
// partition (EBD0A0A2-B9E5-4433-87C0-68B6B72699C7). Returns the volume's
// starting LBA and its size in sectors.
// GUIDs in on-disk byte order.
alignas(8) const u8 GUID_BASIC_DATA[16] = {
    0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44,
    0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7};
// EFI System Partition: C12A7328-F81F-11D2-BA4B-00A0C93EC93B.
// GUID fields 1-3 are stored little-endian; field 3 is 0x11D2, so the bytes
// are D2 11.  The original table had them swapped, which made firmware skip
// the installed ESP and fall through to PXE.
alignas(8) const u8 GUID_ESP[16] = {
    0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
    0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B};

// Reads GPT table parameters: entry array LBA, entry count/size.
// Header may live at LBA 1 (spec) or 2 (shifted legacy tables).
bool gpt_params(usize block_index, u64* entry_lba, u32* entry_count,
                u32* entry_size) {
    alignas(8) u8 header[SECTOR];
    bool ok = false;
    for (u64 candidate : {1ull, 2ull}) {
        if (!block::read_device(block_index, candidate, 1, header)) return false;
        if (memcmp(header, "EFI PART", 8) == 0) {
            ok = true;
            break;
        }
    }
    if (!ok) return false;
    u64 lba;
    memcpy(&lba, header + 72, sizeof(lba));
    u32 count;
    memcpy(&count, header + 80, sizeof(count));
    u32 size;
    memcpy(&size, header + 84, sizeof(size));
    if (size < 128 || count == 0 || count > 128) return false;
    *entry_lba = lba;
    *entry_count = count;
    *entry_size = size;
    return true;
}

bool find_volume(usize block_index, const u8* boot, u64* out_lba,
                 u64* out_size, bool* out_gpt) {
    if (out_gpt != nullptr) *out_gpt = false;

    // Direct FAT32 volume at sector 0.
    if (boot[510] == 0x55 && boot[511] == 0xAA &&
        memcmp(boot + 82, "FAT32", 5) == 0) {
        u32 total = static_cast<u32>(boot[32]) | (static_cast<u32>(boot[33]) << 8) |
                    (static_cast<u32>(boot[34]) << 16) |
                    (static_cast<u32>(boot[35]) << 24);
        if (total == 0) {
            total = static_cast<u32>(boot[19]) | (static_cast<u32>(boot[20]) << 8);
        }
        *out_lba = 0;
        if (out_size != nullptr && total != 0) *out_size = total;
        return true;
    }

    if (boot[510] != 0x55 || boot[511] != 0xAA) return false;

    for (usize i = 0; i < 4; ++i) {
        const u8 type = boot[446 + i * 16 + 4];
        if (type != 0x0B && type != 0x0C) continue;
        u32 lba;
        memcpy(&lba, boot + 446 + i * 16 + 8, sizeof(lba));
        u32 sectors;
        memcpy(&sectors, boot + 446 + i * 16 + 12, sizeof(sectors));
        *out_lba = lba;
        if (out_size != nullptr && sectors != 0) *out_size = sectors;
        return true;
    }

    // GPT: protective MBR (type 0xEE). The primary header lives at LBA 1
    // (spec); also accept LBA 2 for older tables that were shifted.
    const u8 gpt_type = boot[446 + 4];
    if (gpt_type != 0xEE) return false;

    alignas(8) u8 gpt_header[SECTOR];
    bool header_ok = false;
    for (u64 candidate : {1ull, 2ull}) {
        if (!block::read_device(block_index, candidate, 1, gpt_header)) return false;
        if (memcmp(gpt_header, "EFI PART", 8) == 0) {
            header_ok = true;
            break;
        }
    }
    if (!header_ok) return false;

    u64 entry_lba;
    memcpy(&entry_lba, gpt_header + 72, sizeof(entry_lba));
    u32 entry_count;
    memcpy(&entry_count, gpt_header + 80, sizeof(entry_count));
    u32 entry_size;
    memcpy(&entry_size, gpt_header + 84, sizeof(entry_size));
    if (entry_size < 128 || entry_count == 0 || entry_count > 128) return false;
    if (out_gpt != nullptr) *out_gpt = true;

    // Basic-data partition GUID or EFI System Partition GUID.
    alignas(8) static const u8 basic_data[16] = {
        0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44,
        0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7};
    for (u32 index = 0; index < entry_count; ++index) {
        const u64 lba = entry_lba + index / (SECTOR / entry_size);
        const usize offset = (index % (SECTOR / entry_size)) * entry_size;
        alignas(8) u8 entries[SECTOR];
        if (!block::read_device(block_index, lba, 1, entries)) return false;
        const u8* entry = entries + offset;
        if (memcmp(entry, basic_data, 16) != 0 &&
            memcmp(entry, GUID_ESP, 16) != 0) {
            continue;
        }
        u64 start;
        memcpy(&start, entry + 32, sizeof(start));
        u64 end;
        memcpy(&end, entry + 40, sizeof(end));
        if (start == 0 || end < start) continue;
        *out_lba = start;
        if (out_size != nullptr) *out_size = end - start + 1;
        return true;
    }
    return false;
}

} // namespace

// Mounts the FAT32 volume whose boot sector is at `volume_lba`.
bool mount_volume_at(usize block_index, u64 volume_lba,
                     const char* mount_path = nullptr) {
    // The same volume cannot be mounted twice with two independent trees:
    // writes through one copy would not reach the other.
    Volume* existing = find_volume_for_disk(volume_lba, block_index);
    if (existing != nullptr) {
        if (mount_path == nullptr) {
            if (existing->root_mount) {
                bind(existing);
                vfs::switch_root(existing->fat_root);
                vfs::set_root_backed(true);
                return true;
            }
            // Promote a directory mount to the VFS root.
            if (!unmount_volume(existing)) return false;
        } else if (existing->mount_point != nullptr &&
                   strcmp(existing->path, mount_path) == 0) {
            return true; // already mounted right there
        } else {
            log::printf("[fat32] volume already mounted at %s\n", existing->path);
            return false;
        }
    }

    if (mount_path == nullptr) {
        // Switching the root invalidates directory mounts that live under the
        // old tree, so detach those first.
        for (usize i = 0; i < MAX_VOLUMES; ++i) {
            if (g_volumes[i].used && !g_volumes[i].root_mount) {
                unmount_volume(&g_volumes[i]);
            }
        }
        Volume* old_root = find_root_volume();
        if (old_root != nullptr) unmount_volume(old_root);
    } else if (find_volume_by_path(mount_path) != nullptr) {
        log::printf("[fat32] '%s' is already a mount point\n", mount_path);
        return false;
    }

    Volume* v = allocate_volume();
    if (v == nullptr) {
        log::printf("[fat32] too many mounted volumes (max %u)\n",
                    static_cast<unsigned>(MAX_VOLUMES));
        return false;
    }
    v->block_index = block_index;
    v->part_lba = volume_lba;
    v->root_mount = (mount_path == nullptr);
    if (mount_path != nullptr) {
        strncpy(v->path, mount_path, sizeof(v->path) - 1);
        v->path[sizeof(v->path) - 1] = '\0';
    } else {
        strcpy(v->path, "/");
    }
    bind(v);

    alignas(8) u8 bpb[SECTOR];
    if (!block::read_device(block_index, volume_lba, 1, bpb)) {
        release_volume(v);
        return false;
    }

    g_bps = static_cast<u32>(bpb[11]) | (static_cast<u32>(bpb[12]) << 8);
    g_spc = bpb[13];
    g_fats = bpb[16];
    g_fatsz = static_cast<u32>(bpb[36]) | (static_cast<u32>(bpb[37]) << 8) |
              (static_cast<u32>(bpb[38]) << 16) | (static_cast<u32>(bpb[39]) << 24);
    g_root_cluster = static_cast<u32>(bpb[44]) | (static_cast<u32>(bpb[45]) << 8) |
                     (static_cast<u32>(bpb[46]) << 16) |
                     (static_cast<u32>(bpb[47]) << 24);
    const u32 total32 = static_cast<u32>(bpb[32]) | (static_cast<u32>(bpb[33]) << 8) |
                        (static_cast<u32>(bpb[34]) << 16) |
                        (static_cast<u32>(bpb[35]) << 24);
    const u32 reserved = static_cast<u32>(bpb[14]) | (static_cast<u32>(bpb[15]) << 8);

    if (g_bps != SECTOR || g_spc == 0 || g_spc > MAX_SPC || g_fats == 0 ||
        g_fatsz == 0 || g_root_cluster < 2 || total32 == 0 || reserved == 0) {
        log::printf("[fat32] LBA %llu is not a valid FAT32 volume "
                    "(bps=%u spc=%u) - format it first (mkfs -p N)\n",
                    static_cast<unsigned long long>(volume_lba),
                    static_cast<unsigned>(g_bps), static_cast<unsigned>(g_spc));
        release_volume(v);
        return false;
    }

    g_part_lba = volume_lba;
    g_fat_lba = reserved;
    g_data_lba = g_fat_lba + static_cast<u64>(g_fatsz) * g_fats;
    g_total_clusters = (total32 - reserved - static_cast<u64>(g_fatsz) * g_fats) / g_spc;
    g_fat_buf_sector = static_cast<u64>(-1);
    g_free_hint = 2;
    g_mounted = true;
    g_block = block_index;

    vfs::Node* root = build_tree();
    if (root == nullptr) {
        log::printf("[fat32] failed to build directory tree\n");
        release_volume(v);
        return false;
    }

    if (mount_path != nullptr) {
        // Capture the mount point's original backing so umount can restore it.
        vfs::Node* existing = vfs::resolve(mount_path);
        if (existing == nullptr) {
            if (!vfs::create_directory(mount_path)) {
                log::printf("[fat32] cannot create mount point '%s'\n", mount_path);
                release_volume(v);
                return false;
            }
            existing = vfs::resolve(mount_path);
        }
        if (existing != nullptr && existing->type == vfs::NodeType::Directory) {
            v->prev_backed = existing->fs_backed;
            v->prev_volume = existing->fs_volume;
            v->prev_cluster = existing->fs_cluster;
            v->prev_dir_cluster = existing->fs_dir_cluster;
            v->prev_dir_index = existing->fs_dir_index;
        }

        vfs::Node* mount_point = vfs::attach_mount(mount_path, root);
        if (mount_point == nullptr) {
            log::printf("[fat32] cannot mount at '%s'\n", mount_path);
            release_volume(v);
            return false;
        }
        // Keep the globals in sync before store_volume() snapshots them:
        // store_volume() reads fat_root/mount_point from the globals.
        // vfs::attach_mount/create_directory may have bound another volume
        // (the mount point's parent), so reload this one first.
        bind(v);
        v->fat_root = mount_point;
        v->mount_point = mount_point;
        g_fat_root = mount_point;
        g_mount_point = mount_point;
        store_volume(v);
        log::printf("[fat32] mounted at %s: spc=%u clusters=%u root=%u\n",
                    mount_path,
                    static_cast<unsigned>(g_spc),
                    static_cast<unsigned>(g_total_clusters),
                    static_cast<unsigned>(g_root_cluster));
        return true;
    }

    v->fat_root = root;
    v->mount_point = nullptr;
    g_fat_root = root;
    g_mount_point = nullptr;
    store_volume(v);
    vfs::switch_root(root);
    vfs::set_root_backed(true);
    log::printf("[fat32] mounted: spc=%u clusters=%u root=%u\n",
                static_cast<unsigned>(g_spc),
                static_cast<unsigned>(g_total_clusters),
                static_cast<unsigned>(g_root_cluster));
    return true;
}

bool mount(usize block_index) {
    const block::BlockDevice* dev = block::at(block_index);
    if (dev == nullptr) {
        log::printf("[fat32] no block device %llu\n",
                    static_cast<unsigned long long>(block_index));
        return false;
    }

    alignas(8) u8 boot[SECTOR];
    if (!block::read_device(block_index, 0, 1, boot)) {
        log::printf("[fat32] failed to read sector 0\n");
        return false;
    }

    u64 volume_lba = 0;
    bool gpt = false;
    if (!find_volume(block_index, boot, &volume_lba, nullptr, &gpt)) {
        log::printf("[fat32] no FAT32 volume (GPT=%s: no basic-data "
                    "partition)\n", gpt ? "yes" : "no");
        return false;
    }
    return mount_volume_at(block_index, volume_lba, nullptr);
}

bool list_partitions(usize block_index, PartitionInfo* out, u32 max,
                     u32* count) {
    const block::BlockDevice* dev = block::at(block_index);
    if (dev == nullptr) {
        log::printf("[fat32] no block device %llu\n",
                    static_cast<unsigned long long>(block_index));
        return false;
    }

    alignas(8) u8 boot[SECTOR];
    if (!block::read_device(block_index, 0, 1, boot)) return false;
    if (boot[510] != 0x55 || boot[511] != 0xAA) return true; // no table

    u32 found = 0;
    auto add = [&](u64 start, u64 sectors, bool gpt, bool basic, bool esp,
                   u8 type) {
        if (start == 0 || sectors == 0 || found >= max) return;
        out[found].start_lba = start;
        out[found].sectors = sectors;
        out[found].gpt = gpt;
        out[found].basic_data = basic;
        out[found].esp = esp;
        out[found].mbr_type = type;
        ++found;
    };

    if (boot[446 + 4] == 0xEE) {
        // GPT: enumerate all entries with a non-zero type GUID.
        u64 entry_lba;
        u32 entry_count;
        u32 entry_size;
        if (!gpt_params(block_index, &entry_lba, &entry_count, &entry_size)) {
            return true;
        }
        for (u32 index = 0; index < entry_count && found < max; ++index) {
            const u64 lba = entry_lba + index / (SECTOR / entry_size);
            const usize offset = (index % (SECTOR / entry_size)) * entry_size;
            alignas(8) u8 entries[SECTOR];
            if (!block::read_device(block_index, lba, 1, entries)) return false;
            const u8* entry = entries + offset;
            if (memcmp(entry, GUID_BASIC_DATA, 16) != 0 &&
                memcmp(entry, GUID_ESP, 16) != 0) {
                continue;
            }
            u64 start;
            memcpy(&start, entry + 32, sizeof(start));
            u64 end;
            memcpy(&end, entry + 40, sizeof(end));
            if (start == 0 || end < start) continue;
            add(start, end - start + 1, true,
                memcmp(entry, GUID_BASIC_DATA, 16) == 0,
                memcmp(entry, GUID_ESP, 16) == 0, 0);
        }
        *count = found;
        return true;
    }

    // MBR: four entries with a non-zero type.
    for (usize i = 0; i < 4 && found < max; ++i) {
        const u8 type = boot[446 + i * 16 + 4];
        if (type == 0) continue;
        u32 lba;
        memcpy(&lba, boot + 446 + i * 16 + 8, sizeof(lba));
        u32 sectors;
        memcpy(&sectors, boot + 446 + i * 16 + 12, sizeof(sectors));
        add(lba, sectors, false, type == 0x0B || type == 0x0C, false, type);
    }
    *count = found;
    return true;
}

bool mount_partition(usize block_index, u32 part_index) {
    if (part_index == 0) return mount(block_index);

    const block::BlockDevice* dev = block::at(block_index);
    if (dev == nullptr) {
        log::printf("[fat32] no block device %llu\n",
                    static_cast<unsigned long long>(block_index));
        return false;
    }

    PartitionInfo parts[32];
    u32 count = 0;
    if (!list_partitions(block_index, parts, 32, &count)) {
        log::printf("[fat32] failed to read the partition table\n");
        return false;
    }
    if (count == 0) {
        log::printf("[fat32] disk is not partitioned (use: mount sda)\n");
        return false;
    }
    if (part_index > count) {
        log::printf("[fat32] no partition %u (disk has %u)\n",
                    static_cast<unsigned>(part_index),
                    static_cast<unsigned>(count));
        return false;
    }
    const PartitionInfo& p = parts[part_index - 1];
    log::printf("[fat32] mounting partition %u at LBA %llu (%llu sectors)\n",
                static_cast<unsigned>(part_index),
                static_cast<unsigned long long>(p.start_lba),
                static_cast<unsigned long long>(p.sectors));
    return mount_volume_at(block_index, p.start_lba, nullptr);
}

bool mount_at(usize block_index, const char* mount_path) {
    if (mount_path == nullptr || *mount_path == '\0') {
        return mount(block_index);
    }
    const block::BlockDevice* dev = block::at(block_index);
    if (dev == nullptr) {
        log::printf("[fat32] no block device %llu\n",
                    static_cast<unsigned long long>(block_index));
        return false;
    }

    alignas(8) u8 boot[SECTOR];
    if (!block::read_device(block_index, 0, 1, boot)) return false;
    u64 volume_lba = 0;
    if (!find_volume(block_index, boot, &volume_lba, nullptr, nullptr)) {
        log::printf("[fat32] no FAT32 volume for %s\n", mount_path);
        return false;
    }
    return mount_volume_at(block_index, volume_lba, mount_path);
}

bool mount_partition_at(usize block_index, u32 part_index,
                        const char* mount_path) {
    if (mount_path == nullptr || *mount_path == '\0') {
        return mount_partition(block_index, part_index);
    }
    if (part_index == 0) return mount_at(block_index, mount_path);

    const block::BlockDevice* dev = block::at(block_index);
    if (dev == nullptr) {
        log::printf("[fat32] no block device %llu\n",
                    static_cast<unsigned long long>(block_index));
        return false;
    }

    PartitionInfo parts[32];
    u32 count = 0;
    if (!list_partitions(block_index, parts, 32, &count) || count == 0) {
        log::printf("[fat32] disk is not partitioned\n");
        return false;
    }
    if (part_index > count) {
        log::printf("[fat32] no partition %u (disk has %u)\n",
                    static_cast<unsigned>(part_index),
                    static_cast<unsigned>(count));
        return false;
    }

    const PartitionInfo& p = parts[part_index - 1];
    log::printf("[fat32] mounting partition %u at LBA %llu (%llu sectors)\n",
                static_cast<unsigned>(part_index),
                static_cast<unsigned long long>(p.start_lba),
                static_cast<unsigned long long>(p.sectors));
    return mount_volume_at(block_index, p.start_lba, mount_path);
}

bool format_volume_at(usize block_index, u64 volume_lba, u64 volume_sectors) {
    const block::BlockDevice* dev = block::at(block_index);
    if (dev == nullptr) {
        log::printf("[fat32] no block device %llu\n",
                    static_cast<unsigned long long>(block_index));
        return false;
    }
    // If this exact volume is mounted, drop it before overwriting it.
    Volume* existing = find_volume_for_disk(volume_lba, block_index);
    if (existing != nullptr) unmount_volume(existing);

    log::printf("[fat32] mkfs: formatting volume at LBA %llu "
                "(%llu sectors)\n",
                static_cast<unsigned long long>(volume_lba),
                static_cast<unsigned long long>(volume_sectors));

    // Cluster size by volume size (keeps the FAT compact and cluster counts
    // within FAT32 limits).
    u32 spc;
    if (volume_sectors > 4'000'000u) spc = 8;        // > 2 GiB
    else if (volume_sectors > 500'000u) spc = 4;     // > 250 MiB
    else spc = 1;
    const u32 reserved = 32;
    const u32 nfats = 2;

    // FAT size: solve iteratively (fat size depends on cluster count).
    u32 fatsz = 1;
    for (u32 i = 0; i < 8; ++i) {
        const u64 usable = volume_sectors > reserved + 2 * fatsz
                               ? volume_sectors - reserved - 2 * fatsz
                               : 0;
        const u64 clusters = usable / spc;
        if (clusters < 2048) {
            log::printf("[fat32] mkfs: volume too small (%llu sectors, "
                        "spc=%u)\n",
                        static_cast<unsigned long long>(volume_sectors),
                        static_cast<unsigned>(spc));
            return false;
        }
        const u32 new_fatsz = static_cast<u32>((clusters * 4 + SECTOR - 1) / SECTOR);
        if (new_fatsz == fatsz) break;
        fatsz = new_fatsz;
    }

    const u32 total32 = static_cast<u32>(volume_sectors);
    if (total32 != volume_sectors) {
        log::printf("[fat32] mkfs: volume larger than 2 TiB not supported\n");
        return false;
    }

    // Final cluster count with the settled FAT size.
    const u64 final_clusters =
        volume_sectors > reserved + 2 * fatsz
            ? (volume_sectors - reserved - 2 * fatsz) / spc
            : 0;
    if (final_clusters < 65525) {
        // Non-standard FAT32 (Windows insists on >= 65525 clusters) but
        // mountable by us, Linux and mtools; warn instead of refusing.
        log::printf("[fat32] mkfs: warning: %llu clusters (< 65525), "
                    "non-standard FAT32\n",
                    static_cast<unsigned long long>(final_clusters));
    }

    alignas(8) static u8 sector[SECTOR];
    const u64 total_writes = static_cast<u64>(reserved) +
                             static_cast<u64>(nfats) * fatsz + spc;
    diskops::Guard diskop("mkfs", total_writes);
    u64 written = 0;
    u32 last_percent = 0;
    bool pending_announced = false;
    auto progress = [&]() {
        diskops::progress(written, total_writes);
        // Progress line every 1% (max 100 lines) so slow 1 TiB disks do not
        // look hung. The '\r' comes FIRST: clear the row, then draw — the
        // text stays visible on the framebuffer until the next update.
        const u32 percent = static_cast<u32>(written * 100 / total_writes);
        const bool pending = diskops::shutdown_requested();
        const bool announce_pending = pending && !pending_announced;
        if (percent > last_percent || announce_pending) {
            last_percent = percent;
            if (pending) {
                pending_announced = true;
                log::printf("\r[fat32] mkfs: %u%% (%llu/%llu sectors, %llu left) - %s pending...   ",
                            percent,
                            static_cast<unsigned long long>(written),
                            static_cast<unsigned long long>(total_writes),
                            static_cast<unsigned long long>(total_writes -
                                                            written),
                            diskops::shutdown_is_reboot() ? "reboot" : "shutdown");
            } else {
                log::printf("\r[fat32] mkfs: %u%% (%llu/%llu sectors, %llu left)                    ",
                            percent,
                            static_cast<unsigned long long>(written),
                            static_cast<unsigned long long>(total_writes),
                            static_cast<unsigned long long>(total_writes -
                                                            written));
            }
            console::flush();
        }
    };
    auto write_zeroed = [&](u64 lba, u32 count) {
        memset(sector, 0, SECTOR);
        for (u32 i = 0; i < count; ++i) {
            if (!block::write_device(block_index, volume_lba + lba + i, 1, sector)) return false;
            ++written;
            progress();
        }
        return true;
    };

    // Zero the whole reserved area (incl. FSInfo and backup boot slots)
    // BEFORE writing anything there.
    if (!write_zeroed(0, reserved)) return false;

    // Boot sector: BPB.
    memset(sector, 0, SECTOR);
    sector[0] = 0xEB; sector[1] = 0x58; sector[2] = 0x90;
    memcpy(sector + 3, "WNKAOS", 6); // OEM name
    u16 bps = SECTOR;
    memcpy(sector + 11, &bps, 2);
    sector[13] = static_cast<u8>(spc);
    memcpy(sector + 14, &reserved, 2);
    sector[16] = static_cast<u8>(nfats);
    // root entries (17..18) = 0, totsec16 (19..20) = 0.
    sector[21] = 0xF8; // media descriptor
    // sectors per track / heads: standard CHS geometry other FAT tools expect.
    const u16 spt = 63;
    const u16 heads = 16;
    memcpy(sector + 24, &spt, 2);
    memcpy(sector + 26, &heads, 2);
    // hidden sectors (28..31) = 0.
    memcpy(sector + 32, &total32, 4);
    memcpy(sector + 36, &fatsz, 4);
    // FSInfo sector 1, backup boot sector 6.
    sector[48] = 1;
    sector[50] = 6;
    // Root directory cluster.
    const u32 root_cluster = 2;
    memcpy(sector + 44, &root_cluster, 4);
    const u32 volume_id = 0x574E4B41; // "WNKA"
    memcpy(sector + 67, &volume_id, 4);
    sector[66] = 0x29; // extended boot signature
    // Windows and dosfsck expect a valid 11-byte label field.  "NO NAME" is
    // the standard placeholder when the volume is unnamed; leaving the field
    // empty makes some FAT drivers treat the boot sector as invalid.
    memcpy(sector + 71, "NO NAME    ", 11);
    memcpy(sector + 82, "FAT32   ", 8);   // fs type string
    sector[510] = 0x55;
    sector[511] = 0xAA;
    if (!block::write_device(block_index, volume_lba, 1, sector)) return false;

    // FSInfo sector (structure expected by other FAT implementations).
    memset(sector, 0, SECTOR);
    sector[0] = 0x52; sector[1] = 0x52; sector[2] = 0x61; sector[3] = 0x41; // "RRaA"
    const u32 fsinfo_sig = 0x61417272; // "rrAa"
    memcpy(sector + 484, &fsinfo_sig, 4);
    const u32 tail_sig = 0xAA550000;
    const u32 total_clusters =
        (total32 > reserved + 2 * fatsz ? (total32 - reserved - 2 * fatsz) / spc
                                        : 0);
    const u32 free32 = 0xFFFFFFFF; // unknown; tools recompute on fsck
    memcpy(sector + 488, &free32, 4);
    const u32 next_free = 3;
    memcpy(sector + 492, &next_free, 4);
    memcpy(sector + 508, &tail_sig, 4);
    if (!block::write_device(block_index, volume_lba + 1, 1, sector)) return false;

    // Backup boot sector.
    if (!block::read_device(block_index, volume_lba, 1, sector)) return false;
    if (!block::write_device(block_index, volume_lba + 6, 1, sector)) return false;

    for (u32 f = 0; f < nfats; ++f) {
        if (!write_zeroed(reserved + f * fatsz, fatsz)) return false;
        // Entries 0 and 1: media descriptor + EOC; entry 2 (root dir) = EOC.
        memset(sector, 0, SECTOR);
        const u32 e0 = 0x0FFFFFF8;
        const u32 e1 = 0x0FFFFFFF;
        memcpy(sector, &e0, 4);
        memcpy(sector + 4, &e1, 4);
        memcpy(sector + 8, &e1, 4);
        if (!block::write_device(block_index, volume_lba + reserved + f * fatsz, 1, sector)) {
            return false;
        }
    }

    // Root directory: zeroed cluster with the volume label entry.
    const u64 data_lba = reserved + static_cast<u64>(fatsz) * nfats;
    memset(sector, 0, SECTOR);
    memcpy(sector, "WNKA     ", 11); // volume label (attr 0x08)
    sector[11] = 0x08;
    sector[22] = 0x00;
    if (!write_zeroed(data_lba, spc)) return false;
    if (!block::write_device(block_index, volume_lba + data_lba, 1, sector)) return false;

    log::printf("\r[fat32] mkfs done: %u spc, %u FAT sectors, %u clusters\n\n",
                static_cast<unsigned>(spc), static_cast<unsigned>(fatsz),
                static_cast<unsigned>(total_clusters));
    return mount_volume_at(block_index, volume_lba);
}

bool format(usize block_index) {
    const block::BlockDevice* dev = block::at(block_index);
    if (dev == nullptr) {
        log::printf("[fat32] no block device %llu\n",
                    static_cast<unsigned long long>(block_index));
        return false;
    }

    alignas(8) u8 boot[SECTOR];
    if (!block::read_device(block_index, 0, 1, boot)) {
        log::printf("[fat32] mkfs: failed to read sector 0\n");
        return false;
    }

    // Format target: the first data partition when one exists, otherwise
    // the whole disk (this wipes the partition table).
    u64 volume_lba = 0;
    u64 volume_sectors = dev->sector_count;
    if (find_volume(block_index, boot, &volume_lba, &volume_sectors, nullptr)) {
        return format_volume_at(block_index, volume_lba, volume_sectors);
    }
    return format_volume_at(block_index, 0, dev->sector_count);
}

bool format_partition(usize block_index, u32 part_index) {
    if (part_index == 0) return format(block_index);

    const block::BlockDevice* dev = block::at(block_index);
    if (dev == nullptr) {
        log::printf("[fat32] no block device %llu\n",
                    static_cast<unsigned long long>(block_index));
        return false;
    }

    PartitionInfo parts[32];
    u32 count = 0;
    if (!list_partitions(block_index, parts, 32, &count) || count == 0) {
        log::printf("[fat32] disk is not partitioned\n");
        return false;
    }
    if (part_index > count) {
        log::printf("[fat32] no partition %u (disk has %u)\n",
                    static_cast<unsigned>(part_index),
                    static_cast<unsigned>(count));
        return false;
    }
    const PartitionInfo& p = parts[part_index - 1];
    return format_volume_at(block_index, p.start_lba, p.sectors);
}

// CRC32 (reflected, poly 0xEDB88320) as used by GPT headers.
u32 crc32(const u8* data, usize size) {
    u32 crc = 0xFFFFFFFFu;
    for (usize i = 0; i < size; ++i) {
        crc ^= data[i];
        for (u32 b = 0; b < 8; ++b) {
            crc = (crc >> 1) ^ (0xEDB88320u & (~((crc & 1) - 1)));
        }
    }
    return ~crc;
}

namespace {

struct GptPartition {
    u64 start;
    u64 end;
    const u8* type_guid;
    const char* name;
};

// Writes a protective MBR, a 128-entry GPT array and both GPT headers.
// The entry array is always 16 KiB so external tools see a standard table.
bool write_gpt_layout(usize block_index, u64 total,
                      const GptPartition* parts, u32 count) {
    if (count == 0 || count > 128) return false;
    const u64 first_usable = 34;
    const u64 last_usable = total > 34 ? total - 34 : 0;
    if (last_usable <= first_usable) {
        log::printf("[fat32] mkfs: disk is too small for GPT\n");
        return false;
    }
    for (u32 i = 0; i < count; ++i) {
        if (parts[i].start < first_usable || parts[i].end < parts[i].start ||
            parts[i].end > last_usable) {
            log::printf("[fat32] mkfs: partition %u is outside the usable "
                        "range\n", static_cast<unsigned>(i + 1));
            return false;
        }
    }

    alignas(8) static u8 sector[SECTOR];
    auto write_at = [&](u64 lba) {
        return block::write_device(block_index, lba, 1, sector);
    };

    memset(sector, 0, SECTOR);
    // Protective MBR: a single 0xEE entry covering the whole disk.  The boot
    // indicator must stay zero (setting it to 0xEE made some firmware reject
    // the disk) and the size is the disk length minus the backup GPT sector,
    // clamped to the 32-bit field for >2 TiB disks.
    sector[446] = 0x00;
    sector[450] = 0xEE;
    sector[454] = 1;
    const u32 pmbr_sectors = total > 0xFFFFFFFFULL
                                 ? 0xFFFFFFFFu
                                 : static_cast<u32>(total - 1);
    memcpy(sector + 446 + 12, &pmbr_sectors, 4);
    sector[510] = 0x55;
    sector[511] = 0xAA;
    if (!write_at(0)) return false;

    // Partition entry array: 16 KiB (128 entries x 128 bytes) at LBA 2..33.
    alignas(8) static u8 entry_buf[128 * 128];
    memset(entry_buf, 0, sizeof(entry_buf));
    for (u32 i = 0; i < count; ++i) {
        u8* entry = entry_buf + i * 128;
        memcpy(entry, parts[i].type_guid, 16);
        for (usize g = 0; g < 16; ++g) {
            entry[16 + g] = static_cast<u8>(
                (parts[i].start * 31 + g * 7) ^ (i + 1));
        }
        memcpy(entry + 32, &parts[i].start, 8);
        memcpy(entry + 40, &parts[i].end, 8);
        if (parts[i].name != nullptr) {
            for (usize n = 0; n < 35 && parts[i].name[n] != '\0'; ++n) {
                entry[72 + n * 2] =
                    static_cast<u8>(parts[i].name[n]);
            }
        }
    }
    const u32 entries_crc = crc32(entry_buf, sizeof(entry_buf));
    for (u64 lba = 0; lba < 32; ++lba) {
        memcpy(sector, entry_buf + lba * SECTOR, SECTOR);
        if (!write_at(2 + lba)) return false;
    }

    // Primary GPT header at LBA 1.  Revision 1.0 is encoded as 0x00010000;
    // 0x100 (0.1) made UEFI firmware reject the table and fall back to PXE.
    memset(sector, 0, SECTOR);
    memcpy(sector, "EFI PART", 8);
    const u32 revision = 0x00010000;
    memcpy(sector + 8, &revision, 4);
    const u32 header_size = 92;
    memcpy(sector + 12, &header_size, 4);
    const u64 header_lba = 1;
    memcpy(sector + 24, &header_lba, 8);
    const u64 backup_lba = total - 1;
    memcpy(sector + 32, &backup_lba, 8);
    memcpy(sector + 40, &first_usable, 8);
    memcpy(sector + 48, &last_usable, 8);
    for (usize g = 0; g < 16; ++g) sector[56 + g] = static_cast<u8>(0xA0 + g);
    const u64 entries_lba = 2;
    memcpy(sector + 72, &entries_lba, 8);
    const u32 entries32 = 128;
    memcpy(sector + 80, &entries32, 4);
    const u32 entry_size32 = 128;
    memcpy(sector + 84, &entry_size32, 4);
    memcpy(sector + 88, &entries_crc, 4);
    const u32 header_crc = crc32(sector, 92);
    memcpy(sector + 16, &header_crc, 4);
    sector[510] = 0x55;
    sector[511] = 0xAA;
    if (!write_at(1)) return false;

    // Backup entry array and header at the end of the disk.
    if (total > 35) {
        const u32 crc2 = crc32(entry_buf, sizeof(entry_buf));
        for (u64 lba = 0; lba < 32; ++lba) {
            memcpy(sector, entry_buf + lba * SECTOR, SECTOR);
            if (!write_at(total - 33 + lba)) return false;
        }
        memset(sector, 0, SECTOR);
        memcpy(sector, "EFI PART", 8);
        memcpy(sector + 8, &revision, 4);
        memcpy(sector + 12, &header_size, 4);
        const u64 backup_self = total - 1;
        memcpy(sector + 24, &backup_self, 8);
        const u64 primary_lba = 1;
        memcpy(sector + 32, &primary_lba, 8);
        memcpy(sector + 40, &first_usable, 8);
        memcpy(sector + 48, &last_usable, 8);
        for (usize g = 0; g < 16; ++g) sector[56 + g] = static_cast<u8>(0xA0 + g);
        const u64 backup_entries = total - 33;
        memcpy(sector + 72, &backup_entries, 8);
        memcpy(sector + 80, &entries32, 4);
        memcpy(sector + 84, &entry_size32, 4);
        memcpy(sector + 88, &crc2, 4);
        const u32 crc3 = crc32(sector, 92);
        memcpy(sector + 16, &crc3, 4);
        sector[510] = 0x55;
        sector[511] = 0xAA;
        if (!write_at(total - 1)) return false;
    }
    return true;
}

} // namespace

bool create_partitions(usize block_index, u32 count, bool create_layout) {
    diskops::Guard diskop("partition", count);
    const block::BlockDevice* dev = block::at(block_index);
    if (dev == nullptr) {
        log::printf("[fat32] no block device %llu\n",
                    static_cast<unsigned long long>(block_index));
        return false;
    }
    if (count == 0 || count > 16) {
        log::printf("[fat32] mkfs: partition count must be 1..16\n");
        return false;
    }
    // A new partition table invalidates every mounted volume on the disk.
    unmount();

    const u64 total = dev->sector_count;
    const u64 first_usable = 34;
    const u64 last_usable = total > 34 ? total - 34 : 0;
    const u64 usable = last_usable >= first_usable ? last_usable - first_usable + 1 : 0;
    const u64 part_size = usable / count;
    if (part_size == 0) {
        log::printf("[fat32] mkfs: disk too small for %u partitions\n",
                    static_cast<unsigned>(count));
        return false;
    }

    GptPartition parts[16];
    char names[16][3];
    for (u32 i = 0; i < count; ++i) {
        const u64 start = first_usable + i * part_size;
        const u64 end = (i == count - 1) ? last_usable : start + part_size - 1;
        names[i][0] = 'p';
        names[i][1] = static_cast<char>('1' + i);
        names[i][2] = '\0';
        parts[i] = {start, end, GUID_BASIC_DATA, names[i]};
    }
    if (!write_gpt_layout(block_index, total, parts, count)) return false;

    log::printf("[fat32] mkfs: GPT created with %u partitions (%llu sectors "
                "each)\n",
                static_cast<unsigned>(count),
                static_cast<unsigned long long>(part_size));

    // Format every partition, not just the first one.  Formatting from the
    // last partition down leaves partition 1 mounted at the end.
    for (u32 n = count; n >= 1; --n) {
        const u32 i = n - 1;
        if (!format_volume_at(block_index, parts[i].start,
                              parts[i].end - parts[i].start + 1)) {
            return false;
        }
        // format_volume_at mounts the fresh volume, so the standard tree is
        // written onto this partition before moving on to the next one.
        if (create_layout) vfs::create_standard_layout();
    }
    return true;
}

bool create_esp_layout(usize block_index, u64 esp_sectors,
                       bool create_layout, u32 data_partitions) {
    const block::BlockDevice* dev = block::at(block_index);
    if (dev == nullptr) {
        log::printf("[fat32] no block device %llu\n",
                    static_cast<unsigned long long>(block_index));
        return false;
    }
    if (esp_sectors == 0) {
        esp_sectors = (128ull * 1024 * 1024) / SECTOR;
    }
    if (esp_sectors < (16ull * 1024 * 1024) / SECTOR) {
        log::printf("[fat32] install: ESP must be at least 16 MiB\n");
        return false;
    }

    unmount();
    const u64 total = dev->sector_count;
    // Start partitions on a 1 MiB boundary like parted/sgdisk.  The ESP is
    // technically valid from LBA 34, but firmware is more forgiving of the
    // conventional layout (and it keeps the data partition aligned too).
    const u64 first_usable = 2048;
    const u64 last_usable = total > 34 ? total - 34 : 0;
    if (last_usable <= first_usable ||
        first_usable + esp_sectors > last_usable) {
        log::printf("[fat32] install: disk is too small for a %llu MiB ESP\n",
                    static_cast<unsigned long long>(
                        esp_sectors * SECTOR / (1024 * 1024)));
        return false;
    }

    constexpr u32 MAX_DATA_PARTITIONS = 8;
    if (data_partitions == 0) data_partitions = 1;
    if (data_partitions > MAX_DATA_PARTITIONS) {
        log::printf("[fat32] install: at most %u data partitions\n",
                    static_cast<unsigned>(MAX_DATA_PARTITIONS));
        return false;
    }
    static const char* const data_names[MAX_DATA_PARTITIONS] = {
        "DATA", "DATA2", "DATA3", "DATA4",
        "DATA5", "DATA6", "DATA7", "DATA8",
    };

    GptPartition parts[1 + MAX_DATA_PARTITIONS];
    parts[0] = {first_usable, first_usable + esp_sectors - 1,
                GUID_ESP, "ESP"};

    u64 cursor = first_usable + esp_sectors;
    for (u32 i = 0; i < data_partitions; ++i) {
        const u64 remaining = last_usable - cursor + 1;
        const u32 left = data_partitions - i;
        const u64 share = remaining / left;
        if (share < (16ull * 1024 * 1024) / SECTOR) {
            log::printf("[fat32] install: not enough room for %u data "
                        "partitions\n",
                        static_cast<unsigned>(data_partitions));
            return false;
        }
        const u64 end = (i + 1 == data_partitions) ? last_usable
                                                   : cursor + share - 1;
        parts[1 + i] = {cursor, end, GUID_BASIC_DATA, data_names[i]};
        cursor = end + 1;
    }

    if (!write_gpt_layout(block_index, total, parts,
                          1 + data_partitions)) {
        return false;
    }

    for (u32 i = 0; i < data_partitions; ++i) {
        const GptPartition& data = parts[1 + i];
        log::printf("[fat32] install: GPT created (ESP %llu MiB, %s %llu MiB)\n",
                    static_cast<unsigned long long>(
                        esp_sectors * SECTOR / (1024 * 1024)),
                    data.name,
                    static_cast<unsigned long long>(
                        (data.end - data.start + 1) * SECTOR / (1024 * 1024)));
    }

    // Format data first, then ESP, so the ESP is the mounted root afterwards.
    for (u32 i = 0; i < data_partitions; ++i) {
        const GptPartition& data = parts[1 + i];
        if (!format_volume_at(block_index, data.start,
                              data.end - data.start + 1)) {
            return false;
        }
    }
    if (!format_volume_at(block_index, parts[0].start,
                          parts[0].end - parts[0].start + 1)) {
        return false;
    }
    if (create_layout) vfs::create_standard_layout();
    return true;
}

} // namespace fat32
