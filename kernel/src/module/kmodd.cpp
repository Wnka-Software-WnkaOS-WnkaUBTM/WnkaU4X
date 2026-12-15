/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "module/kmodd.h"
#include "arch/paging.h"
#include "core/log.h"
#include "core/string.h"
#include "mm/mm.h"
#include "sysdev/sysdev.h"
#include "task/task.h"

namespace {

constexpr usize PAGE_SIZE = 4096;
constexpr usize MAX_MODULE_SIZE = 16 * PAGE_SIZE;
constexpr usize MAX_MODULE_PAGES = MAX_MODULE_SIZE / PAGE_SIZE;
constexpr u64 FNV_OFFSET = 14695981039346656037ull;
constexpr u64 FNV_PRIME = 1099511628211ull;
constexpr u32 SYSDEV_TYPE_OTHER = 10; // sysdev::Type::Other

// WKMOD header.  `checksum` is FNV-1a over the whole image with bytes 8..15
// zeroed; it detects truncated or corrupted blobs, not malicious ones.
struct WNK_PACKED KmodHeader {
    u8 magic[8];        // "WKMOD\0\0\0"
    u64 checksum;
    u32 abi_version;
    u32 flags;
    u32 total_size;
    u32 header_size;
    u32 text_offset;
    u32 text_size;
    u32 rodata_offset;
    u32 rodata_size;
    u32 data_offset;
    u32 data_size;
    u32 init_offset;
    u32 info_offset;
    u32 cleanup_offset;
    u32 name_offset;
    u32 name_size;
    u32 driver_type;
    u16 vendor_id;
    u16 device_id;
    u32 reserved;
};
static_assert(sizeof(KmodHeader) == 88);
static_assert(__builtin_offsetof(KmodHeader, checksum) == 8);

using KmodInit = i64 (*)(kmodd::Context*);
using KmodInfo = i64 (*)(kmodd::Context*, char*, u64);
using KmodCleanup = void (*)(kmodd::Context*);

struct ModuleSlot {
    bool used;
    bool kind_other;    // .wpk/.img: passed through, not loaded here
    bool processed;     // daemon already attempted this module
    bool busy;          // guards against daemon/shell loading the same slot
    bool loaded;
    bool failed;
    bool unloaded;
    char name[32];
    u64 source;
    usize size;
    u32 kind;
    u32 flags;

    // Loaded state.
    u64 base;
    u64 phys[MAX_MODULE_PAGES];
    usize pages;
    KmodInit init;
    KmodInfo info;
    KmodCleanup cleanup;
    kmodd::Context context;
    i64 result;
    u32 driver_type;
    u16 vendor_id;
    u16 device_id;
    bool driver_registered;
};

// Sets slot.busy for its whole lifetime so the daemon and an interactive
// `kmod load` cannot both map the same slot if a timer tick switches tasks.
struct BusyGuard {
    ModuleSlot& slot;
    explicit BusyGuard(ModuleSlot& target) : slot(target) { slot.busy = true; }
    ~BusyGuard() { slot.busy = false; }
};

ModuleSlot g_slots[kmodd::MAX_MODULES];
usize g_count = 0;
int g_daemon_pid = -1;

bool range_ok(u64 offset, u64 length, u64 size) {
    return offset <= size && length <= size - offset;
}

bool mapped_range(u64 address, u64 size) {
    if (address == 0 || size == 0 || address + size < address) return false;
    for (u64 offset = 0; offset < size; offset += PAGE_SIZE) {
        if (!paging::is_mapped(address + offset)) return false;
    }
    return paging::is_mapped(address + size - 1);
}

u64 image_checksum(const u8* data, usize size) {
    u64 hash = FNV_OFFSET;
    for (usize i = 0; i < size; ++i) {
        // The checksum field itself is excluded from the digest.
        const u8 byte = (i >= 8 && i < 16) ? 0 : data[i];
        hash ^= byte;
        hash *= FNV_PRIME;
    }
    return hash;
}

bool printable_name(const u8* data, usize size) {
    if (size == 0) return false;
    for (usize i = 0; i < size; ++i) {
        if (data[i] < 0x20 || data[i] > 0x7e) return false;
    }
    return true;
}

bool inside(u32 offset, u32 size, u32 region_off, u32 region_size) {
    return region_size != 0 && offset >= region_off &&
           size <= region_size && offset - region_off <= region_size - size;
}

bool validate(const u8* blob, usize size, const KmodHeader*& out) {
    if (blob == nullptr || size < sizeof(KmodHeader) || size > MAX_MODULE_SIZE) {
        return false;
    }
    const auto* header = reinterpret_cast<const KmodHeader*>(blob);
    if (memcmp(header->magic, "WKMOD\0\0\0", 8) != 0) return false;
    if (header->abi_version != kmodd::ABI_VERSION || header->flags != 0) return false;
    if (header->total_size != size || header->header_size != sizeof(KmodHeader)) return false;
    if (header->checksum != image_checksum(blob, size)) return false;

    // Use 64-bit arithmetic so malformed u32 fields cannot wrap past checks.
    const u64 text_end = static_cast<u64>(header->text_offset) + header->text_size;
    const u64 rodata_end = static_cast<u64>(header->rodata_offset) + header->rodata_size;
    const u64 data_end = static_cast<u64>(header->data_offset) + header->data_size;
    if (header->text_offset < header->header_size ||
        (header->text_offset & 15) != 0 || header->text_size == 0 ||
        !range_ok(header->text_offset, header->text_size, size)) return false;
    if (!range_ok(header->rodata_offset, header->rodata_size, size)) return false;
    if (header->data_size == 0 ||
        (header->data_offset & (PAGE_SIZE - 1)) != 0 ||
        (header->data_size & (PAGE_SIZE - 1)) != 0 ||
        !range_ok(header->data_offset, header->data_size, size) ||
        data_end != size) return false;
    if (text_end > header->data_offset || rodata_end > header->data_offset) return false;
    if (header->rodata_size != 0 && header->rodata_offset < text_end) return false;

    if (!inside(header->name_offset, header->name_size,
                header->rodata_offset, header->rodata_size)) return false;
    if (!printable_name(blob + header->name_offset, header->name_size)) return false;

    auto code_offset_ok = [&](u32 offset) {
        return offset >= header->text_offset && offset < text_end &&
               (offset & 15) == 0;
    };
    if (!code_offset_ok(header->init_offset)) return false;
    if (header->info_offset != 0 && !code_offset_ok(header->info_offset)) return false;
    if (header->cleanup_offset != 0 && !code_offset_ok(header->cleanup_offset)) return false;
    if (header->driver_type != 0xffffffffu &&
        header->driver_type > SYSDEV_TYPE_OTHER) return false;
    if (header->reserved != 0 || size % PAGE_SIZE != 0) return false;

    out = header;
    return true;
}

bool unload_slot(ModuleSlot& slot, bool call_cleanup, bool unregister_driver) {
    if (!slot.loaded) return true;
    if (unregister_driver && slot.driver_registered &&
        !sysdev::unregister_module_driver(slot.name)) {
        return false;
    }
    if (call_cleanup && slot.cleanup != nullptr) slot.cleanup(&slot.context);

    for (usize i = 0; i < slot.pages; ++i) {
        paging::unmap_module_page(slot.base + static_cast<u64>(i) * PAGE_SIZE);
        if (slot.phys[i] != 0) phys::free_page(slot.phys[i]);
        slot.phys[i] = 0;
    }
    slot.loaded = false;
    slot.failed = false;
    slot.unloaded = true;
    slot.driver_registered = false;
    slot.init = nullptr;
    slot.info = nullptr;
    slot.cleanup = nullptr;
    slot.base = 0;
    slot.pages = 0;
    return true;
}

void kmod_log(const char* text, u64 length) {
    if (text == nullptr || length == 0 || length > 4096) return;
    log::write(text, static_cast<usize>(length));
}

bool load_slot(ModuleSlot& slot, usize index) {
    if (slot.busy || slot.loaded || !slot.used) return false;
    BusyGuard guard(slot);
    slot.processed = true;
    slot.result = 0;
    if (slot.kind_other) return false;

    const u8* blob = reinterpret_cast<const u8*>(slot.source);
    const KmodHeader* header = nullptr;
    if (!validate(blob, slot.size, header)) {
        log::printf("[KmodD] rejected '%s': invalid WKMOD image\n", slot.name);
        slot.failed = true;
        slot.result = -22;
        return false;
    }

    const usize pages = slot.size / PAGE_SIZE;
    const u64 base = paging::MODULE_BASE +
                     static_cast<u64>(index) * paging::MODULE_SLOT_SIZE;
    for (usize i = 0; i < pages; ++i) {
        slot.phys[i] = phys::alloc_page();
        if (slot.phys[i] == 0 ||
            !paging::map_module_page(base + static_cast<u64>(i) * PAGE_SIZE,
                                     slot.phys[i], true)) {
            for (usize j = 0; j <= i; ++j) {
                paging::unmap_module_page(base + static_cast<u64>(j) * PAGE_SIZE);
                if (slot.phys[j] != 0) phys::free_page(slot.phys[j]);
                slot.phys[j] = 0;
            }
            log::printf("[KmodD] rejected '%s': no mapping pages\n", slot.name);
            slot.failed = true;
            slot.result = -12;
            return false;
        }
        memset(reinterpret_cast<void*>(base + static_cast<u64>(i) * PAGE_SIZE),
               0, PAGE_SIZE);
    }

    memcpy(reinterpret_cast<void*>(base), blob, slot.size);
    // Make every page that contains the header, code or rodata execute-only
    // with respect to writes, before any module code runs.
    const usize code_pages = header->data_offset / PAGE_SIZE;
    for (usize i = 0; i < code_pages; ++i) {
        if (!paging::set_module_page_writable(
                base + static_cast<u64>(i) * PAGE_SIZE, false)) {
            unload_slot(slot, false, false);
            log::printf("[KmodD] rejected '%s': W^X protection failed\n", slot.name);
            slot.failed = true;
            slot.result = -5;
            return false;
        }
    }

    slot.base = base;
    slot.pages = pages;
    slot.init = reinterpret_cast<KmodInit>(base + header->init_offset);
    slot.info = header->info_offset != 0
                    ? reinterpret_cast<KmodInfo>(base + header->info_offset)
                    : nullptr;
    slot.cleanup = header->cleanup_offset != 0
                       ? reinterpret_cast<KmodCleanup>(base + header->cleanup_offset)
                       : nullptr;
    slot.driver_type = header->driver_type;
    slot.vendor_id = header->vendor_id;
    slot.device_id = header->device_id;
    slot.context = kmodd::Context{};
    slot.context.abi_version = kmodd::ABI_VERSION;
    slot.context.handle = static_cast<u64>(index) + 1;
    slot.context.log = reinterpret_cast<u64>(&kmod_log);

    const i64 result = slot.init(&slot.context);
    slot.result = result;
    if (result != 0) {
        unload_slot(slot, false, false);
        log::printf("[KmodD] rejected '%s': init returned %lld\n",
                    slot.name, static_cast<long long>(result));
        slot.driver_type = 0xffffffffu;
        slot.failed = true;
        return false;
    }

    slot.loaded = true;
    slot.unloaded = false;
    slot.driver_registered = false;
    if (slot.driver_type != 0xffffffffu) {
        if (sysdev::register_module_driver(slot.name,
                                           static_cast<sysdev::Type>(slot.driver_type),
                                           slot.vendor_id, slot.device_id)) {
            slot.driver_registered = true;
        } else {
            log::printf("[KmodD] '%s': driver registration failed\n", slot.name);
        }
    }
    log::printf("[KmodD] loaded '%s' (%llu bytes, %llu pages, W^X)\n",
                slot.name, static_cast<unsigned long long>(slot.size),
                static_cast<unsigned long long>(pages));
    return true;
}

void daemon_main(void*) {
    task::Task* self = task::current();
    g_daemon_pid = self != nullptr ? self->pid : -1;
    while (true) {
        if (task::kill_pending()) break;
        kmodd::process_pending();
        task::sleep_ticks(20);
    }
    g_daemon_pid = -1;
    task::exit(0);
}

bool append_text(u8* buffer, usize capacity, usize& pos, const char* text) {
    while (*text != '\0') {
        if (pos >= capacity) return false;
        buffer[pos++] = static_cast<u8>(*text++);
    }
    return true;
}

bool append_decimal(u8* buffer, usize capacity, usize& pos, u64 value) {
    char digits[20];
    usize count = 0;
    do {
        digits[count++] = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value != 0);
    if (count > capacity - pos) return false;
    while (count != 0) buffer[pos++] = static_cast<u8>(digits[--count]);
    return true;
}

bool append_signed(u8* buffer, usize capacity, usize& pos, i64 value) {
    if (value >= 0) return append_decimal(buffer, capacity, pos, static_cast<u64>(value));
    if (!append_text(buffer, capacity, pos, "-")) return false;
    // Negate without overflowing at INT64_MIN.
    const u64 magnitude = static_cast<u64>(-(value + 1)) + 1;
    return append_decimal(buffer, capacity, pos, magnitude);
}

const char* state_of(const ModuleSlot& slot) {
    if (slot.loaded) return "loaded";
    if (slot.failed) return "failed";
    if (slot.kind_other) return "other";
    if (slot.unloaded) return "unloaded";
    return "pending";
}

} // namespace

namespace kmodd {

void init(const wnk::BootInfo& bi) {
    memset(g_slots, 0, sizeof(g_slots));
    g_count = 0;
    g_daemon_pid = -1;

    if (bi.modules == nullptr || bi.module_count == 0) {
        log::printf("[KmodD] no boot modules supplied\n");
    } else {
        if (bi.module_count > MAX_MODULES) {
            log::printf("[KmodD] boot supplied %llu modules, only %u supported\n",
                        static_cast<unsigned long long>(bi.module_count),
                        static_cast<unsigned>(MAX_MODULES));
        }
        const usize limit = bi.module_count < MAX_MODULES
                                ? static_cast<usize>(bi.module_count)
                                : MAX_MODULES;
        if (!mapped_range(reinterpret_cast<u64>(bi.modules),
                          static_cast<u64>(limit) * sizeof(wnk::ModuleInfo))) {
            log::printf("[KmodD] module table is not mapped; ignoring modules\n");
        } else {
            for (usize i = 0; i < limit; ++i) {
                const auto& source = bi.modules[i];
                if (source.size == 0 || source.size > MAX_MODULE_SIZE ||
                    source.name_ptr == nullptr || source.name_len == 0 ||
                    source.name_len >= sizeof(g_slots[i].name) ||
                    !mapped_range(source.address, source.size) ||
                    !mapped_range(reinterpret_cast<u64>(source.name_ptr),
                                  source.name_len)) {
                    log::printf("[KmodD] module %llu has invalid boot ranges\n",
                                static_cast<unsigned long long>(i));
                    continue;
                }
                ModuleSlot& slot = g_slots[g_count];
                memset(&slot, 0, sizeof(slot));
                slot.used = true;
                slot.kind_other = source.kind != 0;
                slot.processed = slot.kind_other;
                slot.source = source.address;
                slot.size = static_cast<usize>(source.size);
                slot.kind = source.kind;
                slot.flags = source.flags;
                slot.driver_type = 0xffffffffu;
                memcpy(slot.name, source.name_ptr, source.name_len);
                slot.name[source.name_len] = '\0';
                if (!printable_name(reinterpret_cast<const u8*>(slot.name),
                                    source.name_len)) {
                    log::printf("[KmodD] module %llu has an invalid name\n",
                                static_cast<unsigned long long>(i));
                    memset(&slot, 0, sizeof(slot));
                    continue;
                }
                bool duplicate = false;
                for (usize j = 0; j < g_count; ++j) {
                    if (strcmp(g_slots[j].name, slot.name) == 0) duplicate = true;
                }
                if (duplicate) {
                    log::printf("[KmodD] duplicate module '%s' ignored\n", slot.name);
                    memset(&slot, 0, sizeof(slot));
                    continue;
                }
                ++g_count;
            }
        }
    }

    log::printf("[KmodD] %llu boot module(s), %llu pending\n",
                static_cast<unsigned long long>(g_count),
                static_cast<unsigned long long>(pending_count()));
    // Load boot modules now so the shell and /proc/modules see a deterministic
    // state.  The daemon still owns later retries and manual requests.
    process_pending();
    task::Task* daemon = task::create(&daemon_main, nullptr, task::Priority::High);
    if (daemon == nullptr) {
        log::printf("[KmodD] daemon task could not be created\n");
    }
}

usize count() { return g_count; }

usize loaded_count() {
    usize n = 0;
    for (usize i = 0; i < g_count; ++i) {
        if (g_slots[i].loaded) ++n;
    }
    return n;
}

usize pending_count() {
    usize n = 0;
    for (usize i = 0; i < g_count; ++i) {
        if (g_slots[i].used && !g_slots[i].processed) ++n;
    }
    return n;
}

int daemon_pid() { return g_daemon_pid; }

bool name_at(usize index, char* buffer, usize capacity) {
    if (index >= g_count || buffer == nullptr || capacity == 0) return false;
    usize pos = 0;
    while (pos + 1 < capacity && g_slots[index].name[pos] != '\0') {
        buffer[pos] = g_slots[index].name[pos];
        ++pos;
    }
    buffer[pos] = '\0';
    return true;
}

bool describe(usize index, char* name, usize name_capacity,
              char* state, usize state_capacity, u64* size, i64* result) {
    if (index >= g_count || !name_at(index, name, name_capacity)) return false;
    usize pos = 0;
    const char* text = state_of(g_slots[index]);
    if (state == nullptr || state_capacity == 0) {
        if (size != nullptr) *size = g_slots[index].size;
        if (result != nullptr) *result = g_slots[index].result;
        return true;
    }
    while (pos + 1 < state_capacity && text[pos] != '\0') {
        state[pos] = text[pos];
        ++pos;
    }
    if (state != nullptr && state_capacity != 0) state[pos] = '\0';
    if (size != nullptr) *size = g_slots[index].size;
    if (result != nullptr) *result = g_slots[index].result;
    return true;
}

usize find(const char* name) {
    if (name == nullptr) return g_count;
    for (usize i = 0; i < g_count; ++i) {
        if (strcmp(g_slots[i].name, name) == 0) return i;
    }
    return g_count;
}

bool load(usize index) {
    if (index >= g_count) return false;
    return load_slot(g_slots[index], index);
}

bool unload(usize index) {
    if (index >= g_count || !g_slots[index].loaded || g_slots[index].busy) {
        return false;
    }
    ModuleSlot& slot = g_slots[index];
    BusyGuard guard(slot);
    if (!unload_slot(slot, true, true)) return false;
    slot.result = 0;
    log::printf("[KmodD] unloaded '%s'\n", slot.name);
    return true;
}

void process_pending() {
    for (usize i = 0; i < g_count; ++i) {
        if (g_slots[i].used && !g_slots[i].processed) load_slot(g_slots[i], i);
    }
}

bool module_info(usize index, char* buffer, usize capacity, usize* written) {
    if (index >= g_count || buffer == nullptr || capacity == 0) return false;
    ModuleSlot& slot = g_slots[index];
    if (slot.busy || !slot.loaded || slot.info == nullptr) {
        buffer[0] = '\0';
        if (written != nullptr) *written = 0;
        return false;
    }
    const i64 result = slot.info(&slot.context, buffer, capacity - 1);
    if (result < 0 || static_cast<u64>(result) >= capacity) {
        buffer[0] = '\0';
        if (written != nullptr) *written = 0;
        return false;
    }
    const usize length = static_cast<usize>(result);
    buffer[length] = '\0';
    if (written != nullptr) *written = length;
    return true;
}

usize generate_proc(u8* buffer, usize capacity) {
    usize pos = 0;
    for (usize i = 0; i < g_count; ++i) {
        if (!append_text(buffer, capacity, pos, g_slots[i].name) ||
            !append_text(buffer, capacity, pos, " ")) return 0;
        if (!append_decimal(buffer, capacity, pos, g_slots[i].size) ||
            !append_text(buffer, capacity, pos, " ")) return 0;
        if (!append_text(buffer, capacity, pos, state_of(g_slots[i])) ||
            !append_text(buffer, capacity, pos, " ")) return 0;
        if (!append_signed(buffer, capacity, pos, g_slots[i].result)) return 0;
        if (!append_text(buffer, capacity, pos, "\n")) return 0;
    }
    return pos;
}

} // namespace kmodd
