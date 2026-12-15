/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "core/types.h"

// Kernel-wide error codes.
//
// The values follow the POSIX/Linux numbering so they are familiar, but they
// are plain `u32` constants: the kernel does not implement per-thread errno.
// APIs that return `bool` publish the most recent code through their own
// accessor (for example `vfs::last_error()`), and the shell prints it as
//
//     error 0x16: invalid argument
//
// Keep this table in sync with the "Kernel error codes" section of
// kernel/README.md.
namespace error {

enum : u32 {
    OK              = 0x00,
    PERM            = 0x01, // operation not permitted
    NOENT           = 0x02, // no such file or directory
    IO              = 0x05, // input/output error
    BADF            = 0x09, // bad file descriptor
    NOMEM           = 0x0C, // out of memory
    ACCES           = 0x0D, // permission denied
    FAULT           = 0x0E, // bad address
    BUSY            = 0x10, // device or resource busy
    EXIST           = 0x11, // file exists
    XDEV            = 0x12, // cross-device link
    NODEV           = 0x13, // no such device
    NOTDIR          = 0x14, // not a directory
    ISDIR           = 0x15, // is a directory
    INVAL           = 0x16, // invalid argument
    NFILE           = 0x17, // too many open files
    MFILE           = 0x18, // too many open files in system
    NOTTY           = 0x19, // inappropriate ioctl for device
    NOSPC           = 0x1C, // no space left on device
    ROFS            = 0x1E, // read-only filesystem
    RANGE           = 0x22, // value too large (ERANGE), e.g. size/path overflow
    NAMETOOLONG     = 0x24, // file name too long
    NOSYS           = 0x26, // function not implemented
    NOTEMPTY        = 0x27, // directory not empty
    NOTSUP          = 0x5F, // operation not supported
};

// Human-readable description used by diagnostics.
const char* text(u32 code);

} // namespace error
