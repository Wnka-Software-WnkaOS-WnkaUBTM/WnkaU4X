/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "core/wpm.h"

#include "core/log.h"
#include "core/string.h"
#include "core/users.h"
#include "fs/vfs.h"
#include "mm/mm.h"

namespace wpm {
namespace {

constexpr usize MAX_PKG = 1024 * 1024; // 1 MiB package metadata/read limit
constexpr usize LINE_MAX = 256;
constexpr usize VAL_MAX = 192;

struct PkgInfo {
    char name[64];
    char version[32];
    char arch[32];
    char multi_arch[8];
    char install_path[128];
    char deps[192];
    char min_ram_mb[16];
    char min_disk_mb[16];
    char console[8];
    char gui[8];
    char show_logs[8];
    char compile[8];
    char terminate_on_finish[8];
    char extra_archives[16]; // ask|auto|none
    char on_missing_dep[16];  // stop|warn|ignore
    char on_arch_mismatch[16]; // stop|warn
    char main[128];
    char desc[192];
};

void set_default(PkgInfo& p) {
    memset(&p, 0, sizeof(p));
    strcpy(p.install_path, "/bin");
    strcpy(p.arch, "x86_64-v1");
    strcpy(p.multi_arch, "0");
    strcpy(p.console, "1");
    strcpy(p.gui, "0");
    strcpy(p.show_logs, "1");
    strcpy(p.compile, "0");
    strcpy(p.terminate_on_finish, "0");
    strcpy(p.extra_archives, "ask");
    strcpy(p.on_missing_dep, "stop");
    strcpy(p.on_arch_mismatch, "stop");
    strcpy(p.main, "install.sh");
}

void copy_field(char* dst, usize cap, const char* src) {
    if (cap == 0) return;
    usize i = 0;
    while (src[i] != '\0' && i + 1 < cap) { dst[i] = src[i]; ++i; }
    dst[i] = '\0';
}

char* trim(char* s) {
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') ++s;
    char* e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) --e;
    *e = '\0';
    return s;
}

bool streq(const char* a, const char* b) { return strcmp(a, b) == 0; }

void sappend(char* dst, usize cap, const char* src) {
    usize d = strlen(dst);
    usize i = 0;
    while (src[i] != '\0' && d + 1 < cap) { dst[d++] = src[i++]; }
    dst[d] = '\0';
}



void apply_kv(PkgInfo& p, const char* key, const char* val) {
    if (streq(key, "name")) copy_field(p.name, sizeof(p.name), val);
    else if (streq(key, "version")) copy_field(p.version, sizeof(p.version), val);
    else if (streq(key, "arch")) copy_field(p.arch, sizeof(p.arch), val);
    else if (streq(key, "multi_arch")) copy_field(p.multi_arch, sizeof(p.multi_arch), val);
    else if (streq(key, "install_path") || streq(key, "installpath")) copy_field(p.install_path, sizeof(p.install_path), val);
    else if (streq(key, "requires") || streq(key, "deps")) copy_field(p.deps, sizeof(p.deps), val);
    else if (streq(key, "min_ram_mb")) copy_field(p.min_ram_mb, sizeof(p.min_ram_mb), val);
    else if (streq(key, "min_disk_mb")) copy_field(p.min_disk_mb, sizeof(p.min_disk_mb), val);
    else if (streq(key, "console")) copy_field(p.console, sizeof(p.console), val);
    else if (streq(key, "gui")) copy_field(p.gui, sizeof(p.gui), val);
    else if (streq(key, "show_logs")) copy_field(p.show_logs, sizeof(p.show_logs), val);
    else if (streq(key, "compile")) copy_field(p.compile, sizeof(p.compile), val);
    else if (streq(key, "terminate_on_finish")) copy_field(p.terminate_on_finish, sizeof(p.terminate_on_finish), val);
    else if (streq(key, "extra_archives")) copy_field(p.extra_archives, sizeof(p.extra_archives), val);
    else if (streq(key, "on_missing_dep")) copy_field(p.on_missing_dep, sizeof(p.on_missing_dep), val);
    else if (streq(key, "on_arch_mismatch")) copy_field(p.on_arch_mismatch, sizeof(p.on_arch_mismatch), val);
    else if (streq(key, "main")) copy_field(p.main, sizeof(p.main), val);
    else if (streq(key, "desc") || streq(key, "description")) copy_field(p.desc, sizeof(p.desc), val);
}

bool parse_wpkinf(const char* text, usize len, PkgInfo& out) {
    set_default(out);
    usize i = 0;
    while (i < len) {
        usize line_end = i;
        while (line_end < len && text[line_end] != '\n') ++line_end;
        char line[LINE_MAX];
        usize n = line_end - i;
        if (n >= sizeof(line)) n = sizeof(line) - 1;
        memcpy(line, text + i, n);
        line[n] = '\0';
        char* s = trim(line);
        if (s[0] != '\0' && s[0] != '#') {
            char* eq = nullptr;
            for (char* p = s; *p; ++p) { if (*p == '=') { eq = p; break; } }
            if (eq != nullptr) {
                *eq = '\0';
                char* key = trim(s);
                char* val = trim(eq + 1);
                apply_kv(out, key, val);
            }
        }
        i = (line_end < len) ? (line_end + 1) : line_end;
    }
    return out.name[0] != '\0';
}

void print_info(const PkgInfo& p) {
    log::printf("wpm package info (.wpkinf)\n");
    log::printf("  name: %s\n", p.name[0] ? p.name : "(missing)");
    log::printf("  version: %s\n", p.version[0] ? p.version : "(none)");
    log::printf("  arch: %s (multi_arch=%s)\n", p.arch, p.multi_arch);
    log::printf("  install_path: %s\n", p.install_path);
    log::printf("  main: %s\n", p.main);
    log::printf("  requires: %s\n", p.deps[0] ? p.deps : "(none)");
    log::printf("  min_ram_mb: %s\n", p.min_ram_mb[0] ? p.min_ram_mb : "(none)");
    log::printf("  min_disk_mb: %s\n", p.min_disk_mb[0] ? p.min_disk_mb : "(none)");
    log::printf("  console: %s  gui: %s\n", p.console, p.gui);
    log::printf("  show_logs: %s  compile: %s  terminate_on_finish: %s\n",
                p.show_logs, p.compile, p.terminate_on_finish);
    log::printf("  extra_archives: %s\n", p.extra_archives);
    log::printf("  on_missing_dep: %s  on_arch_mismatch: %s\n", p.on_missing_dep, p.on_arch_mismatch);
    log::printf("  desc: %s\n", p.desc[0] ? p.desc : "(none)");
}

constexpr usize TAR_BLOCK = 512;

bool tar_is_zero(const u8* b) {
    for (usize i = 0; i < TAR_BLOCK; ++i) if (b[i] != 0) return false;
    return true;
}
bool tar_octal(const u8* b, usize off, usize len, usize& out) {
    usize i = off, end = off + len;
    while (i < end && (b[i] == ' ' || b[i] == '\0')) ++i;
    usize v = 0; bool any = false;
    for (; i < end; ++i) {
        u8 c = b[i];
        if (c == '\0' || c == ' ') break;
        if (c < '0' || c > '7') return false;
        v = (v << 3) + static_cast<usize>(c - '0');
        any = true;
    }
    if (!any) return false;
    out = v; return true;
}
bool tar_checksum_ok(const u8* b) {
    usize stored = 0; if (!tar_octal(b, 148, 8, stored)) return false;
    usize sum = 0;
    for (usize i = 0; i < TAR_BLOCK; ++i) sum += (i >= 148 && i < 156) ? static_cast<u8>(' ') : b[i];
    return sum == stored;
}
bool tar_valid(const u8* b) {
    if (memcmp(b + 257, "ustar", 5) != 0) return false;
    return tar_checksum_ok(b);
}
usize tar_size(const u8* b) { usize s = 0; if (!tar_octal(b, 124, 12, s)) return 0; return s; }
bool tar_regular(const u8* b) { const u8 t = b[156]; return t == '0' || t == '\0'; }
void tar_name(const u8* b, char* out, usize cap) {
    usize pos = 0;
    usize prefix_len = 0;
    while (prefix_len < 155 && b[345 + prefix_len] != 0) ++prefix_len;
    if (prefix_len != 0 && prefix_len + 2 < cap) {
        memcpy(out, b + 345, prefix_len); pos = prefix_len; out[pos++] = '/';
    }
    usize name_len = 0;
    while (name_len < 100 && b[name_len] != 0 && pos + 1 < cap) {
        out[pos++] = static_cast<char>(b[name_len]); ++name_len;
    }
    out[pos] = '\0';
}

struct TarEntry {
    char name[256];
    const u8* data = nullptr;
    usize size = 0;
    bool regular = false;
};

bool tar_find(const u8* buf, usize len, const char* want, TarEntry& out) {
    usize off = 0;
    while (off + TAR_BLOCK <= len) {
        const u8* b = buf + off;
        if (tar_is_zero(b)) return false;
        if (!tar_valid(b)) return false;
        usize sz = tar_size(b);
        char name[256];
        tar_name(b, name, sizeof(name));
        const u8* data = b + TAR_BLOCK;
        if (reinterpret_cast<const u8*>(data) + sz > buf + len) return false;
        if (strcmp(name, want) == 0) {
            copy_field(out.name, sizeof(out.name), name);
            out.data = data;
            out.size = sz;
            out.regular = tar_regular(b);
            return true;
        }
        usize padded = ((sz + TAR_BLOCK - 1) / TAR_BLOCK) * TAR_BLOCK;
        usize next = off + TAR_BLOCK + padded;
        if (next <= off || next > len) return false;
        off = next;
    }
    return false;
}

bool read_vfs_file(const char* path, const u8*& out, usize& size) {
    out = nullptr; size = 0;
    vfs::Node* node = vfs::resolve(path);
    if (node == nullptr || node->type != vfs::NodeType::File || node->data == nullptr) {
        log::printf("wpm: cannot read file: %s\n", path);
        return false;
    }
    out = node->data;
    size = node->size;
    return true;
}

bool load_pkg_info_from_tar(const char* pkg_path, PkgInfo& info, char* err, usize err_cap) {
    if (err_cap) err[0] = '\0';
    const u8* data = nullptr; usize size = 0;
    if (!read_vfs_file(pkg_path, data, size)) {
        copy_field(err, err_cap, "package file not found/readable");
        return false;
    }
    TarEntry e{};
    // try common names
    const char* names[] = { "package.wpkinf", "./package.wpkinf", "pkg.wpkinf", "./pkg.wpkinf" };
    bool found = false;
    for (const char* n : names) { if (tar_find(data, size, n, e)) { found = true; break; } }
    if (!found) {
        // fallback: scan for any *.wpkinf
        usize off = 0;
        while (off + TAR_BLOCK <= size) {
            const u8* b = data + off;
            if (tar_is_zero(b)) break;
            if (!tar_valid(b)) break;
            usize sz = tar_size(b);
            char name[256]; tar_name(b, name, sizeof(name));
            const u8* payload = b + TAR_BLOCK;
            if (payload + sz > data + size) break;
            const char* dot = nullptr;
            for (const char* p = name; *p; ++p) if (*p == '.') dot = p;
            if (dot && strcmp(dot, ".wpkinf") == 0 && tar_regular(b)) {
                e.data = payload; e.size = sz; copy_field(e.name, sizeof(e.name), name); e.regular = true; found = true; break;
            }
            usize padded = ((sz + TAR_BLOCK - 1) / TAR_BLOCK) * TAR_BLOCK;
            usize next = off + TAR_BLOCK + padded;
            if (next <= off || next > size) break;
            off = next;
        }
    }
    if (!found) { copy_field(err, err_cap, ".wpkinf not found in package"); return false; }
    if (!parse_wpkinf(reinterpret_cast<const char*>(e.data), e.size, info)) {
        copy_field(err, err_cap, "invalid .wpkinf (missing name)"); return false;
    }
    return true;
}

void ensure_dir(const char* path) { (void)vfs::create_directory(path); }

void ensure_parent_dirs(const char* path) {
    char tmp[256];
    copy_field(tmp, sizeof(tmp), path);
    for (usize i = 1; tmp[i] != '\0'; ++i) {
        if (tmp[i] == '/') { tmp[i] = '\0'; (void)vfs::create_directory(tmp); tmp[i] = '/'; }
    }
}

bool write_installed_record(const PkgInfo& info) {
    ensure_dir("/sys");
    ensure_dir("/sys/wpm");
    ensure_dir("/sys/wpm/installed");
    char path[192];
    strcpy(path, "/sys/wpm/installed/");
    // append name
    usize p = strlen(path);
    usize i = 0;
    while (info.name[i] && p + 1 < sizeof(path) - 8) { path[p++] = info.name[i++]; }
    path[p] = '\0';
    sappend(path, sizeof(path), ".wpkinf");
    // rebuild a canonical wpkinf text
    char buf[1024];
    usize n = 0;
    auto app = [&](const char* s) { while (*s && n + 1 < sizeof(buf)) buf[n++] = *s++; };
    auto kv = [&](const char* k, const char* v) { app(k); app("="); app(v); app("\n"); };
    kv("name", info.name); kv("version", info.version); kv("arch", info.arch);
    kv("install_path", info.install_path); kv("main", info.main);
    kv("requires", info.deps); kv("desc", info.desc);
    buf[n] = '\0';
    return vfs::write_file(path, buf, n, false);
}

bool arch_supported(const char* pkg_arch) {
    if (pkg_arch == nullptr || pkg_arch[0] == '\0') return true;
    if (streq(pkg_arch, "any") || streq(pkg_arch, "x86_64") || streq(pkg_arch, "x86_64-v1")) return true;
    // v2/v3/v4: accept for now but warn via return true? Better check CPU flags when available.
    // We don't have a full v-level detector here; be permissive and print note.
    if (streq(pkg_arch, "x86_64-v2") || streq(pkg_arch, "x86_64-v3") || streq(pkg_arch, "x86_64-v4")) return true;
    return false;
}

bool dep_installed(const char* name) {
    char path[192];
    strcpy(path, "/sys/wpm/installed/");
    sappend(path, sizeof(path), name);
    sappend(path, sizeof(path), ".wpkinf");
    vfs::Node* n = vfs::resolve(path);
    return n != nullptr && n->type == vfs::NodeType::File;
}

bool check_requires(const PkgInfo& info, bool strict) {
    if (info.deps[0] == '\0') return true;
    char tmp[192];
    copy_field(tmp, sizeof(tmp), info.deps);
    // split by comma/space
    char* p = tmp;
    bool ok = true;
    while (*p) {
        while (*p == ' ' || *p == ',' || *p == ';' || *p == '\t') ++p;
        if (*p == '\0') break;
        char* start = p;
        while (*p && *p != ' ' && *p != ',' && *p != ';' && *p != '\t') ++p;
        char saved = *p;
        *p = '\0';
        if (start[0] != '\0' && !dep_installed(start)) {
            log::printf("wpm: missing dependency: %s\n", start);
            ok = false;
        }
        *p = saved;
    }
    if (!ok && strict) {
        log::printf("wpm: dependency check failed (on_missing_dep=%s)\n", info.on_missing_dep);
        return false;
    }
    return true;
}

void cmd_ver() {
    log::printf("wpm (Wnka Packet Manager) v0.01\n");
    log::printf("package format: .wpk (tar) + .wpkinf\n");
}

void cmd_info(const char* pkg_path) {
    PkgInfo info{}; char err[96];
    if (!load_pkg_info_from_tar(pkg_path, info, err, sizeof(err))) {
        log::printf("wpm: %s\n", err[0] ? err : "failed to read package");
        return;
    }
    print_info(info);
}

void cmd_list() {
    ensure_dir("/sys"); ensure_dir("/sys/wpm"); ensure_dir("/sys/wpm/installed");
    vfs::Node* dir = vfs::resolve("/sys/wpm/installed");
    if (dir == nullptr || dir->type != vfs::NodeType::Directory) {
        log::printf("wpm: no installed packages\n");
        return;
    }
    bool any = false;
    for (auto* n = dir->first_child; n != nullptr; n = n->next_sibling) {
        if (n->type != vfs::NodeType::File) continue;
        any = true;
        log::printf(" - %s\n", n->name);
    }
    if (!any) log::printf("wpm: no installed packages\n");
}

void cmd_remove(const char* name, bool remove_sysdeps) {
    if (name == nullptr || name[0] == '\0') { log::printf("wpm remove: missing package name\n"); return; }
    char path[192];
    strcpy(path, "/sys/wpm/installed/");
    sappend(path, sizeof(path), name);
    sappend(path, sizeof(path), ".wpkinf");
    vfs::Node* n = vfs::resolve(path);
    if (n == nullptr) { log::printf("wpm: package not installed: %s\n", name); return; }
    // Read record to know install_path (best effort)
    // We don't track individual files yet; remove record and warn.
    if (!vfs::remove_file(path)) {
        log::printf("wpm: failed to remove record: %s\n", path);
        return;
    }
    log::printf("wpm: removed package record: %s\n", name);
    if (remove_sysdeps) {
        log::printf("wpm: remove-sd: system dependency cleanup not implemented yet (record removed only)\n");
    } else {
        log::printf("wpm: note: installed files are not tracked yet; remove files manually if needed\n");
    }
}

void cmd_install(const char* pkg_path, const Options& opt) {
    PkgInfo info{}; char err[96];
    if (!load_pkg_info_from_tar(pkg_path, info, err, sizeof(err))) {
        log::printf("wpm: %s\n", err[0] ? err : "failed to read package");
        return;
    }
    if (opt.logs) {
        log::printf("wpm: installing %s %s\n", info.name, info.version[0] ? info.version : "");
        log::printf("wpm: arch=%s install_path=%s main=%s\n", info.arch, info.install_path, info.main);
    }
    if (!arch_supported(info.arch)) {
        log::printf("wpm: unsupported/unknown arch in package: %s\n", info.arch);
        if (streq(info.on_arch_mismatch, "stop")) return;
    }
    if (!check_requires(info, streq(info.on_missing_dep, "stop"))) {
        if (streq(info.on_missing_dep, "stop")) return;
    }
    if (streq(info.compile, "1") || streq(info.compile, "true")) {
        log::printf("wpm: package requests compilation; compiler/build step not automatic in v0.01\n");
    }

    // Extract regular files from tar to install_path
    const u8* data = nullptr; usize size = 0;
    if (!read_vfs_file(pkg_path, data, size)) return;
    ensure_dir("/sys"); ensure_dir("/sys/wpm"); ensure_dir("/sys/wpm/installed");
    ensure_dir(info.install_path);
    // also ensure install_path parents
    { char t[256]; copy_field(t, sizeof(t), info.install_path); ensure_parent_dirs(t); ensure_dir(t); }

    usize off = 0; usize installed_files = 0;
    while (off + TAR_BLOCK <= size) {
        const u8* b = data + off;
        if (tar_is_zero(b)) break;
        if (!tar_valid(b)) { log::printf("wpm: bad tar header\n"); return; }
        usize sz = tar_size(b);
        char name[256]; tar_name(b, name, sizeof(name));
        const u8* payload = b + TAR_BLOCK;
        if (payload + sz > data + size) { log::printf("wpm: truncated tar\n"); return; }
        // skip .wpkinf metadata
        const char* dot = nullptr; for (const char* p = name; *p; ++p) if (*p == '.') dot = p;
        bool is_meta = (dot && strcmp(dot, ".wpkinf") == 0);
        if (tar_regular(b) && !is_meta && name[0] != '\0') {
            // build dest path: install_path + "/" + basename(name)
            const char* base = name;
            for (const char* p = name; *p; ++p) if (*p == '/') base = p + 1;
            if (base[0] != '\0') {
                char dest[320];
                copy_field(dest, sizeof(dest), info.install_path);
                usize dl = strlen(dest);
                if (dl > 0 && dest[dl - 1] != '/') { dest[dl++] = '/'; dest[dl] = '\0'; }
                // append base
                usize bi = 0; while (base[bi] && dl + 1 < sizeof(dest)) dest[dl++] = base[bi++]; dest[dl] = '\0';
                ensure_parent_dirs(dest);
                if (!vfs::write_file(dest, reinterpret_cast<const char*>(payload), sz, false)) {
                    log::printf("wpm: failed to write %s\n", dest);
                    return;
                }
                ++installed_files;
                if (opt.logs) log::printf("wpm: installed %s (%u bytes)\n", dest, static_cast<unsigned>(sz));
            }
        }
        usize padded = ((sz + TAR_BLOCK - 1) / TAR_BLOCK) * TAR_BLOCK;
        usize next = off + TAR_BLOCK + padded;
        if (next <= off || next > size) break;
        off = next;
    }

    if (!write_installed_record(info)) {
        log::printf("wpm: warning: failed to write installed record\n");
    }
    log::printf("wpm: done. %u file(s) installed for %s\n", static_cast<unsigned>(installed_files), info.name);
    if (streq(info.terminate_on_finish, "1")) {
        log::printf("wpm: package requests terminate_on_finish (no-op in shell)\n");
    }
}

void print_usage() {
    log::printf("wpm (Wnka Packet Manager) v0.01\n");
    log::printf("Usage: wpm <command> [args] [options]\n");
    log::printf("Commands:\n");
    log::printf("  install <pkg.wpk>        Install package from tar/.wpk\n");
    log::printf("  remove <name>            Remove installed package record\n");
    log::printf("  remove-sd <name>         Remove with system deps (best-effort)\n");
    log::printf("  info <pkg.wpk|name>      Show package/.wpkinf info\n");
    log::printf("  ver                      Show wpm version\n");
    log::printf("  list                     List installed packages\n");
    log::printf("  update                   Update package indexes (stub)\n");
    log::printf("  upgrade <name>           Upgrade package (stub)\n");
    log::printf("  upgrade all system|-UaS  Upgrade system packages (stub)\n");
    log::printf("  back upgrade             Rollback upgrade (stub)\n");
    log::printf("  update-info-data-bases   Update package info DB (stub)\n");
    log::printf("  info mirrors             Show mirrors (stub)\n");
    log::printf("  update mirrors           Update mirrors (stub)\n");
    log::printf("  fix mirrors|mirror       Fix mirrors (stub)\n");
    log::printf("  connect net              Connect network mode (stub)\n");
    log::printf("  unconnect net            Disconnect network mode (stub)\n");
    log::printf("Options: -y  -l  -dl  -aru <day>  -daru\n");
}

bool is_option(const char* s) { return s && s[0] == '-'; }

} // namespace

void run(int argc, char** argv) {
    if (argc < 2) { print_usage(); return; }
    Options opt;
    // collect options
    for (int i = 1; i < argc; ++i) {
        if (streq(argv[i], "-y")) opt.yes = true;
        else if (streq(argv[i], "-l")) { opt.logs = true; opt.no_logs = false; }
        else if (streq(argv[i], "-dl")) { opt.no_logs = true; opt.logs = false; }
        else if (streq(argv[i], "-daru")) opt.disable_auto_update = true;
        else if (streq(argv[i], "-aru")) { opt.auto_update = true; if (i + 1 < argc && !is_option(argv[i+1])) opt.auto_update_day = argv[++i]; }
    }

    // find command (first non-option arg after wpm)
    int cmd_i = 1;
    while (cmd_i < argc && is_option(argv[cmd_i])) {
        if (streq(argv[cmd_i], "-aru") && opt.auto_update_day && cmd_i + 1 < argc && streq(argv[cmd_i+1], opt.auto_update_day)) ++cmd_i;
        ++cmd_i;
    }
    if (cmd_i >= argc) { print_usage(); return; }
    const char* cmd = argv[cmd_i];
    const char* arg1 = (cmd_i + 1 < argc && !is_option(argv[cmd_i + 1])) ? argv[cmd_i + 1] : nullptr;
    const char* arg2 = (cmd_i + 2 < argc && !is_option(argv[cmd_i + 2])) ? argv[cmd_i + 2] : nullptr;

    if (streq(cmd, "ver") || streq(cmd, "--version") || streq(cmd, "-v")) { cmd_ver(); return; }
    if (streq(cmd, "help") || streq(cmd, "--help")) { print_usage(); return; }
    if (streq(cmd, "list")) { cmd_list(); return; }

    if (streq(cmd, "info")) {
        if (arg1 && streq(arg1, "mirrors")) { log::printf("wpm: mirrors: (none configured). Network/mirrors support is planned.\n"); return; }
        if (!arg1) { log::printf("wpm info: missing package file/name\n"); return; }
        // if looks like file path, read it; else show installed record
        if (strchr(arg1, '/') != nullptr || strchr(arg1, '.') != nullptr) { cmd_info(arg1); }
        else {
            char path[192]; strcpy(path, "/sys/wpm/installed/"); sappend(path, sizeof(path), arg1); sappend(path, sizeof(path), ".wpkinf");
            vfs::Node* n = vfs::resolve(path);
            if (!n || n->type != vfs::NodeType::File) { log::printf("wpm: no installed package '%s'\n", arg1); return; }
            PkgInfo info{}; parse_wpkinf(reinterpret_cast<const char*>(n->data), n->size, info);
            print_info(info);
        }
        return;
    }

    if (streq(cmd, "install")) {
        if (!arg1) { log::printf("wpm install: missing package file (.wpk/.tar)\n"); return; }
        cmd_install(arg1, opt);
        return;
    }

    if (streq(cmd, "remove")) {
        if (!arg1) { log::printf("wpm remove: missing package name\n"); return; }
        cmd_remove(arg1, false);
        return;
    }
    if (streq(cmd, "remove-sd")) {
        if (!arg1) { log::printf("wpm remove-sd: missing package name\n"); return; }
        cmd_remove(arg1, true);
        return;
    }

    if (streq(cmd, "update")) { log::printf("wpm: update: package index update not implemented yet (no network/index backend).\n"); return; }
    if (streq(cmd, "upgrade")) {
        if (arg1 && streq(arg1, "all") && arg2 && streq(arg2, "system")) {
            log::printf("wpm: upgrade all system (-UaS): not implemented yet.\n"); return;
        }
        log::printf("wpm: upgrade: not implemented yet (use install with newer package).\n"); return;
    }
    if (streq(cmd, "back")) {
        if (arg1 && streq(arg1, "upgrade")) { log::printf("wpm: back upgrade: rollback not implemented yet.\n"); return; }
    }
    if (streq(cmd, "update-info-data-bases")) { log::printf("wpm: update-info-data-bases: not implemented yet.\n"); return; }
    if (streq(cmd, "update") && arg1 && streq(arg1, "mirrors")) { log::printf("wpm: update mirrors: not implemented yet.\n"); return; }
    if (streq(cmd, "fix")) {
        if (arg1 && (streq(arg1, "mirrors") || streq(arg1, "mirror"))) { log::printf("wpm: fix mirrors: not implemented yet.\n"); return; }
    }
    if (streq(cmd, "connect")) {
        if (arg1 && streq(arg1, "net")) { log::printf("wpm: connect net: network stack not available yet.\n"); return; }
    }
    if (streq(cmd, "unconnect")) {
        if (arg1 && streq(arg1, "net")) { log::printf("wpm: unconnect net: network stack not available yet.\n"); return; }
    }

    // Special flags as commands (-UaS)
    if (streq(cmd, "-UaS")) { log::printf("wpm: upgrade all system (-UaS): not implemented yet.\n"); return; }

    if (opt.disable_auto_update) { log::printf("wpm: -daru: auto-update disabled (stored setting not implemented yet).\n"); return; }
    if (opt.auto_update) { log::printf("wpm: -aru%s%s: auto-update scheduling not implemented yet.\n", opt.auto_update_day ? " " : "", opt.auto_update_day ? opt.auto_update_day : ""); return; }

    log::printf("wpm: unknown command: %s\n", cmd);
    print_usage();
}

} // namespace wpm
