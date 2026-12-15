/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"
#include "fs/vfs.h"

namespace fat32 {

// Parses the FAT32 filesystem on the given block device (whole disk, an
// MBR partition, or a GPT basic-data partition) and builds a VFS tree with
// its contents. All files are loaded into memory; writes are mirrored back
// to the disk.
bool mount(usize block_index);

// Mounts partition `part_index` (1-based, as listed by list_partitions);
// 0 mounts the whole disk / auto-detected volume (same as mount()).
bool mount_partition(usize block_index, u32 part_index);

// Mounts at a VFS directory (Linux-style mount point) instead of switching
// the root.  The volume stays available below `mount_path`.
bool mount_at(usize block_index, const char* mount_path);
bool mount_partition_at(usize block_index, u32 part_index,
                        const char* mount_path);

// Formats a volume as FAT32 and mounts it: the whole disk when no
// partition is found, otherwise the first data partition. Wipes data.
bool format(usize block_index);

// Formats partition `part_index` (1-based; 0 = whole disk). Wipes data.
bool format_partition(usize block_index, u32 part_index);

// Creates a fresh GPT with `count` equal basic-data partitions on the
// disk, formats all of them and mounts the first one.  When `create_layout`
// is true the standard /bin /sys /log /mnt tree is created on every
// partition.  Wipes the whole disk.
bool create_partitions(usize block_index, u32 count,
                       bool create_layout = false);

// Installer layout: p1 is an EFI System Partition of `esp_sectors` sectors
// (0 selects 128 MiB); the remaining space is split evenly between
// `data_partitions` basic-data partitions (p2..pN, at least one).  All of
// them are formatted as FAT32.  p1 is left mounted as the VFS root, matching
// create_partitions().
bool create_esp_layout(usize block_index, u64 esp_sectors,
                       bool create_layout = false,
                       u32 data_partitions = 1);

bool mounted();

// Drops the mounted volume (the cached VFS tree stays in memory) and switches
// the active root back to the initrd ram-disk.
bool unmount();
bool unmount_at(const char* mount_path);

// One partition (or the whole disk) on a block device.
struct PartitionInfo {
    u64 start_lba;
    u64 sectors;
    bool gpt;        // found in the GPT (otherwise MBR)
    bool basic_data; // GPT basic-data GUID (mountable)
    bool esp;        // GPT EFI system partition GUID
    u8 mbr_type;     // MBR partition type byte (0 for GPT entries)
};

// Enumerates the partition table (MBR or GPT) on the device. Returns
// false only on I/O errors; *count is 0 when the disk is not
// partitioned.
bool list_partitions(usize block_index, PartitionInfo* out, u32 max,
                     u32* count);

// Volume geometry and usage: total/free clusters (free is counted by
// scanning the first FAT, a few hundred ms on large volumes).
struct VolumeStats {
    u32 total_clusters;
    u32 free_clusters;
    u32 bytes_per_cluster;
    u64 volume_lba;    // first sector of the volume on the disk
    u64 volume_sectors;
};
bool stats(VolumeStats* out);

// Usage of the volume mounted at `mount_path`.
bool stats_at(const char* mount_path, VolumeStats* out);

// Number of currently mounted volumes (root mount + directory mounts).
usize mount_count();

// Enumerates mounted volumes (0-based).  Fills the geometry (free cluster
// count left as 0), the mount path ("/" for a root mount) and whether it is
// the root mount.  Returns false when `index` is out of range.
bool mount_info(usize index, VolumeStats* out, char* path, usize path_capacity,
                bool* is_root);

// Builds a fresh root node with the FAT32 contents (used to remount).
vfs::Node* build_tree();

// Mirrors `node` (marked fs_backed) back to the disk: cluster chain,
// directory entry size/cluster.
bool sync_file(vfs::Node* node);

// Creates a directory entry for a new directory node (fs_cluster == 0).
bool create_directory(vfs::Node* node);

// Creates a directory entry for a new file node (fs_cluster == 0).
bool create_file(vfs::Node* node);

// Deletes the node's directory entry (including its LFN parts) and frees the
// cluster chain on the mounted volume.  Used by rm/cp/mv on FAT32 roots.
bool remove_node(vfs::Node* node);

// Flushes FAT32 metadata/buffers for mounted volumes. Safe pre-shutdown sync
// point (writes are mostly write-through today).
bool sync_all();

} // namespace fat32
