/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "user/syscall.h"
#include "user/user.h"
#include "arch/arch.h"
#include "console/console.h"
#include "console/serial.h"
#include "dev/devices.h"
#include "dev/tty.h"
#include "core/log.h"
#include "core/version.h"
#include "drivers/random.h"
#include "drivers/rtc.h"
#include "drivers/mouse.h"
#include "drivers/usb_hid.h"
#include "core/string.h"
#include "core/spinlock.h"
#include "fs/vfs.h"
#include "gfx/framebuffer.h"
#include "ldssfwo/ldssfwo.h"
#include "mm/mm.h"
#include "shell/shell.h"
#include "smp/smp.h"
#include "task/task.h"

extern "C" void fork_child_resume(void);
extern "C" void fork_child_exit(void);

namespace syscall {

volatile unsigned g_shell_bridge_count = 0;

// Copies to/from user memory after validating every byte against the active
// process's page tables.  Shared with user::execve() via user/syscall.h.
bool copy_out(u64 destination, const void* source, usize length) {
    if (length == 0) return true;
    if (!user::valid_user_range(destination, length)) return false;
    memcpy(reinterpret_cast<void*>(destination), source, length);
    return true;
}

bool copy_string(char* destination, usize capacity, u64 source) {
    if (destination == nullptr || capacity == 0 || source == 0) return false;
    for (usize i = 0; i < capacity; ++i) {
        if (!user::valid_user_range(source + i, 1)) return false;
        const char c = *reinterpret_cast<const char*>(source + i);
        destination[i] = c;
        if (c == '\0') return true;
    }
    destination[capacity - 1] = '\0';
    return false;
}

namespace {

constexpr int FIRST_FD = 3;          // ordinary open() starts after the console
constexpr int MAX_FDS = 64;          // 0..2 are the default stdin/stdout/stderr
constexpr int EMFILE = 24;
constexpr u64 MAX_IO = 1u << 20;     // 1 MiB per read/write call
constexpr usize PATH_MAX = vfs::NAME_CAPACITY;

constexpr int EPERM = 1, ENOENT = 2, ESRCH = 3, EIO = 5, EBADF = 9;
constexpr int ENOMEM = 12, EFAULT = 14, EACCES = 13;
constexpr int EINVAL = 22, ENOSYS = 38, ENOTTY = 25, ENOTDIR = 20, EISDIR = 21;
constexpr int EROFS = 30, EEXIST = 17, ENOSPC = 28, ENOTEMPTY = 39;
constexpr int EAGAIN = 11, EPIPE = 32, ERANGE = 34, ENODEV = 19, ECHILD = 10;
// Networking errors used by the AF_UNIX stream socket layer.
constexpr int EINTR = 4, ENOTSOCK = 88, ENOPROTOOPT = 92;
constexpr int EPROTONOSUPPORT = 93, EAFNOSUPPORT = 97, EADDRINUSE = 98;
constexpr int ECONNRESET = 104, EISCONN = 106, ENOTCONN = 107;
constexpr int ECONNREFUSED = 111, EINPROGRESS = 115;
// Linux pollfd event bits.  Only the reliable ready/nval bits are reported;
// POLLERR/POLLHUP are derived from the descriptor state below.
constexpr short POLLIN = 0x0001, POLLOUT = 0x0004;
constexpr short POLLERR = 0x0008, POLLHUP = 0x0010, POLLNVAL = 0x0020;
constexpr u64 MAX_POLL_FDS = 1024;
constexpr int LINUX_EBADF = EBADF;
constexpr u64 AT_FDCWD_BITS = static_cast<u64>(static_cast<i64>(-100));
constexpr u64 AT_EMPTY_PATH = 0x1000;

// Linux declares dirfd as `int`.  glibc often passes AT_FDCWD (-100) in a 64-bit
// register without sign extension (0xffffff9c), while other callers sign-extend
// it (0xffffffffffffff9c).  Both encodings mean the current working directory.
bool is_at_fdcwd(u64 dirfd) {
    return dirfd == AT_FDCWD_BITS ||
           dirfd == static_cast<u64>(static_cast<u32>(AT_FDCWD_BITS));
}
constexpr u64 GRND_NONBLOCK = 0x1, GRND_RANDOM = 0x2, GRND_INSECURE = 0x4;
// There is no separate blocking pool with entropy accounting, so GRND_RANDOM
// is deliberately rejected instead of being silently treated as urandom.
constexpr u64 GRND_SUPPORTED = GRND_NONBLOCK | GRND_INSECURE;

// Defined below with the clock_gettime/time implementations.
i64 wall_clock_ns();

// An open file description holds the state shared by dup()/dup2(): file offset,
// status flags and the VFS node.  A Descriptor is only a fd-table slot pointing
// at one of these, which is why lseek() on one fd moves all of its duplicates.
struct OpenFile;
using CloseHook = void (*)(void*);

struct OpenFile {
    vfs::Node* node;   // nullptr = default console (stdin/stdout/stderr)
    usize offset;
    int flags;
    int refs;
    CloseHook close_hook;  // releases pipe rings and LDSSFWO files
    void* hook_data;
    ldssfwo::File* ldssfwo;  // non-null for descriptors backed by LDSSFWO
};

struct Descriptor {
    OpenFile* file;
    bool used;
};

} // namespace

// Public (opaque in user/syscall.h) so a cloned Linux task can own its own fd
// table.  The shell and native int 0x80 programs keep using g_default_table.
struct FdTable {
    Descriptor fds[MAX_FDS];
    OpenFile files[MAX_FDS];
};

FdTable g_default_table;
// Per-CPU active descriptor table; fork/clone still attach private tables to
// tasks, and scheduler switches restore them with the rest of the task state.
typedef FdTable* __attribute__((may_alias)) FdTablePtrAlias;
#define g_active_table \
    (*reinterpret_cast<FdTablePtrAlias*>(&smp::current_cpu()->active_fd_table))

void init_tables() {
    smp::current_cpu()->active_fd_table = reinterpret_cast<u64>(&g_default_table);
}

namespace {

Descriptor* descriptor(u64 fd) {
    if (fd >= MAX_FDS) return nullptr;
    Descriptor& desc = g_active_table->fds[fd];
    return desc.used ? &desc : nullptr;
}

int access_mode(const Descriptor& desc) { return desc.file->flags & 3; }

OpenFile* allocate_open_file(FdTable* table, vfs::Node* node, int flags,
                             usize offset) {
    for (OpenFile& file : table->files) {
        if (file.refs != 0) continue;
        file.node = node;
        file.offset = offset;
        file.flags = flags;
        file.refs = 1;
        file.close_hook = nullptr;
        file.hook_data = nullptr;
        file.ldssfwo = nullptr;
        return &file;
    }
    return nullptr;
}

void retain(OpenFile* file) {
    if (file != nullptr) ++file->refs;
}

void release(OpenFile* file) {
    if (file == nullptr || --file->refs != 0) return;
    const CloseHook hook = file->close_hook;
    void* data = file->hook_data;
    file->node = nullptr;
    file->offset = 0;
    file->flags = 0;
    file->close_hook = nullptr;
    file->hook_data = nullptr;
    file->ldssfwo = nullptr;
    if (hook != nullptr) hook(data);
}

// fd 0/1/2 start as console descriptors.  A null node means "the default
// terminal", not an invalid fd; dup2()/open() can replace them with a VFS node.
// Each task gets its own FdTable; the shell and native programs use the
// embedded default table, so their ABI is unchanged.
void reset_table(FdTable* table) {
    if (table == nullptr) return;
    for (Descriptor& desc : table->fds) {
        if (desc.used) release(desc.file);
        desc.file = nullptr;
        desc.used = false;
    }
    memset(table->files, 0, sizeof(table->files));

    // Three distinct console descriptions: closing/redirecting one fd must not
    // disturb the other two.
    static const int console_flags[3] = {O_RDONLY, O_WRONLY, O_WRONLY};
    for (int fd = 0; fd < 3; ++fd) {
        OpenFile* file = allocate_open_file(table, nullptr, console_flags[fd], 0);
        if (file == nullptr) return;
        table->fds[fd].file = file;
        table->fds[fd].used = true;
    }
}

// WnShellUX attached to a PTY (SYS_WNKA_SHELL) must keep fd 0/1/2 across
// user::exec() and SYS_EXIT.  A plain reset would call pty_close(), free the
// slave PtyEnd and leave the shell reading/writing the physical console after
// a child program (for example vi) exits.  dup2() makes all three descriptors
// share one OpenFile, so the original objects (and their close hooks) must be
// preserved in place instead of being copied per descriptor.
void close_all_keep_stdio() {
    FdTable* table = g_active_table;
    OpenFile* keep_file[3] = {nullptr, nullptr, nullptr};
    bool keep_used[3] = {false, false, false};
    for (int fd = 0; fd < 3; ++fd) {
        Descriptor& desc = table->fds[fd];
        if (desc.used && desc.file != nullptr) {
            keep_file[fd] = desc.file;
            keep_used[fd] = true;
        }
    }

    for (usize i = 0; i < MAX_FDS; ++i) {
        if (i < 3 && keep_used[i]) continue;
        Descriptor& desc = table->fds[i];
        if (desc.used) release(desc.file);
        desc.file = nullptr;
        desc.used = false;
    }
    // Do not sweep table->files here: fork() clones descriptors that point at
    // OpenFile objects owned by another table.  release() already clears an
    // OpenFile when its last reference is gone; zeroing live slots corrupts the
    // surviving descriptors and breaks the PTY after a program exits.

    static const int console_flags[3] = {O_RDONLY, O_WRONLY, O_WRONLY};
    for (int fd = 0; fd < 3; ++fd) {
        Descriptor& desc = table->fds[fd];
        if (keep_used[fd]) {
            desc.file = keep_file[fd];
            desc.used = true;
            continue;
        }
        OpenFile* file = allocate_open_file(table, nullptr, console_flags[fd], 0);
        if (file == nullptr) continue;
        desc.file = file;
        desc.used = true;
    }
}

void reset_descriptors() {
    task::Task* self = task::current();
    if (self != nullptr && self->shell_attached) {
        close_all_keep_stdio();
        return;
    }
    reset_table(g_active_table);
}

int allocate_descriptor(vfs::Node* node, int flags, int first_fd = FIRST_FD) {
    FdTable* table = g_active_table;
    for (int fd = first_fd; fd < MAX_FDS; ++fd) {
        if (table->fds[fd].used) continue;
        const usize offset =
            (flags & O_APPEND) != 0 && node != nullptr ? node->size : 0;
        OpenFile* file = allocate_open_file(table, node, flags, offset);
        if (file == nullptr) return -1;
        table->fds[fd].file = file;
        table->fds[fd].used = true;
        return fd;
    }
    return -1;
}

// Linux dup()/fcntl(F_DUPFD) allocate the lowest free fd at or above `first`.
i64 duplicate_descriptor(u64 oldfd, int first) {
    Descriptor* old = descriptor(oldfd);
    if (old == nullptr) return -EBADF;
    if (first < 0 || first >= MAX_FDS) return -EMFILE;
    FdTable* table = g_active_table;
    for (int fd = first; fd < MAX_FDS; ++fd) {
        if (table->fds[fd].used) continue;
        retain(old->file);
        table->fds[fd].file = old->file;
        table->fds[fd].used = true;
        return fd;
    }
    return -EMFILE;
}

i64 redirect_descriptor(u64 oldfd, u64 newfd) {
    Descriptor* old = descriptor(oldfd);
    if (old == nullptr) return -EBADF;
    if (newfd >= MAX_FDS) return -EBADF;
    if (oldfd == newfd) return static_cast<i64>(newfd);
    FdTable* table = g_active_table;
    retain(old->file);
    if (table->fds[newfd].used) release(table->fds[newfd].file);
    table->fds[newfd].file = old->file; // closes the previous fd, as dup2 does
    table->fds[newfd].used = true;
    return static_cast<i64>(newfd);
}

// ---- pipe2: a real in-kernel ring buffer exposed through DeviceOps --------
namespace {

/* A blocking syscall must not spin with hlt: the processor stays inside this
 * task and any task pinned to the same CPU (a forked X11 client, another
 * shell) never gets scheduled.  When the scheduler has another ready task,
 * sleep for one tick; otherwise park in hlt until the next interrupt. */
void syscall_wait(void) {
    task::Task* self = task::current();
    if (self != nullptr && self->is_user_task) {
        task::sleep_ticks(1);
    } else {
        // Kernel tasks (including the PTY-attached in-kernel shell) must not
        // recurse here.  Park until the next interrupt, then re-check the ring.
        asm volatile("hlt" : : : "memory");
    }
}

constexpr usize PIPE_CAPACITY = 4096;
constexpr u64 LINUX_O_NONBLOCK = 0x800;
constexpr u64 LINUX_O_CLOEXEC = 0x80000;

struct PipeRing {
    u8 data[PIPE_CAPACITY];
    usize head, tail, count;
    int readers, writers;
    bool nonblock;
};

struct PipeEnd {
    vfs::Node node;   // must stay the first member for Node* -> PipeEnd*
    vfs::DeviceOps ops;
    PipeRing* ring;
    bool writable;
};

void pipe_close(void* data) {
    PipeEnd* end = static_cast<PipeEnd*>(data);
    if (end == nullptr) return;
    PipeRing* ring = end->ring;
    if (end->writable) {
        --ring->writers;
    } else {
        --ring->readers;
    }
    if (ring->readers == 0 && ring->writers == 0) heap::kfree(ring);
    heap::kfree(end);
}

i64 pipe_read(vfs::Node* node, u8* buffer, usize length) {
    if (length == 0) return 0;
    PipeEnd* end = reinterpret_cast<PipeEnd*>(node);
    PipeRing* ring = end->ring;
    while (ring->count == 0) {
        if (ring->writers == 0) return 0;          // EOF
        if (ring->nonblock) return -EAGAIN;
        syscall_wait();                             // timer wakes the syscall
    }
    const usize count = length < ring->count ? length : ring->count;
    for (usize i = 0; i < count; ++i) {
        buffer[i] = ring->data[(ring->head + i) % PIPE_CAPACITY];
    }
    ring->head = (ring->head + count) % PIPE_CAPACITY;
    ring->count -= count;
    return static_cast<i64>(count);
}

i64 pipe_write(vfs::Node* node, const u8* buffer, usize length) {
    if (length == 0) return 0;
    PipeEnd* end = reinterpret_cast<PipeEnd*>(node);
    PipeRing* ring = end->ring;
    if (ring->readers == 0) return -EPIPE;

    usize done = 0;
    while (done < length) {
        while (ring->count == PIPE_CAPACITY && ring->readers != 0) {
            if (ring->nonblock) {
                return done == 0 ? static_cast<i64>(-EAGAIN)
                                 : static_cast<i64>(done);
            }
            syscall_wait();
        }
        if (ring->readers == 0) {
            return done == 0 ? static_cast<i64>(-EPIPE)
                             : static_cast<i64>(done);
        }
        const usize room = PIPE_CAPACITY - ring->count;
        const usize count = room < length - done ? room : length - done;
        for (usize i = 0; i < count; ++i) {
            ring->data[(ring->tail + i) % PIPE_CAPACITY] = buffer[done + i];
        }
        ring->tail = (ring->tail + count) % PIPE_CAPACITY;
        ring->count += count;
        done += count;
    }
    return static_cast<i64>(done);
}

i64 linux_pipe2(u64 array, u64 flags) {
    if ((flags & ~(LINUX_O_NONBLOCK | LINUX_O_CLOEXEC)) != 0) return -EINVAL;
    if (!user::valid_user_range(array, 2 * sizeof(u32))) return -EFAULT;

    PipeRing* ring = static_cast<PipeRing*>(heap::kzalloc(sizeof(PipeRing)));
    PipeEnd* ends[2] = {
        static_cast<PipeEnd*>(heap::kzalloc(sizeof(PipeEnd))),
        static_cast<PipeEnd*>(heap::kzalloc(sizeof(PipeEnd))),
    };
    if (ring == nullptr || ends[0] == nullptr || ends[1] == nullptr) {
        if (ring != nullptr) heap::kfree(ring);
        if (ends[0] != nullptr) heap::kfree(ends[0]);
        if (ends[1] != nullptr) heap::kfree(ends[1]);
        return -ENOMEM;
    }

    ring->readers = 1;
    ring->writers = 1;
    ring->nonblock = (flags & LINUX_O_NONBLOCK) != 0;
    static const bool writable[2] = {false, true};
    for (int i = 0; i < 2; ++i) {
        PipeEnd* end = ends[i];
        end->ring = ring;
        end->writable = writable[i];
        end->node.type = vfs::NodeType::File;
        end->node.mode = 0010000u | 0600u; // S_IFIFO
        end->node.name[0] = 'p';
        end->node.name[1] = 'i';
        end->node.name[2] = 'p';
        end->node.name[3] = 'e';
        end->ops.read = i == 0 ? pipe_read : nullptr;
        end->ops.write = i == 1 ? pipe_write : nullptr;
        end->ops.ioctl = nullptr;
        end->node.device = &end->ops;
    }

    const int pipe_flags = (flags & LINUX_O_NONBLOCK) != 0 ? O_RDONLY | 0x800
                                                            : O_RDONLY;
    const int read_fd = allocate_descriptor(&ends[0]->node, pipe_flags, 0);
    if (read_fd < 0) {
        heap::kfree(ring);
        heap::kfree(ends[0]);
        heap::kfree(ends[1]);
        return -EMFILE;
    }
    const int write_fd = allocate_descriptor(
        &ends[1]->node, O_WRONLY | (ring->nonblock ? 0x800 : 0), 0);
    if (write_fd < 0) {
        release(g_active_table->fds[read_fd].file);
        g_active_table->fds[read_fd].used = false;
        g_active_table->fds[read_fd].file = nullptr;
        heap::kfree(ring);
        heap::kfree(ends[0]);
        heap::kfree(ends[1]);
        return -EMFILE;
    }
    g_active_table->fds[read_fd].file->close_hook = pipe_close;
    g_active_table->fds[read_fd].file->hook_data = ends[0];
    g_active_table->fds[write_fd].file->close_hook = pipe_close;
    g_active_table->fds[write_fd].file->hook_data = ends[1];

    const u32 fds[2] = {static_cast<u32>(read_fd), static_cast<u32>(write_fd)};
    memcpy(reinterpret_cast<void*>(array), fds, sizeof(fds));
    return 0;
}

} // namespace

// ---- pseudo-terminals ------------------------------------------------------
//
// A small but functional pty pair: /dev/ptmx allocates a master and a numbered
// slave (/dev/pts/N).  The slave side implements enough of the line
// discipline for an interactive shell: canonical buffering, erase/kill, echo
// and ONLCR output translation.  descisions are per-pty, and poll() reports
// master/slave readiness plus hang-up when the other side closes.
namespace {

constexpr int MAX_PTYS = 32;
constexpr usize PTY_CAPACITY = 4096;

constexpr u32 TTY_ISIG = 0x0001;
constexpr u32 TTY_ICANON = 0x0002;
constexpr u32 TTY_ECHO = 0x0008;
constexpr u32 TTY_ECHOE = 0x0010;
constexpr u32 TTY_ICRNL = 0x0100;
constexpr u32 TTY_OPOST = 0x0001;
constexpr u32 TTY_ONLCR = 0x0004;

constexpr u64 TIOCSWINSZ = 0x5414;
constexpr u64 TIOCGPTN = 0x80045430;
constexpr u64 TIOCSPTLCK = 0x40045431;

struct PtyRing {
    u8 data[PTY_CAPACITY];
    usize head, tail, count;
};

struct Pty {
    int used;
    int number;
    int locked;
    int master_open;
    int slave_open;
    int slave_ever_opened;
    PtyRing to_master;  // data written by the slave, read by the terminal
    PtyRing to_slave;   // keyboard bytes written by the master
    tty::Termios termios;
    // Line discipline captured before a foreground program runs in the
    // attached WnShellUX.  Programs such as vi switch the PTY to raw mode and
    // do not restore it; the shell needs the snapshot to put echo back.
    tty::Termios saved_termios;
    int saved_valid;
    tty::Winsize winsize;
};

struct PtyEnd {
    vfs::Node node;  // must stay first for Node* -> PtyEnd* casts
    vfs::DeviceOps ops;
    Pty* pty;
    bool master;
    bool nonblock;
};

Pty g_ptys[MAX_PTYS];

bool pty_canonical(const Pty* pty) {
    return (pty->termios.c_lflag & TTY_ICANON) != 0;
}

void pty_ring_clear(PtyRing* ring) {
    ring->head = 0;
    ring->tail = 0;
    ring->count = 0;
}

void pty_default_termios(tty::Termios& termios) {
    termios.c_iflag = TTY_ICRNL | 0x0400; // ICRNL | IXON
    termios.c_oflag = TTY_OPOST | TTY_ONLCR;
    termios.c_cflag = 0x00bf;
    termios.c_lflag =
        TTY_ISIG | TTY_ICANON | TTY_ECHO | TTY_ECHOE | 0x0020 | 0x8000;
    termios.c_cc[0] = 0x04; // VEOF
    termios.c_cc[2] = 0x7f; // VERASE
    termios.c_cc[3] = 0x15; // VKILL
    termios.c_ispeed = 38400;
    termios.c_ospeed = 38400;
}

void pty_ring_push(PtyRing* ring, u8 value) {
    if (ring->count == PTY_CAPACITY) return;
    ring->data[ring->tail] = value;
    ring->tail = (ring->tail + 1) % PTY_CAPACITY;
    ++ring->count;
}

u8 pty_ring_pop(PtyRing* ring) {
    const u8 value = ring->data[ring->head];
    ring->head = (ring->head + 1) % PTY_CAPACITY;
    --ring->count;
    return value;
}

u8 pty_ring_back(const PtyRing* ring) {
    return ring->data[(ring->tail + PTY_CAPACITY - 1) % PTY_CAPACITY];
}

void pty_ring_pop_back(PtyRing* ring) {
    if (ring->count == 0) return;
    ring->tail = (ring->tail + PTY_CAPACITY - 1) % PTY_CAPACITY;
    --ring->count;
}

bool pty_ring_has_newline(const PtyRing* ring) {
    for (usize i = 0; i < ring->count; ++i) {
        if (ring->data[(ring->head + i) % PTY_CAPACITY] == '\n') return true;
    }
    return false;
}

void pty_echo(Pty* pty, u8 byte) { pty_ring_push(&pty->to_master, byte); }

void pty_echo_bytes(Pty* pty, const char* text) {
    for (const char* p = text; *p != '\0'; ++p) {
        pty_echo(pty, static_cast<u8>(*p));
    }
}

void pty_close(void* data) {
    PtyEnd* end = static_cast<PtyEnd*>(data);
    if (end == nullptr) return;
    Pty* pty = end->pty;
    if (end->master) {
        if (pty->master_open > 0) --pty->master_open;
    } else {
        if (pty->slave_open > 0) --pty->slave_open;
    }
    if (pty->master_open <= 0 && pty->slave_open <= 0) {
        pty->used = 0;
        memset(pty, 0, sizeof(*pty));
    }
    heap::kfree(end);
}

i64 pty_master_read(PtyEnd* end, u8* buffer, usize length) {
    if (length == 0) return 0;
    Pty* pty = end->pty;
    for (;;) {
        if (pty->to_master.count != 0) break;
        if (pty->slave_open == 0) {
            if (pty->slave_ever_opened) return -EIO;
            if (end->nonblock) return -EAGAIN;
            syscall_wait();
            continue;
        }
        if (end->nonblock) return -EAGAIN;
        syscall_wait();
    }
    usize count = pty->to_master.count;
    if (count > length) count = length;
    for (usize i = 0; i < count; ++i) buffer[i] = pty_ring_pop(&pty->to_master);
    return static_cast<i64>(count);
}

i64 pty_master_write(PtyEnd* end, const u8* buffer, usize length) {
    Pty* pty = end->pty;
    if (pty->slave_open == 0) return -EIO;
    const bool canonical = pty_canonical(pty);
    const bool echo = (pty->termios.c_lflag & TTY_ECHO) != 0;
    const bool echo_erase = (pty->termios.c_lflag & TTY_ECHOE) != 0;
    const bool icrnl = (pty->termios.c_iflag & TTY_ICRNL) != 0;

    for (usize i = 0; i < length; ++i) {
        u8 byte = buffer[i];
        // The PTY slave may be running a program that does not implement ^C
        // itself (BusyBox vi just prints "not implemented").  Stop only the
        // foreground program of the shell bound to this PTY.
        if (byte == 0x03 &&
            user::terminate_attached_program(pty, -130)) {
            // Consumed by the attached shell as a foreground-program stop.
            // Do not also deliver it to the slave: the returning shell would
            // read ^C as a new line edit and try to terminate itself.
            continue;
        }
        if (icrnl && byte == '\r') byte = '\n';
        if (canonical) {
            if (byte == 0x7f || byte == '\b') {
                if (pty->to_slave.count != 0 &&
                    pty_ring_back(&pty->to_slave) != '\n') {
                    pty_ring_pop_back(&pty->to_slave);
                }
                if (echo && echo_erase) pty_echo_bytes(pty, "\b \b");
                continue;
            }
            if (byte == 0x15) { /* VKILL */
                while (pty->to_slave.count != 0 &&
                       pty_ring_back(&pty->to_slave) != '\n') {
                    pty_ring_pop_back(&pty->to_slave);
                    if (echo && echo_erase) pty_echo_bytes(pty, "\b \b");
                }
                continue;
            }
        }
        pty_ring_push(&pty->to_slave, byte);
        if (echo) {
            if (byte == '\n') {
                pty_echo(pty, '\r');
                pty_echo(pty, '\n');
            } else if (byte == '\t' || byte >= 0x20) {
                pty_echo(pty, byte);
            }
        }
    }
    return static_cast<i64>(length);
}

i64 pty_slave_read(PtyEnd* end, u8* buffer, usize length) {
    if (length == 0) return 0;
    Pty* pty = end->pty;
    const bool canonical = pty_canonical(pty);
    for (;;) {
        if (pty->to_slave.count != 0 &&
            (!canonical || pty_ring_has_newline(&pty->to_slave))) {
            break;
        }
        if (pty->master_open == 0) return 0; // EOF when the terminal closes
        if (end->nonblock) return -EAGAIN;
        syscall_wait();
    }

    usize count = pty->to_slave.count;
    if (canonical) {
        count = 0;
        while (count < pty->to_slave.count) {
            const u8 byte =
                pty->to_slave.data[(pty->to_slave.head + count) %
                                   PTY_CAPACITY];
            ++count;
            if (byte == '\n') break;
        }
    }
    if (count > length) count = length;
    for (usize i = 0; i < count; ++i) buffer[i] = pty_ring_pop(&pty->to_slave);
    return static_cast<i64>(count);
}

i64 pty_slave_write(PtyEnd* end, const u8* buffer, usize length) {
    Pty* pty = end->pty;
    if (pty->master_open == 0) return -EIO;
    const bool onlcr = (pty->termios.c_oflag & TTY_OPOST) != 0 &&
                       (pty->termios.c_oflag & TTY_ONLCR) != 0;
    for (usize i = 0; i < length; ++i) {
        if (onlcr && buffer[i] == '\n') pty_ring_push(&pty->to_master, '\r');
        pty_ring_push(&pty->to_master, buffer[i]);
    }
    return static_cast<i64>(length);
}

i64 pty_read_node(vfs::Node* node, u8* buffer, usize length) {
    PtyEnd* end = reinterpret_cast<PtyEnd*>(node);
    return end->master ? pty_master_read(end, buffer, length)
                       : pty_slave_read(end, buffer, length);
}

i64 pty_write_node(vfs::Node* node, const u8* buffer, usize length) {
    PtyEnd* end = reinterpret_cast<PtyEnd*>(node);
    return end->master ? pty_master_write(end, buffer, length)
                       : pty_slave_write(end, buffer, length);
}

Pty* attached_shell_pty() {
    task::Task* self = task::current();
    if (self == nullptr || !self->shell_attached) return nullptr;
    // SYS_WNKA_SHELL captured this pointer before user::exec() reset the
    // descriptor table for the foreground program.  Resolving shell_in_fd
    // here would find the program's fresh console fd instead of the PTY.
    return static_cast<Pty*>(self->shell_pty);
}

Pty* kernel_fd_pty(int fd) {
    Descriptor* desc = descriptor(static_cast<u64>(fd));
    if (desc == nullptr || desc->file->node == nullptr) return nullptr;
    vfs::Node* node = desc->file->node;
    if (node->device == nullptr ||
        node->device->read != pty_read_node ||
        node->device->write != pty_write_node) {
        return nullptr;
    }
    return reinterpret_cast<PtyEnd*>(node)->pty;
}

// Captured by user::exec just before a foreground program is entered.
void pty_snapshot_attached() {
    Pty* pty = attached_shell_pty();
    if (pty == nullptr) return;
    pty->saved_termios = pty->termios;
    pty->saved_valid = 1;
}

// A terminal host that closed its master leaves the slave at EOF.  The
// attached shell must exit instead of spinning on getchar() == -1.
bool pty_attached_eof() {
    Pty* pty = attached_shell_pty();
    if (pty == nullptr) return false;
    return pty->master_open == 0;
}

// Restore the shell's line discipline after the foreground program unwinds.
// BusyBox vi leaves the PTY in raw mode without echo, which made typed commands
// invisible and left the editor's ~ column/status line on screen.  Only a
// changed discipline is reset (and the screen cleared), so ordinary programs
// keep their already printed output visible.
void pty_restore_attached() {
    Pty* pty = attached_shell_pty();
    if (pty == nullptr) return;

    if (pty->saved_valid &&
        memcmp(&pty->termios, &pty->saved_termios,
               sizeof(tty::Termios)) == 0) {
        pty->saved_valid = 0;
        return;
    }
    if (pty->saved_valid) {
        pty->termios = pty->saved_termios;
        pty->saved_valid = 0;
    } else {
        pty_default_termios(pty->termios);
    }
    pty_ring_clear(&pty->to_slave);
    pty_echo_bytes(pty, "\033[2J\033[H");
}

i64 pty_ioctl_node(vfs::Node* node, u64 request, u64 arg) {
    PtyEnd* end = reinterpret_cast<PtyEnd*>(node);
    Pty* pty = end->pty;
    switch (request) {
        case tty::TCGETS:
            if (!user::valid_user_range(arg, sizeof(tty::Termios))) return -EFAULT;
            memcpy(reinterpret_cast<void*>(arg), &pty->termios,
                   sizeof(pty->termios));
            return 0;
        case tty::TCSETS:
        case tty::TCSETSW:
        case tty::TCSETSF:
            if (!user::valid_user_range(arg, sizeof(tty::Termios))) return -EFAULT;
            memcpy(&pty->termios, reinterpret_cast<const void*>(arg),
                   sizeof(pty->termios));
            return 0;
        case tty::TCGETS2: {
            if (!user::valid_user_range(arg, sizeof(tty::Termios2))) return -EFAULT;
            tty::Termios2 out;
            memset(&out, 0, sizeof(out));
            out.c_iflag = pty->termios.c_iflag;
            out.c_oflag = pty->termios.c_oflag;
            out.c_cflag = pty->termios.c_cflag;
            out.c_lflag = pty->termios.c_lflag;
            out.c_line = pty->termios.c_line;
            memcpy(out.c_cc, pty->termios.c_cc, sizeof(out.c_cc));
            out.c_ispeed = pty->termios.c_ispeed;
            out.c_ospeed = pty->termios.c_ospeed;
            memcpy(reinterpret_cast<void*>(arg), &out, sizeof(out));
            return 0;
        }
        case tty::TCSETS2:
        case tty::TCSETSW2:
        case tty::TCSETSF2: {
            if (!user::valid_user_range(arg, sizeof(tty::Termios2))) return -EFAULT;
            tty::Termios2 in;
            memcpy(&in, reinterpret_cast<const void*>(arg), sizeof(in));
            pty->termios.c_iflag = in.c_iflag;
            pty->termios.c_oflag = in.c_oflag;
            pty->termios.c_cflag = in.c_cflag;
            pty->termios.c_lflag = in.c_lflag;
            pty->termios.c_line = in.c_line;
            memcpy(pty->termios.c_cc, in.c_cc,
                   sizeof(in.c_cc) < sizeof(pty->termios.c_cc)
                       ? sizeof(in.c_cc)
                       : sizeof(pty->termios.c_cc));
            pty->termios.c_ispeed = in.c_ispeed;
            pty->termios.c_ospeed = in.c_ospeed;
            return 0;
        }
        case tty::TIOCGWINSZ:
            if (!user::valid_user_range(arg, sizeof(tty::Winsize))) return -EFAULT;
            memcpy(reinterpret_cast<void*>(arg), &pty->winsize,
                   sizeof(pty->winsize));
            return 0;
        case TIOCSWINSZ:
            if (!user::valid_user_range(arg, sizeof(tty::Winsize))) return -EFAULT;
            memcpy(&pty->winsize, reinterpret_cast<const void*>(arg),
                   sizeof(pty->winsize));
            return 0;
        case TIOCGPTN: {
            if (!end->master) return -ENOTTY;
            if (!user::valid_user_range(arg, sizeof(u32))) return -EFAULT;
            const u32 number = static_cast<u32>(pty->number);
            memcpy(reinterpret_cast<void*>(arg), &number, sizeof(number));
            return 0;
        }
        case TIOCSPTLCK: {
            if (!end->master) return -ENOTTY;
            if (!user::valid_user_range(arg, sizeof(int))) return -EFAULT;
            int value = 0;
            memcpy(&value, reinterpret_cast<const void*>(arg), sizeof(value));
            pty->locked = value != 0;
            return 0;
        }
        default:
            return -ENOTTY;
    }
}

PtyEnd* pty_make_end(Pty* pty, bool master, int flags, const char* name,
                     int* error) {
    PtyEnd* end = static_cast<PtyEnd*>(heap::kzalloc(sizeof(PtyEnd)));
    if (end == nullptr) {
        *error = ENOMEM;
        return nullptr;
    }
    end->pty = pty;
    end->master = master;
    end->nonblock = (flags & LINUX_O_NONBLOCK) != 0;
    end->node.type = vfs::NodeType::File;
    end->node.mode = 0020666u; // S_IFCHR | 0666
    usize length = strlen(name);
    if (length >= vfs::NAME_CAPACITY) length = vfs::NAME_CAPACITY - 1;
    memcpy(end->node.name, name, length);
    end->node.name[length] = '\0';
    end->ops.read = pty_read_node;
    end->ops.write = pty_write_node;
    end->ops.ioctl = pty_ioctl_node;
    end->node.device = &end->ops;
    return end;
}

u64 pty_open_master(int flags, int* error) {
    for (int index = 0; index < MAX_PTYS; ++index) {
        Pty* pty = &g_ptys[index];
        if (pty->used) continue;
        memset(pty, 0, sizeof(*pty));
        pty->used = 1;
        pty->number = index;
        pty->locked = 1;
        pty->master_open = 1;
        pty->slave_open = 0;
        pty->slave_ever_opened = 0;
        pty_ring_clear(&pty->to_master);
        pty_ring_clear(&pty->to_slave);
        pty_default_termios(pty->termios);
        pty->winsize.row = 24;
        pty->winsize.col = 80;
        pty->winsize.xpixel = 0;
        pty->winsize.ypixel = 0;

        PtyEnd* end = pty_make_end(pty, true, flags, "ptmx", error);
        if (end == nullptr) {
            memset(pty, 0, sizeof(*pty));
            return static_cast<u64>(-1);
        }
        const int fd = allocate_descriptor(&end->node, flags, 0);
        if (fd < 0) {
            heap::kfree(end);
            memset(pty, 0, sizeof(*pty));
            *error = EMFILE;
            return static_cast<u64>(-1);
        }
        g_active_table->fds[fd].file->close_hook = pty_close;
        g_active_table->fds[fd].file->hook_data = end;
        return static_cast<u64>(fd);
    }
    *error = ENOMEM;
    return static_cast<u64>(-1);
}

u64 pty_open_slave(const char* digits, int flags, int* error) {
    if (digits == nullptr || digits[0] == '\0') {
        *error = ENOENT;
        return static_cast<u64>(-1);
    }
    int index = 0;
    for (const char* p = digits; *p != '\0'; ++p) {
        if (*p < '0' || *p > '9') {
            *error = ENOENT;
            return static_cast<u64>(-1);
        }
        index = index * 10 + (*p - '0');
        if (index >= MAX_PTYS) {
            *error = ENOENT;
            return static_cast<u64>(-1);
        }
    }
    Pty* pty = &g_ptys[index];
    if (!pty->used || pty->master_open <= 0) {
        *error = ENOENT;
        return static_cast<u64>(-1);
    }
    if (pty->locked) {
        *error = EACCES;
        return static_cast<u64>(-1);
    }
    PtyEnd* end = pty_make_end(pty, false, flags, "pts", error);
    if (end == nullptr) return static_cast<u64>(-1);
    const int fd = allocate_descriptor(&end->node, flags, 0);
    if (fd < 0) {
        heap::kfree(end);
        *error = EMFILE;
        return static_cast<u64>(-1);
    }
    ++pty->slave_open;
    pty->slave_ever_opened = 1;
    g_active_table->fds[fd].file->close_hook = pty_close;
    g_active_table->fds[fd].file->hook_data = end;
    return static_cast<u64>(fd);
}

bool pty_read_ready(const PtyEnd* end) {
    const Pty* pty = end->pty;
    if (end->master) {
        return pty->to_master.count != 0 ||
               (pty->slave_ever_opened && pty->slave_open == 0);
    }
    if (pty->to_slave.count == 0) return pty->master_open == 0;
    return !pty_canonical(pty) ||
           pty_ring_has_newline(&pty->to_slave);
}

bool pty_write_ready(const PtyEnd* end) {
    const Pty* pty = end->pty;
    if (end->master) return pty->slave_open != 0;
    return pty->master_open != 0;
}

bool pty_hangup(const PtyEnd* end) {
    const Pty* pty = end->pty;
    if (end->master) return pty->slave_ever_opened && pty->slave_open == 0;
    return pty->master_open == 0;
}

} // namespace

// ---- AF_UNIX stream sockets -----------------------------------------------
//
// LSSFWO needs an X11 transport, so the Linux syscall layer exposes a small
// but real AF_UNIX SOCK_STREAM implementation.  It deliberately supports only
// what a local display server needs: pathname/abstract bind/connect, listen,
// accept, blocking and non-blocking read/write, shutdown and poll.  Socket
// endpoints are a fixed pool (no heap allocation while a spinlock is held) and
// every buffer operation is bounded by SOCKET_BUFFER.
namespace {

constexpr int AF_UNIX_FAMILY = 1;
constexpr int SOCK_STREAM_TYPE = 1;
constexpr int SOCK_NONBLOCK_FLAG = 0x800;
constexpr int SOCK_CLOEXEC_FLAG = 0x80000;
constexpr usize SOCKET_BUFFER = 16384;
constexpr usize SOCKET_PATH_MAX = 108;
// Each AF_UNIX connection consumes two endpoints (client + accepted server
// side), so 32 X11 clients need 64 endpoints plus the listener and a few
// socketpair()-based tests.
constexpr usize MAX_SOCKETS = 128;
constexpr usize MAX_PENDING = 32;
constexpr u64 SO_ERROR_OPTION = 4;

struct SocketEnd {
    vfs::Node node;   // must be first: DeviceOps callbacks cast Node* back
    vfs::DeviceOps ops;
    u8 inbox[SOCKET_BUFFER];
    usize head, tail, count;
    SocketEnd* peer;
    SocketEnd* listener;  // set while queued on a listening socket
    SocketEnd* pending[MAX_PENDING];
    usize pending_count;
    usize backlog;
    usize local_len;
    char local_path[SOCKET_PATH_MAX];
    usize remote_len;
    char remote_path[SOCKET_PATH_MAX];
    bool used;
    bool listening;
    bool bound;       // explicitly bound; accepted sockets only inherit the path
    bool peer_closed;
    bool nonblock;
    bool read_shutdown;
    bool write_shutdown;
};

SocketEnd g_sockets[MAX_SOCKETS];
SpinLock g_socket_lock;

bool socket_path_equal(const SocketEnd* end, const char* path, usize length) {
    return end->local_len == length &&
           (length == 0 || memcmp(end->local_path, path, length) == 0);
}

SocketEnd* socket_alloc_locked() {
    for (usize i = 0; i < MAX_SOCKETS; ++i) {
        if (!g_sockets[i].used) return &g_sockets[i];
    }
    return nullptr;
}

void socket_destroy_locked(SocketEnd* end) {
    if (end == nullptr || !end->used) return;
    if (end->listener != nullptr) {
        SocketEnd* listener = end->listener;
        for (usize i = 0; i < listener->pending_count; ++i) {
            if (listener->pending[i] != end) continue;
            listener->pending[i] = listener->pending[--listener->pending_count];
            break;
        }
        end->listener = nullptr;
    }
    SocketEnd* peer = end->peer;
    if (peer != nullptr) {
        peer->peer = nullptr;
        peer->peer_closed = true;
        end->peer = nullptr;
    }
    end->pending_count = 0;
    end->used = false;
}

i64 socket_read(vfs::Node* node, u8* buffer, usize length) {
    if (length == 0) return 0;
    SocketEnd* end = reinterpret_cast<SocketEnd*>(node);
    for (;;) {
        spinlock_lock(&g_socket_lock);
        if (!end->used || end->read_shutdown) {
            spinlock_unlock(&g_socket_lock);
            return 0;
        }
        if (end->count != 0) {
            const usize take = length < end->count ? length : end->count;
            for (usize i = 0; i < take; ++i) {
                buffer[i] = end->inbox[(end->head + i) % SOCKET_BUFFER];
            }
            end->head = (end->head + take) % SOCKET_BUFFER;
            end->count -= take;
            spinlock_unlock(&g_socket_lock);
            return static_cast<i64>(take);
        }
        if (end->peer == nullptr || end->peer_closed) {
            spinlock_unlock(&g_socket_lock);
            return 0;  // EOF: the peer called close()/shutdown(SHUT_WR)
        }
        const bool nonblock = end->nonblock;
        spinlock_unlock(&g_socket_lock);
        if (nonblock) return -EAGAIN;
        syscall_wait();  // timer re-checks the ring, like pipe_read()
    }
}

i64 socket_write(vfs::Node* node, const u8* buffer, usize length) {
    if (length == 0) return 0;
    SocketEnd* end = reinterpret_cast<SocketEnd*>(node);
    usize done = 0;
    for (;;) {
        spinlock_lock(&g_socket_lock);
        SocketEnd* peer = end->peer;
        if (!end->used || end->write_shutdown || peer == nullptr ||
            !peer->used || peer->peer_closed || peer->read_shutdown) {
            spinlock_unlock(&g_socket_lock);
            return done == 0 ? static_cast<i64>(-EPIPE) : static_cast<i64>(done);
        }
        const usize room = SOCKET_BUFFER - peer->count;
        if (room != 0) {
            const usize put = (length - done) < room ? (length - done) : room;
            for (usize i = 0; i < put; ++i) {
                peer->inbox[(peer->tail + i) % SOCKET_BUFFER] = buffer[done + i];
            }
            peer->tail = (peer->tail + put) % SOCKET_BUFFER;
            peer->count += put;
            done += put;
            spinlock_unlock(&g_socket_lock);
            if (done == length) return static_cast<i64>(done);
            continue;
        }
        const bool nonblock = end->nonblock;
        spinlock_unlock(&g_socket_lock);
        if (nonblock) {
            return done == 0 ? static_cast<i64>(-EAGAIN)
                             : static_cast<i64>(done);
        }
        syscall_wait();
    }
}

// True once the peer end is gone.  A listening socket and a freshly created
// socket have no peer by design, so they are not "hung up".
bool socket_hup(const SocketEnd* end) {
    return !end->used || end->peer_closed;
}

bool socket_read_ready(const SocketEnd* end) {
    if (!end->used) return true;
    if (end->listening) return end->pending_count != 0;
    if (end->read_shutdown || end->count != 0) return true;
    return socket_hup(end);
}

bool socket_write_ready(const SocketEnd* end) {
    if (!end->used || end->write_shutdown) return false;
    SocketEnd* peer = end->peer;
    return peer != nullptr && peer->used && !peer->peer_closed &&
           !peer->read_shutdown && peer->count < SOCKET_BUFFER;
}

void socket_init(SocketEnd* end) {
    memset(end, 0, sizeof(*end));
    end->used = true;
    end->node.type = vfs::NodeType::File;
    end->node.mode = 0140000u | 0600u;  // S_IFSOCK | 0600
    end->node.name[0] = 's';
    end->node.name[1] = 'o';
    end->node.name[2] = 'c';
    end->node.name[3] = 'k';
    end->ops.read = socket_read;
    end->ops.write = socket_write;
    end->ops.ioctl = nullptr;
    end->node.device = &end->ops;
}

void socket_close(void* data) {
    SocketEnd* end = static_cast<SocketEnd*>(data);
    if (end == nullptr) return;
    SocketEnd* queued[MAX_PENDING];
    usize queued_count = 0;
    spinlock_lock(&g_socket_lock);
    if (end->used) {
        if (end->listening) {
            queued_count = end->pending_count;
            for (usize i = 0; i < queued_count; ++i) {
                queued[i] = end->pending[i];
            }
        }
        socket_destroy_locked(end);
    }
    spinlock_unlock(&g_socket_lock);
    // Closing a listener also closes connections that were never accepted.
    for (usize i = 0; i < queued_count; ++i) socket_close(queued[i]);
}

int socket_install(SocketEnd* end) {
    const int flags = O_RDWR | (end->nonblock ? LINUX_O_NONBLOCK : 0);
    const int fd = allocate_descriptor(&end->node, flags, 0);
    if (fd < 0) return -1;
    OpenFile& file = *g_active_table->fds[fd].file;
    file.close_hook = socket_close;
    file.hook_data = end;
    return fd;
}

bool descriptor_is_socket(const Descriptor* desc) {
    return desc != nullptr && desc->file != nullptr &&
           desc->file->close_hook == socket_close &&
           desc->file->hook_data != nullptr;
}

SocketEnd* socket_of(const Descriptor* desc) {
    return descriptor_is_socket(desc)
               ? static_cast<SocketEnd*>(desc->file->hook_data)
               : nullptr;
}

int read_sockaddr(u64 address, u64 length, char* path, usize* path_len) {
    if (length < 2 || length > 2 + SOCKET_PATH_MAX) return EINVAL;
    if (!user::valid_user_range(address, length)) return EFAULT;
    u16 family = 0;
    memcpy(&family, reinterpret_cast<const void*>(address), sizeof(family));
    if (family != AF_UNIX_FAMILY) return EAFNOSUPPORT;
    const usize bytes = static_cast<usize>(length) - 2;
    if (bytes != 0) {
        memcpy(path, reinterpret_cast<const void*>(address + 2), bytes);
    }
    if (bytes != 0 && path[0] != '\0') {
        usize n = 0;
        while (n < bytes && path[n] != '\0') ++n;
        if (n == bytes) return EINVAL;  // pathname must be NUL terminated
        *path_len = n;
    } else {
        *path_len = bytes;  // abstract namespace keeps its leading NUL
    }
    return 0;
}

int write_sockaddr_data(u64 address, u64 length_address, const char* path,
                        usize path_len) {
    if (length_address == 0) return 0;
    if (!user::valid_user_range(length_address, sizeof(u32))) return EFAULT;
    u32 capacity = 0;
    memcpy(&capacity, reinterpret_cast<const void*>(length_address),
           sizeof(capacity));
    if (address == 0 || capacity == 0) {
        capacity = 0;
        return copy_out(length_address, &capacity, sizeof(capacity))
                   ? 0
                   : EFAULT;
    }
    struct WNK_PACKED SockaddrUn {
        u16 family;
        char path[SOCKET_PATH_MAX];
    } addr;
    memset(&addr, 0, sizeof(addr));
    addr.family = AF_UNIX_FAMILY;
    if (path_len != 0) memcpy(addr.path, path, path_len);
    const usize total = 2 + path_len;
    const usize amount = capacity < total ? capacity : total;
    if (!copy_out(address, &addr, amount)) return EFAULT;
    capacity = static_cast<u32>(total);
    return copy_out(length_address, &capacity, sizeof(capacity)) ? 0 : EFAULT;
}

int write_sockaddr(u64 address, u64 length_address, const SocketEnd* end) {
    return write_sockaddr_data(address, length_address,
                               end != nullptr ? end->local_path : nullptr,
                               end != nullptr ? end->local_len : 0);
}

i64 linux_socket(u64 domain, u64 type, u64 protocol) {
    if (domain != AF_UNIX_FAMILY) return -EAFNOSUPPORT;
    if (protocol != 0) return -EPROTONOSUPPORT;
    const u64 base = type & ~(static_cast<u64>(SOCK_NONBLOCK_FLAG) |
                              static_cast<u64>(SOCK_CLOEXEC_FLAG));
    if (base != SOCK_STREAM_TYPE) return -EPROTONOSUPPORT;

    spinlock_lock(&g_socket_lock);
    SocketEnd* end = socket_alloc_locked();
    if (end != nullptr) {
        socket_init(end);
        end->nonblock = (type & SOCK_NONBLOCK_FLAG) != 0;
    }
    spinlock_unlock(&g_socket_lock);
    if (end == nullptr) return -EMFILE;

    const int fd = socket_install(end);
    if (fd < 0) {
        socket_close(end);
        return -EMFILE;
    }
    return fd;
}

i64 linux_socketpair(u64 domain, u64 type, u64 protocol, u64 array) {
    if (domain != AF_UNIX_FAMILY) return -EAFNOSUPPORT;
    if (protocol != 0) return -EPROTONOSUPPORT;
    const u64 base = type & ~(static_cast<u64>(SOCK_NONBLOCK_FLAG) |
                              static_cast<u64>(SOCK_CLOEXEC_FLAG));
    if (base != SOCK_STREAM_TYPE) return -EPROTONOSUPPORT;
    if (!user::valid_user_range(array, 2 * sizeof(u32))) return -EFAULT;

    spinlock_lock(&g_socket_lock);
    SocketEnd* first = socket_alloc_locked();
    SocketEnd* second = nullptr;
    if (first != nullptr) {
        socket_init(first);
        second = socket_alloc_locked();
        if (second != nullptr) socket_init(second);
    }
    if (first != nullptr && second != nullptr) {
        first->peer = second;
        second->peer = first;
        first->nonblock = second->nonblock =
            (type & SOCK_NONBLOCK_FLAG) != 0;
    }
    spinlock_unlock(&g_socket_lock);
    if (first == nullptr || second == nullptr) {
        if (first != nullptr) socket_close(first);
        return -EMFILE;
    }

    const int first_fd = socket_install(first);
    if (first_fd < 0) {
        socket_close(first);
        socket_close(second);
        return -EMFILE;
    }
    const int second_fd = socket_install(second);
    if (second_fd < 0) {
        release(g_active_table->fds[first_fd].file);
        g_active_table->fds[first_fd].file = nullptr;
        g_active_table->fds[first_fd].used = false;
        socket_close(second);
        return -EMFILE;
    }
    const u32 fds[2] = {static_cast<u32>(first_fd),
                        static_cast<u32>(second_fd)};
    if (!copy_out(array, fds, sizeof(fds))) return -EFAULT;
    return 0;
}

i64 linux_bind(u64 fd, u64 address, u64 length) {
    Descriptor* desc = descriptor(fd);
    SocketEnd* end = socket_of(desc);
    if (end == nullptr) return -ENOTSOCK;
    char path[SOCKET_PATH_MAX];
    usize path_len = 0;
    const int error = read_sockaddr(address, length, path, &path_len);
    if (error != 0) return -error;
    if (path_len == 0) return -EINVAL;

    spinlock_lock(&g_socket_lock);
    if (!end->used) {
        spinlock_unlock(&g_socket_lock);
        return -ENOTSOCK;
    }
    if (end->bound || end->listening || end->peer != nullptr) {
        spinlock_unlock(&g_socket_lock);
        return -EINVAL;
    }
    for (usize i = 0; i < MAX_SOCKETS; ++i) {
        const SocketEnd& other = g_sockets[i];
        if (!other.used || !other.bound) continue;
        if (socket_path_equal(&other, path, path_len)) {
            spinlock_unlock(&g_socket_lock);
            return -EADDRINUSE;
        }
    }
    memcpy(end->local_path, path, path_len);
    end->local_len = path_len;
    end->bound = true;
    spinlock_unlock(&g_socket_lock);
    return 0;
}

i64 linux_listen(u64 fd, u64 backlog) {
    SocketEnd* end = socket_of(descriptor(fd));
    if (end == nullptr) return -ENOTSOCK;
    spinlock_lock(&g_socket_lock);
    if (!end->used) {
        spinlock_unlock(&g_socket_lock);
        return -ENOTSOCK;
    }
    if (!end->bound || end->peer != nullptr) {
        spinlock_unlock(&g_socket_lock);
        return -EINVAL;
    }
    end->listening = true;
    end->backlog = backlog == 0 ? 1
                    : backlog > MAX_PENDING ? MAX_PENDING
                                            : static_cast<usize>(backlog);
    spinlock_unlock(&g_socket_lock);
    return 0;
}

i64 linux_connect(u64 fd, u64 address, u64 length) {
    SocketEnd* end = socket_of(descriptor(fd));
    if (end == nullptr) return -ENOTSOCK;
    char path[SOCKET_PATH_MAX];
    usize path_len = 0;
    const int error = read_sockaddr(address, length, path, &path_len);
    if (error != 0) return -error;

    spinlock_lock(&g_socket_lock);
    if (!end->used) {
        spinlock_unlock(&g_socket_lock);
        return -ENOTSOCK;
    }
    if (end->listening) {
        spinlock_unlock(&g_socket_lock);
        return -EISCONN;
    }
    if (end->peer != nullptr) {
        spinlock_unlock(&g_socket_lock);
        return -EISCONN;
    }
    SocketEnd* listener = nullptr;
    for (usize i = 0; i < MAX_SOCKETS; ++i) {
        SocketEnd& candidate = g_sockets[i];
        if (!candidate.used || !candidate.bound || !candidate.listening) {
            continue;
        }
        if (socket_path_equal(&candidate, path, path_len)) {
            listener = &candidate;
            break;
        }
    }
    if (listener == nullptr ||
        listener->pending_count >= listener->backlog) {
        spinlock_unlock(&g_socket_lock);
        return -ECONNREFUSED;
    }
    SocketEnd* server = socket_alloc_locked();
    if (server == nullptr) {
        spinlock_unlock(&g_socket_lock);
        return -EMFILE;
    }
    socket_init(server);
    server->peer = end;
    end->peer = server;
    server->local_len = listener->local_len;
    memcpy(server->local_path, listener->local_path, listener->local_len);
    end->remote_len = listener->local_len;
    memcpy(end->remote_path, listener->local_path, listener->local_len);
    server->remote_len = end->local_len;
    if (end->local_len != 0) {
        memcpy(server->remote_path, end->local_path, end->local_len);
    }
    server->listener = listener;
    listener->pending[listener->pending_count++] = server;
    spinlock_unlock(&g_socket_lock);
    return 0;
}

i64 linux_accept4(u64 fd, u64 address, u64 length_address, u64 flags) {
    if ((flags & ~(static_cast<u64>(SOCK_NONBLOCK_FLAG) |
                   static_cast<u64>(SOCK_CLOEXEC_FLAG))) != 0) {
        return -EINVAL;
    }
    SocketEnd* listener = socket_of(descriptor(fd));
    if (listener == nullptr) return -ENOTSOCK;
    for (;;) {
        spinlock_lock(&g_socket_lock);
        if (!listener->used) {
            spinlock_unlock(&g_socket_lock);
            return -ENOTSOCK;
        }
        if (!listener->listening) {
            spinlock_unlock(&g_socket_lock);
            return -EINVAL;
        }
        if (listener->pending_count != 0) {
            SocketEnd* connection = listener->pending[0];
            for (usize i = 1; i < listener->pending_count; ++i) {
                listener->pending[i - 1] = listener->pending[i];
            }
            --listener->pending_count;
            connection->listener = nullptr;
            connection->nonblock = (flags & SOCK_NONBLOCK_FLAG) != 0;
            spinlock_unlock(&g_socket_lock);

            const int new_fd = socket_install(connection);
            if (new_fd < 0) {
                socket_close(connection);
                return -EMFILE;
            }
            if (address != 0 && length_address != 0) {
                const int write_error =
                    write_sockaddr_data(address, length_address,
                                        connection->remote_path,
                                        connection->remote_len);
                if (write_error != 0) {
                    release(g_active_table->fds[new_fd].file);
                    g_active_table->fds[new_fd].file = nullptr;
                    g_active_table->fds[new_fd].used = false;
                    return -write_error;
                }
            }
            return new_fd;
        }
        const bool nonblock = listener->nonblock;
        spinlock_unlock(&g_socket_lock);
        if (nonblock) return -EAGAIN;
        syscall_wait();
    }
}

i64 linux_accept(u64 fd, u64 address, u64 length_address) {
    return linux_accept4(fd, address, length_address, 0);
}

i64 linux_shutdown(u64 fd, u64 how) {
    SocketEnd* end = socket_of(descriptor(fd));
    if (end == nullptr) return -ENOTSOCK;
    if (how > 2) return -EINVAL;
    spinlock_lock(&g_socket_lock);
    if (!end->used) {
        spinlock_unlock(&g_socket_lock);
        return -ENOTSOCK;
    }
    if (how == 0 || how == 2) end->read_shutdown = true;
    if (how == 1 || how == 2) {
        end->write_shutdown = true;
        if (end->peer != nullptr) end->peer->peer_closed = true;
    }
    spinlock_unlock(&g_socket_lock);
    return 0;
}

i64 linux_getsockname(u64 fd, u64 address, u64 length_address) {
    SocketEnd* end = socket_of(descriptor(fd));
    if (end == nullptr) return -ENOTSOCK;
    const int error = write_sockaddr(address, length_address, end);
    return error == 0 ? 0 : -error;
}

i64 linux_getpeername(u64 fd, u64 address, u64 length_address) {
    SocketEnd* end = socket_of(descriptor(fd));
    if (end == nullptr) return -ENOTSOCK;
    spinlock_lock(&g_socket_lock);
    const int error = write_sockaddr_data(address, length_address,
                                          end->remote_path, end->remote_len);
    spinlock_unlock(&g_socket_lock);
    return error == 0 ? 0 : -error;
}

i64 linux_setsockopt(u64 fd, u64 level, u64 option, u64 value, u64 length) {
    (void)level;
    (void)option;
    (void)value;
    (void)length;
    SocketEnd* end = socket_of(descriptor(fd));
    return end == nullptr ? -ENOTSOCK : 0;
}

i64 linux_getsockopt(u64 fd, u64 level, u64 option, u64 value, u64 length) {
    (void)level;
    SocketEnd* end = socket_of(descriptor(fd));
    if (end == nullptr) return -ENOTSOCK;
    if (option != SO_ERROR_OPTION) return 0;
    if (value == 0 || length == 0) return 0;
    if (!user::valid_user_range(length, sizeof(u32)) ||
        !user::valid_user_range(value, sizeof(i32))) {
        return -EFAULT;
    }
    u32 capacity = 0;
    memcpy(&capacity, reinterpret_cast<const void*>(length), sizeof(capacity));
    if (capacity < sizeof(i32)) return -EINVAL;
    const i32 error = 0;
    return copy_out(value, &error, sizeof(error)) ? 0 : -EFAULT;
}

} // namespace

i64 linux_fcntl(u64 fd, u64 cmd, u64 arg) {
    constexpr u64 F_DUPFD = 0, F_GETFD = 1, F_SETFD = 2;
    constexpr u64 F_GETFL = 3, F_SETFL = 4, F_DUPFD_CLOEXEC = 1030;
    Descriptor* desc = descriptor(fd);
    if (desc == nullptr) return -EBADF;
    switch (cmd) {
        case F_DUPFD:
        case F_DUPFD_CLOEXEC:
            return duplicate_descriptor(fd, static_cast<int>(arg));
        case F_GETFD:
            return 0; // FD_CLOEXEC is not tracked: exec() resets the fd table
        case F_SETFD:
            return 0;
        case F_GETFL:
            return desc->file->flags;
        case F_SETFL:
            // O_APPEND changes file behaviour and O_NONBLOCK controls socket
            // readiness; the access mode is fixed at open() time, as on Linux.
            // The change is visible to all dup()s.
            desc->file->flags = (desc->file->flags & 3) |
                                (static_cast<int>(arg) &
                                 (O_APPEND | LINUX_O_NONBLOCK));
            if (descriptor_is_socket(desc)) {
                socket_of(desc)->nonblock =
                    (arg & LINUX_O_NONBLOCK) != 0;
            }
            return 0;
        default:
            return -EINVAL;
    }
}

// copy_out()/copy_string() are declared in user/syscall.h so execve() shares
// exactly the same bounded user-pointer checks as the dispatcher.

// Maps the VFS error from the most recent operation to a Linux errno.  Callers
// must clear_error() before the operation they want to diagnose.
int vfs_errno() {
    switch (vfs::last_error()) {
        case error::OK:       return 0;
        case error::PERM:     return EPERM;
        case error::NOENT:    return ENOENT;
        case error::IO:       return EIO;
        case error::BADF:     return EBADF;
        case error::NOMEM:    return ENOMEM;
        case error::ACCES:    return EACCES;
        case error::FAULT:    return EFAULT;
        case error::EXIST:    return EEXIST;
        case error::NOTDIR:   return ENOTDIR;
        case error::ISDIR:    return EISDIR;
        case error::INVAL:    return EINVAL;
        case error::ROFS:     return EROFS;
        case error::NOSPC:    return ENOSPC;
        case error::NOTEMPTY: return ENOTEMPTY;
        default:              return EIO;
    }
}

// Resolves the path of an *at() syscall into an absolute VFS path.  Absolute
// paths ignore `dirfd` entirely (Linux semantics); relative paths are resolved
// against AT_FDCWD or against the directory behind a valid dirfd.  This is the
// shared primitive for openat and future mkdirat/unlinkat/newfstatat work.
bool absolute_at_path(u64 dirfd, const char* relative, char* absolute, usize capacity,
                      int* error = nullptr) {
    const auto fail = [error](int code) {
        if (error != nullptr) *error = code;
        return false;
    };
    if (relative == nullptr || absolute == nullptr || capacity == 0) return fail(EFAULT);
    if (relative[0] == '\0') return fail(ENOENT); // Linux: openat("") -> ENOENT
    if (relative[0] == '/') {
        const usize length = strlen(relative);
        if (length >= capacity) return fail(EINVAL);
        memcpy(absolute, relative, length + 1);
        return true;
    }

    const vfs::Node* base = nullptr;
    if (is_at_fdcwd(dirfd)) {
        base = vfs::current_directory();
    } else {
        Descriptor* desc = descriptor(dirfd);
        if (desc == nullptr || desc->file->node == nullptr) return fail(EBADF);
        if (desc->file->node->type != vfs::NodeType::Directory) return fail(ENOTDIR);
        base = desc->file->node;
    }
    if (base == nullptr) return fail(EBADF);

    char prefix[PATH_MAX];
    if (!vfs::build_path(base, prefix, sizeof(prefix))) return fail(ENOENT);
    const usize prefix_length = strlen(prefix);
    const usize relative_length = strlen(relative);
    if (prefix_length + 1 + relative_length >= capacity) return fail(EINVAL);
    memcpy(absolute, prefix, prefix_length);
    // build_path(root) already ends with '/'; don't produce "//relative".
    const usize separator = prefix[prefix_length - 1] == '/' ? 0 : 1;
    if (separator != 0) absolute[prefix_length] = '/';
    memcpy(absolute + prefix_length + separator, relative, relative_length + 1);
    return true;
}

// LDSSFWO devices are ordinary VFS nodes for listing/stat, but a descriptor
// opened on one gets a driver-owned File instead of raw DeviceOps callbacks.
const char* ldssfwo_driver_for_node(vfs::Node* node) {
    if (node == nullptr || node->type != vfs::NodeType::File ||
        !vfs::is_device(node)) {
        return nullptr;
    }
    char path[vfs::NAME_CAPACITY];
    if (!vfs::build_path(node, path, sizeof(path))) return nullptr;
    if (strcmp(path, ldssfwo::DEFAULT_DEVICE_PATH) == 0) {
        return ldssfwo::NULL_DRIVER_NAME;
    }
    if (strcmp(path, ldssfwo::ZERO_DEVICE_PATH) == 0) {
        return ldssfwo::ZERO_DRIVER_NAME;
    }
    if (strcmp(path, ldssfwo::RTC_DEVICE_PATH) == 0) {
        return ldssfwo::RTC_DRIVER_NAME;
    }
    if (strcmp(path, ldssfwo::FB_DEVICE_PATH) == 0) {
        return ldssfwo::FB_DRIVER_NAME;
    }
    return nullptr;
}

int ldssfwo_errno(i64 result) {
    return result < 0 ? static_cast<int>(-result) : EIO;
}

u64 do_open_path(const char* path, int flags, int* error = nullptr) {
    const auto fail = [error](int code) {
        if (error != nullptr) *error = code;
        return static_cast<u64>(-1);
    };
    const usize length = strlen(path);
    const bool trailing_slash = length > 1 && path[length - 1] == '/';

    /* Pseudo-terminals are allocated per open, so they bypass the static VFS
     * node table.  /dev/ptmx creates the master; /dev/pts/N opens the slave
     * that ptsname()/unlockpt() describe. */
    if (strcmp(path, "/dev/ptmx") == 0) {
        int local_error = ENOENT;
        int* err = error != nullptr ? error : &local_error;
        return pty_open_master(flags, err);
    }
    if (strncmp(path, "/dev/pts/", 9) == 0) {
        int local_error = ENOENT;
        int* err = error != nullptr ? error : &local_error;
        return pty_open_slave(path + 9, flags, err);
    }

    vfs::Node* node = vfs::resolve(path);
    if (node == nullptr) {
        if ((flags & O_CREAT) == 0) return fail(ENOENT);
        if (trailing_slash) return fail(ENOTDIR);
        if (!vfs::create_file(path)) return fail(ENOENT);
        node = vfs::resolve(path);
        if (node == nullptr) return fail(ENOENT);
    }
    // Linux rejects "file/" with ENOTDIR; the VFS resolver itself ignores a
    // trailing slash, so check the resolved node type here.
    if (trailing_slash && node->type != vfs::NodeType::Directory) return fail(ENOTDIR);

    const char* ldssfwo_driver = ldssfwo_driver_for_node(node);
    if (ldssfwo_driver != nullptr) {
        if ((flags & O_TRUNC) != 0) return fail(EINVAL);
        ldssfwo::File* handle = nullptr;
        const i64 opened = ldssfwo::open(ldssfwo_driver, flags & 3, &handle);
        if (opened != 0) return fail(ldssfwo_errno(opened));
        const int fd = allocate_descriptor(node, flags);
        if (fd < 0) {
            ldssfwo::close(handle);
            return fail(EMFILE);
        }
        OpenFile& file = *g_active_table->fds[fd].file;
        file.ldssfwo = handle;
        file.close_hook = ldssfwo::close_hook;
        file.hook_data = handle;
        return static_cast<u64>(fd);
    }

    if (node->type == vfs::NodeType::Directory) {
        // Directories are read-only and can only be listed with readdir().
        if ((flags & 3) != O_RDONLY) return fail(EISDIR);
        if ((flags & O_TRUNC) != 0) return fail(EINVAL);
    } else {
        if ((flags & O_DIRECTORY) != 0) return fail(ENOTDIR);
        if (vfs::is_dynamic(node)) {
            // proc-style files are read-only; never truncate their generated
            // contents or let an O_CREAT/O_WRONLY open bypass that rule.
            if ((flags & 3) != O_RDONLY || (flags & O_TRUNC) != 0) {
                return fail(EACCES);
            }
            if (!vfs::refresh_node(node)) return fail(EIO);
        } else if (vfs::is_device(node)) {
            if ((flags & O_TRUNC) != 0) return fail(EINVAL);
            const int mode = flags & 3;
            const bool can_read = node->device->read != nullptr;
            const bool can_write = node->device->write != nullptr;
            if ((mode == O_RDONLY && !can_read) ||
                (mode == O_WRONLY && !can_write) ||
                (mode == O_RDWR && (!can_read || !can_write))) {
                return fail(EACCES);
            }
        } else if ((flags & O_TRUNC) != 0 && (flags & 3) != O_RDONLY) {
            if (!vfs::truncate_node(node, 0)) return fail(EINVAL);
        }
    }

    const int fd = allocate_descriptor(node, flags);
    if (fd < 0) return fail(ENOMEM);
    return static_cast<u64>(fd);
}

// Native WKernelU4X int 0x80 ABI: a plain -1 on failure, unchanged.
u64 do_open(u64 path_address, u64 flags_value, u64 mode) {
    (void)mode;
    char path[PATH_MAX];
    if (!copy_string(path, sizeof(path), path_address)) return static_cast<u64>(-1);
    return do_open_path(path, static_cast<int>(flags_value));
}

i64 do_open_linux(u64 path_address, u64 flags_value, u64 mode) {
    (void)mode;
    char path[PATH_MAX];
    if (!copy_string(path, sizeof(path), path_address)) return -EFAULT;
    if (path[0] == '\0') return -ENOENT;
    int error = ENOENT;
    const u64 result = do_open_path(path, static_cast<int>(flags_value), &error);
    return result == static_cast<u64>(-1) ? -error : static_cast<i64>(result);
}

i64 do_open_at(u64 dirfd, u64 path_address, u64 flags_value, u64 mode) {
    (void)mode;
    char relative[PATH_MAX];
    if (!copy_string(relative, sizeof(relative), path_address)) return -EFAULT;
    char path[PATH_MAX];
    int error = 0;
    if (!absolute_at_path(dirfd, relative, path, sizeof(path), &error)) return -error;
    const u64 result = do_open_path(path, static_cast<int>(flags_value), &error);
    return result == static_cast<u64>(-1) ? -error : static_cast<i64>(result);
}

u64 do_close(u64 fd) {
    Descriptor* desc = descriptor(fd);
    if (desc == nullptr) return static_cast<u64>(-1);
    release(desc->file);
    desc->file = nullptr;
    desc->used = false;
    return 0;
}

u64 do_read(u64 fd, u64 buffer, u64 length) {
    Descriptor* desc = descriptor(fd);
    if (desc == nullptr || length > MAX_IO ||
        !user::valid_user_range(buffer, length)) {
        return static_cast<u64>(-1);
    }
    if (desc->file->ldssfwo != nullptr) {
        if (access_mode(*desc) == O_WRONLY) return static_cast<u64>(-1);
        const i64 result = ldssfwo::read(desc->file->ldssfwo,
                                         reinterpret_cast<u8*>(buffer),
                                         static_cast<usize>(length));
        return result < 0 ? static_cast<u64>(-1) : static_cast<u64>(result);
    }
    if (desc->file->node == nullptr) {
        // Default stdin: the canonical serial/keyboard terminal.
        if (access_mode(*desc) == O_WRONLY) return static_cast<u64>(-1);
        return static_cast<u64>(tty::read(reinterpret_cast<char*>(buffer),
                                          static_cast<usize>(length)));
    }
    if (desc->file->node->type != vfs::NodeType::File) return static_cast<u64>(-1);
    if (access_mode(*desc) == O_WRONLY) return static_cast<u64>(-1);
    if (vfs::is_device(desc->file->node)) {
        const i64 result = vfs::device_read(
            desc->file->node, reinterpret_cast<u8*>(buffer), static_cast<usize>(length));
        return result < 0 ? static_cast<u64>(-1) : static_cast<u64>(result);
    }
    // Regenerate proc-style contents for a fresh sequential read.  Offsets
    // beyond zero keep the snapshot taken by the first read of the stream.
    if (desc->file->offset == 0 && !vfs::refresh_node(desc->file->node)) {
        return static_cast<u64>(-1);
    }

    const usize available =
        desc->file->offset < desc->file->node->size ? desc->file->node->size - desc->file->offset : 0;
    const usize count = length < available ? static_cast<usize>(length) : available;
    if (count != 0) {
        if (!copy_out(buffer, desc->file->node->data + desc->file->offset, count)) {
            return static_cast<u64>(-1);
        }
    }
    desc->file->offset += count;
    return count;
}

u64 do_write(u64 fd, u64 buffer, u64 length) {
    Descriptor* desc = descriptor(fd);
    if (desc == nullptr || length > MAX_IO ||
        !user::valid_user_range(buffer, length)) {
        return static_cast<u64>(-1);
    }
    if (desc->file->ldssfwo != nullptr) {
        if (access_mode(*desc) == O_RDONLY) return static_cast<u64>(-1);
        const i64 result = ldssfwo::write(desc->file->ldssfwo,
                                          reinterpret_cast<const u8*>(buffer),
                                          static_cast<usize>(length));
        return result < 0 ? static_cast<u64>(-1) : static_cast<u64>(result);
    }
    if (desc->file->node == nullptr) {
        // Default stdout/stderr: the kernel console.  dup2() can replace these
        // descriptors with a file, which then takes this same generic path.
        if (access_mode(*desc) == O_RDONLY) return static_cast<u64>(-1);
        if (length != 0) {
            tty::write(reinterpret_cast<const char*>(buffer),
                       static_cast<usize>(length));
        }
        return length;
    }
    if (desc->file->node->type != vfs::NodeType::File) return static_cast<u64>(-1);
    if (access_mode(*desc) == O_RDONLY) return static_cast<u64>(-1);
    if (vfs::is_device(desc->file->node)) {
        const i64 result = vfs::device_write(
            desc->file->node, reinterpret_cast<const u8*>(buffer),
            static_cast<usize>(length));
        return result < 0 ? static_cast<u64>(-1) : static_cast<u64>(result);
    }

    const usize offset =
        (desc->file->flags & O_APPEND) != 0 ? desc->file->node->size : desc->file->offset;
    if (!user::valid_user_range(buffer, length)) return static_cast<u64>(-1);
    if (!vfs::write_node(desc->file->node, offset,
                         reinterpret_cast<const char*>(buffer),
                         static_cast<usize>(length))) {
        return static_cast<u64>(-1);
    }
    desc->file->offset = offset + static_cast<usize>(length);
    return length;
}

u64 do_lseek(u64 fd, u64 offset_value, u64 whence_value) {
    Descriptor* desc = descriptor(fd);
    if (desc == nullptr) return static_cast<u64>(-1);
    if (desc->file->ldssfwo != nullptr) {
        const i64 result = ldssfwo::lseek(
            desc->file->ldssfwo, static_cast<i64>(offset_value),
            static_cast<int>(whence_value));
        return result < 0 ? static_cast<u64>(-1) : static_cast<u64>(result);
    }
    if (desc->file->node == nullptr) return static_cast<u64>(-1);
    if (desc->file->node->type != vfs::NodeType::File) return static_cast<u64>(-1);

    const i64 offset = static_cast<i64>(offset_value);
    i64 base = 0;
    switch (whence_value) {
        case SEEK_SET: base = 0; break;
        case SEEK_CUR: base = static_cast<i64>(desc->file->offset); break;
        case SEEK_END: base = static_cast<i64>(desc->file->node->size); break;
        default: return static_cast<u64>(-1);
    }
    const i64 result = base + offset;
    if (result < 0) return static_cast<u64>(-1);
    desc->file->offset = static_cast<usize>(result);
    return static_cast<u64>(result);
}

u64 do_stat(u64 path_address, u64 stat_address) {
    char path[PATH_MAX];
    if (!copy_string(path, sizeof(path), path_address)) return static_cast<u64>(-1);
    vfs::Node* node = vfs::resolve(path);
    if (node == nullptr) return static_cast<u64>(-1);
    if (node->type == vfs::NodeType::File && !vfs::refresh_node(node)) {
        return static_cast<u64>(-1);
    }

    Stat info;
    info.size = node->type == vfs::NodeType::File ? node->size : 0;
    info.type = node->type == vfs::NodeType::Directory ? S_IFDIR : S_IFREG;
    info.mode = node->mode;
    info.cluster = node->fs_backed ? node->fs_cluster : 0;
    info.links = 1;
    if (!copy_out(stat_address, &info, sizeof(info))) return static_cast<u64>(-1);
    return 0;
}

u64 do_mkdir(u64 path_address) {
    char path[PATH_MAX];
    if (!copy_string(path, sizeof(path), path_address)) return static_cast<u64>(-1);
    if (vfs::resolve(path) != nullptr) return static_cast<u64>(-1);
    return vfs::create_directory(path) ? 0 : static_cast<u64>(-1);
}

u64 do_unlink(u64 path_address) {
    char path[PATH_MAX];
    if (!copy_string(path, sizeof(path), path_address)) return static_cast<u64>(-1);
    return vfs::remove_file(path) ? 0 : static_cast<u64>(-1);
}

u64 do_rmdir(u64 path_address) {
    char path[PATH_MAX];
    if (!copy_string(path, sizeof(path), path_address)) return static_cast<u64>(-1);
    return vfs::remove_directory(path) ? 0 : static_cast<u64>(-1);
}

u64 do_chdir(u64 path_address) {
    char path[PATH_MAX];
    if (!copy_string(path, sizeof(path), path_address)) return static_cast<u64>(-1);
    return vfs::change_directory(path) ? 0 : static_cast<u64>(-1);
}

u64 do_getcwd(u64 buffer, u64 size) {
    if (size == 0 || size > MAX_IO) return static_cast<u64>(-1);
    char path[PATH_MAX];
    if (!vfs::build_path(vfs::current_directory(), path, sizeof(path))) {
        return static_cast<u64>(-1);
    }
    const usize length = strlen(path) + 1; // include the trailing NUL
    if (length > size) return static_cast<u64>(-1);
    if (!copy_out(buffer, path, length)) return static_cast<u64>(-1);
    return length - 1;
}

u64 do_readdir(u64 fd, u64 dirent_address, u64 size) {
    Descriptor* desc = descriptor(fd);
    if (desc == nullptr || desc->file->node == nullptr) return static_cast<u64>(-1);
    if (desc->file->node->type != vfs::NodeType::Directory) return static_cast<u64>(-1);
    if (size < sizeof(Dirent)) return static_cast<u64>(-1);

    vfs::Node* child = desc->file->node->first_child;
    for (usize index = 0; child != nullptr && index < desc->file->offset; ++index) {
        child = child->next_sibling;
    }
    if (child == nullptr) return 0;

    Dirent entry;
    memset(&entry, 0, sizeof(entry));
    strncpy(entry.name, child->name, NAME_MAX - 1);
    entry.name[NAME_MAX - 1] = '\0';
    entry.type = child->type == vfs::NodeType::Directory ? DT_DIR : DT_FILE;
    entry.size = child->type == vfs::NodeType::File
                     ? static_cast<u32>(child->size)
                     : 0;
    if (!copy_out(dirent_address, &entry, sizeof(entry))) {
        return static_cast<u64>(-1);
    }
    desc->file->offset++;
    return 1;
}

u64 do_truncate(u64 path_address, u64 length) {
    char path[PATH_MAX];
    if (!copy_string(path, sizeof(path), path_address)) return static_cast<u64>(-1);
    vfs::Node* node = vfs::resolve(path);
    if (node == nullptr) return static_cast<u64>(-1);
    if (length > MAX_IO * 16) return static_cast<u64>(-1);
    return vfs::truncate_node(node, static_cast<usize>(length)) ? 0
                                                                : static_cast<u64>(-1);
}

u64 do_ticks() {
    const u64 hz = timer::frequency();
    if (hz == 0) return 0;
    return timer::ticks() * 1000 / hz;
}

u64 do_getpid() {
    task::Task* current = task::current();
    return current != nullptr ? static_cast<u64>(current->pid)
                              : static_cast<u64>(-1);
}

u64 do_getchar() {
    const int c = keyboard::getchar();
    return c < 0 ? static_cast<u64>(-1) : static_cast<u64>(c);
}

u64 do_fb_info(u64 address) {
    if (!gfx::framebuffer::available()) return static_cast<u64>(-1);
    const gfx::framebuffer::Info source = gfx::framebuffer::info();
    FbInfo info;
    info.phys_base = source.phys_base;
    info.width = source.width;
    info.height = source.height;
    info.stride = source.stride;
    info.pixel_format = source.pixel_format;
    info.size_bytes = source.size_bytes;
    if (!copy_out(address, &info, sizeof(info))) return static_cast<u64>(-1);
    return 0;
}

u64 do_fb_map(u64 address) {
    u64 mapped = 0;
    if (!user::map_framebuffer(mapped)) return static_cast<u64>(-1);
    if (address != 0 && !copy_out(address, &mapped, sizeof(mapped))) {
        return static_cast<u64>(-1);
    }
    return mapped;
}

u64 do_mouse_state(u64 address) {
    // USB HID mice/keyboards are polled (no IRQ path). Poll here so
    // userspace (xserver/TinyWM) sees USB mouse movement even without keypresses.
    usb::hid::poll_input();
    const mouse::State state = mouse::read();
    MouseState out;
    out.dx = state.dx;
    out.dy = state.dy;
    out.buttons = state.buttons;
    out.packets = mouse::packets();
    if (!copy_out(address, &out, sizeof(out))) return static_cast<u64>(-1);
    return 0;
}

u64 do_key_event(u64 address) {
    const int key = keyboard::getchar();
    if (key < 0) return 0;
    KeyEvent event;
    event.code = key;
    event.mods = (keyboard::ctrl_down() ? KEY_MOD_CTRL : 0u) |
                 (keyboard::shift_down() ? KEY_MOD_SHIFT : 0u) |
                 (keyboard::alt_down() ? KEY_MOD_ALT : 0u);
    event.pressed = 1;
    event.reserved = 0;
    if (!copy_out(address, &event, sizeof(event))) return static_cast<u64>(-1);
    return 1;
}

// ---- LSSFWO: Linux x86-64 ABI layer ---------------------------------------

struct WNK_PACKED LinuxStat {
    u64 dev, ino, nlink;
    u32 mode, uid, gid;
    i32 pad0;
    u64 rdev, size, blksize, blocks;
    u64 atime, atime_ns, mtime, mtime_ns, ctime, ctime_ns;
    u64 unused[3];
};
static_assert(sizeof(LinuxStat) == 144);

struct WNK_PACKED LinuxTimespec {
    i64 sec;
    i64 nsec;
};

struct WNK_PACKED LinuxDirent64 {
    u64 ino;
    i64 off;
    u16 reclen;
    u8 type;
    char name[256];
};

// Linux x86-64 sysinfo layout: 112 bytes with natural alignment.
struct LinuxSysinfo {
    i64 uptime;
    u64 loads[3];
    u64 totalram;
    u64 freeram;
    u64 sharedram;
    u64 bufferram;
    u64 totalswap;
    u64 freeswap;
    u16 procs;
    u16 pad;
    u64 totalhigh;
    u64 freehigh;
    u32 mem_unit;
    u32 pad2;
};
static_assert(sizeof(LinuxSysinfo) == 112);

void fill_linux_stat(vfs::Node* node, u64 address) {
    if (!user::valid_user_range(address, sizeof(LinuxStat))) return;
    LinuxStat info;
    memset(&info, 0, sizeof(info));
    info.nlink = 1;
    info.blksize = 4096;
    if (node == nullptr) {
        // fd 0/1/2 and other console-backed descriptors have no VFS node.
        // Report them as a character device: glibc uses st_mode from fstat
        // (not isatty) to decide whether stdout is line buffered.  Leaving
        // mode zero made stdout fully buffered, so prompts stayed invisible
        // until exit or an explicit fflush().
        info.mode = 020666u; // S_IFCHR | 0666
        info.rdev = 0x0500;
    } else {
        if (node->type == vfs::NodeType::File) vfs::refresh_node(node);
        info.mode = node->mode;
        info.size = node->type == vfs::NodeType::File ? node->size : 0;
        info.blocks = (info.size + 511) / 512;
        info.atime = node->atime;
        info.mtime = node->mtime;
        info.ctime = node->ctime;
    }
    memcpy(reinterpret_cast<void*>(address), &info, sizeof(info));
}

// Resolves a Linux *at() path against dirfd/AT_FDCWD using the same primitive
// as openat().  Returns 0 on success or a negative errno; a plain chmod/stat
// is just the AT_FDCWD case.
i64 resolve_at_node(u64 dirfd, u64 path_address, vfs::Node** out) {
    char relative[PATH_MAX];
    if (!copy_string(relative, sizeof(relative), path_address)) return -EFAULT;
    char path[PATH_MAX];
    int error = 0;
    if (!absolute_at_path(dirfd, relative, path, sizeof(path), &error)) {
        return -error;
    }
    vfs::Node* node = vfs::resolve(path);
    if (node == nullptr) return -ENOENT;
    *out = node;
    return 0;
}

// Plain Linux syscalls used by glibc and busybox all delegate to their *at()
// forms, so directory-relative paths and -errno values stay consistent.
i64 linux_mkdirat(u64 dirfd, u64 path_address) {
    char relative[PATH_MAX];
    if (!copy_string(relative, sizeof(relative), path_address)) return -EFAULT;
    char path[PATH_MAX];
    int error = 0;
    if (!absolute_at_path(dirfd, relative, path, sizeof(path), &error)) {
        return -error;
    }
    vfs::clear_error();
    return vfs::create_directory(path) ? 0 : -vfs_errno();
}

i64 linux_mkdir(u64 path_address) {
    return linux_mkdirat(AT_FDCWD_BITS, path_address);
}

i64 linux_unlinkat(u64 dirfd, u64 path_address, u64 flags) {
    constexpr u64 AT_REMOVEDIR = 0x200;
    if ((flags & ~AT_REMOVEDIR) != 0) return -EINVAL;
    char relative[PATH_MAX];
    if (!copy_string(relative, sizeof(relative), path_address)) return -EFAULT;
    char path[PATH_MAX];
    int error = 0;
    if (!absolute_at_path(dirfd, relative, path, sizeof(path), &error)) {
        return -error;
    }
    vfs::clear_error();
    const bool ok = (flags & AT_REMOVEDIR) != 0 ? vfs::remove_directory(path)
                                               : vfs::remove_file(path);
    return ok ? 0 : -vfs_errno();
}

i64 linux_rmdir(u64 path_address) {
    return linux_unlinkat(AT_FDCWD_BITS, path_address, 0x200);
}

i64 linux_unlink(u64 path_address) {
    return linux_unlinkat(AT_FDCWD_BITS, path_address, 0);
}

i64 linux_chmod_node(vfs::Node* node, u64 mode) {
    if (node == nullptr) return -ENOENT;
    vfs::clear_error();
    return vfs::chmod_node(node, static_cast<u32>(mode)) ? 0 : -vfs_errno();
}

i64 linux_fchmodat(u64 dirfd, u64 path_address, u64 mode, u64 flags) {
    if ((flags & ~AT_EMPTY_PATH) != 0) return -EINVAL;
    if ((flags & AT_EMPTY_PATH) != 0) {
        char probe[PATH_MAX];
        if (path_address == 0 || (copy_string(probe, sizeof(probe), path_address) &&
                                  probe[0] == '\0')) {
            Descriptor* desc = descriptor(dirfd);
            if (desc == nullptr) return -EBADF;
            return linux_chmod_node(desc->file->node, mode);
        }
    }
    vfs::Node* node = nullptr;
    const int error = resolve_at_node(dirfd, path_address, &node);
    return error != 0 ? error : linux_chmod_node(node, mode);
}

i64 linux_chmod(u64 path_address, u64 mode) {
    return linux_fchmodat(AT_FDCWD_BITS, path_address, mode, 0);
}

// Linux utimensat() uses UTIME_NOW/UTIME_OMIT sentinel nanoseconds.  Both are
// handled here instead of being stored as absurd timestamps.
i64 linux_utimensat(u64 dirfd, u64 path_address, u64 times_address, u64 flags) {
    constexpr u64 AT_SYMLINK_NOFOLLOW = 0x100;
    constexpr i64 UTIME_OMIT = 1073741822;
    constexpr i64 UTIME_NOW = 1073741823;
    if ((flags & ~AT_SYMLINK_NOFOLLOW) != 0) return -EINVAL;

    LinuxTimespec times[2];
    if (times_address == 0) {
        // Linux treats a NULL times pointer as "set both timestamps to now";
        // busybox touch uses this form when no -t/-d option is given.
        times[0] = {0, UTIME_NOW};
        times[1] = {0, UTIME_NOW};
    } else {
        if (!user::valid_user_range(times_address, sizeof(times))) return -EFAULT;
        memcpy(times, reinterpret_cast<const void*>(times_address), sizeof(times));
    }

    vfs::Node* node = nullptr;
    const int error = resolve_at_node(dirfd, path_address, &node);
    if (error != 0) return error;
    const u64 now = static_cast<u64>(wall_clock_ns() / 1000000000ll);
    const u64 atime = times[0].nsec == UTIME_OMIT ? node->atime
                      : times[0].nsec == UTIME_NOW ? now
                      : static_cast<u64>(times[0].sec);
    const u64 mtime = times[1].nsec == UTIME_OMIT ? node->mtime
                      : times[1].nsec == UTIME_NOW ? now
                      : static_cast<u64>(times[1].sec);
    vfs::clear_error();
    return vfs::set_times(node, atime, mtime) ? 0 : -vfs_errno();
}

// Linux getcwd() uses the same VFS cwd as the native SYS_GETCWD, but reports
// errno values.  glibc calls this during startup (static GNU as does too), so
// leaving it unsupported made later unwinding fault with #GP.
i64 linux_getcwd(u64 buffer, u64 size) {
    if (size == 0) return -EINVAL;
    char path[PATH_MAX];
    if (!vfs::build_path(vfs::current_directory(), path, sizeof(path))) {
        return -ENOENT;
    }
    const usize length = strlen(path) + 1; // include the trailing NUL
    if (length > size) return -ERANGE;
    if (!copy_out(buffer, path, length)) return -EFAULT;
    return static_cast<i64>(length - 1);
}

i64 linux_read(u64 fd, u64 buffer, u64 length) {
    if (length > MAX_IO) return -EINVAL;
    if (!user::valid_user_range(buffer, length)) return -EFAULT;

    Descriptor* desc = descriptor(fd);
    if (desc == nullptr) return -EBADF;
    if (desc->file->ldssfwo != nullptr) {
        return ldssfwo::read(desc->file->ldssfwo,
                             reinterpret_cast<u8*>(buffer), length);
    }
    if (desc->file->node != nullptr && vfs::is_device(desc->file->node)) {
        return vfs::device_read(desc->file->node, reinterpret_cast<u8*>(buffer), length);
    }

    const u64 result = do_read(fd, buffer, length);
    return result == static_cast<u64>(-1) ? -LINUX_EBADF : static_cast<i64>(result);
}

i64 linux_write(u64 fd, u64 buffer, u64 length) {
    if (length > MAX_IO) return -EINVAL;
    if (!user::valid_user_range(buffer, length)) return -EFAULT;

    Descriptor* desc = descriptor(fd);
    if (desc == nullptr) return -EBADF;
    if (desc->file->ldssfwo != nullptr) {
        return ldssfwo::write(desc->file->ldssfwo,
                              reinterpret_cast<const u8*>(buffer), length);
    }
    if (desc->file->node != nullptr && vfs::is_device(desc->file->node)) {
        return vfs::device_write(desc->file->node,
                                 reinterpret_cast<const u8*>(buffer), length);
    }

    const u64 result = do_write(fd, buffer, length);
    return result == static_cast<u64>(-1) ? -EBADF : static_cast<i64>(result);
}

// CLOCK_REALTIME is anchored once to the CMOS clock and then advanced by the
// monotonic timer.  Without a usable RTC it degrades to uptime from 1970,
// which is still monotonic and never fabricates a "secure" clock.
i64 wall_clock_ns() {
    static i64 base_ns = 0;
    if (base_ns == 0) {
        i64 seconds = 0;
        if (rtc::epoch_seconds(seconds)) {
            base_ns = seconds * 1000000000ll -
                      static_cast<i64>(timer::ticks_ns());
        } else {
            base_ns = 1;
        }
    }
    return base_ns + static_cast<i64>(timer::ticks_ns());
}

i64 linux_sleep(u64 nanoseconds) {
    const u32 hz = timer::frequency();
    const u64 ticks = hz == 0 ? 0 : (nanoseconds / 1000000 * hz + 999) / 1000;
    const u64 until = timer::ticks() + ticks;
    // Sleep through the scheduler, not a bare hlt loop: a parent waiting for a
    // freshly forked server must release its CPU so the child can reach execve.
    while (timer::ticks() < until) task::sleep_ticks(1);
    return 0;
}

// clock_nanosleep(2).  glibc's usleep(3) is implemented on top of this
// syscall, so without it every short delay in an LSSFWO program falls back to
// an ENOSYS round trip.  Only the two clocks the rest of the ABI exposes are
// accepted; other clock ids get EINVAL instead of a made-up delay.
i64 linux_clock_nanosleep(u64 clock, u64 flags, u64 request_address,
                          u64 remaining_address) {
    constexpr u64 TIMER_ABSTIME = 1;
    constexpr u64 CLOCK_REALTIME = 0;
    constexpr u64 CLOCK_MONOTONIC = 1;
    if ((flags & ~TIMER_ABSTIME) != 0) return -EINVAL;
    if (clock != CLOCK_REALTIME && clock != CLOCK_MONOTONIC) return -EINVAL;
    if (!user::valid_user_range(request_address, sizeof(LinuxTimespec))) {
        return -EFAULT;
    }
    LinuxTimespec request = {};
    memcpy(&request, reinterpret_cast<const void*>(request_address),
           sizeof(request));
    if (request.sec < 0 || request.nsec < 0 ||
        request.nsec >= 1000000000ll || request.sec > 100000000ll) {
        return -EINVAL;
    }
    i64 remainder = request.sec * 1000000000ll + request.nsec;
    if ((flags & TIMER_ABSTIME) != 0) {
        const i64 now = clock == CLOCK_REALTIME ? wall_clock_ns()
                                                : static_cast<i64>(timer::ticks_ns());
        remainder -= now;
        if (remainder <= 0) remainder = 0;
    }
    if (remainder > 0) linux_sleep(static_cast<u64>(remainder));
    if (remaining_address != 0) {
        if (!user::valid_user_range(remaining_address, sizeof(LinuxTimespec))) {
            return -EFAULT;
        }
        LinuxTimespec zero = {};
        memcpy(reinterpret_cast<void*>(remaining_address), &zero,
               sizeof(zero));
    }
    return 0;
}

// Linux struct pollfd: int fd; short events; short revents.
struct PollFd {
    int fd;
    short events;
    short revents;
};
static_assert(sizeof(PollFd) == 8);

bool fd_is_tty(const Descriptor& desc) {
    return desc.file->node == nullptr || devices::is_tty_node(desc.file->node);
}

bool poll_read_ready(const Descriptor& desc) {
    if (fd_is_tty(desc)) return tty::input_ready();
    if (descriptor_is_socket(&desc)) {
        return socket_read_ready(socket_of(&desc));
    }
    if (desc.file->close_hook == pipe_close && desc.file->hook_data != nullptr) {
        PipeEnd* end = static_cast<PipeEnd*>(desc.file->hook_data);
        return end->ring->count != 0 || end->ring->writers == 0;
    }
    if (desc.file->close_hook == pty_close && desc.file->hook_data != nullptr) {
        return pty_read_ready(static_cast<PtyEnd*>(desc.file->hook_data));
    }
    if (vfs::is_device(desc.file->node)) return true; // /dev/null, /dev/zero, ...
    return desc.file->node->type == vfs::NodeType::File;
}

bool poll_write_ready(const Descriptor& desc) {
    if (fd_is_tty(desc)) return true;
    if (descriptor_is_socket(&desc)) {
        return socket_write_ready(socket_of(&desc));
    }
    if (desc.file->close_hook == pipe_close && desc.file->hook_data != nullptr) {
        PipeEnd* end = static_cast<PipeEnd*>(desc.file->hook_data);
        if (end->ring->readers == 0) return false;
        return end->ring->count < PIPE_CAPACITY;
    }
    if (desc.file->close_hook == pty_close && desc.file->hook_data != nullptr) {
        return pty_write_ready(static_cast<PtyEnd*>(desc.file->hook_data));
    }
    if (vfs::is_device(desc.file->node)) return true;
    return desc.file->node->type == vfs::NodeType::File;
}

// BusyBox vi uses poll(2) to wait for a keypress without burning CPU.  Support
// the ready bits that our descriptors can answer truthfully; anything else is
// reported as not ready rather than guessed.
i64 linux_poll(u64 fds_address, u64 nfds, i64 timeout_ms) {
    if (nfds > MAX_POLL_FDS) return -EINVAL;
    if (nfds != 0 && !user::valid_user_range(fds_address, nfds * sizeof(PollFd))) {
        return -EFAULT;
    }
    PollFd* fds = reinterpret_cast<PollFd*>(fds_address);

    for (;;) {
        int ready = 0;
        for (u64 i = 0; i < nfds; ++i) {
            PollFd& item = fds[i];
            item.revents = 0;
            Descriptor* desc = descriptor(static_cast<u64>(static_cast<u32>(item.fd)));
            if (desc == nullptr) {
                item.revents |= POLLNVAL;
            } else {
                if ((item.events & POLLIN) != 0 && poll_read_ready(*desc)) {
                    item.revents |= POLLIN;
                }
                if ((item.events & POLLOUT) != 0 && poll_write_ready(*desc)) {
                    item.revents |= POLLOUT;
                }
                if (descriptor_is_socket(desc)) {
                    const SocketEnd* end = socket_of(desc);
                    if (!end->used) {
                        item.revents |= POLLHUP;
                        item.revents |= POLLERR;
                    } else if (end->peer_closed) {
                        item.revents |= POLLHUP;
                    }
                }
                if (desc->file->close_hook == pipe_close &&
                    desc->file->hook_data != nullptr) {
                    PipeEnd* end = static_cast<PipeEnd*>(desc->file->hook_data);
                    if (end->ring->readers == 0) item.revents |= POLLERR;
                    if (end->ring->writers == 0) item.revents |= POLLHUP;
                }
                if (desc->file->close_hook == pty_close &&
                    desc->file->hook_data != nullptr) {
                    if (pty_hangup(
                            static_cast<PtyEnd*>(desc->file->hook_data))) {
                        item.revents |= POLLHUP;
                    }
                }
            }
            if (item.revents != 0) ++ready;
        }
        if (ready != 0 || timeout_ms == 0) return ready;

        // Sleep in bounded slices so a negative (infinite) timeout still
        // rechecks input.  vi passes short positive timeouts.
        // A long slice made vi wait up to a second for a keypress: hlt wakes on
        // the keyboard IRQ, but the slice loop kept sleeping until its deadline.
        constexpr i64 POLL_SLICE_MS = 10;
        const i64 slice = timeout_ms < 0 || timeout_ms > POLL_SLICE_MS
                              ? POLL_SLICE_MS
                              : timeout_ms;
        linux_sleep(static_cast<u64>(slice) * 1000000ull);
        if (timeout_ms > 0) timeout_ms -= slice;
    }
}

// Linux prctl(2).  BusyBox ash sets/reads the process name at startup.  Only
// options with a defined kernel-side state are accepted; everything else gets
// EINVAL instead of a fake success.
i64 linux_prctl(u64 option, u64 arg2) {
    constexpr u64 PR_SET_PDEATHSIG = 1, PR_GET_PDEATHSIG = 2;
    constexpr u64 PR_GET_DUMPABLE = 3, PR_SET_DUMPABLE = 4;
    constexpr u64 PR_SET_NAME = 15, PR_GET_NAME = 16;
    constexpr u64 PR_SET_NO_NEW_PRIVS = 38, PR_GET_NO_NEW_PRIVS = 39;
    static char process_name[16] = {};
    static int parent_death_signal = 0;
    static int dumpable = 0;
    static bool no_new_privs = false;

    switch (option) {
        case PR_SET_PDEATHSIG:
            parent_death_signal = static_cast<int>(arg2);
            return 0;
        case PR_GET_PDEATHSIG:
            if (!user::valid_user_range(arg2, sizeof(int))) return -EFAULT;
            *reinterpret_cast<int*>(arg2) = parent_death_signal;
            return 0;
        case PR_SET_DUMPABLE:
            if (arg2 > 1) return -EINVAL;
            dumpable = static_cast<int>(arg2);
            return 0;
        case PR_GET_DUMPABLE:
            return dumpable;
        case PR_SET_NAME: {
            // copy_string() stops at NUL without clearing the tail; prctl's
            // name is a fixed 16-byte field, so zero it before filling.
            char name[sizeof(process_name)] = {};
            if (!copy_string(name, sizeof(name), arg2)) return -EFAULT;
            memcpy(process_name, name, sizeof(process_name));
            return 0;
        }
        case PR_GET_NAME:
            if (!user::valid_user_range(arg2, sizeof(process_name))) return -EFAULT;
            memcpy(reinterpret_cast<void*>(arg2), process_name,
                   sizeof(process_name));
            return 0;
        case PR_SET_NO_NEW_PRIVS:
            if (arg2 > 1) return -EINVAL;
            no_new_privs = arg2 != 0;
            return 0;
        case PR_GET_NO_NEW_PRIVS:
            return no_new_privs ? 1 : 0;
        default:
            return -EINVAL;
    }
}

// BusyBox vi saves with write()+ftruncate(); without syscall 77 it left stale
// bytes when a file was shortened and logged an unsupported-syscall warning.
i64 linux_ftruncate(u64 fd, u64 length) {
    Descriptor* desc = descriptor(fd);
    if (desc == nullptr) return -EBADF;
    vfs::Node* node = desc->file->node;
    if (node == nullptr || node->type != vfs::NodeType::File ||
        vfs::is_special(node)) {
        return -EINVAL;
    }
    if (access_mode(*desc) == 0) return -EINVAL; // opened O_RDONLY

    vfs::clear_error();
    if (!vfs::truncate_node(node, static_cast<usize>(length))) {
        return -vfs_errno();
    }
    return 0;
}

i64 linux_getdents64(u64 fd, u64 buffer, u64 count) {
    Descriptor* desc = descriptor(fd);
    if (desc == nullptr || desc->file->node == nullptr ||
        desc->file->node->type != vfs::NodeType::Directory) return -EBADF;
    if (count < sizeof(LinuxDirent64)) return -EINVAL;
    if (!user::valid_user_range(buffer, sizeof(LinuxDirent64))) return -EFAULT;

    vfs::Node* child = desc->file->node->first_child;
    for (usize i = 0; child != nullptr && i < desc->file->offset; ++i) {
        child = child->next_sibling;
    }
    if (child == nullptr) return 0;

    LinuxDirent64 entry;
    memset(&entry, 0, sizeof(entry));
    strncpy(entry.name, child->name, sizeof(entry.name) - 1);
    const usize length = strlen(entry.name) + 1;
    entry.reclen = static_cast<u16>(sizeof(entry));
    entry.type = child->type == vfs::NodeType::Directory ? 2 : 1;
    entry.off = static_cast<i64>(desc->file->offset + 1);
    memcpy(reinterpret_cast<void*>(buffer), &entry,
           sizeof(LinuxDirent64) - sizeof(entry.name) + length);
    desc->file->offset++;
    return entry.reclen;
}

} // namespace

// Public entry points used by user::exec around a nested foreground program.
// The implementation lives with the PTY helpers above so it can reach the
// private descriptor and ring structures.
void snapshot_attached_shell_pty() { pty_snapshot_attached(); }
void restore_attached_shell_pty() { pty_restore_attached(); }
bool attached_shell_pty_eof() { return pty_attached_eof(); }

i64 kernel_fd_read(int fd, void* buffer, usize length) {
    Descriptor* desc = descriptor(static_cast<u64>(fd));
    if (desc == nullptr || desc->file->node == nullptr) return -1;
    if (access_mode(*desc) == O_WRONLY) return -1;
    if (vfs::is_device(desc->file->node)) {
        return vfs::device_read(desc->file->node, static_cast<u8*>(buffer),
                                length);
    }
    return -1;
}

i64 kernel_fd_write(int fd, const void* buffer, usize length) {
    Descriptor* desc = descriptor(static_cast<u64>(fd));
    if (desc == nullptr || desc->file->node == nullptr) return -1;
    if (access_mode(*desc) == O_RDONLY) return -1;
    if (vfs::is_device(desc->file->node)) {
        return vfs::device_write(desc->file->node,
                                 static_cast<const u8*>(buffer), length);
    }
    return -1;
}

void handle(InterruptFrame* frame) {
    const u64 number = frame->rax;
    const u64 arg1 = frame->rdi;
    const u64 arg2 = frame->rsi;
    const u64 arg3 = frame->rdx;

    u64 result = static_cast<u64>(-1);
    switch (number) {
        case SYS_EXIT:
            close_all();
            user::terminate(static_cast<int>(arg1));
            return;
        case SYS_WRITE:
            result = do_write(arg1, arg2, arg3);
            break;
        case SYS_YIELD:
            task::yield();
            result = 0;
            break;
        case SYS_SLEEP: {
            if (user::active()) {
                // A user program is not a schedulable task, so run its sleep
                // as an interrupt-driven wait instead of parking the shell
                // task (the timer does not schedule while user mode is
                // active).
                const u32 hz = timer::frequency();
                const u64 ticks = hz == 0 ? 0
                                          : (arg1 * hz + 999) / 1000;
                const u64 until = timer::ticks() + ticks;
                while (timer::ticks() < until) {
                    asm volatile("hlt" : : : "memory");
                }
            } else {
                task::Task* current = task::current();
                if (current != nullptr) {
                    current->sleep_ticks = arg1 / 10; // 1 tick = 10 ms at 100 Hz
                    current->state = task::TaskState::Sleeping;
                    task::yield();
                }
            }
            result = 0;
            break;
        }
        case SYS_OPEN:     result = do_open(arg1, arg2, arg3); break;
        case SYS_CLOSE:    result = do_close(arg1); break;
        case SYS_READ:     result = do_read(arg1, arg2, arg3); break;
        case SYS_LSEEK:    result = do_lseek(arg1, arg2, arg3); break;
        case SYS_STAT:     result = do_stat(arg1, arg2); break;
        case SYS_MKDIR:    result = do_mkdir(arg1); break;
        case SYS_UNLINK:   result = do_unlink(arg1); break;
        case SYS_RMDIR:    result = do_rmdir(arg1); break;
        case SYS_CHDIR:    result = do_chdir(arg1); break;
        case SYS_GETCWD:   result = do_getcwd(arg1, arg2); break;
        case SYS_READDIR:  result = do_readdir(arg1, arg2, arg3); break;
        case SYS_TRUNCATE: result = do_truncate(arg1, arg2); break;
        case SYS_TICKS:    result = do_ticks(); break;
        case SYS_GETPID:   result = do_getpid(); break;
        case SYS_GETCHAR:  result = do_getchar(); break;
        case SYS_GFX_INFO:   result = do_fb_info(arg1); break;
        case SYS_GFX_MAP:    result = do_fb_map(arg1); break;
        case SYS_MOUSE:      result = do_mouse_state(arg1); break;
        case SYS_KEY:        result = do_key_event(arg1); break;
        default:
            result = static_cast<u64>(-1);
            break;
    }
    frame->rax = result;
}

// --- Linux process control -------------------------------------------------

namespace {

constexpr u64 CLONE_VM       = 0x00000100ull;
constexpr u64 CLONE_FILES    = 0x00000400ull;
constexpr u64 CLONE_PARENT_SETTID = 0x00100000ull;
constexpr u64 CLONE_CHILD_SETTID  = 0x01000000ull;
constexpr u64 CLONE_CHILD_CLEARTID = 0x02000000ull;
constexpr u64 CLONE_THREAD   = 0x00010000ull;
constexpr u64 CLONE_SIGHAND  = 0x00000800ull;
constexpr u64 CLONE_VFORK    = 0x00004000ull;
constexpr u64 CLONE_SETTLS   = 0x00040000ull;

u64 read_fs_base() {
    u32 lo = 0, hi = 0;
    asm volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000100u));
    return (static_cast<u64>(hi) << 32) | lo;
}

// Writes `value` through a user pointer while the *child's* page tables are
// resident.  CLONE_CHILD_SETTID requires this to happen in the child's space.
bool write_in_process(u64 root, u64 address, u32 value) {
    if (!paging::is_user_mapped_in(root, address) ||
        !paging::is_user_mapped_in(root, address + 3)) {
        return false;
    }
    u64 previous = 0;
    asm volatile("mov %%cr3, %0" : "=r"(previous));
    asm volatile("mov %0, %%cr3" : : "r"(root) : "memory");
    *reinterpret_cast<volatile u32*>(address) = value;
    asm volatile("mov %0, %%cr3" : : "r"(previous) : "memory");
    return true;
}

// Builds a fake unwind frame at the top of the child's kernel stack so that a
// normal user::terminate() calls task::exit() instead of returning into the
// shell's synchronous user::exec() frame.
void setup_child_stack(task::Task* child, LinuxFrame* parent_frame) {
    // The unwind frame must live on the Task-embedded syscall stack: timer
    // IRQs push their frame through TSS.RSP0 at kernel_rsp_top and would
    // overwrite a frame placed there, turning fork_child_exit's retq into a
    // jump to garbage.  syscall_stack_top was reserved by init_process_fields.
    const u64 top = child->syscall_stack_top;
    auto* unwind = reinterpret_cast<u64*>(top);
    unwind[-1] = reinterpret_cast<u64>(&fork_child_exit);
    for (int i = 2; i <= 7; ++i) unwind[-i] = 0;

    auto* frame = reinterpret_cast<LinuxFrame*>(top - 128 - sizeof(LinuxFrame));
    memcpy(frame, parent_frame, sizeof(LinuxFrame));
    frame->rax = 0;

    child->syscall_stack_top = top - 128;
    child->user_saved_kernel_rsp = reinterpret_cast<u64>(unwind - 7);
    child->user_exit_status = 0;
    child->user_exit_pending = 0;
    child->exec_pending = 0;
    child->exec_entry = 0;
    child->exec_stack = 0;
    child->fork_frame = reinterpret_cast<u64>(frame);
    child->linux_user_rsp = frame->rsp;

    const u64 resume_slot = reinterpret_cast<u64>(frame) - 8;
    *reinterpret_cast<u64*>(resume_slot) = reinterpret_cast<u64>(&fork_child_resume);
    child->context.rsp = resume_slot;
}

} // namespace

i64 do_clone(u64 flags, u64 child_stack, u64 parent_tid, u64 child_tid, u64 tls,
             LinuxFrame* frame) {
    // Threads, signal-handler sharing and namespaces are deliberately not
    // advertised: none of them can be faked without breaking real semantics.
    if ((flags & (CLONE_THREAD | CLONE_SIGHAND)) != 0) return -EINVAL;
    if (child_stack != 0) return -EINVAL;

    task::Task* parent = task::current();
    if (parent == nullptr || !parent->is_user_task) return -EPERM;
    // A forked child must be able to run before it can execve() and choose a
    // program priority.  Inheriting the parent's priority keeps an interactive
    // parent (for example the High-priority shell) from starving its own child
    // on the same CPU.  execve() still applies the per-program priority once
    // the new image is loaded.
    task::Task* child = task::allocate(parent->priority);
    if (child == nullptr) return -EAGAIN;
    // Failure paths below reap the child explicitly; the timer must not touch
    // a half-built task on another CPU in the meantime.
    child->auto_reap = false;
    // task::allocate() already placed the child on the least-loaded CPU and
    // pinned it there, so its Linux ABI state never has to travel between
    // processors after the resume frame is built.

    const bool share_vm = (flags & CLONE_VM) != 0;
    const bool share_files = (flags & (CLONE_FILES | CLONE_VM)) != 0;
    const bool vfork = (flags & CLONE_VFORK) != 0;
    user::Process* process = share_vm ? user::current_process()
                                      : user::create_process(user::current_process());
    if (process == nullptr) {
        child->state = task::TaskState::Zombie;
        task::reap(child->pid);
        return -ENOMEM;
    }
    FdTable* table = share_files ? current_fd_table() : clone_fd_table(current_fd_table());
    if (table == nullptr) {
        if (!share_vm) user::destroy_process(process);
        child->state = task::TaskState::Zombie;
        task::reap(child->pid);
        return -ENOMEM;
    }

    child->is_user_task = true;
    child->auto_reap = false;
    child->owns_process = !share_vm;
    child->owns_fd_table = !share_files;
    child->user_process = process;
    child->fd_table = table;
    child->cr3 = user::process_root(process);
    child->ppid = parent->pid;
    child->context.fs_base = read_fs_base();
    if ((flags & CLONE_SETTLS) != 0) child->context.fs_base = tls;
    setup_child_stack(child, frame);

    if (child_tid != 0 && (flags & CLONE_CHILD_SETTID) != 0) {
        if (!write_in_process(child->cr3, child_tid,
                              static_cast<u32>(child->pid))) {
            if (!share_vm) user::destroy_process(process);
            if (!share_files) destroy_fd_table(table);
            child->state = task::TaskState::Zombie;
            task::reap(child->pid);
            return -EFAULT;
        }
    }
    if (child_tid != 0 && (flags & CLONE_CHILD_CLEARTID) != 0) {
        child->clear_child_tid = child_tid;
    }
    if (parent_tid != 0 && (flags & CLONE_PARENT_SETTID) != 0) {
        const u32 pid = static_cast<u32>(child->pid);
        if (!copy_out(parent_tid, &pid, sizeof(pid))) {
            if (!share_vm) user::destroy_process(process);
            if (!share_files) destroy_fd_table(table);
            child->state = task::TaskState::Zombie;
            task::reap(child->pid);
            return -EFAULT;
        }
    }

    // The child is fully constructed and owns a valid resume frame now, so it
    // may enter the run queue.
    task::publish_ready(child);

    if (vfork) {
        parent->vfork_child = child->pid;
        parent->state = task::TaskState::Sleeping;
        task::schedule();
    }
    return child->pid;
}

i64 do_wait4(i64 pid, u64 status_address, i64 options, u64 rusage) {
    if (rusage != 0) return -EINVAL;
    task::Task* parent = task::current();
    if (parent == nullptr) return -EFAULT;

    for (;;) {
        task::ZombieClaim child = {};
        if (task::claim_zombie_child(parent->pid, pid, child)) {
            const u32 status = static_cast<u32>((child.exit_code & 0xff) << 8);
            if (status_address != 0 && !copy_out(status_address, &status, sizeof(status))) {
                if (child.owns_process && child.user_process != nullptr) {
                    user::destroy_process(static_cast<user::Process*>(child.user_process));
                }
                if (child.owns_fd_table && child.fd_table != nullptr) {
                    destroy_fd_table(static_cast<FdTable*>(child.fd_table));
                }
                if (parent->vfork_child == child.pid) parent->vfork_child = 0;
                return -EFAULT;
            }
            if (child.owns_process && child.user_process != nullptr) {
                user::destroy_process(static_cast<user::Process*>(child.user_process));
            }
            if (child.owns_fd_table && child.fd_table != nullptr) {
                destroy_fd_table(static_cast<FdTable*>(child.fd_table));
            }
            if (parent->vfork_child == child.pid) parent->vfork_child = 0;
            return child.pid;
        }
        if ((options & 1) != 0) return 0; // WNOHANG

        if (!task::has_child(parent->pid)) return -ECHILD;
        parent->state = task::TaskState::Sleeping;
        task::schedule();
        // If there was nobody else to run, keep waiting; the loop retries.
        if (parent->state == task::TaskState::Sleeping) {
            parent->state = task::TaskState::Running;
        }
    }
}

// --- LDSSFWO driver syscalls ----------------------------------------------

static_assert(sizeof(LdssfwoInfo) == sizeof(ldssfwo::Info));
static_assert(sizeof(LdssfwoDriverInfo) == sizeof(ldssfwo::DriverInfo));

i64 linux_ldssfwo_info(u64 address) {
    if (!user::valid_user_range(address, sizeof(LdssfwoInfo))) return -EFAULT;
    const ldssfwo::Info source = ldssfwo::info();
    const LdssfwoInfo value = LdssfwoInfo{
        source.version, source.driver_count, source.max_drivers, source.flags};
    if (!copy_out(address, &value, sizeof(value))) return -EFAULT;
    return 0;
}

i64 linux_ldssfwo_list(u64 buffer, u64 capacity) {
    if (capacity == 0) return 0;
    const usize wanted =
        capacity < ldssfwo::MAX_DRIVERS ? static_cast<usize>(capacity)
                                      : ldssfwo::MAX_DRIVERS;
    const usize bytes = wanted * sizeof(LdssfwoDriverInfo);
    if (!user::valid_user_range(buffer, bytes)) return -EFAULT;

    LdssfwoDriverInfo local[ldssfwo::MAX_DRIVERS];
    const usize count =
        ldssfwo::list(reinterpret_cast<ldssfwo::DriverInfo*>(local), wanted);
    if (!copy_out(buffer, local, count * sizeof(LdssfwoDriverInfo))) {
        return -EFAULT;
    }
    return static_cast<i64>(count);
}

i64 linux_ldssfwo_open(u64 name_address, u64 flags) {
    char name[ldssfwo::DRIVER_NAME_MAX * 2];
    if (!copy_string(name, sizeof(name), name_address)) return -EFAULT;

    ldssfwo::File* handle = nullptr;
    const i64 result = ldssfwo::open(name, static_cast<int>(flags & 3), &handle);
    if (result != 0) return result;

    const int fd = allocate_descriptor(nullptr, static_cast<int>(flags & 3));
    if (fd < 0) {
        ldssfwo::close(handle);
        return -EMFILE;
    }
    OpenFile& file = *g_active_table->fds[fd].file;
    file.ldssfwo = handle;
    file.close_hook = ldssfwo::close_hook;
    file.hook_data = handle;
    return fd;
}

i64 linux_ldssfwo_ioctl(u64 fd, u64 request, u64 argument) {
    Descriptor* desc = descriptor(fd);
    if (desc == nullptr) return -EBADF;
    if (desc->file->ldssfwo == nullptr) return -ENOTTY;
    return ldssfwo::ioctl(desc->file->ldssfwo, request, argument);
}

void handle_linux(LinuxFrame* frame) {
    const u64 number = frame->rax;
    const u64 a1 = frame->rdi, a2 = frame->rsi, a3 = frame->rdx;
    const u64 a4 = frame->r10, a5 = frame->r8, a6 = frame->r9;
    i64 result = -ENOSYS;

    switch (number) {
        case 0:  result = linux_read(a1, a2, a3); break;                  // read
        case 1:  result = linux_write(a1, a2, a3); break;                 // write
        case 2: result = do_open_linux(a1, a2, a3); break;                  // open
        case 3: {                                                          // close
            const u64 r = do_close(a1);
            result = r == static_cast<u64>(-1) ? -EBADF : 0;
            break;
        }
        case 4: {                                                          // stat
            char path[PATH_MAX];
            if (!copy_string(path, sizeof(path), a1)) { result = -EFAULT; break; }
            vfs::Node* node = vfs::resolve(path);
            if (node == nullptr) { result = -ENOENT; break; }
            fill_linux_stat(node, a2);
            result = 0;
            break;
        }
        case 5: {                                                          // fstat
            Descriptor* desc = descriptor(a1);
            if (desc == nullptr) { result = -EBADF; break; }
            fill_linux_stat(desc->file->node, a2);
            result = 0;
            break;
        }
        case 7:  result = linux_poll(a1, a2, static_cast<i32>(a3)); break;   // poll
        case 8: {                                                          // lseek
            Descriptor* desc = descriptor(a1);
            if (desc != nullptr && desc->file->ldssfwo != nullptr) {
                result = ldssfwo::lseek(desc->file->ldssfwo,
                                        static_cast<i64>(a2), static_cast<int>(a3));
                break;
            }
            const u64 r = do_lseek(a1, a2, a3);
            result = r == static_cast<u64>(-1) ? -EINVAL : static_cast<i64>(r);
            break;
        }
        case 9: {                                                          // mmap
            // Linux passes addr, length, prot, flags, fd, offset.  An LDSSFWO
            // descriptor may provide a device mapping (for example /dev/fb0).
            Descriptor* desc = descriptor(a5);
            if (desc != nullptr && desc->file->ldssfwo != nullptr) {
                u64 mapped = 0;
                const i64 status = ldssfwo::map(
                    desc->file->ldssfwo, a1, static_cast<usize>(a2), a6,
                    &mapped);
                result = status < 0 ? status : static_cast<i64>(mapped);
                break;
            }
            const u64 address = user::mmap(a2);
            result = address == static_cast<u64>(-1) ? -ENOMEM
                                                     : static_cast<i64>(address);
            break;
        }
        case 10: result = user::mprotect(a1, a2, a3) == 0 ? 0 : -EINVAL; break;
        case 11: result = user::munmap(a1, a2) == 0 ? 0 : -EINVAL; break;   // munmap
        case 12: {                                                          // brk
            const u64 address = user::brk(a1);
            result = address == 0 ? -ENOMEM : static_cast<i64>(address);
            break;
        }
        case 13: result = 0; break;                   // rt_sigaction (no signals)
        case 14: result = 0; break;                   // rt_sigprocmask
        case 16: {                                    // ioctl
            // Each ioctl handler validates the exact argument size for its
            // request (termios, termios2, rtc_time, ...).
            Descriptor* desc = descriptor(a1);
            if (desc != nullptr && desc->file->ldssfwo != nullptr) {
                result = ldssfwo::ioctl(desc->file->ldssfwo, a2, a3);
            } else if (desc != nullptr && desc->file->node != nullptr &&
                       vfs::is_device(desc->file->node)) {
                result = vfs::device_ioctl(desc->file->node, a2, a3);
            } else if (a1 <= 2) {
                result = tty::ioctl(a2, a3);
            } else {
                result = -ENOTTY;
            }
            break;
        }
        case 22: result = linux_pipe2(a1, 0); break;                   // pipe
        case 21: {                                    // access
            char path[PATH_MAX];
            if (!copy_string(path, sizeof(path), a1)) { result = -EFAULT; break; }
            result = vfs::resolve(path) == nullptr ? -ENOENT : 0;
            break;
        }
        case 24: task::yield(); result = 0; break;    // sched_yield
        case 35: result = linux_sleep(a1 * 1000000000ull + a2); break; // nanosleep
        case 230: result = linux_clock_nanosleep(a1, a2, a3, a4); break;
        case 39: result = static_cast<i64>(do_getpid()); break;        // getpid
        case 56: result = do_clone(a1, a2, a3, a4, a5, frame); break;  // clone
        case 57: result = do_clone(17, 0, 0, 0, 0, frame); break;      // fork
        case 58: result = do_clone(17 | CLONE_VM | CLONE_FILES | CLONE_VFORK,
                                   0, 0, 0, 0, frame); break;         // vfork
        case 59: {                                                     // execve
            u64 entry = 0, stack = 0;
            if (!user::execve(reinterpret_cast<const char*>(a1),
                              reinterpret_cast<char* const*>(a2),
                              reinterpret_cast<char* const*>(a3), entry, stack)) {
                result = -ENOENT;
                break;
            }
            task::Task* self = task::current();
            if (self != nullptr && self->ppid > 0) {
                task::Task* parent = task::find(self->ppid);
                if (parent != nullptr && parent->vfork_child == self->pid) {
                    parent->vfork_child = 0;
                    task::wake(parent->pid);
                }
            }
            return; // syscall_entry iretqs into the new image
        }
        case 61: result = do_wait4(static_cast<i64>(a1), a2,
                                   static_cast<i64>(a3), a4); break;   // wait4
        // x86-64 numbers: ash calls getcwd(79) and getppid(110) at startup.
        // 98 is the i386 number and is kept for the native dispatcher.
        case 79: result = static_cast<i64>(linux_getcwd(a1, a2)); break; // getcwd
        case 60: user::terminate(static_cast<int>(a1)); return;        // exit
        case 62:                                                        // kill
            if (static_cast<i64>(a1) == static_cast<i64>(do_getpid())) {
                user::terminate(128 + static_cast<int>(a2));
                return;
            }
            result = -ESRCH;
            break;
        case 63: {                                    // uname
            // glibc implements gethostname() through uname() on x86-64, so
            // this also supplies the hostname reported by fetch-style tools.
            struct WNK_PACKED Utsname {
                char sysname[65], nodename[65], release[65], version[65],
                     machine[65], domainname[65];
            };
            if (!user::valid_user_range(a1, sizeof(Utsname))) {
                result = -EFAULT;
                break;
            }
            Utsname uts;
            memset(&uts, 0, sizeof(uts));
            strncpy(uts.sysname, "Linux", 64);
            strncpy(uts.nodename, "wnka", 64);
            strncpy(uts.release, version::RELEASE, 64);
            strncpy(uts.version, version::BUILD, 64);
            strncpy(uts.machine, "x86_64", 64);
            memcpy(reinterpret_cast<void*>(a1), &uts, sizeof(uts));
            result = 0;
            break;
        }
        case 99: {                                                      // sysinfo
            if (!user::valid_user_range(a1, sizeof(LinuxSysinfo))) {
                result = -EFAULT;
                break;
            }
            LinuxSysinfo info;
            memset(&info, 0, sizeof(info));
            info.uptime = static_cast<i64>(timer::ticks_ns() / 1000000000ull);
            info.totalram = static_cast<u64>(phys::total_pages()) * 4096ull;
            info.freeram = static_cast<u64>(phys::free_pages()) * 4096ull;
            info.procs = 1;
            info.mem_unit = 1;
            memcpy(reinterpret_cast<void*>(a1), &info, sizeof(info));
            result = 0;
            break;
        }
        case 32: result = duplicate_descriptor(a1, 0); break;           // dup
        case 33: result = redirect_descriptor(a1, a2); break;          // dup2
        // AF_UNIX stream sockets: the local transport for the X11 server.
        case 41: result = linux_socket(a1, a2, a3); break;              // socket
        case 42: result = linux_connect(a1, a2, a3); break;             // connect
        case 43: result = linux_accept(a1, a2, a3); break;              // accept
        case 44: result = linux_write(a1, a2, a3); break;               // sendto
        case 45: result = linux_read(a1, a2, a3); break;                // recvfrom
        case 48: result = linux_shutdown(a1, a2); break;                // shutdown
        case 49: result = linux_bind(a1, a2, a3); break;                // bind
        case 50: result = linux_listen(a1, a2); break;                  // listen
        case 51: result = linux_getsockname(a1, a2, a3); break;         // getsockname
        case 52: result = linux_getpeername(a1, a2, a3); break;         // getpeername
        case 53: result = linux_socketpair(a1, a2, a3, a4); break;      // socketpair
        case 54: result = linux_setsockopt(a1, a2, a3, a4, a5); break;  // setsockopt
        case 55: result = linux_getsockopt(a1, a2, a3, a4, a5); break;  // getsockopt
        case 288: result = linux_accept4(a1, a2, a3, a4); break;        // accept4
        case 72: result = linux_fcntl(a1, a2, a3); break;              // fcntl
        case 77: result = linux_ftruncate(a1, a2); break;         // ftruncate
        case 83: result = linux_mkdir(a1); break;     // mkdir
        case 84: result = linux_rmdir(a1); break;     // rmdir
        case 87: result = linux_unlink(a1); break;    // unlink
        case 90: result = linux_chmod(a1, a2); break; // chmod
        case 98: result = linux_getcwd(a1, a2); break; // getcwd
        case 102: case 104: case 107: case 108:       // getuid/gid/euid/egid
            result = 0;
            break;
        // No child-process table exists yet; the parent is the kernel task
        // that launched this program, so getppid() matches getpid() today.
        case 110: {                                                    // getppid
            task::Task* self = task::current();
            result = self != nullptr ? static_cast<i64>(self->ppid)
                                     : static_cast<i64>(do_getpid());
            break;
        }
        case 157: result = linux_prctl(a1, a2); break;                 // prctl
        case 158: {                                   // arch_prctl
            constexpr u64 ARCH_SET_FS = 0x1002, ARCH_GET_FS = 0x1003;
            constexpr u64 MSR_FS_BASE = 0xC0000100;
            if (a1 == ARCH_SET_FS) {
                // "A" only loads RAX on x86-64; wrmsr needs EDX:EAX.
                asm volatile("wrmsr"
                             :
                             : "c"(static_cast<u32>(MSR_FS_BASE)),
                               "a"(static_cast<u32>(a2)),
                               "d"(static_cast<u32>(a2 >> 32)));
                // switch.S saves/restores FS from the task context on every
                // context switch, so the cached value must follow the MSR.
                task::Task* self = task::current();
                if (self != nullptr) self->context.fs_base = a2;
                result = 0;
            } else if (a1 == ARCH_GET_FS && user::valid_user_range(a2, 8)) {
                u32 low, high;
                asm volatile("rdmsr" : "=a"(low), "=d"(high)
                             : "c"(static_cast<u32>(MSR_FS_BASE)));
                *reinterpret_cast<u64*>(a2) =
                    (static_cast<u64>(high) << 32) | low;
                result = 0;
            } else {
                result = -EINVAL;
            }
            break;
        }
        case 186: result = static_cast<i64>(do_getpid()); break;        // gettid
        case 201: {                                                     // time
            const i64 seconds = wall_clock_ns() / 1000000000ll;
            if (a1 != 0) {
                if (!user::valid_user_range(a1, 8)) { result = -EFAULT; break; }
                memcpy(reinterpret_cast<void*>(a1), &seconds, sizeof(seconds));
            }
            result = seconds;
            break;
        }
        case 202: result = 0; break;                                    // futex
        case 217: result = linux_getdents64(a1, a2, a3); break;         // getdents64
        case 218: {                                                     // set_tid_address
            task::Task* self = task::current();
            if (self == nullptr || !user::valid_user_range(a1, sizeof(u32))) {
                result = -EFAULT;
                break;
            }
            self->clear_child_tid = a1;
            result = static_cast<i64>(self->pid);
            break;
        }
        case 228: {                                                     // clock_gettime
            constexpr u64 CLOCK_MONOTONIC = 1;
            if ((a1 != 0 && a1 != CLOCK_MONOTONIC) ||
                !user::valid_user_range(a2, 16)) {
                result = -EINVAL;
                break;
            }
            const u64 ns = a1 == 0 ? static_cast<u64>(wall_clock_ns())
                                   : timer::ticks_ns();
            struct WNK_PACKED Timespec { i64 sec; i64 nsec; };
            Timespec ts;
            ts.sec = static_cast<i64>(ns / 1000000000ull);
            ts.nsec = static_cast<i64>(ns % 1000000000ull);
            memcpy(reinterpret_cast<void*>(a2), &ts, sizeof(ts));
            result = 0;
            break;
        }
        case 231: user::terminate(static_cast<int>(a1)); return;        // exit_group
        case 257: result = do_open_at(a1, a2, a3, a4); break;            // openat
        case 258: result = linux_mkdirat(a1, a2); break;                // mkdirat
        case 262: {                                                     // newfstatat
            vfs::Node* node = nullptr;
            if ((a4 & AT_EMPTY_PATH) != 0) {
                Descriptor* desc = descriptor(a1);
                if (desc == nullptr) { result = -EBADF; break; }
                node = desc->file->node;
            } else {
                const int error = resolve_at_node(a1, a2, &node);
                if (error != 0) { result = error; break; }
            }
            fill_linux_stat(node, a3);
            result = 0;
            break;
        }
        case 263: result = linux_unlinkat(a1, a2, a3); break;           // unlinkat
        case 267: result = -ENOENT; break;                               // readlinkat
        case 268: result = linux_fchmodat(a1, a2, a3, a4); break;        // fchmodat
        case 273: result = 0; break;                                     // set_robust_list
        case 293: result = linux_pipe2(a1, a2); break;                  // pipe2
        case 292:                                                        // dup3
            if (a1 == a2 || (a3 & ~0x80000u) != 0) {
                result = -EINVAL;
            } else {
                result = redirect_descriptor(a1, a2);
            }
            break;
        case 280: result = linux_utimensat(a1, a2, a3, a4); break;       // utimensat
        case 302: {                                                      // prlimit64
            if (user::valid_user_range(a3, 16)) {
                memset(reinterpret_cast<void*>(a3), 0xFF, 16);
            }
            result = 0;
            break;
        }
        case 318: {                                                      // getrandom
            if ((a3 & ~GRND_SUPPORTED) != 0) {
                result = -EINVAL;
                break;
            }
            const u64 length = a2;
            if (length == 0) { result = 0; break; }
            if (length > MAX_IO) { result = -EINVAL; break; }
            if (!user::valid_user_range(a1, length)) { result = -EFAULT; break; }
            // No weak fallback: if neither RDSEED nor RDRAND works we report
            // ENOSYS instead of returning predictable bytes as "random".
            if (!random::secure_bytes(reinterpret_cast<void*>(a1), static_cast<usize>(length))) {
                result = -ENOSYS;
                break;
            }
            result = static_cast<i64>(length);
            break;
        }
        case 334: result = -ENOSYS; break;                               // rseq
        case SYS_FB_INFO: {                                              // 1000
            const auto info = gfx::framebuffer::info();
            if (!gfx::framebuffer::available() ||
                !copy_out(a1, &info, sizeof(info))) {
                result = -ENODEV;
                break;
            }
            result = 0;
            break;
        }
        case SYS_FB_MAP: {                                               // 1001
            u64 address = 0;
            if (!user::map_framebuffer(address)) { result = -ENODEV; break; }
            if (a1 != 0 && !copy_out(a1, &address, sizeof(address))) {
                result = -EFAULT;
                break;
            }
            result = static_cast<i64>(address);
            break;
        }
        case SYS_LDSSFWO_INFO:  result = linux_ldssfwo_info(a1); break;
        case SYS_LDSSFWO_LIST:  result = linux_ldssfwo_list(a1, a2); break;
        case SYS_LDSSFWO_OPEN:  result = linux_ldssfwo_open(a1, a2); break;
        case SYS_LDSSFWO_IOCTL: result = linux_ldssfwo_ioctl(a1, a2, a3); break;
        case SYS_WNKA_SHELL: {                                           // 1104
            task::Task* self = task::current();
            Descriptor* in = descriptor(a1);
            Descriptor* out = descriptor(a2);
            if (self == nullptr || !self->is_user_task || in == nullptr ||
                out == nullptr || in->file->node == nullptr ||
                out->file->node == nullptr) {
                result = -EBADF;
                break;
            }
            self->shell_attached = true;
            self->shell_in_fd = static_cast<int>(a1);
            self->shell_out_fd = static_cast<int>(a2);
            self->shell_pty = kernel_fd_pty(static_cast<int>(a1));
            self->shell_program_running = false;
            __atomic_fetch_add(&g_shell_bridge_count, 1u, __ATOMIC_ACQ_REL);
            shell::run_attached(); // returns after `exit`
            __atomic_fetch_sub(&g_shell_bridge_count, 1u, __ATOMIC_ACQ_REL);
            self->shell_attached = false;
            self->shell_in_fd = -1;
            self->shell_out_fd = -1;
            self->shell_pty = nullptr;
            self->shell_program_running = false;
            // The attached shell ran programs through user::exec(), which
            // released the caller's original user image.  There is nowhere to
            // sysretq to, so finish this task directly; its parent waits on it.
            task::exit(0);
            return;
        }
        case SYS_MOUSE_STATE: {                                          // 1002
            struct WNK_PACKED MouseState {
                i32 dx;
                i32 dy;
                u32 buttons;
                u32 packets;
            };
            if (a1 == 0 || !user::valid_user_range(a1, sizeof(MouseState))) {
                result = -EFAULT;
                break;
            }
            const mouse::State state = mouse::read();
            MouseState out;
            out.dx = state.dx;
            out.dy = state.dy;
            out.buttons = state.buttons;
            out.packets = mouse::packets();
            if (!copy_out(a1, &out, sizeof(out))) {
                result = -EFAULT;
                break;
            }
            result = 0;
            break;
        }
        default:
            log::printf("[user] unsupported linux syscall %llu\n",
                        static_cast<unsigned long long>(number));
            result = -ENOSYS;
            break;
    }
    (void)a5;
    (void)a6;
    frame->rax = static_cast<u64>(result);
}

FdTable* create_fd_table() {
    FdTable* table = static_cast<FdTable*>(heap::kzalloc(sizeof(FdTable)));
    if (table == nullptr) return nullptr;
    reset_table(table);
    return table;
}

FdTable* clone_fd_table(FdTable* source) {
    if (source == nullptr) source = &g_default_table;
    FdTable* table = static_cast<FdTable*>(heap::kzalloc(sizeof(FdTable)));
    if (table == nullptr) return nullptr;
    for (int fd = 0; fd < MAX_FDS; ++fd) {
        Descriptor& desc = source->fds[fd];
        if (!desc.used || desc.file == nullptr) continue;
        table->fds[fd].used = true;
        table->fds[fd].file = desc.file;
        retain(desc.file);
    }
    return table;
}

void destroy_fd_table(FdTable* table) {
    if (table == nullptr || table == &g_default_table) return;
    if (g_active_table == table) g_active_table = &g_default_table;
    reset_table(table);
    heap::kfree(table);
}

FdTable* current_fd_table() { return g_active_table; }

void switch_fd_table(FdTable* table) {
    g_active_table = table != nullptr ? table : &g_default_table;
}

void close_all() { reset_descriptors(); }

} // namespace syscall

extern "C" u64 linux_syscall_dispatch(syscall::LinuxFrame* frame) {
    syscall::handle_linux(frame);
    return frame->rax;
}
