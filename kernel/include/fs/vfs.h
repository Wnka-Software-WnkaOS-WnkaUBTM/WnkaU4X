/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/error.h"
#include "core/types.h"

namespace vfs {

struct Node;

constexpr usize NAME_CAPACITY = 256;
enum class NodeType : u8 {
    File,
    Directory,
};

// Dynamic (proc-style) files produce their contents on demand.  The callback
// writes at most `capacity` bytes and returns the number of bytes written.
using DynamicGenerator = usize (*)(u8* buffer, usize capacity);

// Character-device-like files.  Callbacks return bytes transferred (>= 0) or
// a negative Linux errno.  The syscall layer validates user buffers first.
struct DeviceOps {
    i64 (*read)(Node* node, u8* buffer, usize length);
    i64 (*write)(Node* node, const u8* buffer, usize length);
    i64 (*ioctl)(Node* node, u64 request, u64 arg);
};

struct Node {
    char name[NAME_CAPACITY];
    NodeType type;
    usize size;
    usize capacity;
    const u8* data;
    u8* storage;
    Node* parent;
    Node* first_child;
    Node* next_sibling;
    // Backing filesystem fields (used when the node lives on FAT32).
    bool fs_backed;
    void* fs_volume;      // owning fat32::Volume (opaque to the VFS)
    u32 fs_cluster;       // first data cluster of the file
    u32 fs_dir_cluster;   // cluster of the directory holding the entry
    u32 fs_dir_index;     // index of the entry within that directory
    // Non-null only for read-only files whose contents are generated each time
    // they are opened or read (for example /proc/version and /proc/uptime).
    DynamicGenerator generate;
    // Non-null for character-device-like files (/dev/null, /dev/tty, ...).
    const DeviceOps* device;
    // POSIX metadata.  `mode` includes the S_IF* type bits; timestamps are
    // whole seconds since 1970-01-01 (0 until touched).
    u32 mode;
    u64 atime, mtime, ctime;
};

void init();

// Creates the standard directory skeleton in the active root:
//   /bin/{user,root,sys}  /sys/{dev,lib,drivers}  /log/{user,sys}  /mnt
void create_standard_layout();

// Initial contents from the initrd.  Files are copy-on-write.
bool add_file(const char* path, usize size, const u8* data);

// Registers a read-only dynamically generated file.  The definition survives
// root switches and is recreated in every active root.  Open/stat/read refresh
// the stored contents through the generator.
bool add_dynamic_file(const char* path, DynamicGenerator generate);
bool is_dynamic(const Node* node);
bool refresh_node(Node* node);

// Registers a character-device-like file.  The definition survives root
// switches just like a dynamic proc file.
bool add_device(const char* path, const DeviceOps& ops);
bool is_device(const Node* node);
bool is_special(const Node* node);
i64 device_read(Node* node, u8* buffer, usize length);
i64 device_write(Node* node, const u8* buffer, usize length);
i64 device_ioctl(Node* node, u64 request, u64 arg);

// Allocates a detached directory node usable as a mountable root.
Node* new_root();

// Builds children under an arbitrary parent (used by filesystem mounts).
Node* new_child_directory(Node* parent, const char* name);
Node* new_child_file(Node* parent, const char* name, usize size, const u8* data);

// Switches the active root (and cwd) to `new_root` and creates the
// /sys/dev/rd0 and /sys/dev/sda0 link files inside it.  The previous root
// tree stays intact so switching back is possible.
void switch_root(Node* new_root);

// Marks the active root as backed by a real filesystem (FAT32): files
// created through the VFS are mirrored to the backing device.
void set_root_backed(bool backed);

// Attaches the children of `tree` (a filesystem root built by fat32) to the
// directory at `path`, creating it when needed.  The mount point becomes the
// root of the mounted subtree; the rest of the VFS is untouched.  Returns the
// mount-point node, or nullptr when the target exists but is not an empty
// directory.
Node* attach_mount(const char* path, Node* tree);

// Detaches a mount point.  Its children are dropped from the VFS without
// deleting anything from the backing device.  The mount point itself stays
// as a normal empty directory.
bool detach_mount(Node* mount_point);

// Frees a detached tree (its children and the root node) without touching the
// backing device.  Used when a mounted filesystem root is replaced.
void discard_tree(Node* root);

// Returns the initrd-backed root created by init().
Node* default_root();

// RamFS operations.  Missing parent directories are created automatically.
bool create_file(const char* path);
bool create_directory(const char* path);
bool write_file(const char* path, const char* data, usize length, bool append);
// Creates a file whose bytes live outside the heap (for example inside the
// bootloader-provided installer payload) and mirrors it to the backing FAT32
// volume.  sync_file walks the source pointer cluster by cluster, so a 22 MiB
// initrd does not need 22 MiB of heap.
bool write_file_external(const char* path, const u8* data, usize length);
bool remove_file(const char* path);
bool remove_directory(const char* path);

// Node-based I/O used by the syscall layer (open file descriptors).  Writes
// at an arbitrary offset, zero-filling the gap, and mirrors the result to the
// backing FAT32 volume when the node is disk-backed.  truncate_node shrinks or
// grows a file to `length` bytes.
bool write_node(Node* node, usize offset, const char* data, usize length);
bool truncate_node(Node* node, usize length);
// Metadata mutation.  Both reject dynamic/dev nodes: those are read-only ABI
// shims, not filesystem objects.
bool chmod_node(Node* node, u32 mode);
bool set_times(Node* node, u64 atime, u64 mtime);

// Reads the current working directory and serialises any node's absolute path
// into `buffer` (NUL-terminated).  Returns false when the buffer is too small.
Node* current_directory();
bool build_path(const Node* node, char* buffer, usize capacity);

// Removes children before their parent.  The root itself is never removed.
bool remove_tree(const char* path);

// Removes every child of a directory and keeps the directory itself.
bool clear_directory(const char* path);

// Resolves absolute and relative paths, including "." and "..".
Node* resolve(const char* path);

// Empty path changes to the root directory.
bool change_directory(const char* path);

void list(const char* path);
void print_info(const Node* node);
void print_path(const Node* node);
void print_cwd();

// Error code of the most recent failing VFS operation (see core/error.h).
// Successful operations do not clear it; call clear_error() before a group
// of operations if the exact failure point matters.
u32 last_error();
void clear_error();

} // namespace vfs
