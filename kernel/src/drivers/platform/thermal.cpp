/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "drivers/thermal.h"
#include "acpi/acpi.h"
#include "arch/paging.h"
#include "core/log.h"
#include "core/string.h"

namespace {

constexpr u32 AML_BUDGET = 200000;
constexpr usize MAX_ZONES = 8;

struct Reader {
    const u8* data;
    usize length;
    usize position;
    u32 budget;

    bool byte(u8& out) {
        if (position >= length || budget == 0) return false;
        --budget;
        out = data[position++];
        return true;
    }

    bool peek(u8& out) const {
        if (position >= length) return false;
        out = data[position];
        return true;
    }

    bool skip(usize count) {
        if (count > length - position) return false;
        position += count;
        return true;
    }
};

bool is_name_char(u8 c) {
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

bool decode_name_segment(Reader& reader, char* out, usize capacity, usize& used) {
    for (int i = 0; i < 4; ++i) {
        u8 c = 0;
        if (!reader.byte(c)) return false;
        if (used + 1 < capacity) out[used++] = static_cast<char>(c);
    }
    return true;
}

bool decode_name(Reader& reader, char* out, usize capacity) {
    usize used = 0;
    for (int prefix = 0; prefix < 4; ++prefix) {
        u8 c = 0;
        if (!reader.peek(c)) return false;
        if (c == 0x5C || c == 0x5E) { // root / parent prefix
            reader.byte(c);
            continue;
        }
        break;
    }
    u8 c = 0;
    if (!reader.byte(c)) return false;
    if (c == 0x2E) { // dual name path
        if (!decode_name_segment(reader, out, capacity, used)) return false;
        if (used + 1 < capacity) out[used++] = '.';
        return decode_name_segment(reader, out, capacity, used);
    }
    if (c == 0x2F) { // multi name path
        u8 count = 0;
        if (!reader.byte(count) || count == 0 || count > 8) return false;
        for (u8 i = 0; i < count; ++i) {
            if (!decode_name_segment(reader, out, capacity, used)) return false;
            if (used + 1 < capacity) out[used++] = '.';
        }
        return true;
    }
    // A single NameSeg starts with the byte we just consumed.
    if (used + 1 < capacity) out[used++] = static_cast<char>(c);
    for (int i = 1; i < 4; ++i) {
        if (!reader.byte(c)) return false;
        if (used + 1 < capacity) out[used++] = static_cast<char>(c);
    }
    out[used] = '\0';
    return true;
}

bool name_ends_with(const char* name, const char* target) {
    if (name == nullptr || target == nullptr) return false;
    const usize n = strlen(name);
    const usize t = strlen(target);
    return n >= t && memcmp(name + n - t, target, t) == 0;
}

bool decode_integer(Reader& reader, u64& value) {
    u8 opcode = 0;
    if (!reader.byte(opcode)) return false;
    if (opcode == 0x00) { value = 0; return true; }
    if (opcode == 0x01) { value = 1; return true; }
    if (opcode == 0x0A) {
        u8 v = 0;
        if (!reader.byte(v)) return false;
        value = v;
        return true;
    }
    if (opcode == 0x0B || opcode == 0x0C || opcode == 0x0E) {
        const usize width = opcode == 0x0B ? 2 : (opcode == 0x0C ? 4 : 8);
        u64 result = 0;
        for (usize i = 0; i < width; ++i) {
            u8 v = 0;
            if (!reader.byte(v)) return false;
            result |= static_cast<u64>(v) << (i * 8);
        }
        value = result;
        return true;
    }
    return false;
}

bool decode_pkg_length(Reader& reader, u64& length) {
    u8 first = 0;
    if (!reader.byte(first)) return false;
    const u8 byte_count = static_cast<u8>(first >> 6);
    length = first & 0x0Fu;
    if (byte_count == 0) return true;
    if (byte_count > 3) return false;
    length = (first & 0x30u) >> 2;
    for (u8 i = 0; i < byte_count; ++i) {
        u8 v = 0;
        if (!reader.byte(v)) return false;
        length |= static_cast<u64>(v) << (i * 8);
    }
    return true;
}

// Scans a bounded region for ReturnOp followed by an integer constant.
u64 scan_return(Reader& reader, usize end) {
    while (reader.position < end && reader.budget != 0) {
        u8 opcode = 0;
        if (!reader.byte(opcode)) break;
        if (opcode == 0xA4) { // ReturnOp
            u64 value = 0;
            if (decode_integer(reader, value)) return value;
        }
    }
    return 0;
}

bool plausible_kelvin(u64 value) {
    // 0..10000 tenths of Kelvin covers roughly -273 C .. +727 C.
    return value != 0 && value <= 10000;
}

void update_method(thermal::Zone& zone, const char* name, u64 value) {
    if (!plausible_kelvin(value)) return;
    if (name_ends_with(name, "_TMP") && !zone.has_tmp) {
        zone.has_tmp = true;
        zone.tmp = value;
    } else if (name_ends_with(name, "_CRT") && !zone.has_crt) {
        zone.has_crt = true;
        zone.crt = value;
    } else if (name_ends_with(name, "_HOT") && !zone.has_hot) {
        zone.has_hot = true;
        zone.hot = value;
    } else if (name_ends_with(name, "_PSV") && !zone.has_psv) {
        zone.has_psv = true;
        zone.psv = value;
    }
}

void scan_table(const u8* data, usize length, thermal::Zone& zone) {
    Reader reader{data, length, 0, AML_BUDGET};
    while (reader.position + 1 < length && reader.budget != 0) {
        const usize before = reader.position;
        u8 opcode = 0;
        reader.peek(opcode);

        if (opcode == 0x08) { // NameOp: name + integer data object
            reader.byte(opcode);
            char name[32] = {};
            if (decode_name(reader, name, sizeof(name))) {
                u64 value = 0;
                if (decode_integer(reader, value)) {
                    update_method(zone, name, value);
                }
            }
            reader.position = before;
        } else if (opcode == 0x14) { // MethodOp: PkgLength, name, flags, body
            reader.byte(opcode);
            u64 package_length = 0;
            bool ok = decode_pkg_length(reader, package_length);
            char name[32] = {};
            if (ok) ok = decode_name(reader, name, sizeof(name));
            if (ok) {
                u8 flags = 0;
                ok = reader.byte(flags);
            }
            if (ok && package_length > 0) {
                const usize body_end = reader.position + static_cast<usize>(package_length);
                if (body_end <= length) {
                    const u64 value = scan_return(reader, body_end);
                    update_method(zone, name, value);
                    reader.position = body_end;
                } else {
                    reader.position = before;
                }
            } else {
                reader.position = before;
            }
        } else if (opcode >= 'A' && opcode <= 'Z' &&
                   reader.position + 4 <= length) {
            if (data[reader.position] == 'T' && data[reader.position + 1] == 'Z' &&
                is_name_char(data[reader.position + 2]) &&
                is_name_char(data[reader.position + 3])) {
                if (!zone.found) {
                    zone.found = true;
                    for (int i = 0; i < 4; ++i) {
                        zone.name[i] = static_cast<char>(data[reader.position + i]);
                    }
                    zone.name[4] = '\0';
                }
            }
        }
        // Every iteration must make progress, even if decoding failed.
        if (reader.position <= before) reader.position = before + 1;
    }

}

thermal::Zone g_zone;
bool g_detected = false;

} // namespace

namespace thermal {

void detect() {
    if (g_detected) return;
    g_detected = true;

    const u64 dsdt = acpi::fadt().dsdt;
    if (dsdt != 0) {
        usize length = 0;
        paging::map_device(dsdt, 0x1000);
        const auto* header = reinterpret_cast<const acpi::TableHeader*>(dsdt);
        if (header->length >= 36 && header->length < 2u * 1024 * 1024) {
            length = header->length;
            paging::map_device(dsdt, length);
            scan_table(reinterpret_cast<const u8*>(dsdt), length, g_zone);
        }
    }

    const void* tables[8] = {};
    usize lengths[8] = {};
    const usize count = acpi::tables("SSDT", tables, lengths, 8);
    for (usize i = 0; i < count; ++i) {
        scan_table(static_cast<const u8*>(tables[i]), lengths[i], g_zone);
    }

    log::printf("[thermal] %s\n",
                g_zone.found ? "thermal zone detected"
                             : "no ACPI thermal zone in DSDT/SSDT");
}

usize zone_count() { return g_zone.found ? 1 : 0; }

const Zone& zone(usize index) {
    static const Zone empty;
    return index == 0 && g_zone.found ? g_zone : empty;
}

void print() {
    if (!g_zone.found) {
        log::printf("Thermal: no ACPI thermal zone with usable data found\n");
        return;
    }
    log::printf("Thermal zone %s:\n", g_zone.name);
    const char* methods[] = {"_TMP", "_CRT", "_HOT", "_PSV"};
    const bool present[] = {g_zone.has_tmp, g_zone.has_crt, g_zone.has_hot,
                            g_zone.has_psv};
    const u64 values[] = {g_zone.tmp, g_zone.crt, g_zone.hot, g_zone.psv};
    for (int i = 0; i < 4; ++i) {
        if (!present[i]) {
            log::printf("  %s: not provided\n", methods[i]);
            continue;
        }
        const i64 celsius = static_cast<i64>(values[i] / 10) - 273;
        log::printf("  %s: %lld.%u K (%lld C)\n", methods[i],
                    static_cast<long long>(values[i] / 10),
                    static_cast<unsigned>(values[i] % 10),
                    static_cast<long long>(celsius));
    }
}

} // namespace thermal