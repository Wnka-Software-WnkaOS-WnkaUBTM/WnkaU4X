/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "core/error.h"

namespace error {

const char* text(u32 code) {
    switch (code) {
        case OK: return "success";
        case PERM: return "operation not permitted";
        case NOENT: return "no such file or directory";
        case IO: return "input/output error";
        case BADF: return "bad file descriptor";
        case NOMEM: return "out of memory";
        case ACCES: return "permission denied";
        case FAULT: return "bad address";
        case BUSY: return "resource busy";
        case EXIST: return "file exists";
        case XDEV: return "cross-device link";
        case NODEV: return "no such device";
        case NOTDIR: return "not a directory";
        case ISDIR: return "is a directory";
        case INVAL: return "invalid argument";
        case NFILE: return "too many open files";
        case MFILE: return "too many open files in system";
        case NOSPC: return "no space left on device";
        case ROFS: return "read-only filesystem";
        case RANGE: return "value too large";
        case NAMETOOLONG: return "file name too long";
        case NOSYS: return "function not implemented";
        case NOTEMPTY: return "directory not empty";
        case NOTSUP: return "operation not supported";
        default: return "unknown error";
    }
}

} // namespace error
