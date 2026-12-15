/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "core/config.h"
#include "core/log.h"
#include "core/string.h"
#include "fs/vfs.h"

namespace {

const char* const kKnown[] = {
    "/cfg/sys/system.conf",
    "/cfg/sys/shell/shell.conf",
    "/cfg/sys/drivers/ps2.conf",
    "/cfg/sys/mouse/mouse.conf",
    "/cfg/sys/gui/gui.conf",
    "/cfg/sys/gui/hotkeys.conf",
};

constexpr usize MAX_FILE = 4096;
constexpr usize LINE_MAX = 192;

char* trim(char* text) {
    while (*text == ' ' || *text == '\t') ++text;
    char* end = text + strlen(text);
    while (end > text && (end[-1] == ' ' || end[-1] == '\t' ||
                          end[-1] == '\r' || end[-1] == '\n')) {
        --end;
    }
    *end = '\0';
    return text;
}

bool truthy(const char* value) {
    return strcmp(value, "1") == 0 || strcmp(value, "true") == 0 ||
           strcmp(value, "TRUE") == 0 || strcmp(value, "yes") == 0 ||
           strcmp(value, "YES") == 0 || strcmp(value, "on") == 0 ||
           strcmp(value, "ON") == 0;
}

bool falsey(const char* value) {
    return strcmp(value, "0") == 0 || strcmp(value, "false") == 0 ||
           strcmp(value, "FALSE") == 0 || strcmp(value, "no") == 0 ||
           strcmp(value, "NO") == 0 || strcmp(value, "off") == 0 ||
           strcmp(value, "OFF") == 0;
}

bool parse_int(const char* text, i32& out) {
    bool negative = false;
    if (*text == '-') {
        negative = true;
        ++text;
    }
    if (*text == '\0') return false;
    i32 value = 0;
    for (; *text != '\0'; ++text) {
        if (*text < '0' || *text > '9') return false;
        value = value * 10 + (*text - '0');
    }
    out = negative ? -value : value;
    return true;
}

} // namespace

namespace config {

usize known_count() { return sizeof(kKnown) / sizeof(kKnown[0]); }

const char* known_path(usize index) {
    return index < known_count() ? kKnown[index] : nullptr;
}

bool read_value(const char* path, const char* key, char* out, usize capacity) {
    if (path == nullptr || key == nullptr || out == nullptr || capacity == 0) {
        return false;
    }
    vfs::Node* node = vfs::resolve(path);
    if (node == nullptr || node->type != vfs::NodeType::File) return false;
    const char* data = reinterpret_cast<const char*>(node->data);
    if (data == nullptr && node->size != 0) return false;

    char line[LINE_MAX];
    usize len = 0;
    for (usize i = 0; i <= node->size; ++i) {
        const char c = i < node->size ? data[i] : '\n';
        if (c != '\n') {
            if (len + 1 < sizeof(line)) line[len++] = c;
            continue;
        }
        line[len] = '\0';
        len = 0;

        char* text = trim(line);
        if (*text == '\0' || *text == '#') continue;
        char* equals = text;
        while (*equals != '\0' && *equals != '=') ++equals;
        if (*equals != '=') continue;
        *equals++ = '\0';
        char* line_key = trim(text);
        char* value = trim(equals);
        if (strcmp(line_key, key) != 0) continue;

        usize value_len = strlen(value);
        if (value_len + 1 > capacity) return false;
        memcpy(out, value, value_len + 1);
        return true;
    }
    return false;
}

bool read_bool(const char* path, const char* key, bool fallback) {
    char value[32];
    if (!read_value(path, key, value, sizeof(value))) return fallback;
    if (truthy(value)) return true;
    if (falsey(value)) return false;
    return fallback;
}

i32 read_int(const char* path, const char* key, i32 fallback) {
    char value[32];
    if (!read_value(path, key, value, sizeof(value))) return fallback;
    i32 result = fallback;
    if (!parse_int(value, result)) return fallback;
    return result;
}

bool write_value(const char* path, const char* key, const char* value) {
    if (path == nullptr || key == nullptr || value == nullptr) return false;

    char output[MAX_FILE];
    usize used = 0;
    bool replaced = false;

    vfs::Node* node = vfs::resolve(path);
    if (node != nullptr && node->type == vfs::NodeType::File) {
        const char* data = reinterpret_cast<const char*>(node->data);
        if (data == nullptr && node->size != 0) return false;
        if (node->size > MAX_FILE / 2) return false;

        char line[LINE_MAX];
        usize len = 0;
        for (usize i = 0; i <= node->size; ++i) {
            const char c = i < node->size ? data[i] : '\n';
            if (c != '\n') {
                if (len + 1 < sizeof(line)) line[len++] = c;
                continue;
            }
            line[len] = '\0';
            len = 0;

            char copy[LINE_MAX];
            usize copy_len = strlen(line);
            memcpy(copy, line, copy_len + 1);

            char* text = trim(copy);
            char* line_key = text;
            char* equals = text;
            while (*equals != '\0' && *equals != '=') ++equals;
            if (*equals == '=') {
                *equals = '\0';
                line_key = trim(text);
            } else {
                line_key = text;
            }

            if (*line_key != '#' && strcmp(line_key, key) == 0) {
                if (replaced) continue; // keep only the first assignment
                replaced = true;
                const usize need = strlen(key) + strlen(value) + 2;
                if (used + need + 1 > sizeof(output)) return false;
                memcpy(output + used, key, strlen(key));
                used += strlen(key);
                output[used++] = '=';
                memcpy(output + used, value, strlen(value));
                used += strlen(value);
                output[used++] = '\n';
            } else {
                const usize need = strlen(line) + 1;
                if (used + need + 1 > sizeof(output)) return false;
                memcpy(output + used, line, need - 1);
                used += need - 1;
                output[used++] = '\n';
            }
        }
    }

    if (!replaced) {
        const usize need = strlen(key) + strlen(value) + 2;
        if (used + need + 1 > sizeof(output)) return false;
        memcpy(output + used, key, strlen(key));
        used += strlen(key);
        output[used++] = '=';
        memcpy(output + used, value, strlen(value));
        used += strlen(value);
        output[used++] = '\n';
    }

    return vfs::write_file(path, output, used, false);
}

void list() {
    log::printf("System configuration files:\n");
    for (usize i = 0; i < known_count(); ++i) {
        vfs::Node* node = vfs::resolve(kKnown[i]);
        const bool exists = node != nullptr && node->type == vfs::NodeType::File;
        log::printf("  %-30s %s\n", kKnown[i], exists ? "present" : "missing");
    }
}

} // namespace config
