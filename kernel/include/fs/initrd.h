/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

namespace initrd {

// One entry in the archive.  `name` and `data` are valid only during the
// callback passed to for_each().
struct FileEntry {
    const char* name;
    usize size;
    const u8* data;
    bool is_directory;
};

// Return false to stop enumeration.
using FileVisitor = bool (*)(const FileEntry& file, void* context);

// A null pointer, zero size, or invalid USTAR header leaves the archive empty.
void init(const u8* addr, usize size);

// Optional second archive (installer).  The kernel exposes it separately.
void init_extra(const u8* addr, usize size);

// Walks regular files and directories of the primary archive; returns false
// for an invalid image.
bool for_each(FileVisitor visitor, void* context);

// Same for the optional secondary archive.
bool for_each_extra(FileVisitor visitor, void* context);

// Returned storage is static and overwritten by the next call.
FileEntry* find_file(const char* filename);

void print_file_info(const FileEntry* file);

} // namespace initrd
