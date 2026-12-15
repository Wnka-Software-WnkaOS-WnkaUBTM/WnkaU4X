/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "drivers/ahci.h"
#include "arch/paging.h"
#include "core/log.h"
#include "core/string.h"
#include "device/block.h"
#include "device/device.h"
#include "device/driver.h"
#include "device/pci.h"
#include "mm/mm.h"

// AHCI driver modeled on a minimal, field-tested implementation:
// packed register structures, one-page rebase (CLB @0, FB @+1024, CT @+1280),
// no COMRESET (firmware already initialized the link) and single-slot
// command execution. The only additions are timeouts and cache-safe DMA
// pages so the driver also works on real hardware.

namespace {

#pragma pack(push, 1)

struct HBACommandHeader {
    u16 cfl : 5;   // command FIS length in dwords
    u16 atapi : 1;
    u16 write : 1; // W: data flows host -> device
    u16 prefetch : 1;
    u16 reset : 1;
    u16 bist : 1;
    u16 clear_busy : 1;
    u16 reserved0 : 1;
    u16 pmp : 4;
    u16 prdtl;     // PRDT entry count
    u32 prdbc;     // transferred byte count
    u32 ctba;      // command table base (physical)
    u32 ctbau;
    u32 reserved1[4];
};

struct HBAPRDTEntry {
    u32 dba;
    u32 dbau;
    u32 reserved0;
    u32 dbc : 22;      // byte count - 1
    u32 reserved1 : 9;
    u32 interrupt : 1;
};

struct HBACommandTable {
    u8 cfis[64];
    u8 acmd[16];
    u8 reserved[48];
    HBAPRDTEntry prdt_entry[8];
};

struct HBAFisRegH2D {
    u8 fis_type;
    u8 pmport : 4;
    u8 reserved0 : 3;
    u8 cmd_flag : 1;   // C: command FIS
    u8 command;
    u8 feature_low;
    u8 lba0;
    u8 lba1;
    u8 lba2;
    u8 device;         // bit 6 = LBA mode
    u8 lba3;
    u8 lba4;
    u8 lba5;
    u8 feature_high;
    u8 count_low;
    u8 count_high;
    u8 icc;
    u8 control;
    u8 reserved1[4];
};

struct HBAPort {
    u32 clb;
    u32 clbu;
    u32 fb;
    u32 fbu;
    u32 is;     // interrupt status
    u32 ie;     // interrupt enable
    u32 cmd;    // command/status
    u32 reserved0;
    u32 tfd;    // task file data
    u32 sig;
    u32 ssts;
    u32 sctl;
    u32 serr;
    u32 sact;
    u32 ci;     // command issue
    u32 sntf;
    u32 fbs;
    u32 reserved1[11];
    u32 vendor[4];
};

struct HBAMemory {
    u32 cap;
    u32 ghc;
    u32 is;
    u32 pi;      // ports implemented
    u32 vs;
    u32 ccc_ctl;
    u32 ccc_pts;
    u32 em_loc;
    u32 em_ctl;
    u32 cap2;
    u32 bohc;
    u8 reserved[116];
    u8 vendor[96];
    HBAPort ports[32];
};

#pragma pack(pop)

constexpr u32 SATA_SIG_ATA = 0x00000101;

// PxCMD bits.
constexpr u32 PORT_CMD_ST = 1u << 0;
constexpr u32 PORT_CMD_FRE = 1u << 4;
constexpr u32 PORT_CMD_FR = 1u << 14;
constexpr u32 PORT_CMD_CR = 1u << 15;

constexpr u32 TIMEOUT = 8'000'000;

constexpr usize SECTOR = 512;
constexpr usize CHUNK_SECTORS = 8; // staging page fits 8 sectors
constexpr usize MAX_AHCI_DISKS = 32;

struct AhciDisk {
    HBAMemory* hba;
    HBAPort* port;
    u64 dma_page;
    u64 staging;
    u64 sector_count;
    char model[41];
};
AhciDisk g_disks[32];
usize g_disk_count = 0;

bool block_read_thunk(u64 lba, u32 count, void* buffer, void* context);
bool block_write_thunk(u64 lba, u32 count, const void* buffer, void* context);

void port_stop(HBAPort* port) {
    port->cmd &= ~PORT_CMD_ST;
    port->cmd &= ~PORT_CMD_FRE;
    for (u32 i = 0; i < TIMEOUT; ++i) {
        if ((port->cmd & PORT_CMD_FR) == 0 && (port->cmd & PORT_CMD_CR) == 0) {
            return;
        }
        asm volatile("pause");
    }
    log::printf("[ahci] port_stop: engine stuck, cmd=0x%08x\n",
                static_cast<unsigned>(port->cmd));
}

void port_start(HBAPort* port) {
    for (u32 i = 0; i < TIMEOUT; ++i) {
        if ((port->cmd & PORT_CMD_CR) == 0) break;
        asm volatile("pause");
    }
    port->cmd |= PORT_CMD_FRE;
    port->cmd |= PORT_CMD_ST;
}

// Programs the port DMA structures into the pre-allocated DMA page.
void port_rebase(HBAPort* port, AhciDisk& disk) {
    port_stop(port);

    const u64 phys = disk.dma_page;
    port->clb = static_cast<u32>(phys & 0xFFFFFFFF);
    port->clbu = static_cast<u32>(phys >> 32);
    port->fb = static_cast<u32>((phys + 1024) & 0xFFFFFFFF);
    port->fbu = static_cast<u32>((phys + 1024) >> 32);

    auto* header = reinterpret_cast<volatile HBACommandHeader*>(phys);
    header[0].prdtl = 8;
    header[0].ctba = static_cast<u32>((phys + 1280) & 0xFFFFFFFF);
    header[0].ctbau = static_cast<u32>((phys + 1280) >> 32);

    port_start(port);
}

// Builds the H2D FIS for READ/WRITE DMA EXT in slot 0.
bool execute(u8 command, u64 lba, u16 count, u64 data_phys, bool to_device, AhciDisk& disk) {
    auto* port = disk.port;
    port->is = 0xFFFFFFFFu;

    auto* header =
        reinterpret_cast<volatile HBACommandHeader*>(disk.dma_page) + 0;
    header->cfl = sizeof(HBAFisRegH2D) / 4;
    header->write = to_device ? 1 : 0;
    header->prdtl = 1;

    auto* table = reinterpret_cast<volatile HBACommandTable*>(disk.dma_page + 1280);
    {
        volatile u8* bytes = reinterpret_cast<volatile u8*>(disk.dma_page + 1280);
        for (usize i = 0; i < sizeof(HBACommandTable); ++i) bytes[i] = 0;
    }

    table->prdt_entry[0].dba = static_cast<u32>(data_phys & 0xFFFFFFFF);
    table->prdt_entry[0].dbau = static_cast<u32>(data_phys >> 32);
    table->prdt_entry[0].dbc = static_cast<u32>(count * SECTOR - 1);
    table->prdt_entry[0].interrupt = 1;

    auto* fis = reinterpret_cast<volatile HBAFisRegH2D*>(disk.dma_page + 1280);
    fis->fis_type = 0x27;
    fis->cmd_flag = 1;
    fis->command = command;
    fis->lba0 = static_cast<u8>(lba);
    fis->lba1 = static_cast<u8>(lba >> 8);
    fis->lba2 = static_cast<u8>(lba >> 16);
    fis->device = 1u << 6; // LBA mode, master
    fis->lba3 = static_cast<u8>(lba >> 24);
    fis->lba4 = static_cast<u8>(lba >> 32);
    fis->lba5 = static_cast<u8>(lba >> 40);
    fis->count_low = static_cast<u8>(count & 0xFF);
    fis->count_high = static_cast<u8>((count >> 8) & 0xFF);

    asm volatile("mfence" ::: "memory");
    port->ci = 1u << 0;

    for (u32 i = 0; i < TIMEOUT; ++i) {
        if ((port->ci & 1u) == 0) {
            if ((port->tfd & 0x01) != 0) {
                log::printf("[ahci] execute: ERR tfd=0x%08x\n",
                            static_cast<unsigned>(port->tfd));
                return false;
            }
            asm volatile("lfence" ::: "memory");
            return true;
        }
        if ((port->is & (1u << 30)) != 0) {
            log::printf("[ahci] execute: interface fatal, is=0x%08x\n",
                        static_cast<unsigned>(port->is));
            return false;
        }
        asm volatile("pause");
    }
    log::printf("[ahci] execute: timeout cmd=0x%02x lba=%llu count=%u "
                "(tfd=0x%08x is=0x%08x)\n",
                static_cast<unsigned>(command),
                static_cast<unsigned long long>(lba),
                static_cast<unsigned>(count),
                static_cast<unsigned>(port->tfd),
                static_cast<unsigned>(port->is));
    return false;
}

bool identify(AhciDisk& disk) {
    if (!execute(0xEC, 0, 1, disk.staging, false, disk)) return false;

    const auto* data = reinterpret_cast<const volatile u16*>(disk.staging);
    // Words 100..103 hold the 48-bit max LBA.
    const u64 sectors = static_cast<u64>(data[100]) |
                        (static_cast<u64>(data[101]) << 16) |
                        (static_cast<u64>(data[102]) << 32) |
                        (static_cast<u64>(data[103]) << 48);
    if (sectors == 0) return false;

    for (usize i = 0; i < 20; ++i) {
        disk.model[i * 2] = static_cast<char>(data[27 + i] >> 8);
        disk.model[i * 2 + 1] = static_cast<char>(data[27 + i] & 0xFF);
    }
    disk.model[40] = '\0';
    for (int i = 39; i >= 0; --i) {
        if (disk.model[i] == ' ') disk.model[i] = '\0';
        else break;
    }
    disk.sector_count = sectors;
    return true;
}

bool init_controller(AhciDisk& disk) {
    disk.hba->ghc |= (1u << 31); // AHCI enable
    const usize first = g_disk_count;

    for (int i = 0; i < 32 && g_disk_count < MAX_AHCI_DISKS; ++i) {
        if ((disk.hba->pi & (1u << i)) == 0) continue;
        const u32 ssts = disk.hba->ports[i].ssts;
        const u8 det = static_cast<u8>(ssts & 0x0F);
        const u8 ipm = static_cast<u8>((ssts >> 8) & 0x0F);
        if (det != 3 || ipm != 1) continue;
        if (disk.hba->ports[i].sig != SATA_SIG_ATA) continue;

        AhciDisk* found = (g_disk_count == first) ? &disk : &g_disks[g_disk_count];
        if (found != &disk) {
            found->hba = disk.hba;
            found->dma_page = phys::alloc_page();
            found->staging = phys::alloc_page();
            if (found->dma_page == 0 || found->staging == 0) continue;
            memset(reinterpret_cast<void*>(found->dma_page), 0, 4096);
            memset(reinterpret_cast<void*>(found->staging), 0, 4096);
            const u64 found_pages[] = {found->dma_page, found->staging};
            for (usize pi = 0; pi < 2; ++pi) {
                paging::map_device(found_pages[pi] & ~0x1FFFFFull, 0x200000);
                paging::flush_tlb_page(found_pages[pi]);
            }
        }

        log::printf("[ahci] SATA drive on port %d\n", i);
        found->port = &disk.hba->ports[i];
        port_rebase(found->port, *found);
        if (!identify(*found)) continue;
        if (g_disk_count == first) g_disk_count = first + 1;
        else g_disk_count++;
    }
    return g_disk_count != first;
}

} // namespace

namespace ahci {

bool probe(device::Device& dev) {
    if (g_disk_count >= MAX_AHCI_DISKS) return false;

    const u32 class_rev = pci::read_config(dev.bus_num, dev.slot, dev.func, 0x08);
    const u8 base_class = static_cast<u8>(class_rev >> 24);
    const u8 subclass = static_cast<u8>((class_rev >> 16) & 0xFF);
    const u8 prog_if = static_cast<u8>((class_rev >> 8) & 0xFF);
    if (base_class != 0x01 || subclass != 0x06 ||
        (prog_if != 0x00 && prog_if != 0x01)) {
        return false;
    }

    const u32 bar5 = pci::read_config(dev.bus_num, dev.slot, dev.func, 0x24);
    if (bar5 == 0 || (bar5 & 0x1) != 0) return false;

    // Enable memory space, bus master, and disable INTx (polling driver).
    const u32 value = pci::read_config(dev.bus_num, dev.slot, dev.func, 0x04);
    pci::write_config(dev.bus_num, dev.slot, dev.func, 0x04,
                      (value & 0xFFFF0000u) | ((value & 0xFFFF) | 0x06u | (1u << 10)));

    const u64 abar = bar5 & ~0x0Full;
    paging::map_device(abar & ~0xFFFFFull, 0x200000);
    asm volatile("mfence" ::: "memory");
    auto& disk = g_disks[g_disk_count];
    disk.hba = reinterpret_cast<HBAMemory*>(abar);

    // DMA pages: uncached (bus-master DMA is not cache-coherent).
    disk.dma_page = phys::alloc_page();
    disk.staging = phys::alloc_page();
    if (disk.dma_page == 0 || disk.staging == 0) {
        log::printf("[ahci] failed to allocate DMA pages\n");
        return false;
    }
    memset(reinterpret_cast<void*>(disk.dma_page), 0, 4096);
    memset(reinterpret_cast<void*>(disk.staging), 0, 4096);
    const u64 dma_pages[] = {disk.dma_page, disk.staging};
    for (const u64 page : dma_pages) {
        paging::map_device(page & ~0x1FFFFFull, 0x200000);
        paging::flush_tlb_page(page);
    }

    if (!init_controller(disk)) {
        log::printf("[ahci] no SATA drive found (pi=0x%x)\n",
                    static_cast<unsigned>(disk.hba->pi));
        return false;
    }

    log::printf("[ahci] '%s', %llu sectors (%llu MiB)\n", disk.model,
                static_cast<unsigned long long>(disk.sector_count),
                static_cast<unsigned long long>(disk.sector_count * SECTOR /
                                                (1024 * 1024)));
    dev.driver_data = disk.hba;
    for (usize i = 0; i < g_disk_count; ++i) {
        AhciDisk& found = g_disks[i];
        block::BlockDevice block_dev;
        memset(block_dev.name, 0, sizeof(block_dev.name));
        block_dev.name[0] = 's';
        block_dev.name[1] = 'd';
        block_dev.name[2] = static_cast<char>('a' + i);
        block_dev.sector_size = SECTOR;
        block_dev.sector_count = found.sector_count;
        block_dev.read = block_read_thunk;
        block_dev.write = block_write_thunk;
        block_dev.driver = "ahci";
        block_dev.context = &found;
        block::register_device(block_dev);
    }
    return true;
}

void register_driver() {
    device::Driver driver;
    memset(driver.name, 0, sizeof(driver.name));
    strcpy(driver.name, "ahci");
    driver.match_class = device::DeviceClass::Storage;
    driver.match_vendor = device::ANY_ID;
    driver.match_device = device::ANY_ID;
    driver.probe = ahci::probe;
    if (!drivers::register_driver(driver)) {
        log::printf("[ahci] driver table full\n");
    }
}

bool present() { return g_disk_count > 0; }
usize disk_count() { return g_disk_count; }

usize find_disk(const char* name) {
    if (name == nullptr) return ahci::MAX_DISKS;
    const block::BlockDevice* dev = block::find_by_name(name);
    if (dev == nullptr) return ahci::MAX_DISKS;
    for (usize i = 0; i < g_disk_count; ++i) {
        if (dev->context == &g_disks[i]) return i;
    }
    return ahci::MAX_DISKS;
}

u64 sector_count(usize index) {
    if (index >= g_disk_count) return 0;
    return g_disks[index].sector_count;
}

const char* model(usize index) {
    if (index >= g_disk_count) return nullptr;
    return g_disks[index].model;
}

bool read(u64 lba, u32 count, void* buffer, usize index) {
    if (index >= g_disk_count) return false;
    auto& disk = g_disks[index];
    if (disk.port == nullptr || count == 0 || buffer == nullptr) return false;
    if (count > disk.sector_count || lba > disk.sector_count - count) return false;

    auto* out = static_cast<u8*>(buffer);
    while (count != 0) {
        const u32 chunk = count > CHUNK_SECTORS ? CHUNK_SECTORS : count;
        if (!execute(0x25, lba, static_cast<u16>(chunk), disk.staging, false, disk)) {
            return false;
        }
        memcpy(out, reinterpret_cast<const void*>(disk.staging), chunk * SECTOR);
        out += chunk * SECTOR;
        lba += chunk;
        count -= chunk;
    }
    return true;
}

bool write(u64 lba, u32 count, const void* buffer, usize index) {
    if (index >= g_disk_count) return false;
    auto& disk = g_disks[index];
    if (disk.port == nullptr || count == 0 || buffer == nullptr) return false;
    if (count > disk.sector_count || lba > disk.sector_count - count) return false;

    auto* in = static_cast<const u8*>(buffer);
    while (count != 0) {
        const u32 chunk = count > CHUNK_SECTORS ? CHUNK_SECTORS : count;
        memcpy(reinterpret_cast<void*>(disk.staging), in, chunk * SECTOR);
        asm volatile("sfence" ::: "memory");
        if (!execute(0x35, lba, static_cast<u16>(chunk), disk.staging, true, disk)) {
            return false;
        }
        in += chunk * SECTOR;
        lba += chunk;
        count -= chunk;
    }
    return true;
}

} // namespace ahci

namespace {

// Thunks matching the block::ReadFn/WriteFn signatures.
bool block_read_thunk(u64 lba, u32 count, void* buffer, void* context) {
    auto* disk = static_cast<AhciDisk*>(context);
    if (disk == nullptr) return false;
    return ahci::read(lba, count, buffer, disk - g_disks);
}

bool block_write_thunk(u64 lba, u32 count, const void* buffer, void* context) {
    auto* disk = static_cast<AhciDisk*>(context);
    if (disk == nullptr) return false;
    return ahci::write(lba, count, buffer, disk - g_disks);
}

} // namespace
