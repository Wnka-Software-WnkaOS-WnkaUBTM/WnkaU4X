/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "arch/arch.h"
#include "arch/paging.h"

namespace task { struct Task; }

namespace user {

// Static ELF64 programs are linked at paging::USER_BASE and run on this stack.
constexpr u64 STACK_TOP  = paging::USER_BASE + 0x200000;
constexpr u64 STACK_SIZE = 64 * 1024;

// Opaque per-process user address space: page list, brk/mmap arenas and CR3.
// The shell still runs in task 0, but fork/execve give each child its own.
struct Process;

// Initializes the BSP's per-CPU user state before the first user program.
void init();
Process* current_process();
Process* create_process(Process* parent); // eager copy of pages and page tables
void destroy_process(Process* process);
u64 process_root(Process* process);
void bind_process(task::Task* task, Process* process);

// Copies the ring-3 entry/exit globals to/from a Task around a context switch.
void save_task_state(task::Task* task);
void load_task_state(task::Task* task);
void clear_child_tid(task::Task* task);

// Loads and runs a static ELF64 program from the RamFS.  `command_line` is
// split on spaces/tabs into argv (path is argv[0]).  Returns false when the
// image cannot be started; otherwise stores the exit status.
bool exec(const char* command_line, int& exit_status);

// Replaces the current process image.  On success returns the new ring-3 entry
// point and stack pointer for syscall_entry to iretq into; the old pages are
// released.  Returns false on -ENOENT/-ENOEXEC/-E2BIG (reported by the caller).
bool execve(const char* path, char* const argv[], char* const envp[],
            u64& entry, u64& stack);

// Maps the boot GOP framebuffer into the current process at a stable address.
bool map_framebuffer(u64& address);

bool active();

// Stops only the foreground program of the PTY-attached shell bound to `pty`.
// Used by Ctrl+C so xserver, TinyWM, wnka-term and the shell itself survive.
bool terminate_attached_program(void* pty, int status);

// True when [address, address+length) is mapped user memory (range checks for
// pointers received from ring 3).
bool valid_user_range(u64 address, u64 length);

// Minimal user-space allocator used by the LSSFWO layer.
u64 brk(u64 request);
u64 mmap(u64 length);
int munmap(u64 address, u64 length);
int mprotect(u64 address, u64 length, u64 prot);

// Called from the int 0x80 dispatcher.
void handle_syscall(InterruptFrame* frame);

// Logs a CPU exception inside a user program and requests termination.
void fault(u64 vector, u64 error, u64 rip, u64 cr2);

// Marks the current program for termination; actual unwinding happens in
// isr_common after the interrupt is fully handled.
void terminate(int status);

} // namespace user
