/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "fs/vfs.h"
#include "core/string.h"
#include "core/log.h"
#include "core/users.h"
#include "fs/fat32.h"
#include "mm/mm.h"

namespace vfs {

namespace {

constexpr usize MAX_NODES = 4096;
constexpr usize INITIAL_CAPACITY = 64;

Node g_nodes[MAX_NODES];
usize g_node_count = 0;
Node* g_free_list = nullptr;
Node* g_root = nullptr;
Node* g_cwd = nullptr;
Node* g_default_root = nullptr;
bool g_root_backed = false;
u32 g_last_error = error::OK;

bool fail(u32 code) {
    g_last_error = code;
    return false;
}

constexpr usize MAX_DYNAMIC_FILES = 8;
constexpr usize MAX_DEVICES = 10;
struct DynamicDefinition {
    char path[NAME_CAPACITY];
    DynamicGenerator generate;
};
struct DeviceDefinition {
    char path[NAME_CAPACITY];
    DeviceOps ops;
};

DynamicDefinition g_dynamic_files[MAX_DYNAMIC_FILES];
usize g_dynamic_count = 0;
DeviceDefinition g_devices[MAX_DEVICES];
usize g_device_count = 0;

bool register_dynamic(const char* path, DynamicGenerator generate) {
    for (usize i = 0; i < g_dynamic_count; ++i) {
        if (strcmp(g_dynamic_files[i].path, path) == 0) {
            g_dynamic_files[i].generate = generate;
            return true;
        }
    }
    if (g_dynamic_count >= MAX_DYNAMIC_FILES) return fail(error::NFILE);
    auto& entry = g_dynamic_files[g_dynamic_count++];
    strncpy(entry.path, path, NAME_CAPACITY - 1);
    entry.path[NAME_CAPACITY - 1] = '\0';
    entry.generate = generate;
    return true;
}

bool register_device(const char* path, const DeviceOps& ops) {
    for (usize i = 0; i < g_device_count; ++i) {
        if (strcmp(g_devices[i].path, path) == 0) {
            g_devices[i].ops = ops;
            return true;
        }
    }
    if (g_device_count >= MAX_DEVICES) return fail(error::NFILE);
    auto& entry = g_devices[g_device_count++];
    strncpy(entry.path, path, NAME_CAPACITY - 1);
    entry.path[NAME_CAPACITY - 1] = '\0';
    entry.ops = ops;
    return true;
}

bool contains_special(const Node* node) {
    if (node == nullptr) return false;
    if (is_special(node)) return true;
    for (const Node* child = node->first_child; child != nullptr;
         child = child->next_sibling) {
        if (contains_special(child)) return true;
    }
    return false;
}

// Type and default POSIX mode are set together so every path that creates a
// VFS node (initrd, FAT32 mount, dynamic/device shims and syscalls) reports a
// consistent st_mode through stat().
void set_type(Node* node, NodeType type) {
    node->type = type;
    node->mode = type == NodeType::Directory ? 040755u : 0100644u;
}

Node* alloc_node() {
    Node* node = g_free_list;
    if (node != nullptr) {
        g_free_list = node->next_sibling;
    } else {
        if (g_node_count >= MAX_NODES) {
            log::printf("Error: VFS node limit reached.\n");
            return nullptr;
        }
        node = &g_nodes[g_node_count++];
    }
    memset(node, 0, sizeof(*node));
    return node;
}

void release_node(Node* node) {
    if (node->storage != nullptr) heap::kfree(node->storage);
    memset(node, 0, sizeof(*node));
    node->next_sibling = g_free_list;
    g_free_list = node;
}

bool is_within(const Node* node, const Node* ancestor) {
    for (const Node* current = node; current != nullptr; current = current->parent) {
        if (current == ancestor) return true;
    }
    return false;
}

void destroy_children(Node* directory) {
    // Keep the current directory on a node that survives the deletion.
    if (g_cwd != directory && is_within(g_cwd, directory)) g_cwd = directory;

    Node* child = directory->first_child;
    while (child != nullptr) {
        Node* next = child->next_sibling;
        if (child->type == NodeType::Directory) destroy_children(child);
        // Mirror the deletion to the backing FAT32 volume (if any).  Children
        // are removed before their parent directory, so the directory entry
        // and the cluster chain are still valid at this point.
        if (child->fs_backed && !fat32::remove_node(child)) {
            log::printf("[vfs] warning: failed to delete '%s' from FAT32\n",
                        child->name);
        }
        child->parent = nullptr;
        child->next_sibling = nullptr;
        release_node(child);
        child = next;
    }
    directory->first_child = nullptr;
}

// Releases VFS nodes without touching the backing device.  Used when a
// filesystem is unmounted (the disk contents must stay intact).
void release_children_only(Node* directory) {
    Node* child = directory->first_child;
    while (child != nullptr) {
        Node* next = child->next_sibling;
        if (child->type == NodeType::Directory) release_children_only(child);
        child->parent = nullptr;
        child->next_sibling = nullptr;
        release_node(child);
        child = next;
    }
    directory->first_child = nullptr;
}

void set_name(Node* node, const char* source, usize length) {
    memcpy(node->name, source, length);
    node->name[length] = '\0';
}

Node* find_child(Node* directory, const char* name, usize length) {
    for (Node* node = directory->first_child; node != nullptr; node = node->next_sibling) {
        if (strlen(node->name) == length && strncmp(node->name, name, length) == 0) {
            return node;
        }
    }
    return nullptr;
}

void append_child(Node* parent, Node* child) {
    child->parent = parent;
    child->next_sibling = nullptr;
    if (parent->first_child == nullptr) {
        parent->first_child = child;
        return;
    }
    Node* last = parent->first_child;
    while (last->next_sibling != nullptr) last = last->next_sibling;
    last->next_sibling = child;
}

void detach_child(Node* node) {
    Node* parent = node->parent;
    if (parent == nullptr) return;
    if (parent->first_child == node) {
        parent->first_child = node->next_sibling;
        return;
    }
    for (Node* current = parent->first_child; current != nullptr; current = current->next_sibling) {
        if (current->next_sibling == node) {
            current->next_sibling = node->next_sibling;
            return;
        }
    }
}

// Splits `path` into the directory that contains the last component.  Missing
// intermediate directories are created.
bool resolve_parent(const char* path, Node*& parent, const char*& name, usize& length) {
    if (path == nullptr || g_root == nullptr) return false;

    Node* current = path[0] == '/' ? g_root : g_cwd;
    const char* p = path;
    while (*p == '/') ++p;
    if (*p == '\0') return false;

    for (;;) {
        const char* start = p;
        usize component = 0;
        while (p[component] != '\0' && p[component] != '/') ++component;
        if (component == 0 || component >= NAME_CAPACITY) return false;

        const char* next = p + component;
        while (*next == '/') ++next;

        if (*next == '\0') {
            if ((component == 1 && start[0] == '.') ||
                (component == 2 && start[0] == '.' && start[1] == '.')) {
                return false;
            }
            parent = current;
            name = start;
            length = component;
            return true;
        }

        Node* child = find_child(current, start, component);
        if (child == nullptr) {
            child = alloc_node();
            if (child == nullptr) return false;
            set_name(child, start, component);
            set_type(child, NodeType::Directory);
            // Inherit the backing state from the directory we are entering:
            // a path below a mounted FAT subtree must stay FAT-backed even
            // when the VFS root itself is a ram-disk.
            child->fs_backed = current->fs_backed;
            child->fs_volume = current->fs_volume;
            append_child(current, child);
        } else if (child->type != NodeType::Directory) {
            return false;
        }
        current = child;
        p = next;
    }
}

Node* make_node(const char* path, NodeType type) {
    Node* parent = nullptr;
    const char* name = nullptr;
    usize length = 0;
    if (!resolve_parent(path, parent, name, length)) {
        g_last_error = error::NOENT;
        return nullptr;
    }

    Node* existing = find_child(parent, name, length);
    if (existing != nullptr) {
        g_last_error = existing->type == type ? error::OK : error::EXIST;
        return existing->type == type ? existing : nullptr;
    }

    Node* node = alloc_node();
    if (node == nullptr) {
        g_last_error = error::NOMEM;
        return nullptr;
    }
    set_name(node, name, length);
    set_type(node, type);
    node->mode = type == NodeType::Directory ? 040755u : 0100644u;
    node->fs_backed = parent->fs_backed;
    node->fs_volume = parent->fs_volume;
    append_child(parent, node);
    return node;
}

// Allocates writable heap storage and copies the current contents into it.
bool ensure_storage(Node* node, usize required) {
    if (required == 0 && node->storage == nullptr) return true;
    if (node->storage != nullptr && node->capacity >= required) {
        node->data = node->storage;
        return true;
    }

    // A shrinking write still has to copy the old contents before truncating.
    const usize needed = required > node->size ? required : node->size;
    usize capacity = node->capacity >= INITIAL_CAPACITY ? node->capacity : INITIAL_CAPACITY;
    while (capacity < needed) {
        if (capacity > static_cast<usize>(-1) / 2) {
            capacity = needed;
            break;
        }
        capacity *= 2;
    }

    auto* storage = static_cast<u8*>(heap::kmalloc(capacity));
    if (storage == nullptr) {
        log::printf("Error: out of heap memory.\n");
        g_last_error = error::NOMEM;
        return false;
    }
    if (node->size != 0) memcpy(storage, node->data, node->size);

    if (node->storage != nullptr) heap::kfree(node->storage);
    node->storage = storage;
    node->capacity = capacity;
    node->data = storage;
    return true;
}

void print_entry(const Node* node) {
    if (node->type == NodeType::Directory) {
        log::printf("%-24s <dir>\n", node->name);
    } else {
        log::printf("%-24s %llu byte%s\n", node->name,
                    static_cast<unsigned long long>(node->size),
                    node->size == 1 ? "" : "s");
    }
}

} // namespace

void init() {
    memset(g_nodes, 0, sizeof(g_nodes));
    g_node_count = 0;
    g_free_list = nullptr;
    g_root = nullptr;
    g_cwd = nullptr;
    g_default_root = nullptr;

    Node* root = alloc_node();
    if (root == nullptr) return;
    root->name[0] = '/';
    root->name[1] = '\0';
    set_type(root, NodeType::Directory);
    g_root = root;
    g_cwd = root;
    g_default_root = root;
}

void create_standard_layout() {
    static const char* const dirs[] = {
        "/bin", "/bin/user", "/bin/root", "/bin/sys",
        "/sys", "/sys/dev",  "/sys/lib",  "/sys/drivers", "/sys/users",
        "/home",
        "/log", "/log/user", "/log/sys",  "/mnt",
    };
    for (const char* path : dirs) create_directory(path);
}

Node* new_root() {
    Node* root = alloc_node();
    if (root == nullptr) return nullptr;
    root->name[0] = '/';
    root->name[1] = '\0';
    set_type(root, NodeType::Directory);
    return root;
}

Node* default_root() { return g_default_root; }

Node* new_child_directory(Node* parent, const char* name) {
    if (parent == nullptr || parent->type != NodeType::Directory ||
        name == nullptr || strlen(name) >= NAME_CAPACITY) {
        return nullptr;
    }
    Node* node = alloc_node();
    if (node == nullptr) return nullptr;
    strncpy(node->name, name, NAME_CAPACITY - 1);
    node->name[NAME_CAPACITY - 1] = '\0';
    set_type(node, NodeType::Directory);
    append_child(parent, node);
    return node;
}

Node* new_child_file(Node* parent, const char* name, usize size, const u8* data) {
    Node* node = new_child_directory(parent, name);
    if (node == nullptr) return nullptr;
    set_type(node, NodeType::File);
    node->size = size;
    node->data = data;
    return node;
}

namespace {

// Creates /sys/dev/rd0 and /sys/dev/sda0 in the active root if missing.
// The small text contents act as stable references to the devices across
// root switches.
void ensure_device_links() {
    create_directory("/sys");
    create_directory("/sys/dev");
    if (resolve("/sys/dev/rd0") == nullptr) {
        write_file("/sys/dev/rd0", "ram-disk (initrd)\n", 17, false);
    }
    if (resolve("/sys/dev/sda0") == nullptr) {
        write_file("/sys/dev/sda0", "ahci sata disk\n", 15, false);
    }
}

// Marks every node in a tree with the backing-filesystem flag.  Dynamic and
// device nodes are never mirrored to disk, even under a mounted root.
void mark_tree_backed(Node* node, bool backed) {
    if (node == nullptr) return;
    node->fs_backed = !is_special(node) && backed;
    for (Node* child = node->first_child; child != nullptr;
         child = child->next_sibling) {
        mark_tree_backed(child, backed);
    }
}

// Creates or refreshes one registered dynamic file in the active root.  An
// existing non-dynamic node with the same name is never overwritten.
bool instantiate_dynamic(const char* path, DynamicGenerator generate) {
    Node* node = resolve(path);
    if (node != nullptr) {
        if (node->type != NodeType::File || node->generate != generate) {
            return fail(error::EXIST);
        }
        return refresh_node(node);
    }

    node = make_node(path, NodeType::File);
    if (node == nullptr) return false;
    node->generate = generate;
    node->data = nullptr;
    node->storage = nullptr;
    node->capacity = 0;
    node->size = 0;
    node->fs_backed = false;
    node->fs_volume = nullptr;
    node->fs_cluster = 0;
    node->fs_dir_cluster = 0;
    node->fs_dir_index = 0;
    return refresh_node(node);
}

// Creates one registered device node in the active root.  Existing files are
// never replaced by a device, which keeps initrd-provided paths authoritative.
bool instantiate_device(const char* path) {
    const DeviceOps* stored = nullptr;
    for (usize i = 0; i < g_device_count; ++i) {
        if (strcmp(g_devices[i].path, path) == 0) {
            stored = &g_devices[i].ops;
            break;
        }
    }
    if (stored == nullptr) return fail(error::NODEV);

    Node* node = resolve(path);
    if (node != nullptr) {
        return node->type == NodeType::File && node->device == stored;
    }

    node = make_node(path, NodeType::File);
    if (node == nullptr) return false;
    node->generate = nullptr;
    node->device = stored;
    node->mode = 0020000u | 0666u; // S_IFCHR
    node->data = nullptr;
    node->storage = nullptr;
    node->capacity = 0;
    node->size = 0;
    node->fs_backed = false;
    node->fs_volume = nullptr;
    node->fs_cluster = 0;
    node->fs_dir_cluster = 0;
    node->fs_dir_index = 0;
    return true;
}

} // namespace

void switch_root(Node* new_root) {
    if (new_root == nullptr || new_root->type != NodeType::Directory) return;
    if (!users::require(users::Level::Root)) {
        g_last_error = error::PERM;
        return;
    }
    log::printf("[vfs] switch_root: %s\n", new_root->name);
    g_root = new_root;
    g_cwd = new_root;
    g_root_backed = false;
    ensure_device_links();
    for (usize i = 0; i < g_dynamic_count; ++i) {
        instantiate_dynamic(g_dynamic_files[i].path, g_dynamic_files[i].generate);
    }
    for (usize i = 0; i < g_device_count; ++i) {
        instantiate_device(g_devices[i].path);
    }
}

void set_root_backed(bool backed) {
    g_root_backed = backed;

    if (g_root != nullptr) {
        g_root->fs_backed = backed;
    }

    // Applies to the entire tree below the active root.
    if (g_root == nullptr) return;
    for (Node* child = g_root->first_child; child != nullptr;
         child = child->next_sibling) {
        mark_tree_backed(child, backed);
    }
}

Node* attach_mount(const char* path, Node* tree) {
    if (tree == nullptr || tree->type != NodeType::Directory) return nullptr;
    if (!users::check_path(path == nullptr ? "/" : path, users::Access::Admin)) {
        g_last_error = error::PERM;
        return nullptr;
    }

    Node* mount_point = resolve(path);
    if (mount_point == nullptr) {
        if (!create_directory(path)) return nullptr;
        mount_point = resolve(path);
    }
    if (mount_point == nullptr || mount_point->type != NodeType::Directory) {
        return nullptr;
    }
    if (mount_point->first_child != nullptr) {
        log::printf("[vfs] mount point '%s' is not empty\n", path);
        return nullptr;
    }

    // Move the mounted filesystem's children under the mount point.
    Node* child = tree->first_child;
    while (child != nullptr) {
        Node* next = child->next_sibling;
        child->parent = mount_point;
        child->next_sibling = nullptr;
        append_child(mount_point, child);
        child = next;
    }
    tree->first_child = nullptr;

    mount_point->fs_backed = true;
    mount_point->fs_volume = tree->fs_volume;
    mount_point->fs_cluster = 0;
    mount_point->fs_dir_cluster = 0;
    mount_point->fs_dir_index = 0;
    release_node(tree);
    return mount_point;
}

void discard_tree(Node* root) {
    if (root == nullptr) return;
    if (root == g_root || root == g_default_root) return;
    if (root->type == NodeType::Directory) release_children_only(root);
    release_node(root);
}

bool detach_mount(Node* mount_point) {
    if (mount_point == nullptr || !mount_point->fs_backed) return false;
    char mount_path[512];
    if (!build_path(mount_point, mount_path, sizeof(mount_path)) ||
        !users::check_path(mount_path, users::Access::Admin)) {
        g_last_error = error::PERM;
        return false;
    }
    if (g_cwd != nullptr && is_within(g_cwd, mount_point)) {
        g_cwd = mount_point->parent != nullptr ? mount_point->parent : g_root;
    }
    release_children_only(mount_point);
    mount_point->fs_backed = false;
    mount_point->fs_volume = nullptr;
    mount_point->fs_cluster = 0;
    mount_point->fs_dir_cluster = 0;
    mount_point->fs_dir_index = 0;
    return true;
}

bool add_file(const char* path, usize size, const u8* data) {
    Node* node = make_node(path, NodeType::File);
    if (node == nullptr) return false;
    if (is_special(node)) return fail(error::EXIST);

    if (node->storage != nullptr) {
        heap::kfree(node->storage);
        node->storage = nullptr;
        node->capacity = 0;
    }
    node->size = size;
    node->data = data;
    return true;
}

bool refresh_node(Node* node) {
    if (node == nullptr || node->type != NodeType::File) {
        return fail(error::INVAL);
    }
    if (node->generate == nullptr) return true;

    // /proc/cpuinfo grows with the number of online CPUs, so leave room for
    // several full processor entries.
    u8 buffer[1024];
    const usize length = node->generate(buffer, sizeof(buffer));
    if (length > sizeof(buffer)) return fail(error::RANGE);
    if (length != 0 && !ensure_storage(node, length)) return fail(error::NOMEM);
    if (length != 0) memcpy(node->storage, buffer, length);
    node->data = length == 0 ? nullptr : node->storage;
    node->size = length;
    return true;
}

bool add_dynamic_file(const char* path, DynamicGenerator generate) {
    if (path == nullptr || generate == nullptr || strlen(path) >= NAME_CAPACITY) {
        return fail(error::INVAL);
    }
    if (!register_dynamic(path, generate)) return false;
    return instantiate_dynamic(path, generate);
}

bool is_dynamic(const Node* node) {
    return node != nullptr && node->generate != nullptr;
}

bool add_device(const char* path, const DeviceOps& ops) {
    if (path == nullptr || strlen(path) >= NAME_CAPACITY ||
        (ops.read == nullptr && ops.write == nullptr && ops.ioctl == nullptr)) {
        return fail(error::INVAL);
    }
    if (!register_device(path, ops)) return false;
    return instantiate_device(path);
}

bool is_device(const Node* node) {
    return node != nullptr && node->device != nullptr;
}

bool is_special(const Node* node) {
    return node != nullptr && (node->generate != nullptr || node->device != nullptr);
}

i64 device_read(Node* node, u8* buffer, usize length) {
    if (!is_device(node) || node->device->read == nullptr) return -error::BADF;
    return node->device->read(node, buffer, length);
}

i64 device_write(Node* node, const u8* buffer, usize length) {
    if (!is_device(node) || node->device->write == nullptr) return -error::BADF;
    return node->device->write(node, buffer, length);
}

i64 device_ioctl(Node* node, u64 request, u64 arg) {
    if (!is_device(node) || node->device->ioctl == nullptr) return -error::NOTTY;
    return node->device->ioctl(node, request, arg);
}

bool create_file(const char* path) {
    if (!users::check_path(path, users::Access::Write)) {
        return fail(error::ACCES);
    }
    Node* node = make_node(path, NodeType::File);
    if (node == nullptr) return false;
    if (is_special(node)) return fail(error::EXIST);

    // A file created below a FAT-backed directory must get a directory entry.
    node->fs_backed = node->parent != nullptr ? node->parent->fs_backed
                                              : g_root_backed;
    node->fs_volume = node->parent != nullptr ? node->parent->fs_volume
                                              : nullptr;
    if (node->fs_backed && !fat32::create_file(node)) {
        detach_child(node);
        release_node(node);
        return false;
    }
    return true;
}

bool create_directory(const char* path) {
    if (!users::check_path(path, users::Access::Write)) {
        return fail(error::ACCES);
    }
    Node* node = make_node(path, NodeType::Directory);
    if (node == nullptr) return false;
    if (node->fs_backed) {
        if (node->fs_cluster == 0 && !fat32::create_directory(node)) {
            detach_child(node);
            release_node(node);
            return false;
        }
    }
    return true;
}

bool write_file(const char* path, const char* data, usize length, bool append) {
    if (!users::check_path(path, users::Access::Write)) {
        return fail(error::ACCES);
    }
    Node* node = resolve(path);
    if (node == nullptr) {
        node = make_node(path, NodeType::File);
        if (node == nullptr) return fail(g_last_error != error::OK
                                              ? g_last_error
                                              : error::NOENT);
    }
    if (node->type != NodeType::File) return fail(error::ISDIR);
    if (is_special(node)) return fail(error::ROFS);

    const usize offset = append ? node->size : 0;
    if (length > static_cast<usize>(-1) - offset) return fail(error::RANGE);
    const usize required = offset + length;

    if (!ensure_storage(node, required)) return fail(error::NOMEM);
    if (length != 0) memcpy(node->storage + offset, data, length);
    node->size = required;
    if (node->storage != nullptr) node->data = node->storage;

    // Mirror the new contents to the backing FAT32 filesystem when the
    // active root is disk-backed.
    if (node->fs_backed) {
        if (node->fs_dir_cluster == 0) {
            log::printf("[vfs] creating FAT dir entry for '%s'\n", path);
            if (!fat32::create_file(node)) return fail(error::IO);
        }
        if (!fat32::sync_file(node)) return fail(error::IO);
    }
    return true;
}

bool write_file_external(const char* path, const u8* data, usize length) {
    if (!users::check_path(path, users::Access::Write)) {
        return fail(error::ACCES);
    }
    Node* node = resolve(path);
    if (node == nullptr) {
        node = make_node(path, NodeType::File);
        if (node == nullptr) return fail(g_last_error != error::OK
                                              ? g_last_error
                                              : error::NOENT);
    }
    if (node->type != NodeType::File) return fail(error::ISDIR);
    if (is_special(node)) return fail(error::ROFS);

    // Replace any heap-backed contents: the new bytes stay at the caller's
    // address (bootloader payload memory) instead of being copied.
    if (node->storage != nullptr) {
        heap::kfree(node->storage);
        node->storage = nullptr;
    }
    node->capacity = 0;
    node->size = length;
    node->data = data;

    if (node->fs_backed) {
        if (node->fs_dir_cluster == 0 &&
            !fat32::create_file(node)) {
            return fail(error::IO);
        }
        if (!fat32::sync_file(node)) return fail(error::IO);
    }
    return true;
}

namespace {

// Recursively appends "/component" for `node`, starting at g_root.
bool append_path(const Node* node, char* buffer, usize capacity, usize& pos) {
    if (node == nullptr) return false;
    if (node == g_root) {
        if (pos + 1 >= capacity) return false;
        buffer[pos++] = '/';
        buffer[pos] = '\0';
        return true;
    }
    if (!append_path(node->parent, buffer, capacity, pos)) return false;
    if (pos != 0 && buffer[pos - 1] != '/') {
        if (pos + 1 >= capacity) return false;
        buffer[pos++] = '/';
    }
    const usize length = strlen(node->name);
    if (pos + length >= capacity) return false;
    memcpy(buffer + pos, node->name, length);
    pos += length;
    buffer[pos] = '\0';
    return true;
}

} // namespace

bool permit_node(Node* node, users::Access access) {
    char path[512];
    if (node == nullptr || !build_path(node, path, sizeof(path))) return false;
    return users::check_path(path, access);
}

bool write_node(Node* node, usize offset, const char* data, usize length) {
    if (node == nullptr || node->type != NodeType::File) return fail(error::INVAL);
    if (!permit_node(node, users::Access::Write)) return fail(error::ACCES);
    if (is_special(node)) return fail(error::ROFS);
    if (length > static_cast<usize>(-1) - offset) return fail(error::RANGE);
    const usize required = offset + length;
    if (!ensure_storage(node, required)) return false;

    // Writing past the end creates a sparse region; fill it with zeros so the
    // in-memory image matches what a POSIX read would return.
    if (offset > node->size) {
        memset(node->storage + node->size, 0, offset - node->size);
    }
    if (length != 0) memcpy(node->storage + offset, data, length);
    if (required > node->size) node->size = required;
    if (node->storage != nullptr) node->data = node->storage;

    if (node->fs_backed) {
        if (node->fs_dir_cluster == 0 && !fat32::create_file(node)) return false;
        if (!fat32::sync_file(node)) return false;
    }
    return true;
}

bool truncate_node(Node* node, usize length) {
    if (node == nullptr || node->type != NodeType::File) return fail(error::INVAL);
    if (!permit_node(node, users::Access::Write)) return fail(error::ACCES);
    if (is_special(node)) return fail(error::ROFS);
    if (length > node->size) {
        if (!ensure_storage(node, length)) return fail(error::NOMEM);
        memset(node->storage + node->size, 0, length - node->size);
        node->size = length;
        if (node->storage != nullptr) node->data = node->storage;
    } else if (length < node->size) {
        node->size = length;
        if (node->storage != nullptr) node->data = node->storage;
    }

    if (node->fs_backed) {
        if (node->fs_dir_cluster == 0 && !fat32::create_file(node)) return fail(error::IO);
        if (!fat32::sync_file(node)) return fail(error::IO);
    }
    return true;
}

bool chmod_node(Node* node, u32 mode) {
    if (node == nullptr) return fail(error::INVAL);
    if (!permit_node(node, users::Access::Write)) return fail(error::ACCES);
    if (is_special(node)) return fail(error::PERM);
    // Linux chmod() takes permission bits; keep the VFS file-type bits intact.
    node->mode = (node->mode & 0170000u) | (mode & 07777u);
    return true;
}

bool set_times(Node* node, u64 atime, u64 mtime) {
    if (node == nullptr) return fail(error::INVAL);
    if (!permit_node(node, users::Access::Write)) return fail(error::ACCES);
    if (is_special(node)) return fail(error::PERM);
    node->atime = atime;
    node->mtime = mtime;
    node->ctime = mtime;
    return true;
}

Node* current_directory() { return g_cwd; }

bool build_path(const Node* node, char* buffer, usize capacity) {
    if (buffer == nullptr || capacity == 0) return false;
    usize pos = 0;
    buffer[0] = '\0';
    return append_path(node, buffer, capacity, pos);
}

bool remove_file(const char* path) {
    if (!users::check_path(path, users::Access::Write)) return fail(error::ACCES);
    Node* node = resolve(path);
    if (node == nullptr) return fail(error::NOENT);
    if (node == g_root) return fail(error::PERM);
    if (node->type != NodeType::File) return fail(error::ISDIR);
    if (is_special(node)) return fail(error::PERM);
    if (node->fs_backed && !fat32::remove_node(node)) return fail(error::IO);
    detach_child(node);
    release_node(node);
    return true;
}

bool remove_directory(const char* path) {
    if (!users::check_path(path, users::Access::Write)) return fail(error::ACCES);
    Node* node = resolve(path);
    if (node == nullptr) return fail(error::NOENT);
    if (node == g_root) return fail(error::PERM);
    if (node->type != NodeType::Directory) return fail(error::NOTDIR);
    if (node->first_child != nullptr) return fail(error::NOTEMPTY);
    if (node->fs_backed && !fat32::remove_node(node)) return fail(error::IO);
    if (g_cwd == node) g_cwd = g_root;
    detach_child(node);
    release_node(node);
    return true;
}

bool remove_tree(const char* path) {
    if (!users::check_path(path, users::Access::Write)) return fail(error::ACCES);
    Node* node = resolve(path);
    if (node == nullptr) return fail(error::NOENT);
    if (node == g_root) return fail(error::PERM);
    if (contains_special(node)) return fail(error::PERM);

    if (is_within(g_cwd, node)) g_cwd = g_root;
    if (node->type == NodeType::Directory) destroy_children(node);
    if (node->fs_backed && !fat32::remove_node(node)) return fail(error::IO);
    detach_child(node);
    release_node(node);
    return true;
}

bool clear_directory(const char* path) {
    if (!users::check_path(path, users::Access::Write)) {
        return fail(error::ACCES);
    }
    Node* node = resolve(path);
    if (node == nullptr || node->type != NodeType::Directory) {
        return fail(error::NOTDIR);
    }
    if (contains_special(node)) return fail(error::PERM);
    destroy_children(node);
    return true;
}

Node* resolve(const char* path) {
    if (g_root == nullptr) return nullptr;
    if (!users::check_path(path == nullptr ? "/" : path, users::Access::Read)) {
        g_last_error = error::ACCES;
        return nullptr;
    }
    Node* current = (path != nullptr && path[0] == '/') ? g_root : g_cwd;
    if (path == nullptr) return current;

    const char* p = path;
    while (*p != '\0') {
        while (*p == '/') ++p;
        if (*p == '\0') break;

        const char* start = p;
        usize length = 0;
        while (p[length] != '\0' && p[length] != '/') ++length;

        if (length == 1 && start[0] == '.') {
            p += length;
            continue;
        }
        if (length == 2 && start[0] == '.' && start[1] == '.') {
            if (current->parent != nullptr) current = current->parent;
            p += length;
            continue;
        }
        if (length >= NAME_CAPACITY) return nullptr;

        Node* child = find_child(current, start, length);
        if (child == nullptr) return nullptr;
        current = child;
        p += length;
    }
    return current;
}

bool change_directory(const char* path) {
    Node* target = resolve(path == nullptr || *path == '\0' ? "/" : path);
    if (target == nullptr || target->type != NodeType::Directory) return false;
    g_cwd = target;
    return true;
}

void list(const char* path) {
    Node* target = resolve(path);
    if (target == nullptr) {
        log::printf("Path not found.\n");
        return;
    }
    if (target->type == NodeType::File) {
        print_entry(target);
        return;
    }
    if (target->first_child == nullptr) {
        log::printf("(empty)\n");
        return;
    }
    for (Node* node = target->first_child; node != nullptr; node = node->next_sibling) {
        print_entry(node);
    }
}

void print_info(const Node* node) {
    if (node == nullptr) {
        log::printf("Path not found.\n");
        return;
    }
    log::printf("Path : ");
    print_path(node);
    log::printf("\nType : %s\n", node->type == NodeType::Directory ? "directory" : "file");
    if (node->type == NodeType::File) {
        log::printf("Size : %llu byte%s\n", static_cast<unsigned long long>(node->size),
                    node->size == 1 ? "" : "s");
    }
}

void print_path(const Node* node) {
    if (node == nullptr) {
        log::printf("?");
        return;
    }
    if (node == g_root) {
        log::printf("/");
        return;
    }
    if (node->parent != g_root) print_path(node->parent);
    log::printf("/%s", node->name);
}

void print_cwd() {
    print_path(g_cwd);
}

u32 last_error() { return g_last_error; }

void clear_error() { g_last_error = error::OK; }

} // namespace vfs
