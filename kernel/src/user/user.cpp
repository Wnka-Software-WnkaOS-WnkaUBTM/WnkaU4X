/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "task/task.h"
#include "user/user.h"
#include "smp/smp.h"
#include "arch/arch.h"
#include "arch/paging.h"
#include "boot/kernel.h"
#include "console/console.h"
#include "core/log.h"
#include "core/panic.h"
#include "core/string.h"
#include "fs/vfs.h"
#include "gfx/framebuffer.h"
#include "mm/mm.h"
#include "user/elf.h"
#include "user/syscall.h"

extern "C" {
u64 user_enter(u64 entry, u64 stack_top, u64* saved_rsp);
// Defined in user.S: unwinds an interrupt frame back into the caller after the
// interrupt has been fully handled.  It reads the per-CPU fields through %gs.
void user_unwind(void);
void fork_child_exit(void);
}

// These were process-global in the single-core kernel.  They now live in the
// per-CPU state so two CPUs can switch Linux tasks without overwriting each
// other's TLS base, exit status or syscall frame.  The names stay unchanged to
// keep the existing user-mode code readable.
#define g_syscall_stack_top   (smp::current_cpu()->syscall_stack_top)
#define g_linux_user_rsp      (smp::current_cpu()->linux_user_rsp)
#define g_exec_pending        (smp::current_cpu()->exec_pending)
#define g_exec_entry          (smp::current_cpu()->exec_entry)
#define g_exec_stack          (smp::current_cpu()->exec_stack)
#define g_running             (smp::current_cpu()->running)

namespace user {

struct Process {
    struct Page {
        u64 virt;
        u64 phys;
        bool owned;      // false for the framebuffer (firmware-owned memory)
        bool writable;
        bool write_combined;
    };

    static constexpr usize PAGES_PER_BLOCK = 4096;
    struct PageBlock {
        Page pages[PAGES_PER_BLOCK];
        PageBlock* next;
        usize used;
    };

    PageBlock* blocks = nullptr;
    usize page_count = 0;
    u64 root = 0;
    u64 brk = 0;
    u64 brk_initial = 0;
    u64 brk_limit = 0;
    u64 mmap_next = 0;
    u64 mmap_end = 0;
};

} // namespace user

namespace {

constexpr u64 PAGE_SIZE = 4096;
constexpr u64 STACK_BOTTOM = user::STACK_TOP - user::STACK_SIZE;
constexpr usize MAX_PAGES = 131072; // 512 MiB of resident user pages
constexpr u64 LINUX_BASE = 0x0000000000400000ull;

// Anonymous mappings start above USER_BASE and may use the rest of the lower
// canonical half: about 126 TiB of address space.
constexpr u64 MMAP_GUARD     = 0x0000000200000000ull; // 8 GiB before canonical end
constexpr u64 MMAP_ARENA_END = paging::USER_LIMIT - MMAP_GUARD;
constexpr u64 MMAP_START     = paging::USER_BASE + 0x400000ull;
constexpr u64 HEAP_GAP       = 0x0000000000100000ull;
// Fixed guest mapping for the boot GOP framebuffer, well clear of the initial
// stack and the first anonymous mmap.
constexpr u64 FB_USER_VADDR  = paging::USER_BASE + 0x100000000ull;

using Process = user::Process;
using Page = Process::Page;
using PageBlock = Process::PageBlock;

// Extra 16 KiB guard gap at the top: syscall handlers run down from the top
// and a stack overrun must not spill into the adjacent linker boot stack.
alignas(16) u8 g_syscall_stack[64 * 1024 + 16 * 1024];
Process g_boot_process;

// Per-CPU pointer to the active Linux address space.
typedef Process* __attribute__((may_alias)) ProcessPtrAlias;
#define g_current_process \
    (*reinterpret_cast<ProcessPtrAlias*>(&smp::current_cpu()->current_process))

u64 align_page(u64 value) { return (value + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1); }

// Load a PML4 without disturbing the caller's interrupt state.  Kernel and
// user page tables share the higher-half mappings, so kernel code and the
// current stack stay reachable across the switch.
void load_root(u64 root) {
    u64 flags;
    asm volatile("pushfq\n\tpop %0" : "=r"(flags));
    asm volatile("cli\n\tmov %0, %%cr3\n\tpush %1\n\tpopfq"
                 :
                 : "r"(root), "r"(flags)
                 : "memory");
}

bool in_user_window(u64 address) {
    if (address >= paging::MODULE_BASE && address < paging::MODULE_LIMIT) return false;
    return address >= LINUX_BASE && address < paging::USER_LIMIT;
}

Page* find_page(Process& process, u64 virt) {
    for (PageBlock* block = process.blocks; block != nullptr; block = block->next) {
        for (usize i = 0; i < block->used; ++i) {
            if (block->pages[i].virt == virt) return &block->pages[i];
        }
    }
    return nullptr;
}

Page* append_page(Process& process) {
    PageBlock* block = process.blocks;
    while (block != nullptr && block->used == Process::PAGES_PER_BLOCK) {
        block = block->next;
    }
    if (block == nullptr) {
        block = static_cast<PageBlock*>(heap::kzalloc(sizeof(PageBlock)));
        if (block == nullptr) return nullptr;
        block->next = process.blocks;
        process.blocks = block;
    }
    return &block->pages[block->used++];
}

void remove_page(Process& process, Page* page) {
    PageBlock* last = nullptr;
    for (PageBlock* block = process.blocks; block != nullptr; block = block->next) {
        if (block->used != 0) last = block;
    }
    if (last == nullptr) return;
    Page* tail = &last->pages[last->used - 1];
    if (tail != page) *page = *tail;
    --last->used;
    --process.page_count;
}

bool map_physical(Process& process, u64 virt, u64 phys, bool owned,
                  bool writable, bool write_combined) {
    if (process.page_count >= MAX_PAGES) return false;
    if (find_page(process, virt) != nullptr) return true;
    if (!paging::map_user_page_in(process.root, virt, phys, writable,
                                  write_combined)) {
        return false;
    }
    Page* record = append_page(process);
    if (record == nullptr) {
        paging::unmap_user_page_in(process.root, virt);
        return false;
    }
    record->virt = virt;
    record->phys = phys;
    record->owned = owned;
    record->writable = writable;
    record->write_combined = write_combined;
    ++process.page_count;
    return true;
}

bool map_page(Process& process, u64 virt, bool write_combined = false) {
    const u64 phys = phys::alloc_page();
    if (phys == 0) return false;
    memset(reinterpret_cast<void*>(phys), 0, PAGE_SIZE);
    if (!map_physical(process, virt, phys, true, true, write_combined)) {
        phys::free_page(phys);
        return false;
    }
    return true;
}

bool ensure_page(Process& process, u64 virt) {
    return find_page(process, virt) != nullptr || map_page(process, virt);
}

void unmap_page(Process& process, u64 virt) {
    Page* page = find_page(process, virt);
    if (page == nullptr) return;
    paging::unmap_user_page_in(process.root, page->virt);
    if (page->owned) phys::free_page(page->phys);
    remove_page(process, page);
}

void release_pages(Process& process) {
    for (PageBlock* block = process.blocks; block != nullptr; block = block->next) {
        for (usize i = 0; i < block->used; ++i) {
            const Page& page = block->pages[i];
            paging::unmap_user_page_in(process.root, page.virt);
            if (page.owned) phys::free_page(page.phys);
        }
    }
    PageBlock* block = process.blocks;
    while (block != nullptr) {
        PageBlock* next = block->next;
        heap::kfree(block);
        block = next;
    }
    process.blocks = nullptr;
    process.page_count = 0;
}

bool fresh_root(Process& process) {
    process.root = paging::create_user_root();
    return process.root != 0;
}

void reset_process(Process& process) {
    release_pages(process);
    // Keep the root: the boot process runs on the kernel PML4, and a forked
    // child already has CR3 loaded with its own root.  Replacing the root
    // here would map the new image where the CPU is not looking.
    if (process.root == 0) process.root = paging::kernel_root();
    process.brk = process.brk_initial = process.brk_limit = 0;
    process.mmap_next = process.mmap_end = 0;
}

bool user_range_ok(Process& process, u64 address, u64 length) {
    if (length == 0) return true;
    if (!in_user_window(address)) return false;
    // Reject ranges whose end would wrap around the 64-bit address space.
    // Without this check a huge length makes address + length - 1 wrap into a
    // low "valid" page and the page walk below can run for an unbounded time.
    if (length > paging::USER_LIMIT - address) return false;
    const u64 last_address = address + length - 1;
    if (!in_user_window(last_address)) return false;

    const u64 first = address & ~(PAGE_SIZE - 1);
    const u64 last = last_address & ~(PAGE_SIZE - 1);
    for (u64 virt = first;; virt += PAGE_SIZE) {
        if (!paging::is_user_mapped_in(process.root, virt)) return false;
        if (virt == last) break;
    }
    return true;
}

void put_u64(u64 address, u64 value) {
    *reinterpret_cast<u64*>(address) = value;
}

constexpr int MAX_EXEC_ARGV = 64;
constexpr int MAX_EXEC_ENVP = 64;

// Builds the System V initial stack: argc, argv, envp, auxv, random bytes.
u64 build_stack(int argc, char* const argv[], int envc, char* const envp[],
                const elf::Image& image) {
    u64 argv_pointers[MAX_EXEC_ARGV];
    u64 envp_pointers[MAX_EXEC_ENVP];
    u64 sp = user::STACK_TOP;

    // Reserve `bytes` below the current stack pointer, refusing to run past the
    // bottom of the mapped user stack.  A crafted execve() argument list could
    // otherwise make sp underflow and have the kernel memcpy into an unmapped
    // address.
    auto reserve = [&](u64 bytes) -> bool {
        if (sp < STACK_BOTTOM || bytes > sp - STACK_BOTTOM) return false;
        sp -= bytes;
        return true;
    };

    for (int i = envc - 1; i >= 0; --i) {
        const usize length = strlen(envp[i]) + 1;
        if (!reserve(length)) return 0;
        memcpy(reinterpret_cast<void*>(sp), envp[i], length);
        envp_pointers[i] = sp;
    }
    for (int i = argc - 1; i >= 0; --i) {
        const usize length = strlen(argv[i]) + 1;
        if (!reserve(length)) return 0;
        memcpy(reinterpret_cast<void*>(sp), argv[i], length);
        argv_pointers[i] = sp;
    }

    // Keep room for the fixed argv/envp/auxv vectors below the strings.
    if (!reserve(4096)) return 0;

    sp -= 16;
    const u64 random_ptr = sp;
    u64 seed = timer::ticks() ^ reinterpret_cast<u64>(&seed);
    for (int i = 0; i < 2; ++i) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        put_u64(sp + static_cast<u64>(i) * 8, seed);
    }

    sp &= ~(u64)15;

    constexpr u64 aux_pairs[18][2] = {
        {3, 0},  {4, 0},  {5, 0},    {6, 4096}, {7, 0},   {8, 0},
        {9, 0},  {11, 0}, {12, 0},   {13, 0},   {14, 0},  {16, 0},
        {17, 100}, {25, 0}, {23, 0}, {31, 0},  {33, 0},  {0, 0},
    };
    const u64 argv_bytes = static_cast<u64>(argc + 1) * 8;
    const u64 envp_bytes = static_cast<u64>(envc + 1) * 8;
    const u64 fixed_bytes = sizeof(aux_pairs) + 8 + argv_bytes + envp_bytes + 8;
    const u64 padding = (16 - (fixed_bytes & 15)) & 15;
    sp -= padding;

    sp -= sizeof(aux_pairs);
    for (usize i = 0; i < 18; ++i) {
        u64 value = aux_pairs[i][1];
        switch (aux_pairs[i][0]) {
            case 3:  value = image.load_bias + image.phdr_vaddr; break;
            case 4:  value = image.phentsize; break;
            case 5:  value = image.phnum; break;
            case 9:  value = image.entry; break;
            case 25: value = random_ptr; break;
            case 31: value = argv_pointers[0]; break;
            default: break;
        }
        put_u64(sp + i * 16, aux_pairs[i][0]);
        put_u64(sp + i * 16 + 8, value);
    }

    sp -= 8; put_u64(sp, 0); // envp terminator
    sp -= envp_bytes;
    for (int i = 0; i < envc; ++i) put_u64(sp + static_cast<u64>(i) * 8, envp_pointers[i]);
    put_u64(sp + static_cast<u64>(envc) * 8, 0);

    sp -= argv_bytes;
    for (int i = 0; i < argc; ++i) put_u64(sp + static_cast<u64>(i) * 8, argv_pointers[i]);
    put_u64(sp + static_cast<u64>(argc) * 8, 0);
    sp -= 8; put_u64(sp, static_cast<u64>(argc));
    return sp;
}

bool load_segment(Process& process, const elf::Segment& segment,
                  const u8* file, u64 bias) {
    if (segment.memsz == 0) return true;
    if (segment.vaddr > ~static_cast<u64>(0) - bias) return false;
    const u64 vaddr = segment.vaddr + bias;
    if (!in_user_window(vaddr)) return false;
    // The end check must not wrap: a malicious PT_LOAD with vaddr near the top
    // of the address space would otherwise pass and copy file data to a kernel
    // or unmapped address.
    if (segment.memsz > paging::USER_LIMIT - vaddr) return false;

    const u64 start = vaddr & ~(PAGE_SIZE - 1);
    const u64 end = align_page(vaddr + segment.memsz);
    for (u64 virt = start; virt < end; virt += PAGE_SIZE) {
        if (!ensure_page(process, virt)) return false;
    }
    if (segment.filesz != 0) {
        memcpy(reinterpret_cast<void*>(vaddr), file + segment.offset,
               segment.filesz);
    }
    return true;
}

bool load_stack(Process& process) {
    for (u64 virt = STACK_BOTTOM; virt < user::STACK_TOP; virt += PAGE_SIZE) {
        if (!ensure_page(process, virt)) return false;
    }
    return true;
}

// Replaces the current address space with `node` and returns its ELF image.
bool load_image(Process& process, vfs::Node* node, elf::Image& image) {
    if (!elf::parse(node->data, node->size, image)) return false;
    reset_process(process);

    bool ok = true;
    u64 image_end = 0;
    for (usize i = 0; i < image.segment_count && ok; ++i) {
        ok = load_segment(process, image.segments[i], node->data, image.load_bias);
        const elf::Segment& s = image.segments[i];
        const u64 end = s.vaddr + image.load_bias + s.memsz;
        if (end > image_end) image_end = end;
    }
    if (ok) ok = elf::relocate(node->data, image);
    if (ok) ok = load_stack(process);
    if (ok && !paging::is_user_mapped_in(process.root, image.entry)) ok = false;
    if (!ok) {
        release_pages(process);
        return false;
    }

    process.brk = align_page(image_end);
    process.brk_initial = process.brk;
    const u64 mmap_base = process.brk < paging::USER_BASE
                              ? MMAP_START
                              : align_page(process.brk + 0x40000000ull);
    process.brk_limit = process.brk < paging::USER_BASE
                            ? paging::MODULE_BASE - HEAP_GAP
                            : mmap_base - HEAP_GAP;
    process.mmap_next = mmap_base;
    process.mmap_end = MMAP_ARENA_END;
    return true;
}

bool copy_user_strings(char* const user_list[], int max_count,
                       char* kernel_list[], int& count) {
    count = 0;
    if (user_list == nullptr) return true;
    for (; count < max_count; ++user_list) {
        char* pointer = nullptr;
        if (!user::valid_user_range(reinterpret_cast<u64>(user_list), sizeof(pointer))) {
            return false;
        }
        pointer = *user_list;
        if (pointer == nullptr) return true;
        kernel_list[count] = static_cast<char*>(heap::kzalloc(512));
        if (kernel_list[count] == nullptr) return false;
        // copy_string() rejects unterminated user strings; no silent truncation.
        if (!syscall::copy_string(kernel_list[count], 512, reinterpret_cast<u64>(pointer))) {
            return false;
        }
        ++count;
    }
    return false; // more entries than the ABI allows
}

} // namespace

namespace user {

void init() {
    smp::PerCpu* cpu = smp::current_cpu();
    cpu->current_process = reinterpret_cast<u64>(&g_boot_process);
    // Leave the trailing 16 KiB as a guard gap below the linker boot stack.
    cpu->syscall_stack_top = reinterpret_cast<u64>(
        g_syscall_stack + sizeof(g_syscall_stack) - 16 * 1024);
    cpu->running = 0;
}

bool active() {
    task::Task* current = task::current();
    return current != nullptr && current->is_user_task;
}

bool valid_user_range(u64 address, u64 length) {
    Process* process = current_process();
    return process != nullptr && user_range_ok(*process, address, length);
}

Process* current_process() {
    Process* process = reinterpret_cast<Process*>(smp::current_cpu()->current_process);
    return process != nullptr ? process : &g_boot_process;
}

u64 process_root(Process* process) { return process != nullptr ? process->root : 0; }

void bind_process(task::Task* task, Process* process) {
    if (task != nullptr) task->user_process = process;
}

Process* create_process(Process* parent) {
    if (parent == nullptr) parent = &g_boot_process;
    auto* child = static_cast<Process*>(heap::kzalloc(sizeof(Process)));
    if (child == nullptr || !fresh_root(*child)) {
        heap::kfree(child);
        return nullptr;
    }

    for (PageBlock* block = parent->blocks; block != nullptr; block = block->next) {
        for (usize i = 0; i < block->used; ++i) {
            const Page& src = block->pages[i];
            u64 phys = 0;
            if (src.owned) {
                phys = phys::alloc_page();
                if (phys == 0) {
                    destroy_process(child);
                    return nullptr;
                }
                memcpy(reinterpret_cast<void*>(phys),
                       reinterpret_cast<const void*>(src.phys),
                       PAGE_SIZE);
            } else {
                phys = src.phys; // firmware framebuffer: shared, never freed
            }
            if (!map_physical(*child, src.virt, phys, src.owned, src.writable,
                              src.write_combined)) {
                if (src.owned) phys::free_page(phys);
                destroy_process(child);
                return nullptr;
            }
        }
    }
    child->brk = parent->brk;
    child->brk_initial = parent->brk_initial;
    child->brk_limit = parent->brk_limit;
    child->mmap_next = parent->mmap_next;
    child->mmap_end = parent->mmap_end;
    return child;
}

void destroy_process(Process* process) {
    if (process == nullptr || process == &g_boot_process) return;
    release_pages(*process);
    if (process->root != 0) paging::destroy_user_root(process->root);
    heap::kfree(process);
}

void save_task_state(task::Task* task) {
    if (task == nullptr) return;
    smp::PerCpu* cpu = smp::current_cpu();
    task->linux_user_rsp = cpu->linux_user_rsp;
    task->user_saved_kernel_rsp = cpu->user_saved_kernel_rsp;
    task->user_exit_status = cpu->user_exit_status;
    task->user_exit_pending = cpu->user_exit_pending;
    task->exec_pending = cpu->exec_pending;
    task->exec_entry = cpu->exec_entry;
    task->exec_stack = cpu->exec_stack;
}

void load_task_state(task::Task* task) {
    if (task == nullptr) return;
    smp::PerCpu* cpu = smp::current_cpu();
    cpu->linux_user_rsp = task->linux_user_rsp;
    cpu->user_saved_kernel_rsp = task->user_saved_kernel_rsp;
    cpu->user_exit_status = task->user_exit_status;
    cpu->user_exit_pending = task->user_exit_pending;
    cpu->exec_pending = task->exec_pending;
    cpu->exec_entry = task->exec_entry;
    cpu->exec_stack = task->exec_stack;
    cpu->fork_child_frame = task->fork_frame;
    cpu->current_process = reinterpret_cast<u64>(task->user_process);
    if (cpu->current_process == 0) {
        cpu->current_process = reinterpret_cast<u64>(&g_boot_process);
    }
    // Descriptor tables travel with the task too: a task stolen by an idle AP
    // must keep its own stdin/stdout and open files.
    syscall::switch_fd_table(reinterpret_cast<syscall::FdTable*>(task->fd_table));
    // Task 0 and per-CPU idle tasks use the shared global syscall stack;
    // forked children use their own Task-embedded stack.  An idle task has no
    // syscall stack of its own, and switching to it must not leave a zero RSP
    // behind for the next sysret path.
    g_syscall_stack_top = (task->pid == 0 || task->syscall_stack_top == 0)
                              ? reinterpret_cast<u64>(g_syscall_stack +
                                    sizeof(g_syscall_stack) - 16 * 1024)
                              : task->syscall_stack_top;
}

void clear_child_tid(task::Task* task) {
    if (task == nullptr || task->clear_child_tid == 0) return;
    auto* process = static_cast<Process*>(task->user_process);
    if (process == nullptr) process = &g_boot_process;
    const u64 address = task->clear_child_tid;
    if (!user_range_ok(*process, address, 8)) return;
    *reinterpret_cast<u64*>(address) = 0;
    task->clear_child_tid = 0;
}

u64 brk(u64 request) {
    Process& process = *g_current_process;
    if (request == 0) return process.brk;
    if (request < process.brk_initial || request > process.brk_limit) return process.brk;

    if (request > process.brk) {
        for (u64 virt = align_page(process.brk); virt < align_page(request);
             virt += PAGE_SIZE) {
            if (!ensure_page(process, virt)) return process.brk;
        }
    } else if (request < process.brk) {
        for (u64 virt = align_page(request); virt < align_page(process.brk);
             virt += PAGE_SIZE) {
            unmap_page(process, virt);
        }
    }
    process.brk = request;
    return request;
}

u64 mmap(u64 length) {
    Process& process = *g_current_process;
    if (length == 0 || process.mmap_next == 0) return static_cast<u64>(-1);
    // Check the unaligned length against the remaining arena first: aligning a
    // near-U64_MAX request would wrap and otherwise look like a tiny mapping.
    const u64 available = process.mmap_end - process.mmap_next;
    if (length > available) return static_cast<u64>(-1);
    length = align_page(length);
    if (length > available) return static_cast<u64>(-1);

    const u64 address = process.mmap_next;
    for (u64 virt = address; virt < address + length; virt += PAGE_SIZE) {
        if (find_page(process, virt) != nullptr) return static_cast<u64>(-1);
    }
    for (u64 virt = address; virt < address + length; virt += PAGE_SIZE) {
        if (!map_page(process, virt)) return static_cast<u64>(-1);
    }
    process.mmap_next += length;
    return address;
}

int munmap(u64 address, u64 length) {
    if (length == 0 || !in_user_window(address)) return -1;
    // address + length must not wrap; the loop below would otherwise walk the
    // whole address space instead of the requested (valid) range.
    if (length > paging::USER_LIMIT - address) return -1;
    const u64 end = address + length;
    for (u64 virt = address & ~(PAGE_SIZE - 1); virt < end; virt += PAGE_SIZE) {
        unmap_page(*g_current_process, virt);
    }
    return 0;
}

int mprotect(u64 address, u64 length, u64 /*prot*/) {
    if (length == 0 || !valid_user_range(address, length)) return -1;
    return 0;
}

bool exec(const char* command_line, int& exit_status) {
    char line[1024];
    strncpy(line, command_line, sizeof(line) - 1);
    line[sizeof(line) - 1] = '\0';

    char* argv[MAX_EXEC_ARGV + 1];
    int argc = 0;
    char* cursor = line;
    while (*cursor != '\0' && argc < MAX_EXEC_ARGV) {
        while (*cursor == ' ' || *cursor == '\t') ++cursor;
        if (*cursor == '\0') break;
        argv[argc++] = cursor;
        while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t') ++cursor;
        if (*cursor != '\0') *cursor++ = '\0';
    }
    argv[argc] = nullptr;

    const char* path = argc != 0 ? argv[0] : line;
    vfs::Node* node = vfs::resolve(path);
    if (node == nullptr || node->type != vfs::NodeType::File) {
        log::printf("exec: '%s' is not a file.\n", path);
        return false;
    }

    elf::Image image;

    // Synchronous shell programs reuse the boot process: only one runs at a
    // time.  Shell background jobs are ordinary kernel tasks, and each one
    // needs its own Process.  Otherwise load_image() calls reset_process()
    // on the shared boot process and unmaps the image of a background job
    // that is merely preempted, producing a user #PF when it resumes.
    task::Task* self = task::current();
    // Programs do not choose a priority themselves: BusyBox applets (vi
    // included) stay at Normal, everything else runs at Idle.  The interactive
    // shell (pid 0) keeps its explicitly requested High priority.
    if (self != nullptr && self->pid != 0) {
        task::set_priority(self->pid, task::program_priority(path));
    }
    bool private_process = false;
    u64 previous_root = 0;
    Process* process_pointer = g_current_process;
    if (self != nullptr && self->pid != 0 && !self->is_user_task &&
        self->user_process == nullptr) {
        process_pointer = static_cast<Process*>(heap::kzalloc(sizeof(Process)));
        if (process_pointer == nullptr) {
            log::printf("exec: no memory for process '%s'.\n", path);
            return false;
        }
        if (!fresh_root(*process_pointer)) {
            heap::kfree(process_pointer);
            log::printf("exec: no page tables for process '%s'.\n", path);
            return false;
        }
        private_process = true;
        self->user_process = process_pointer;
        self->cr3 = process_pointer->root;
        smp::current_cpu()->current_process =
            reinterpret_cast<u64>(process_pointer);

        // load_image() writes through virtual addresses, so the new PML4 must
        // already be active when it maps the ELF segments and stack.
        previous_root = paging::cr3();
        load_root(process_pointer->root);
    }

    if (!load_image(*process_pointer, node, image)) {
        log::printf("exec: failed to load '%s'.\n", path);
        if (private_process && self != nullptr) {
            load_root(previous_root);
            self->user_process = nullptr;
            self->cr3 = 0;
            paging::destroy_user_root(process_pointer->root);
            smp::current_cpu()->current_process =
                reinterpret_cast<u64>(&g_boot_process);
            heap::kfree(process_pointer);
        }
        return false;
    }
    char* const envp[] = {nullptr};
    const u64 stack = build_stack(argc, argv, 0, envp, image);
    if (stack == 0) {
        log::printf("exec: argument list does not fit the user stack.\n");
        release_pages(*process_pointer);
        if (private_process && self != nullptr) {
            load_root(previous_root);
            self->user_process = nullptr;
            self->cr3 = 0;
            paging::destroy_user_root(process_pointer->root);
            smp::current_cpu()->current_process =
                reinterpret_cast<u64>(&g_boot_process);
            heap::kfree(process_pointer);
        }
        return false;
    }

    if (self != nullptr) {
        self->is_user_task = true;
        self->user_process = process_pointer;
    }
    // User-mode interrupts and syscalls run on a dedicated kernel stack.  The
    // boot task may share the global stack, but every other task owns one:
    // sharing it lets a preempted job's interrupt frame be overwritten by a
    // different job, which turns the later iretq into a #GP.
    // A PTY-attached shell runs *inside* SYS_WNKA_SHELL, so its own kernel
    // frames already occupy the task's syscall stack.  A program launched from
    // that shell re-enters syscall_entry from the top of the same stack and
    // would overwrite the outer frames (including run_attached's return
    // address), which only shows up as a hang when the shell later exits.
    // Give the nested user image its own temporary stack and restore the outer
    // one as soon as it unwinds.
    u64 saved_syscall_top = 0;
    u8* nested_stack = nullptr;
    u64 syscall_top =
        (self != nullptr && self->pid != 0 && self->syscall_stack_top != 0)
            ? self->syscall_stack_top
            : reinterpret_cast<u64>(g_syscall_stack + sizeof(g_syscall_stack) - 16 * 1024);
    if (self != nullptr && self->shell_attached) {
        saved_syscall_top = syscall_top;
        nested_stack = static_cast<u8*>(
            heap::kzalloc(task::SYSCALL_STACK_SIZE));
        if (nested_stack == nullptr) {
            release_pages(*process_pointer);
            if (private_process && self != nullptr) {
                load_root(previous_root);
                self->user_process = nullptr;
                self->cr3 = 0;
                paging::destroy_user_root(process_pointer->root);
                smp::current_cpu()->current_process =
                    reinterpret_cast<u64>(&g_boot_process);
                heap::kfree(process_pointer);
            }
            log::printf("exec: no memory for nested syscall stack.\n");
            return false;
        }
        syscall_top = reinterpret_cast<u64>(
            nested_stack + task::SYSCALL_STACK_SIZE - 128);
        self->syscall_stack_top = syscall_top;
    }
    gdt::set_kernel_stack(syscall_top);
    g_syscall_stack_top = syscall_top;
    syscall::close_all();
    syscall::FdTable* table = syscall::current_fd_table();
    if (self != nullptr) self->fd_table = table;
    smp::PerCpu* cpu = smp::current_cpu();
    cpu->user_saved_kernel_rsp = 0;
    cpu->user_exit_pending = 0;
    g_running = true;
    // Mark the attached shell as having a foreground program.  A Ctrl+C on
    // its PTY master can then unwind this image without touching the terminal
    // host or the window manager.
    if (self != nullptr && self->shell_attached) {
        self->shell_program_running = true;
        syscall::snapshot_attached_shell_pty();
    }

    const u64 status = user_enter(image.entry, stack,
                                  &cpu->user_saved_kernel_rsp);
    exit_status = static_cast<int>(status);

    if (self != nullptr && self->shell_attached) {
        self->shell_program_running = false;
        // Every unwind path reaches here, including Ctrl+C (-130).  A raw-mode
        // program must not leave WnShellUX without echo or with vi's old
        // screen still drawn behind the prompt.
        syscall::restore_attached_shell_pty();
    }
    g_running = false;
    if (nested_stack != nullptr && self != nullptr) {
        self->syscall_stack_top = saved_syscall_top;
        g_syscall_stack_top = saved_syscall_top;
        gdt::set_kernel_stack(saved_syscall_top);
        heap::kfree(nested_stack);
        nested_stack = nullptr;
    }
    // A graphics client may own the framebuffer. Normal exit, Ctrl+C/fault
    // termination and any other unwind all return here, so force the terminal
    // back before the shell prints its status line.  Only the process that
    // entered graphics mode may release it; a forked child such as the
    // terminal must not steal the display from a still-running WM/server.
    console::release_graphics(self != nullptr ? self->pid : 0);
    // SYS_WNKA_SHELL entered through a Linux syscall, so the calling task must
    // stay marked as a user task after each nested program unwinds.  Clearing
    // it made the final task::exit() zombie invisible to waitpid().
    if (self != nullptr && !self->shell_attached) self->is_user_task = false;
    syscall::close_all();
    release_pages(*process_pointer);
    process_pointer->brk = process_pointer->brk_initial = process_pointer->brk_limit = 0;
    process_pointer->mmap_next = process_pointer->mmap_end = 0;
    if (private_process && self != nullptr) {
        load_root(previous_root);
        self->user_process = nullptr;
        self->cr3 = 0;
        paging::destroy_user_root(process_pointer->root);
        smp::current_cpu()->current_process =
            reinterpret_cast<u64>(&g_boot_process);
        heap::kfree(process_pointer);
    }
    // A PTY-attached shell stays alive after the program returns: restore its
    // fd table so a later task switch does not replace it with the console
    // default.  Ordinary callers drop the table they just closed.
    if (self != nullptr) {
        self->fd_table = (self->shell_attached && table != nullptr) ? table
                                                                   : nullptr;
    }
    return true;
}

bool execve(const char* path, char* const argv[], char* const envp[],
            u64& entry, u64& stack) {
    char kernel_path[vfs::NAME_CAPACITY];
    if (!syscall::copy_string(kernel_path, sizeof(kernel_path),
                     reinterpret_cast<u64>(path))) {
        return false;
    }
    vfs::Node* node = vfs::resolve(kernel_path);
    if (node == nullptr || node->type != vfs::NodeType::File) return false;

    char* argv_copy[MAX_EXEC_ARGV];
    char* envp_copy[MAX_EXEC_ENVP];
    int argc = 0, envc = 0;
    if (!copy_user_strings(argv, MAX_EXEC_ARGV, argv_copy, argc) ||
        !copy_user_strings(envp, MAX_EXEC_ENVP, envp_copy, envc)) {
        return false;
    }

    elf::Image image;
    if (!load_image(*g_current_process, node, image)) return false;
    stack = build_stack(argc, argv_copy, envc, envp_copy, image);
    if (stack == 0) return false;
    entry = image.entry;

    task::Task* self = task::current();
    if (self != nullptr) {
        self->is_user_task = true;
        self->user_process = g_current_process;
        self->context.fs_base = 0;
        // Same rule as user::exec(): only BusyBox applets keep Normal, every
        // other program starts at Idle unless the parent chose otherwise.
        if (self->pid != 0) {
            task::set_priority(self->pid, task::program_priority(kernel_path));
        }
    }
    // arch_prctl(ARCH_SET_FS) from the old image must not leak into execve.
    asm volatile("wrmsr"
                 :
                 : "c"(static_cast<u32>(0xC0000100)), "a"(0u), "d"(0u));
    g_exec_entry = entry;
    g_exec_stack = stack;
    g_exec_pending = 1;

    // A vfork parent is released as soon as the child has a new image; it no
    // longer shares this address space.
    if (self != nullptr && self->ppid > 0) {
        task::Task* parent = task::find(self->ppid);
        if (parent != nullptr && parent->vfork_child == self->pid) {
            parent->vfork_child = 0;
            task::wake(parent->pid);
        }
    }
    return true;
}

bool map_framebuffer(u64& address) {
    if (!gfx::framebuffer::available()) return false;
    const auto info = gfx::framebuffer::info();
    const u64 vaddr = FB_USER_VADDR;
    if (find_page(*g_current_process, vaddr) != nullptr) {
        address = vaddr;
        return true;
    }

    const u64 first = info.phys_base & ~(PAGE_SIZE - 1);
    const u64 end = align_page(info.phys_base + info.size_bytes);
    for (u64 phys = first; phys < end; phys += PAGE_SIZE) {
        if (!map_physical(*g_current_process, vaddr + (phys - first), phys,
                          false, true, true)) {
            for (u64 undo = first; undo < phys; undo += PAGE_SIZE) {
                unmap_page(*g_current_process, vaddr + (undo - first));
            }
            return false;
        }
    }
    if (g_current_process->mmap_next < vaddr + (end - first)) {
        g_current_process->mmap_next = align_page(vaddr + (end - first));
    }
    address = vaddr;
    return true;
}

void terminate(int status) {
    // Does not switch stacks here: the caller (IRQ handler, syscall or fault
    // dispatcher) returns normally.  isr_common/syscall_entry unwind via
    // user_unwind() once the interrupt has been fully handled.
    smp::PerCpu* cpu = smp::current_cpu();
    cpu->user_exit_status = static_cast<u64>(static_cast<long long>(status));
    cpu->user_exit_pending = 1;
}

bool terminate_attached_program(void* pty, int status) {
    // A byte written to a PTY master is consumed by the terminal host, not by
    // the shell task running on the slave.  Find the shell bound to this exact
    // PTY and arm its pending unwind; a global flag would let ^C in one window
    // stop a program in another (or kill xserver itself).
    task::Task* target = nullptr;
    for (usize i = 0; i < task::count(); ++i) {
        task::Task* t = task::at(i);
        if (t == nullptr || !t->shell_attached || !t->shell_program_running ||
            t->shell_pty != pty) {
            continue;
        }
        if (t->state == task::TaskState::Running ||
            t->state == task::TaskState::Ready ||
            t->state == task::TaskState::Sleeping) {
            target = t;
            break;
        }
    }
    if (target == nullptr) return false;

    target->user_exit_status =
        static_cast<u64>(static_cast<long long>(status));
    target->user_exit_pending = 1;
    for (u32 cpu_index = 0; cpu_index < gdt::MAX_CPUS; ++cpu_index) {
        smp::PerCpu& cpu = smp::cpu_state(cpu_index);
        if (cpu.current_task == reinterpret_cast<u64>(target)) {
            cpu.user_exit_status = target->user_exit_status;
            cpu.user_exit_pending = 1;
        }
    }
    // The shell may be sleeping in the PTY read; make sure it reaches the
    // syscall epilogue where the pending unwind is consumed.
    task::wake(target->pid);
    return true;
}

void fault(u64 vector, u64 error, u64 rip, u64 cr2) {
    log::printf("\n[user] exception %llu at rip=0x%llx error=%llu cr2=0x%llx\n",
                static_cast<unsigned long long>(vector),
                static_cast<unsigned long long>(rip),
                static_cast<unsigned long long>(error),
                static_cast<unsigned long long>(cr2));
    terminate(128 + static_cast<int>(vector));
}

} // namespace user

// A forked child's exit path: user_unwind() returns here instead of into the
// shell's synchronous user::exec() frame.
extern "C" void fork_child_exit(void) {
    task::Task* self = task::current();
    console::release_graphics(self != nullptr ? self->pid : 0);
    smp::PerCpu* cpu = smp::current_cpu();
    task::exit(static_cast<int>(cpu->user_exit_status));
}

// Native int 0x80 dispatcher is unchanged; Linux programs use the syscall gate.
void user::handle_syscall(InterruptFrame* frame) { syscall::handle(frame); }
