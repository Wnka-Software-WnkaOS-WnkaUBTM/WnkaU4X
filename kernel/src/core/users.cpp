/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "core/users.h"

#include "arch/arch.h"
#include "console/console.h"
#include "console/serial.h"
#include "core/log.h"
#include "core/string.h"
#include "crypto/sha2.h"
#include "device/block.h"
#include "fs/fat32.h"
#include "fs/vfs.h"

namespace users {
namespace {

constexpr usize PATH_CAPACITY = 512;
constexpr usize SALT_BYTES = 16;
constexpr const char* MARKER_TEXT = "WnkaOS accounts v1\n";
constexpr const char* WSS_GROUP = "sys_acc";

Session g_session;

// Temporary elevation used by kernel-side account management.  Callers must
// check the real session with require(Level::Root) first.
struct StoreGuard {
    Session saved;
    StoreGuard() : saved(g_session) {
        g_session.level = Level::Wss;
        strncpy(g_session.name, "wss", NAME_CAPACITY - 1);
        g_session.name[NAME_CAPACITY - 1] = '\0';
    }
    ~StoreGuard() { g_session = saved; }
};

bool copy_text(char* destination, usize capacity, const char* source) {
    if (destination == nullptr || capacity == 0 || source == nullptr) return false;
    usize length = strlen(source);
    if (length + 1 > capacity) length = capacity - 1;
    memcpy(destination, source, length);
    destination[length] = '\0';
    return true;
}

bool append(char* buffer, usize capacity, usize& length, const char* text) {
    const usize add = strlen(text);
    if (length + add + 1 > capacity) return false;
    memcpy(buffer + length, text, add);
    length += add;
    buffer[length] = '\0';
    return true;
}

bool join(const char* a, const char* b, char* out, usize capacity) {
    usize length = 0;
    out[0] = '\0';
    if (!append(out, capacity, length, a)) return false;
    if (length != 0 && out[length - 1] != '/' &&
        !append(out, capacity, length, "/")) {
        return false;
    }
    return append(out, capacity, length, b);
}

bool join3(const char* a, const char* b, const char* c, char* out,
           usize capacity) {
    char first[PATH_CAPACITY];
    return join(a, b, first, sizeof(first)) &&
           join(first, c, out, capacity);
}

bool path_under(const char* path, const char* prefix) {
    const usize length = strlen(prefix);
    if (strncmp(path, prefix, length) != 0) return false;
    return path[length] == '\0' || path[length] == '/';
}

// Account stores may live at the canonical location, on a mounted data
// volume, or below a numbered mount such as /mnt2 (the installer uses that to
// avoid the non-empty /mnt directory).
bool is_data_store(const char* base) {
    if (path_under(base, STORE_PATH) || path_under(base, "/mnt") ||
        path_under(base, "/data")) {
        return true;
    }
    if (strncmp(base, "/mnt", 4) == 0 && base[4] >= '0' && base[4] <= '9') {
        return true;
    }
    if (strncmp(base, "/data", 5) == 0 && base[5] >= '0' && base[5] <= '9') {
        return true;
    }
    return false;
}

// Collapses a possibly relative path into an absolute one, resolving "." and
// "..".  The result is always rooted at '/'.
bool normalize(const char* path, char* out) {
    if (path == nullptr || *path == '\0') path = "/";

    char joined[PATH_CAPACITY];
    if (path[0] == '/') {
        if (!copy_text(joined, sizeof(joined), path)) return false;
    } else {
        char cwd[PATH_CAPACITY];
        if (!vfs::build_path(vfs::current_directory(), cwd, sizeof(cwd))) {
            return false;
        }
        if (!join(cwd, path, joined, sizeof(joined))) return false;
    }

    char result[PATH_CAPACITY];
    usize length = 0;
    result[0] = '/';
    result[1] = '\0';

    const char* p = joined;
    while (*p != '\0') {
        while (*p == '/') ++p;
        if (*p == '\0') break;
        const char* start = p;
        usize part = 0;
        while (p[part] != '\0' && p[part] != '/') ++part;

        if (part == 1 && start[0] == '.') {
            p += part;
            continue;
        }
        if (part == 2 && start[0] == '.' && start[1] == '.') {
            while (length > 0 && result[length] != '/') --length;
            if (length > 0) --length;
            if (length == 0) {
                result[0] = '/';
                result[1] = '\0';
            } else {
                result[length] = '\0';
            }
            p += part;
            continue;
        }

        if (length > 0 && result[length - 1] != '/') {
            if (length + 1 >= PATH_CAPACITY) return false;
            result[length++] = '/';
        }
        if (length + part >= PATH_CAPACITY) return false;
        memcpy(result + length, start, part);
        length += part;
        result[length] = '\0';
        p += part;
    }
    if (length == 0) {
        result[0] = '/';
        result[1] = '\0';
    }
    return copy_text(out, PATH_CAPACITY, result);
}

bool owner_of_home(const char* path, const char* user) {
    static const char* const prefixes[] = {"/home/", "/sys/users/home/"};
    for (const char* prefix : prefixes) {
        if (!path_under(path, prefix)) continue;
        const usize length = strlen(prefix);
        const char* leaf = path + length;
        usize leaf_length = 0;
        while (leaf[leaf_length] != '\0' && leaf[leaf_length] != '/') {
            ++leaf_length;
        }
        const usize user_length = strlen(user);
        if (leaf_length == user_length &&
            memcmp(leaf, user, user_length) == 0) {
            return true;
        }
    }
    return false;
}

bool is_immutable_system(const char* path) {
    static const char* const prefixes[] = {
        "/bin", "/lib", "/lib64", "/boot", "/EFI", "/sys",
        "/proc", "/kernel", "/usr",
    };
    for (const char* prefix : prefixes) {
        if (path_under(path, prefix)) return true;
    }
    return false;
}

bool is_shared_data(const char* path) {
    static const char* const prefixes[] = {"/mnt", "/data", "/media"};
    for (const char* prefix : prefixes) {
        if (path_under(path, prefix)) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// record parsing
// ---------------------------------------------------------------------------

struct Record {
    Level level = Level::LiteUser;
    char name[NAME_CAPACITY] = {};
    char alg[16] = {};
    u8 salt[SALT_BYTES] = {};
    usize salt_length = 0;
    char hash[129] = {};
    usize hash_length = 0;
};

int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool hex_decode(const char* text, usize length, u8* out, usize capacity,
                usize& out_length) {
    if (length % 2 != 0 || length / 2 > capacity) return false;
    for (usize i = 0; i < length / 2; ++i) {
        const int high = hex_value(text[i * 2]);
        const int low = hex_value(text[i * 2 + 1]);
        if (high < 0 || low < 0) return false;
        out[i] = static_cast<u8>((high << 4) | low);
    }
    out_length = length / 2;
    return true;
}

void hex_encode(const u8* bytes, usize length, char* out) {
    static const char digits[] = "0123456789abcdef";
    for (usize i = 0; i < length; ++i) {
        out[i * 2] = digits[bytes[i] >> 4];
        out[i * 2 + 1] = digits[bytes[i] & 15];
    }
    out[length * 2] = '\0';
}

bool field(const char* text, usize length, const char* key, char* out,
           usize capacity) {
    const usize key_length = strlen(key);
    usize position = 0;
    while (position < length) {
        usize end = position;
        while (end < length && text[end] != '\n' && text[end] != '\r') ++end;

        if (end - position > key_length + 1 &&
            memcmp(text + position, key, key_length) == 0 &&
            text[position + key_length] == '=') {
            const char* value = text + position + key_length + 1;
            const usize value_length = end - position - key_length - 1;
            if (value_length + 1 > capacity) return false;
            memcpy(out, value, value_length);
            out[value_length] = '\0';
            return true;
        }

        position = end;
        while (position < length &&
               (text[position] == '\n' || text[position] == '\r')) {
            ++position;
        }
    }
    return false;
}

bool parse_record(const char* text, usize length, Record& record) {
    char value[160];

    if (!field(text, length, "name", value, sizeof(value))) return false;
    if (!copy_text(record.name, sizeof(record.name), value)) return false;

    if (!field(text, length, "level", value, sizeof(value))) return false;
    if (!level_from_name(value, record.level)) return false;

    if (!field(text, length, "alg", value, sizeof(value))) return false;
    if (!copy_text(record.alg, sizeof(record.alg), value)) return false;

    if (!field(text, length, "salt", value, sizeof(value))) return false;
    if (!hex_decode(value, strlen(value), record.salt, sizeof(record.salt),
                    record.salt_length) ||
        record.salt_length != SALT_BYTES) {
        return false;
    }

    if (!field(text, length, "hash", value, sizeof(value))) return false;
    const usize hash_length = strlen(value);
    if (hash_length + 1 > sizeof(record.hash)) return false;
    memcpy(record.hash, value, hash_length + 1);
    record.hash_length = hash_length;
    return true;
}

bool read_record_file(const char* path, const char* expected_name,
                      Record& record) {
    vfs::Node* node = vfs::resolve(path);
    if (node == nullptr || node->type != vfs::NodeType::File ||
        node->data == nullptr) {
        return false;
    }
    if (!parse_record(reinterpret_cast<const char*>(node->data), node->size,
                      record)) {
        return false;
    }
    if (strcmp(record.name, expected_name) != 0) return false;
    if (strcmp(record.alg, record.level == Level::Wss ? "sha512" : "sha256") !=
        0) {
        return false;
    }
    return true;
}

bool find_record(const char* base, const char* name, Record& record) {
    static const Level levels[] = {Level::Root, Level::User, Level::LiteUser,
                                   Level::Wss};
    char path[PATH_CAPACITY];
    for (Level level : levels) {
        if (!join3(base, level_group(level), name, path, sizeof(path))) {
            continue;
        }
        usize length = strlen(path);
        if (!append(path, sizeof(path), length, ".usr")) continue;
        Record candidate;
        if (!read_record_file(path, name, candidate)) continue;
        if (candidate.level != level) continue;
        record = candidate;
        return true;
    }
    return false;
}

usize count_accounts(const char* base) {
    static const Level levels[] = {Level::Root, Level::User, Level::LiteUser,
                                   Level::Wss};
    usize total = 0;
    char path[PATH_CAPACITY];
    for (Level level : levels) {
        if (!join(base, level_group(level), path, sizeof(path))) continue;
        vfs::Node* directory = vfs::resolve(path);
        if (directory == nullptr || directory->type != vfs::NodeType::Directory) {
            continue;
        }
        for (vfs::Node* child = directory->first_child; child != nullptr;
             child = child->next_sibling) {
            if (child->type != vfs::NodeType::File) continue;
            const usize length = strlen(child->name);
            if (length > 4 && strcmp(child->name + length - 4, ".usr") == 0) {
                ++total;
            }
        }
    }
    return total;
}

bool valid_name(const char* name) {
    if (name == nullptr || *name == '\0') return false;
    const usize length = strlen(name);
    if (length >= NAME_CAPACITY) return false;
    if (name[0] == '.') return false;
    for (usize i = 0; i < length; ++i) {
        const char c = name[i];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                        c == '.';
        if (!ok) return false;
    }
    return true;
}

u64 mix64(u64 value) {
    value ^= value >> 30;
    value *= 0xbf58476d1ce4e5b9ull;
    value ^= value >> 27;
    value *= 0x94d049bb133111ebull;
    value ^= value >> 31;
    return value;
}

u64 timestamp_counter = 0;

void random_bytes(u8* out, usize length) {
    u32 low = 0, high = 0;
    asm volatile("rdtsc" : "=a"(low), "=d"(high));
    u64 state = (static_cast<u64>(high) << 32) | low;
    state ^= timer::ticks();
    state ^= ++timestamp_counter * 0x9e3779b97f4a7c15ull;
    state ^= reinterpret_cast<u64>(out);
    for (usize i = 0; i < length; ++i) {
        state = mix64(state + i);
        out[i] = static_cast<u8>(state >> 24);
    }
}

bool constant_time_equal(const char* a, const char* b, usize length) {
    u8 difference = 0;
    for (usize i = 0; i < length; ++i) {
        difference |= static_cast<u8>(a[i] ^ b[i]);
    }
    return difference == 0;
}

bool verify_password(const Record& record, const char* password) {
    const usize password_length = strlen(password);
    if (password_length > PASSWORD_CAPACITY) return false;

    u8 material[SALT_BYTES + PASSWORD_CAPACITY];
    memcpy(material, record.salt, SALT_BYTES);
    memcpy(material + SALT_BYTES, password, password_length);

    u8 digest[64];
    usize digest_length = 0;
    char hex[129];
    if (record.level == Level::Wss) {
        crypto::sha512(material, SALT_BYTES + password_length, digest);
        digest_length = 64;
    } else {
        crypto::sha256(material, SALT_BYTES + password_length, digest);
        digest_length = 32;
    }
    if (record.hash_length != digest_length * 2) return false;
    hex_encode(digest, digest_length, hex);
    return constant_time_equal(hex, record.hash, record.hash_length);
}

int next_key() {
    // The shell batches console output and flushes before blocking.  Login
    // prompts are printed before the shell loop, so flush here as well: the
    // password prompt must be visible on the framebuffer, not only on COM1.
    console::flush();
    for (;;) {
        int value = keyboard::getchar();
        if (value < 0) value = serial::try_getc();
        if (value >= 0) return value;
        asm volatile("hlt" : : : "memory");
    }
}

bool read_line(char* out, usize capacity, bool hidden) {
    usize length = 0;
    for (;;) {
        const int key = next_key();
        if (key == '\r' || key == '\n') {
            out[length] = '\0';
            log::printf("\n");
            return true;
        }
        if (key == '\b' || key == 0x7f) {
            if (length > 0) {
                --length;
                log::printf("\b \b");
            }
            continue;
        }
        if (key == 0x03) { // Ctrl+C clears the current line.
            length = 0;
            log::printf("^C\n");
            continue;
        }
        if (key >= 0x20 && key < 0x7f && length + 1 < capacity) {
            out[length++] = static_cast<char>(key);
            if (hidden) {
                log::printf("*");
            } else {
                log::printf("%c", static_cast<char>(key));
            }
        }
    }
}

void sleep_ms(u32 milliseconds) {
    const u64 until = timer::ticks() + milliseconds / 10;
    while (timer::ticks() < until) asm volatile("hlt" : : : "memory");
}

const char* g_store_base = STORE_PATH;

struct BootConfig {
    bool loaded = false;
    bool valid = false;
    Level level = Level::User;
    char user[NAME_CAPACITY] = {};
    char shell[64] = {};
};
BootConfig g_boot_config;

bool has_marker_at(const char* base) {
    char marker[PATH_CAPACITY];
    if (!join(base, STORE_MARKER, marker, sizeof(marker))) return false;
    vfs::Node* node = vfs::resolve(marker);
    return node != nullptr && node->type == vfs::NodeType::File;
}

bool has_old_root_store() {
    // Old installs stored accounts at the volume root: /root/*.usr and /.wnka-users.
    return has_marker_at("/");
}

const char* detect_store_base() {
    // Prefer the canonical /sys/users store when it contains accounts/marker.
    if (vfs::resolve(STORE_PATH) != nullptr &&
        (count_accounts(STORE_PATH) != 0 || has_marker_at(STORE_PATH))) {
        return STORE_PATH;
    }
    // Backward compat: old root-level store (p2 mounted as /).
    if (count_accounts("/") != 0 || has_old_root_store()) {
        return "/";
    }
    // Default canonical location (may be created later).
    if (vfs::resolve(STORE_PATH) != nullptr) return STORE_PATH;
    return STORE_PATH;
}

void refresh_store_base() { g_store_base = detect_store_base(); }

bool contains_username(const char* text, const char* user) {
    if (text == nullptr || user == nullptr || *user == '\0') return false;
    const usize user_length = strlen(user);
    const usize text_length = strlen(text);
    if (user_length > text_length) return false;
    for (usize i = 0; i + user_length <= text_length; ++i) {
        bool match = true;
        for (usize j = 0; j < user_length; ++j) {
            if (text[i + j] != user[j]) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

void parse_boot_config_text(const char* text, usize length, BootConfig& out) {
    out = BootConfig{};
    out.loaded = true;

    char line[160];
    usize line_length = 0;
    auto finish_line = [&](const char* current, usize current_length) {
        // trim
        usize start = 0;
        while (start < current_length &&
               (current[start] == ' ' || current[start] == '\t' ||
                current[start] == '\r')) {
            ++start;
        }
        usize end = current_length;
        while (end > start &&
               (current[end - 1] == ' ' || current[end - 1] == '\t' ||
                current[end - 1] == '\r')) {
            --end;
        }
        if (end <= start) return;
        if (current[start] == '#') return;
        // split at =
        usize eq = start;
        while (eq < end && current[eq] != '=') ++eq;
        if (eq >= end) return;
        usize key_end = eq;
        while (key_end > start &&
               (current[key_end - 1] == ' ' || current[key_end - 1] == '\t')) {
            --key_end;
        }
        usize value_start = eq + 1;
        while (value_start < end &&
               (current[value_start] == ' ' || current[value_start] == '\t')) {
            ++value_start;
        }
        char key[32];
        char value[96];
        const usize key_length = key_end - start;
        const usize value_length = end - value_start;
        if (key_length == 0 || key_length + 1 > sizeof(key)) return;
        if (value_length + 1 > sizeof(value)) return;
        memcpy(key, current + start, key_length);
        key[key_length] = '\0';
        memcpy(value, current + value_start, value_length);
        value[value_length] = '\0';

        if (strcmp(key, "USER") == 0) {
            copy_text(out.user, sizeof(out.user), value);
        } else if (strcmp(key, "GROUP") == 0) {
            Level level = Level::User;
            if (level_from_name(value, level)) out.level = level;
            else {
                // mark invalid by clearing user later? keep parsed but may fail validation
                out.user[0] = '\0';
                out.valid = false;
            }
        } else if (strcmp(key, "SHELL") == 0) {
            copy_text(out.shell, sizeof(out.shell), value);
        }
    };

    for (usize i = 0; i < length; ++i) {
        const char c = text[i];
        if (c == '\n') {
            finish_line(line, line_length);
            line_length = 0;
            continue;
        }
        if (line_length + 1 < sizeof(line)) line[line_length++] = c;
    }
    if (line_length > 0) finish_line(line, line_length);

    out.valid = out.user[0] != '\0' && valid_name(out.user);
}

} // namespace

Session& session() { return g_session; }

void initialize() {
    g_session.level = Level::Root;
    g_session.authenticated = false;
    copy_text(g_session.name, sizeof(g_session.name), "root");
}

const char* level_name(Level level) {
    switch (level) {
        case Level::Wss:      return "wss";
        case Level::Root:     return "root";
        case Level::User:     return "user";
        case Level::LiteUser: return "lite-user";
    }
    return "unknown";
}

const char* level_group(Level level) {
    switch (level) {
        case Level::Wss:      return WSS_GROUP;
        case Level::Root:     return "root";
        case Level::User:     return "user";
        case Level::LiteUser: return "lite-user";
    }
    return "user";
}

bool level_from_name(const char* text, Level& out) {
    if (text == nullptr) return false;
    if (strcmp(text, "lite-user") == 0 || strcmp(text, "lite") == 0) {
        out = Level::LiteUser;
        return true;
    }
    if (strcmp(text, "user") == 0) {
        out = Level::User;
        return true;
    }
    if (strcmp(text, "root") == 0) {
        out = Level::Root;
        return true;
    }
    if (strcmp(text, "wss") == 0 || strcmp(text, "sys_acc") == 0) {
        out = Level::Wss;
        return true;
    }
    return false;
}

const char* store_base() { return g_store_base; }

bool accounts_present() {
    StoreGuard guard;
    refresh_store_base();
    return count_accounts(g_store_base) != 0;
}

bool mount_store() {
    if (g_session.level < Level::Root) return false;
    // The live installation media carries the payload at /install_files.  Do
    // not adopt a target disk's account store while the installer is running.
    if (vfs::resolve("/install_files/payload") != nullptr) return false;

    refresh_store_base();
    if (accounts_present()) {
        log::printf("[users] account store present at %s\n", g_store_base);
        return true;
    }

    if (block::count() == 0) return false;
    if (vfs::resolve(STORE_PATH) == nullptr && !vfs::create_directory(STORE_PATH)) {
        return false;
    }

    // Backward compat: old installs kept account records at the p2 volume root.
    // Mount p2 at /sys/users only when that root contains the old marker.
    for (usize disk = 0; disk < block::count(); ++disk) {
        fat32::PartitionInfo parts[8];
        u32 count = 0;
        if (!fat32::list_partitions(disk, parts, 8, &count) || count < 2) {
            continue;
        }
        if (!parts[1].basic_data) continue;
        if (!fat32::mount_partition_at(disk, 2, STORE_PATH)) continue;

        char marker[PATH_CAPACITY];
        const bool has_new = join(STORE_PATH, STORE_MARKER, marker, sizeof(marker)) &&
                             vfs::resolve(marker) != nullptr;
        const bool has_old = has_old_root_store();
        if (has_new || has_old || count_accounts(STORE_PATH) != 0) {
            refresh_store_base();
            log::printf("[users] account store mounted from disk %llu partition 2\n",
                        static_cast<unsigned long long>(disk));
            return true;
        }
        fat32::unmount_at(STORE_PATH);
    }
    refresh_store_base();
    return false;
}

bool login(const char* name, const char* password) {
    if (name == nullptr || password == nullptr) return false;

    Level level = Level::Root;
    char authenticated_name[NAME_CAPACITY];
    {
        StoreGuard guard; // account files are only readable with full access
        refresh_store_base();
        Record record;
        if (!find_record(g_store_base, name, record)) return false;
        if (!verify_password(record, password)) return false;
        level = record.level;
        copy_text(authenticated_name, sizeof(authenticated_name), record.name);
    }

    g_session.level = level;
    g_session.authenticated = true;
    copy_text(g_session.name, sizeof(g_session.name), authenticated_name);
    return true;
}

bool load_boot_config() {
    g_boot_config = BootConfig{};
    const char* path = CONFIG_PATH;
    vfs::Node* node = vfs::resolve(path);
    if (node == nullptr || node->type != vfs::NodeType::File ||
        node->data == nullptr) {
        return false;
    }
    parse_boot_config_text(reinterpret_cast<const char*>(node->data),
                           node->size, g_boot_config);
    if (!g_boot_config.valid) return false;

    // Config must name an existing account.  Read under StoreGuard because
    // /sys/users may be unreadable to non-root sessions.
    StoreGuard guard;
    refresh_store_base();
    Record record;
    if (!find_record(g_store_base, g_boot_config.user, record)) {
        g_boot_config.valid = false;
        return false;
    }
    // Use the account's actual level/group as the authoritative level.
    g_boot_config.level = record.level;
    copy_text(g_boot_config.user, sizeof(g_boot_config.user), record.name);
    log::printf("[users] active config: user=%s group=%s shell=%s\n",
                g_boot_config.user, level_name(g_boot_config.level),
                g_boot_config.shell[0] != '\0' ? g_boot_config.shell : "(default)");
    return true;
}

bool has_boot_config() { return g_boot_config.valid; }
const char* configured_user() { return g_boot_config.user; }
Level configured_level() { return g_boot_config.level; }
const char* configured_shell() { return g_boot_config.shell; }

void format_prompt(const char* user, Level level, const char* shell_template,
                   char* out, usize capacity) {
    if (out == nullptr || capacity == 0) return;
    out[0] = '\0';
    const char* name = (user != nullptr && user[0] != '\0') ? user : "user";
    const char* group = level_name(level);
    const char* tmpl = (shell_template != nullptr) ? shell_template : "";

    char expanded[128];
    usize length = 0;
    expanded[0] = '\0';
    bool has_user = false;
    for (usize i = 0; tmpl[i] != '\0' && length + 1 < sizeof(expanded); ++i) {
        if (tmpl[i] == '%' && tmpl[i + 1] == 'u') {
            const usize n = strlen(name);
            if (length + n >= sizeof(expanded)) break;
            memcpy(expanded + length, name, n);
            length += n;
            expanded[length] = '\0';
            has_user = true;
            ++i;
            continue;
        }
        if (tmpl[i] == '%' && tmpl[i + 1] == 'g') {
            const usize n = strlen(group);
            if (length + n >= sizeof(expanded)) break;
            memcpy(expanded + length, group, n);
            length += n;
            expanded[length] = '\0';
            ++i;
            continue;
        }
        expanded[length++] = tmpl[i];
        expanded[length] = '\0';
    }

    if (length == 0) {
        const char* prefix = (level == Level::Root || level == Level::Wss) ? "#" : "~";
        const usize p = strlen(prefix);
        const usize n = strlen(name);
        if (p + n + 1 > capacity) return;
        memcpy(out, prefix, p);
        memcpy(out + p, name, n);
        out[p + n] = '\0';
        return;
    }

    if (!has_user && !contains_username(expanded, name)) {
        const usize n = strlen(name);
        if (length + n < sizeof(expanded)) {
            memcpy(expanded + length, name, n);
            length += n;
            expanded[length] = '\0';
        }
    }

    const usize n = strlen(expanded);
    const usize copy_len = n + 1 <= capacity ? n : capacity - 1;
    memcpy(out, expanded, copy_len);
    out[copy_len] = '\0';
}

static bool is_live_media() {
    if (vfs::resolve("/install_files/payload") != nullptr) return true;
    if (vfs::resolve("/install_files") != nullptr) return true;
    return false;
}

static bool has_letter_and_digit(const char* text) {
    bool has_letter = false;
    bool has_digit = false;
    for (usize i = 0; text[i] != '\0'; ++i) {
        const char c = text[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) has_letter = true;
        if (c >= '0' && c <= '9') has_digit = true;
    }
    return has_letter && has_digit;
}

static bool create_account_internal(const char* base, Level level, const char* name,
                                    const char* password, char* error,
                                    usize capacity, bool require_root) {
    const auto fail = [error, capacity](const char* message) {
        if (error != nullptr) copy_text(error, capacity, message);
        return false;
    };

    if (require_root && !require(Level::Root)) return fail("permission denied");
    if (base == nullptr || base[0] != '/') return fail("invalid store path");
    if (!is_data_store(base)) {
        return fail("account store must be under /sys/users, /mnt or /data");
    }
    if (!valid_name(name)) return fail("invalid user name");

    const usize password_length = password == nullptr ? 0 : strlen(password);
    if (level == Level::Wss) {
        if (password_length != 12) {
            return fail("wss password must be exactly 12 characters");
        }
    } else if (level == Level::Root) {
        if (password_length < 4 || !has_letter_and_digit(password)) {
            return fail("root password must be at least 4 chars with letters and digits");
        }
    } else {
        // user/lite-user may have no password.
        if (password_length > 0 && password_length < 1) {
            return fail("invalid password");
        }
    }
    if (password_length > PASSWORD_CAPACITY) return fail("password too long");

    StoreGuard guard;

    Record existing;
    if (find_record(base, name, existing)) return fail("user already exists");

    if (level == Level::Wss) {
        char group_path[PATH_CAPACITY];
        if (!join(base, WSS_GROUP, group_path, sizeof(group_path))) {
            return fail("path too long");
        }
        vfs::Node* group = vfs::resolve(group_path);
        if (group != nullptr && group->type == vfs::NodeType::Directory &&
            group->first_child != nullptr) {
            return fail("a wss account already exists");
        }
    }

    u8 salt[SALT_BYTES];
    random_bytes(salt, sizeof(salt));
    char salt_hex[SALT_BYTES * 2 + 1];
    hex_encode(salt, sizeof(salt), salt_hex);

    u8 material[SALT_BYTES + PASSWORD_CAPACITY];
    memcpy(material, salt, SALT_BYTES);
    if (password_length != 0) {
        memcpy(material + SALT_BYTES, password, password_length);
    }

    u8 digest[64];
    usize digest_length = 0;
    const char* algorithm = "sha256";
    if (level == Level::Wss) {
        crypto::sha512(material, SALT_BYTES + password_length, digest);
        digest_length = 64;
        algorithm = "sha512";
    } else {
        crypto::sha256(material, SALT_BYTES + password_length, digest);
        digest_length = 32;
    }
    char hash_hex[129];
    hex_encode(digest, digest_length, hash_hex);

    char record[320];
    record[0] = '\0';
    usize length = 0;
    if (!append(record, sizeof(record), length, "name=") ||
        !append(record, sizeof(record), length, name) ||
        !append(record, sizeof(record), length, "\nlevel=") ||
        !append(record, sizeof(record), length, level_name(level)) ||
        !append(record, sizeof(record), length, "\nalg=") ||
        !append(record, sizeof(record), length, algorithm) ||
        !append(record, sizeof(record), length, "\nsalt=") ||
        !append(record, sizeof(record), length, salt_hex) ||
        !append(record, sizeof(record), length, "\nhash=") ||
        !append(record, sizeof(record), length, hash_hex) ||
        !append(record, sizeof(record), length, "\n")) {
        return fail("record too large");
    }

    char group_path[PATH_CAPACITY];
    char path[PATH_CAPACITY];
    if (!join(base, level_group(level), group_path, sizeof(group_path)) ||
        !join(group_path, name, path, sizeof(path)) ||
        !append(path, sizeof(path), length = strlen(path), ".usr")) {
        return fail("path too long");
    }

    if (!vfs::create_directory(base)) return fail("cannot create account store");
    if (!vfs::create_directory(group_path)) return fail("cannot create group");
    if (!vfs::write_file(path, record, strlen(record), false)) {
        return fail("cannot write account record");
    }
    vfs::Node* node = vfs::resolve(path);
    if (node != nullptr) vfs::chmod_node(node, 0600);

    char marker[PATH_CAPACITY];
    if (join(base, STORE_MARKER, marker, sizeof(marker)) &&
        vfs::resolve(marker) == nullptr) {
        vfs::write_file(marker, MARKER_TEXT, strlen(MARKER_TEXT), false);
    }

    if (error != nullptr) error[0] = '\0';
    return true;
}

static void setup_tui() {
    // Minimal first-boot account setup when no accounts exist.
    log::printf("\n=== WnkaOS User Setup ===\n");
    log::printf("No user accounts found. Create at least one account.\n");
    log::printf("Groups: root, user, lite-user, wss\n");
    log::printf("Rules: root >=4 chars (letters+digits), user/lite-user may be empty,\n");
    log::printf("       wss must be exactly 12 chars.\n");

    for (;;) {
        char name[NAME_CAPACITY];
        char group[32];
        char password[PASSWORD_CAPACITY + 1];
        char confirm[PASSWORD_CAPACITY + 1];

        log::printf("\nNew user name (empty to finish): ");
        read_line(name, sizeof(name), false);
        if (name[0] == '\0') {
            if (accounts_present()) break;
            log::printf("At least one account is required.\n");
            continue;
        }

        log::printf("Group [root/user/lite-user/wss]: ");
        read_line(group, sizeof(group), false);
        if (group[0] == '\0') copy_text(group, sizeof(group), "user");
        Level level = Level::User;
        if (!level_from_name(group, level)) {
            log::printf("Unknown group '%s'.\n", group);
            continue;
        }

        log::printf("Password (empty allowed for user/lite-user): ");
        read_line(password, sizeof(password), true);
        log::printf("Confirm password: ");
        read_line(confirm, sizeof(confirm), true);
        if (strcmp(password, confirm) != 0) {
            log::printf("Passwords do not match.\n");
            continue;
        }

        char error[128];
        error[0] = '\0';
        refresh_store_base();
        if (!create_account_internal(g_store_base, level, name, password, error,
                                     sizeof(error), false)) {
            log::printf("Cannot create account: %s\n",
                        error[0] != '\0' ? error : "error");
            continue;
        }
        log::printf("Account '%s' (%s) created.\n", name, level_name(level));

        log::printf("Create another account? [y/N]: ");
        char answer[8];
        read_line(answer, sizeof(answer), false);
        if (answer[0] != 'y' && answer[0] != 'Y') break;
    }
}

bool login_prompt() {
    // Live installation media boots without account passthrough.
    if (is_live_media()) {
        g_session.level = Level::Root;
        g_session.authenticated = false;
        copy_text(g_session.name, sizeof(g_session.name), "wnka");
        log::printf("\nWnkaOS live session (wnka)\n");
        return true;
    }

    while (!accounts_present()) {
        setup_tui();
        if (!accounts_present()) {
            // No account store or no account created: do not fall through to
            // an unauthenticated shell on an installed system.
            log::printf("Login unavailable: no user accounts.\n");
            sleep_ms(1000);
        }
    }

    // Config is loaded for prompt defaults/shell, but login always asks for
    // the user name first.
    if (!g_boot_config.loaded) load_boot_config();

    log::printf("\nWnkaOS login\n");
    for (;;) {
        char name[NAME_CAPACITY];
        char password[PASSWORD_CAPACITY + 1];

        log::printf("WnkaOS User: ");
        read_line(name, sizeof(name), false);
        if (name[0] == '\0') continue;

        log::printf("Password: ");
        read_line(password, sizeof(password), true);

        if (login(name, password)) {
            log::printf("Welcome, %s (%s).\n", g_session.name,
                        level_name(g_session.level));
            return true;
        }
        log::printf("Login incorrect.\n");
        sleep_ms(700);
    }
}

bool create_account(const char* base, Level level, const char* name,
                    const char* password, char* error, usize capacity) {
    // The live/unauthenticated session can only create accounts through the
    // controlled first-boot setup path; normal callers still require root.
    const bool require_root = g_session.authenticated;
    return create_account_internal(base, level, name, password, error, capacity,
                                   require_root);
}

bool can_access(Level level, const char* user, const char* path,
                Access access) {
    // Kernel bring-up and the live installer run before login; they keep the
    // unrestricted internal session so the standard layout can be created and
    // the installer can write the target disk.
    if (!g_session.authenticated) return true;

    char absolute[PATH_CAPACITY];
    if (!normalize(path, absolute)) return false;

    if (level == Level::Wss) return true;

    // The security service store is invisible to everybody else.
    if (path_under(absolute, "/sys/users/sys_acc")) return false;

    const bool read_only = access == Access::Read || access == Access::Execute;

    if (user != nullptr && owner_of_home(absolute, user)) return true;

    // Other users' homes: root may inspect, nobody below may.
    if (strcmp(absolute, "/home") == 0 ||
        strcmp(absolute, "/sys/users/home") == 0) {
        return true;
    }
    if (path_under(absolute, "/home") ||
        path_under(absolute, "/sys/users/home")) {
        return read_only && level >= Level::Root;
    }

    // Account database: root manages non-wss records.
    if (path_under(absolute, "/sys/users")) return level >= Level::Root;

    if (path_under(absolute, "/root")) return level >= Level::Root;

    if (is_immutable_system(absolute)) {
        // Executables and libraries are world-readable; only wss may modify.
        return read_only;
    }

    if (path_under(absolute, "/log")) {
        return read_only || level >= Level::Root;
    }

    // Character devices enforce their own read/write capabilities.
    if (path_under(absolute, "/dev")) return true;

    if (path_under(absolute, "/tmp")) {
        return read_only || level >= Level::User;
    }

    if (is_shared_data(absolute)) {
        return read_only || level >= Level::User;
    }

    if (read_only) return true;
    return level >= Level::Root;
}

bool check_path(const char* path, Access access) {
    return can_access(g_session.level, g_session.name, path, access);
}

bool require(Level minimum) { return g_session.level >= minimum; }

usize list_accounts(const char* base) {
    StoreGuard guard;
    static const Level levels[] = {Level::Root, Level::User, Level::LiteUser,
                                   Level::Wss};
    usize total = 0;
    char path[PATH_CAPACITY];
    for (Level level : levels) {
        if (!join(base, level_group(level), path, sizeof(path))) continue;
        vfs::Node* directory = vfs::resolve(path);
        if (directory == nullptr || directory->type != vfs::NodeType::Directory) {
            continue;
        }
        for (vfs::Node* child = directory->first_child; child != nullptr;
             child = child->next_sibling) {
            if (child->type != vfs::NodeType::File) continue;
            const usize length = strlen(child->name);
            if (length <= 4 || strcmp(child->name + length - 4, ".usr") != 0) {
                continue;
            }
            char file_path[PATH_CAPACITY];
            if (!join(path, child->name, file_path, sizeof(file_path))) {
                continue;
            }
            vfs::Node* file = vfs::resolve(file_path);
            if (file == nullptr || file->data == nullptr) continue;
            Record record;
            if (!parse_record(reinterpret_cast<const char*>(file->data),
                              file->size, record)) {
                continue;
            }
            log::printf("[%s] %s\n", level_name(record.level), record.name);
            ++total;
        }
    }
    if (total == 0) log::printf("(no accounts)\n");
    return total;
}

} // namespace users
