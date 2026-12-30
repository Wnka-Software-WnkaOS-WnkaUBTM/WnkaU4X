/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "core/installer.h"

#include "console/console.h"
#include "core/diskops.h"
#include "core/log.h"
#include "core/string.h"
#include "device/block.h"
#include "drivers/ahci.h"
#include "fs/fat32.h"
#include "fs/vfs.h"

namespace installer {

namespace {

constexpr const char* PAYLOAD = "/install_files/payload";
constexpr const char* ESP_MOUNT = "/mnt/esp";
constexpr const char* DATA_MOUNT = "/mnt/data";
constexpr const char* DATA_USERS = "/mnt/data/sys/users";
constexpr const char* DATA_CONFIG = "/mnt/data/sys/users/config/users/configu.cfg";

void report(ProgressFn progress, const char* phase, u32 percent,
            void* context) {
    diskops::progress(percent, 100);
    if (progress != nullptr) progress(phase, percent, context);
}

bool copy_file(const char* source_path, const char* dest_path,
               const char* label) {
    vfs::Node* source = vfs::resolve(source_path);
    if (source == nullptr || source->type != vfs::NodeType::File) {
        log::printf("[install] missing payload file: %s\n", source_path);
        return false;
    }
    log::printf("[install] %s -> %s (%llu bytes)\n", label, dest_path,
                static_cast<unsigned long long>(source->size));
    console::flush();
    if (!vfs::write_file_external(dest_path, source->data, source->size)) {
        log::printf("[install] failed to write %s (vfs error %u)\n",
                    dest_path, vfs::last_error());
        return false;
    }
    vfs::Node* written = vfs::resolve(dest_path);
    if (written == nullptr || written->type != vfs::NodeType::File ||
        written->size != source->size) {
        log::printf("[install] size verification failed for %s\n", dest_path);
        return false;
    }
    return true;
}

bool write_text(const char* path, const char* text) {
    const usize length = strlen(text);
    if (!vfs::write_file_external(path,
                                  reinterpret_cast<const u8*>(text),
                                  length)) {
        log::printf("[install] failed to write %s (vfs error %u)\n",
                    path, vfs::last_error());
        return false;
    }
    return true;
}

bool prepare_mounts(usize block_index) {
    if (!vfs::create_directory("/mnt")) return false;
    if (!vfs::create_directory(ESP_MOUNT)) return false;
    if (!vfs::create_directory(DATA_MOUNT)) return false;
    if (!fat32::mount_partition_at(block_index, 1, ESP_MOUNT)) {
        log::printf("[install] cannot mount ESP partition\n");
        return false;
    }
    if (!fat32::mount_partition_at(block_index, 2, DATA_MOUNT)) {
        log::printf("[install] cannot mount data partition\n");
        fat32::unmount_at(ESP_MOUNT);
        return false;
    }
    return true;
}

bool join_path(const char* base, const char* name, char* out, usize cap) {
    const usize base_len = strlen(base);
    const usize name_len = strlen(name);
    if (base_len + 1 + name_len + 1 > cap) return false;
    memcpy(out, base, base_len);
    usize pos = base_len;
    if (pos == 0 || out[pos - 1] != '/') out[pos++] = '/';
    memcpy(out + pos, name, name_len);
    pos += name_len;
    out[pos] = '\0';
    return true;
}

bool copy_node_recursive(const vfs::Node* node, const char* dest_path) {
    if (node == nullptr || dest_path == nullptr) return false;
    if (vfs::is_special(const_cast<vfs::Node*>(node))) return true;

    if (node->type == vfs::NodeType::Directory) {
        if (!vfs::create_directory(dest_path)) {
            // May already exist; verify.
            vfs::Node* existing = vfs::resolve(dest_path);
            if (existing == nullptr || existing->type != vfs::NodeType::Directory) {
                log::printf("[install] cannot create directory %s\n", dest_path);
                return false;
            }
        }
        for (const vfs::Node* child = node->first_child; child != nullptr;
             child = child->next_sibling) {
            if (vfs::is_special(const_cast<vfs::Node*>(child))) continue;
            char child_dest[512];
            if (!join_path(dest_path, child->name, child_dest, sizeof(child_dest))) {
                log::printf("[install] path too long: %s/%s\n", dest_path, child->name);
                return false;
            }
            if (!copy_node_recursive(child, child_dest)) return false;
        }
        return true;
    }

    if (node->type == vfs::NodeType::File) {
        const u8* data = node->data;
        const usize size = node->size;
        if (data == nullptr && size != 0) {
            log::printf("[install] skipping file with no data: %s\n", dest_path);
            return false;
        }
        if (!vfs::write_file_external(dest_path, data, size)) {
            log::printf("[install] failed to copy %s (vfs error %u)\n",
                        dest_path, vfs::last_error());
            return false;
        }
        return true;
    }
    return true;
}

bool copy_tree(const char* source_path, const char* dest_path) {
    vfs::Node* source = vfs::resolve(source_path);
    if (source == nullptr) {
        log::printf("[install] missing source tree: %s\n", source_path);
        return false;
    }
    log::printf("[install] copy %s -> %s\n", source_path, dest_path);
    console::flush();
    return copy_node_recursive(source, dest_path);
}

bool ensure_programs(const char* data_mount) {
    static const char* const required[] = {
        "/mnt/data/bin/busybox",
        "/mnt/data/bin/tcc",
        "/mnt/data/bin/as",
        "/mnt/data/bin/tinywm",
        "/mnt/data/bin/wnka-panel",
    };
    (void)data_mount;
    for (const char* path : required) {
        vfs::Node* node = vfs::resolve(path);
        if (node == nullptr || node->type != vfs::NodeType::File || node->size == 0) {
            log::printf("[install] missing required program after copy: %s\n", path);
            return false;
        }
    }
    return true;
}

bool write_active_config(const AccountSpec* accounts, usize account_count) {
    const AccountSpec* active = nullptr;
    for (usize i = 0; i < account_count; ++i) {
        if (accounts[i].active) {
            active = &accounts[i];
            break;
        }
    }
    if (active == nullptr && account_count > 0) active = &accounts[0];
    if (active == nullptr) return true;

    if (!vfs::create_directory("/mnt/data/sys")) return false;
    if (!vfs::create_directory("/mnt/data/sys/users")) return false;
    if (!vfs::create_directory("/mnt/data/sys/users/config")) return false;
    if (!vfs::create_directory("/mnt/data/sys/users/config/users")) return false;

    char content[256];
    content[0] = '\0';
    // GROUP / USER / SHELL as specified.
    const char* group = users::level_name(active->level);
    const char* name = active->name;
    char shell[64];
    shell[0] = '\0';
    // Default prefix convention: # for root/wss, ~ for user/lite-user.
    if (active->level == users::Level::Root || active->level == users::Level::Wss) {
        // produces "#<name>" via default when SHELL='#' and name appended.
        shell[0] = '#';
        shell[1] = '\0';
    } else {
        shell[0] = '~';
        shell[1] = '\0';
    }

    // Build config text.
    usize pos = 0;
    const char* header = "# WnkaOS active user configuration\n";
    usize n = strlen(header);
    if (pos + n >= sizeof(content)) return false;
    memcpy(content + pos, header, n); pos += n;

    const char* gk = "GROUP=";
    n = strlen(gk); memcpy(content + pos, gk, n); pos += n;
    n = strlen(group); memcpy(content + pos, group, n); pos += n;
    content[pos++] = '\n';

    const char* uk = "USER=";
    n = strlen(uk); memcpy(content + pos, uk, n); pos += n;
    n = strlen(name); memcpy(content + pos, name, n); pos += n;
    content[pos++] = '\n';

    const char* sk = "SHELL=";
    n = strlen(sk); memcpy(content + pos, sk, n); pos += n;
    n = strlen(shell); memcpy(content + pos, shell, n); pos += n;
    content[pos++] = '\n';
    content[pos] = '\0';

    if (!vfs::write_file_external(DATA_CONFIG,
                                  reinterpret_cast<const u8*>(content), pos)) {
        log::printf("[install] failed to write active user config\n");
        return false;
    }
    log::printf("[install] active user config: user=%s group=%s\n", name, group);
    return true;
}

} // namespace

bool check_target(usize block_index, char* reason, usize capacity) {
    if (reason != nullptr && capacity != 0) reason[0] = '\0';
    const block::BlockDevice* dev = block::at(block_index);
    if (dev == nullptr) {
        if (reason != nullptr && capacity != 0) {
            strncpy(reason, "no such block device", capacity - 1);
            reason[capacity - 1] = '\0';
        }
        return false;
    }
    if (dev->sector_count < MIN_TARGET_SECTORS) {
        if (reason != nullptr && capacity != 0) {
            strncpy(reason, "disk is smaller than 256 MiB", capacity - 1);
            reason[capacity - 1] = '\0';
        }
        return false;
    }
    return true;
}

bool install(usize block_index, ProgressFn progress, void* context,
             const AccountSpec* accounts, usize account_count,
             u32 data_partitions) {
    char reason[96];
    if (!check_target(block_index, reason, sizeof(reason))) {
        log::printf("[install] unusable target: %s\n", reason);
        return false;
    }
    diskops::Guard diskop("install", 100);
    const block::BlockDevice* dev = block::at(block_index);
    log::printf("[install] target %s, %llu MiB\n", dev->name,
                static_cast<unsigned long long>(dev->sector_count * 512 /
                                                (1024 * 1024)));

    // The payload must be complete before the target is touched.
    report(progress, "Checking installation payload", 0, context);
    static const char* const required[] = {
        "/install_files/payload/BOOTX64.EFI",
        "/install_files/payload/kernel.elf",
        "/install_files/payload/initrd.tar",
        "/install_files/payload/boot.cfg",
        "/install_files/payload/system.info",
    };
    for (const char* path : required) {
        vfs::Node* node = vfs::resolve(path);
        if (node == nullptr || node->type != vfs::NodeType::File) {
            log::printf("[install] installer payload is incomplete: %s\n",
                        path);
            return false;
        }
    }
    log::printf("[install] payload found at %s\n", PAYLOAD);

    if (data_partitions == 0) data_partitions = 1;
    report(progress, "Creating GPT (128 MiB ESP + data)", 5, context);
    if (!fat32::create_esp_layout(block_index, 0, false, data_partitions)) {
        log::printf("[install] partition/format failed\n");
        return false;
    }

    report(progress, "Mounting new partitions", 20, context);
    // create_esp_layout leaves the ESP mounted as the root; return to the
    // initrd root so /install_files stays reachable, then mount both volumes.
    fat32::unmount();
    if (!prepare_mounts(block_index)) {
        return false;
    }

    report(progress, "Creating ESP directories", 25, context);
    if (!vfs::create_directory("/mnt/esp/EFI") ||
        !vfs::create_directory("/mnt/esp/EFI/BOOT")) {
        log::printf("[install] cannot create EFI/BOOT on the ESP\n");
        fat32::unmount();
        return false;
    }

    report(progress, "Copying UEFI bootloader", 30, context);
    if (!copy_file("/install_files/payload/BOOTX64.EFI",
                   "/mnt/esp/EFI/BOOT/BOOTX64.EFI", "bootloader")) {
        fat32::unmount();
        return false;
    }

    report(progress, "Copying kernel", 35, context);
    if (!copy_file("/install_files/payload/kernel.elf",
                   "/mnt/esp/kernel.elf", "kernel")) {
        fat32::unmount();
        return false;
    }

    report(progress, "Copying initial ram-disk (streaming)", 40, context);
    if (!copy_file("/install_files/payload/initrd.tar",
                   "/mnt/esp/initrd.tar", "initrd")) {
        fat32::unmount();
        return false;
    }

    report(progress, "Writing boot configuration", 55, context);
    if (!copy_file("/install_files/payload/boot.cfg",
                   "/mnt/esp/boot.cfg", "boot.cfg")) {
        fat32::unmount();
        return false;
    }
    if (!copy_file("/install_files/payload/system.info",
                   "/mnt/esp/system.info", "system.info")) {
        fat32::unmount();
        return false;
    }
    if (!write_text("/mnt/esp/INSTALLED",
                    "WKernelU4X installed system\n"
                    "Boot partition: GPT p1 (EFI System Partition)\n")) {
        fat32::unmount();
        return false;
    }

    report(progress, "Preparing data partition", 60, context);
    if (!vfs::create_directory("/mnt/data/Documents")) {
        fat32::unmount();
        return false;
    }
    if (!copy_file("/install_files/payload/system.info",
                   "/mnt/data/system.info", "system.info")) {
        fat32::unmount();
        return false;
    }
    if (!write_text("/mnt/data/README.txt",
                    "WKernelU4X data partition\n"
                    "This volume is mounted as p2 on the installed disk.\n")) {
        fat32::unmount();
        return false;
    }
    if (!write_text("/mnt/data/INSTALLED",
                    "WKernelU4X data partition formatted by the installer\n")) {
        fat32::unmount();
        return false;
    }

    // Copy programs and support trees to the installed DATA partition (p2).
    // This makes the installed system runnable from disk without the ramdisk.
    report(progress, "Copying programs to data partition", 65, context);
    // Ensure standard top-level dirs exist on the target.
    vfs::create_directory("/mnt/data/bin");
    vfs::create_directory("/mnt/data/sys");
    vfs::create_directory("/mnt/data/etc");
    vfs::create_directory("/mnt/data/cfg");
    vfs::create_directory("/mnt/data/tcc");
    vfs::create_directory("/mnt/data/wblibc");

    static const char* const trees[] = {
        "/bin", "/tcc", "/wblibc", "/cfg", "/etc",
    };
    for (const char* tree : trees) {
        char dest[256];
        // dest = /mnt/data + tree
        const usize base_len = strlen(DATA_MOUNT);
        const usize tree_len = strlen(tree);
        if (base_len + tree_len + 1 > sizeof(dest)) {
            log::printf("[install] path too long for %s\n", tree);
            fat32::unmount();
            return false;
        }
        memcpy(dest, DATA_MOUNT, base_len);
        memcpy(dest + base_len, tree, tree_len + 1);
        vfs::Node* source = vfs::resolve(tree);
        if (source == nullptr) {
            // /etc may be absent on some builds; treat as non-fatal only for /etc.
            if (strcmp(tree, "/etc") == 0) {
                log::printf("[install] optional tree missing: %s (skipped)\n", tree);
                continue;
            }
            log::printf("[install] missing required source tree: %s\n", tree);
            fat32::unmount();
            return false;
        }
        if (!copy_tree(tree, dest)) {
            fat32::unmount();
            return false;
        }
    }

    if (!ensure_programs(DATA_MOUNT)) {
        fat32::unmount();
        return false;
    }

    if (!vfs::create_directory("/mnt/data/sys")) { fat32::unmount(); return false; }
    if (!write_text("/mnt/data/sys/programs.version",
                    "wnka-programs=1\n"
                    "busybox=1\n"
                    "tcc=1\n"
                    "as=1\n"
                    "tinywm=1\n")) {
        fat32::unmount();
        return false;
    }

    if (accounts != nullptr && account_count != 0) {
        report(progress, "Creating user accounts", 88, context);
        // New layout: accounts live under /sys/users on the installed root.
        if (!vfs::create_directory("/mnt/data/sys")) { fat32::unmount(); return false; }
        if (!vfs::create_directory(DATA_USERS)) { fat32::unmount(); return false; }
        char error[128];
        for (usize i = 0; i < account_count; ++i) {
            const AccountSpec& account = accounts[i];
            if (!users::create_account(DATA_USERS, account.level, account.name,
                                       account.password, error, sizeof(error))) {
                log::printf("[install] account '%s': %s\n", account.name,
                            error[0] != '\0' ? error : "failed");
                fat32::unmount();
                return false;
            }
            log::printf("[install] account '%s' (%s) created\n", account.name,
                        users::level_name(account.level));
        }
        // Marker in the canonical store location.
        if (!write_text("/mnt/data/sys/users/.wnka-users",
                        "WnkaOS accounts v1\n")) {
            fat32::unmount();
            return false;
        }
        if (!write_active_config(accounts, account_count)) {
            fat32::unmount();
            return false;
        }
    } else {
        log::printf("[install] warning: no user accounts configured; system will boot without login\n");
    }

    report(progress, "Verifying installation", 95, context);
    vfs::Node* boot = vfs::resolve("/mnt/esp/EFI/BOOT/BOOTX64.EFI");
    vfs::Node* kernel = vfs::resolve("/mnt/esp/kernel.elf");
    vfs::Node* initrd = vfs::resolve("/mnt/esp/initrd.tar");
    vfs::Node* busybox = vfs::resolve("/mnt/data/bin/busybox");
    if (boot == nullptr || kernel == nullptr || initrd == nullptr ||
        boot->size == 0 || kernel->size == 0 || initrd->size == 0) {
        log::printf("[install] verification failed: ESP is incomplete\n");
        fat32::unmount();
        return false;
    }
    if (busybox == nullptr || busybox->size == 0) {
        log::printf("[install] verification failed: /bin/busybox missing on data partition\n");
        fat32::unmount();
        return false;
    }
    log::printf("[install] ESP bootloader=%llu kernel=%llu initrd=%llu bytes\n",
                static_cast<unsigned long long>(boot->size),
                static_cast<unsigned long long>(kernel->size),
                static_cast<unsigned long long>(initrd->size));

    // Cleanly detach both volumes; the shell is back on the initrd root.
    fat32::unmount();
    report(progress, "Installation complete", 100, context);
    return true;
}

} // namespace installer
