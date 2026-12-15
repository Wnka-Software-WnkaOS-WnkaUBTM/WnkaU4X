/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

namespace elf {

constexpr usize MAX_SEGMENTS = 8;
constexpr u64 DYNAMIC_BASE   = 0x0000000000400000ull;

struct Segment {
    u64 vaddr;
    u64 offset;
    u64 filesz;
    u64 memsz;
};

struct Image {
    u64 entry;
    u64 load_bias;
    u64 phdr_offset;
    u64 phdr_vaddr;     // virtual address of the program header table
    u16 phnum;
    u16 phentsize;
    usize rela_offset;   // file offset of DT_RELA, 0 when absent
    usize rela_count;
    usize jmprel_offset; // file offset of DT_JMPREL (.rela.plt), 0 when absent
    usize jmprel_count;
    usize segment_count;
    Segment segments[MAX_SEGMENTS];
};

// Parses a static little-endian ELF64 executable for x86-64. ET_EXEC images
// are loaded at their p_vaddr; ET_DYN (static-pie) images get DYNAMIC_BASE as
// a load bias and DT_RELA relocations are applied by the loader.
bool parse(const u8* data, usize size, Image& image);

// Applies R_X86_64_RELATIVE/IRELATIVE relocations after segments are mapped.
bool relocate(const u8* data, const Image& image);

} // namespace elf
