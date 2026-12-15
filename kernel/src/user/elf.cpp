/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "user/elf.h"
#include "user/user.h"
#include "core/string.h"

namespace {

struct WNK_PACKED Elf64Header {
    u8 ident[16];
    u16 type;
    u16 machine;
    u32 version;
    u64 entry;
    u64 phoff;
    u64 shoff;
    u32 flags;
    u16 ehsize;
    u16 phentsize;
    u16 phnum;
    u16 shentsize;
    u16 shnum;
    u16 shstrndx;
};
static_assert(sizeof(Elf64Header) == 64);

struct WNK_PACKED Elf64ProgramHeader {
    u32 type;
    u32 flags;
    u64 offset;
    u64 vaddr;
    u64 paddr;
    u64 filesz;
    u64 memsz;
    u64 align;
};
static_assert(sizeof(Elf64ProgramHeader) == 56);

struct WNK_PACKED Elf64Dyn {
    i64 tag;
    u64 value;
};
static_assert(sizeof(Elf64Dyn) == 16);

struct WNK_PACKED Elf64Rela {
    u64 offset;
    u64 info;
    i64 addend;
};
static_assert(sizeof(Elf64Rela) == 24);

constexpr u16 ET_EXEC  = 2;
constexpr u16 ET_DYN   = 3;
constexpr u16 EM_X86_64 = 62;
constexpr u32 PT_LOAD  = 1;
constexpr u32 PT_DYNAMIC = 2;

constexpr i64 DT_NULL    = 0;
constexpr i64 DT_PLTRELSZ = 2;
constexpr i64 DT_RELA    = 7;
constexpr i64 DT_RELASZ  = 8;
constexpr i64 DT_JMPREL  = 23;
constexpr i64 DT_PLTREL  = 20;

constexpr u32 R_X86_64_RELATIVE  = 8;
constexpr u32 R_X86_64_IRELATIVE = 37;

bool file_offset(const elf::Image& image, u64 vaddr, usize& offset) {
    for (usize i = 0; i < image.segment_count; ++i) {
        const elf::Segment& s = image.segments[i];
        // Compare by difference so vaddr + filesz cannot overflow.
        if (vaddr >= s.vaddr && vaddr - s.vaddr < s.filesz) {
            offset = static_cast<usize>(s.offset + (vaddr - s.vaddr));
            return true;
        }
    }
    return false;
}

} // namespace

bool elf::parse(const u8* data, usize size, Image& image) {
    if (data == nullptr || size < sizeof(Elf64Header)) return false;

    const auto* header = reinterpret_cast<const Elf64Header*>(data);
    if (memcmp(header->ident, "\x7f" "ELF", 4) != 0) return false;
    if (header->ident[4] != 2 || header->ident[5] != 1) return false; // 64-bit LE
    if ((header->type != ET_EXEC && header->type != ET_DYN) ||
        header->machine != EM_X86_64) return false;
    if (header->phentsize < sizeof(Elf64ProgramHeader) || header->phnum == 0) return false;
    if (header->phoff > size) return false;
    if (header->phnum > (size - header->phoff) / header->phentsize) return false;

    image.load_bias = header->type == ET_DYN ? DYNAMIC_BASE : 0;
    image.entry = header->entry + image.load_bias;
    image.phdr_offset = header->phoff;
    image.phnum = header->phnum;
    image.phentsize = header->phentsize;
    image.rela_offset = image.rela_count = 0;
    image.jmprel_offset = image.jmprel_count = 0;
    image.segment_count = 0;

    u64 dynamic_vaddr = 0;
    for (u16 i = 0; i < header->phnum; ++i) {
        const auto* ph = reinterpret_cast<const Elf64ProgramHeader*>(
            data + header->phoff + static_cast<usize>(i) * header->phentsize);
        if (ph->type == PT_DYNAMIC) dynamic_vaddr = ph->vaddr;
        if (ph->type != PT_LOAD || ph->memsz == 0) continue;

        if (ph->filesz > ph->memsz) return false;
        if (ph->offset > size || ph->filesz > size - ph->offset) return false;
        if (image.segment_count >= MAX_SEGMENTS) return false;

        image.segments[image.segment_count++] =
            Segment{ph->vaddr, ph->offset, ph->filesz, ph->memsz};
    }

    // AT_PHDR must be a virtual address, not a file offset.  The program
    // headers live inside the first PT_LOAD segment at phoff - p_offset.
    image.phdr_vaddr = 0;
    for (usize i = 0; i < image.segment_count; ++i) {
        const Segment& s = image.segments[i];
        if (header->phoff >= s.offset && header->phoff < s.offset + s.filesz) {
            image.phdr_vaddr = s.vaddr + (header->phoff - s.offset);
            break;
        }
    }
    if (image.segment_count == 0) return false;
    if (image.phdr_vaddr == 0) {
        // WKernelU4X's own programs place the program headers in the ELF header,
        // outside any PT_LOAD segment.  They do not consume AT_PHDR, so keep
        // accepting them and provide the legacy file-offset value.
        image.phdr_vaddr = image.load_bias + header->phoff;
    }
    if (dynamic_vaddr == 0) return image.entry != 0;

    usize dynamic_offset = 0;
    if (!file_offset(image, dynamic_vaddr, dynamic_offset)) return false;
    if (dynamic_offset + sizeof(Elf64Dyn) > size) return false;

    u64 rela_vaddr = 0, rela_size = 0;
    u64 jmprel_vaddr = 0, jmprel_size = 0;
    bool rela_entries_are_rela = false;
    for (usize at = dynamic_offset; at + sizeof(Elf64Dyn) <= size; at += sizeof(Elf64Dyn)) {
        const auto* dyn = reinterpret_cast<const Elf64Dyn*>(data + at);
        if (dyn->tag == DT_NULL) break;
        switch (dyn->tag) {
            case DT_RELA:       rela_vaddr = dyn->value; break;
            case DT_RELASZ:     rela_size = dyn->value; break;
            case DT_JMPREL:     jmprel_vaddr = dyn->value; break;
            case DT_PLTRELSZ:   jmprel_size = dyn->value; break;
            case DT_PLTREL:     rela_entries_are_rela = dyn->value == DT_RELA; break;
            default: break;
        }
    }

    if (rela_vaddr != 0 && rela_size != 0) {
        if (!file_offset(image, rela_vaddr, image.rela_offset)) return false;
        if (image.rela_offset + rela_size > size) return false;
        image.rela_count = static_cast<usize>(rela_size / sizeof(Elf64Rela));
    }
    if (jmprel_vaddr != 0 && jmprel_size != 0 && rela_entries_are_rela) {
        if (!file_offset(image, jmprel_vaddr, image.jmprel_offset)) return false;
        if (image.jmprel_offset + jmprel_size > size) return false;
        image.jmprel_count = static_cast<usize>(jmprel_size / sizeof(Elf64Rela));
    }
    return image.entry != 0;
}

bool elf::relocate(const u8* data, const Image& image) {
    if (image.load_bias == 0) return true;

    const usize ranges[2][2] = {
        {image.rela_offset, image.rela_count},
        {image.jmprel_offset, image.jmprel_count},
    };
    for (const auto& range : ranges) {
        const usize offset = range[0];
        const usize count = range[1];
        for (usize i = 0; i < count; ++i) {
            const auto* rela = reinterpret_cast<const Elf64Rela*>(
                data + offset + i * sizeof(Elf64Rela));
            const u32 type = static_cast<u32>(rela->info);
            const u64 target = image.load_bias + rela->offset;
            if (!user::valid_user_range(target, sizeof(u64))) return false;

            if (type == R_X86_64_RELATIVE) {
                *reinterpret_cast<u64*>(target) =
                    image.load_bias + static_cast<u64>(rela->addend);
            } else if (type == R_X86_64_IRELATIVE) {
                using Resolver = u64 (*)();
                const u64 function = image.load_bias + static_cast<u64>(rela->addend);
                *reinterpret_cast<u64*>(target) = reinterpret_cast<Resolver>(function)();
            }
        }
    }
    return true;
}
