/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "core/startup.h"

#include "core/log.h"
#include "core/string.h"
#include "device/block.h"
#include "fs/fat32.h"
#include "fs/vfs.h"

namespace startup {
namespace {

bool is_live_media() {
    return vfs::resolve("/install_files/payload") != nullptr ||
           vfs::resolve("/install_files") != nullptr;
}

bool has_installed_marker_at(const char* mount_path) {
    char path[256];
    const usize base = strlen(mount_path);
    // FAT names are stored in upper case but the VFS lower-cases them while
    // building the directory tree.
    const char* suffix = "/installed";
    const usize suffix_len = strlen(suffix);
    if (base + suffix_len + 1 > sizeof(path)) return false;
    memcpy(path, mount_path, base);
    memcpy(path + base, suffix, suffix_len + 1);
    vfs::Node* node = vfs::resolve(path);
    return node != nullptr && node->type == vfs::NodeType::File;
}

} // namespace

bool adopt_installed_root() {
    if (is_live_media()) {
        log::printf("[startup] live install media detected; keeping ramdisk root\n");
        return false;
    }

    if (block::count() == 0) {
        log::printf("[startup] no block devices; keeping ramdisk root\n");
        return false;
    }

    if (!vfs::create_directory("/mnt")) {
        // may already exist
    }
    if (!vfs::create_directory("/mnt/system")) {
        // may already exist
    }

    for (usize disk = 0; disk < block::count(); ++disk) {
        fat32::PartitionInfo parts[8];
        u32 count = 0;
        if (!fat32::list_partitions(disk, parts, 8, &count) || count < 2) {
            continue;
        }
        // Installed layout: p1 ESP, p2 DATA.
        if (!parts[1].basic_data) continue;

        if (!fat32::mount_partition_at(disk, 2, "/mnt/system")) {
            continue;
        }

        const bool installed = has_installed_marker_at("/mnt/system");
        if (!installed) {
            fat32::unmount_at("/mnt/system");
            continue;
        }

        log::printf("[startup] found installed system on disk %llu partition 2\n",
                    static_cast<unsigned long long>(disk));

        // Detach temporary mount before switching root.
        fat32::unmount_at("/mnt/system");

        if (!fat32::mount_partition(disk, 2)) {
            log::printf("[startup] failed to mount disk %llu partition 2 as root\n",
                        static_cast<unsigned long long>(disk));
            return false;
        }

        log::printf("[startup] root switched to installed DATA partition (disk %llu p2)\n",
                    static_cast<unsigned long long>(disk));
        return true;
    }

    log::printf("[startup] no installed system found; keeping ramdisk root\n");
    return false;
}

} // namespace startup
