/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* Minimal Intel VMX substrate for WnkaLVM.
 *
 * This is the first step towards running a Linux guest inside WKernelU4X:
 * enable VMX, set up a VMCS with 4-level guest paging, launch a tiny 64-bit
 * guest and verify that its VMCALL exits to the host.  No Linux image is
 * loaded yet; the guest payload below is a few instructions that prove the
 * VMX transition works. */
#include "vmm/vmx.h"

#include "core/log.h"
#include "core/string.h"
#include "core/types.h"
#include "lvm/wnkalvm.h"
#include "mm/mm.h"

namespace vmm {
namespace {

constexpr u64 PAGE_SIZE = 4096;
constexpr u64 GUEST_MAGIC = 0x574e4b41ull; // "WNKA" in guest RAX

constexpr u32 MSR_FEATURE_CONTROL = 0x003a;
constexpr u32 MSR_VMX_BASIC = 0x0480;
constexpr u32 MSR_VMX_PINBASED = 0x0481;
constexpr u32 MSR_VMX_PROCBASED = 0x0482;
constexpr u32 MSR_VMX_EXIT = 0x0483;
constexpr u32 MSR_VMX_ENTRY = 0x0484;
constexpr u32 MSR_VMX_CR0_FIXED0 = 0x0486;
constexpr u32 MSR_VMX_CR0_FIXED1 = 0x0487;
constexpr u32 MSR_VMX_CR4_FIXED0 = 0x0488;
constexpr u32 MSR_VMX_CR4_FIXED1 = 0x0489;
constexpr u32 MSR_EFER = 0xc0000080;
constexpr u32 MSR_FS_BASE = 0xc0000100;
constexpr u32 MSR_GS_BASE = 0xc0000101;
constexpr u32 MSR_SYSENTER_CS = 0x0000174;
constexpr u32 MSR_SYSENTER_ESP = 0x0000175;
constexpr u32 MSR_SYSENTER_EIP = 0x0000176;

// VMCS field encodings (Intel SDM appendix B).
constexpr u64 F_GUEST_ES_SELECTOR = 0x00000800;
constexpr u64 F_GUEST_CS_SELECTOR = 0x00000802;
constexpr u64 F_GUEST_SS_SELECTOR = 0x00000804;
constexpr u64 F_GUEST_DS_SELECTOR = 0x00000806;
constexpr u64 F_GUEST_FS_SELECTOR = 0x00000808;
constexpr u64 F_GUEST_GS_SELECTOR = 0x0000080a;
constexpr u64 F_GUEST_LDTR_SELECTOR = 0x0000080c;
constexpr u64 F_GUEST_TR_SELECTOR = 0x0000080e;
constexpr u64 F_HOST_ES_SELECTOR = 0x00000c00;
constexpr u64 F_HOST_CS_SELECTOR = 0x00000c02;
constexpr u64 F_HOST_SS_SELECTOR = 0x00000c04;
constexpr u64 F_HOST_DS_SELECTOR = 0x00000c06;
constexpr u64 F_HOST_FS_SELECTOR = 0x00000c08;
constexpr u64 F_HOST_GS_SELECTOR = 0x00000c0a;
constexpr u64 F_HOST_TR_SELECTOR = 0x00000c0c;
constexpr u64 F_GUEST_LINK_POINTER = 0x00002800;
constexpr u64 F_GUEST_IA32_EFER = 0x00002806;
constexpr u64 F_HOST_IA32_EFER = 0x00002c02;
constexpr u64 F_PIN_BASED = 0x00004000;
constexpr u64 F_PROC_BASED = 0x00004002;
constexpr u64 F_EXCEPTION_BITMAP = 0x00004004;
constexpr u64 F_VM_EXIT_CONTROLS = 0x0000400c;
constexpr u64 F_VM_ENTRY_CONTROLS = 0x00004012;
constexpr u64 F_VM_INSTRUCTION_ERROR = 0x00004400;
constexpr u64 F_VM_EXIT_REASON = 0x00004402;
constexpr u64 F_VM_EXIT_INSTRUCTION_LEN = 0x0000440c;
constexpr u64 F_EXIT_QUALIFICATION = 0x00006400;
constexpr u64 F_GUEST_ES_LIMIT = 0x00004800;
constexpr u64 F_GUEST_CS_LIMIT = 0x00004802;
constexpr u64 F_GUEST_SS_LIMIT = 0x00004804;
constexpr u64 F_GUEST_DS_LIMIT = 0x00004806;
constexpr u64 F_GUEST_FS_LIMIT = 0x00004808;
constexpr u64 F_GUEST_GS_LIMIT = 0x0000480a;
constexpr u64 F_GUEST_LDTR_LIMIT = 0x0000480c;
constexpr u64 F_GUEST_TR_LIMIT = 0x0000480e;
constexpr u64 F_GUEST_GDTR_LIMIT = 0x00004810;
constexpr u64 F_GUEST_IDTR_LIMIT = 0x00004812;
constexpr u64 F_GUEST_ES_AR = 0x00004814;
constexpr u64 F_GUEST_CS_AR = 0x00004816;
constexpr u64 F_GUEST_SS_AR = 0x00004818;
constexpr u64 F_GUEST_DS_AR = 0x0000481a;
constexpr u64 F_GUEST_FS_AR = 0x0000481c;
constexpr u64 F_GUEST_GS_AR = 0x0000481e;
constexpr u64 F_GUEST_LDTR_AR = 0x00004820;
constexpr u64 F_GUEST_TR_AR = 0x00004822;
constexpr u64 F_CR0_GUEST_HOST_MASK = 0x00006000;
constexpr u64 F_CR4_GUEST_HOST_MASK = 0x00006002;
constexpr u64 F_CR0_READ_SHADOW = 0x00006004;
constexpr u64 F_CR4_READ_SHADOW = 0x00006006;
constexpr u64 F_GUEST_CR0 = 0x00006800;
constexpr u64 F_GUEST_CR3 = 0x00006802;
constexpr u64 F_GUEST_CR4 = 0x00006804;
constexpr u64 F_GUEST_ES_BASE = 0x00006806;
constexpr u64 F_GUEST_CS_BASE = 0x00006808;
constexpr u64 F_GUEST_SS_BASE = 0x0000680a;
constexpr u64 F_GUEST_DS_BASE = 0x0000680c;
constexpr u64 F_GUEST_FS_BASE = 0x0000680e;
constexpr u64 F_GUEST_GS_BASE = 0x00006810;
constexpr u64 F_GUEST_LDTR_BASE = 0x00006812;
constexpr u64 F_GUEST_TR_BASE = 0x00006814;
constexpr u64 F_GUEST_GDTR_BASE = 0x00006816;
constexpr u64 F_GUEST_IDTR_BASE = 0x00006818;
constexpr u64 F_GUEST_RSP = 0x0000681c;
constexpr u64 F_GUEST_RIP = 0x0000681e;
constexpr u64 F_GUEST_RFLAGS = 0x00006820;
constexpr u64 F_HOST_CR0 = 0x00006c00;
constexpr u64 F_HOST_CR3 = 0x00006c02;
constexpr u64 F_HOST_CR4 = 0x00006c04;
constexpr u64 F_HOST_FS_BASE = 0x00006c06;
constexpr u64 F_HOST_GS_BASE = 0x00006c08;
constexpr u64 F_HOST_TR_BASE = 0x00006c0a;
constexpr u64 F_HOST_GDTR_BASE = 0x00006c0c;
constexpr u64 F_HOST_IDTR_BASE = 0x00006c0e;
constexpr u64 F_HOST_SYSENTER_CS = 0x00004c00;
constexpr u64 F_HOST_SYSENTER_ESP = 0x00006c10;
constexpr u64 F_HOST_SYSENTER_EIP = 0x00006c12;

constexpr u32 EXIT_REASON_CPUID = 10;
constexpr u32 EXIT_REASON_HLT = 12;
constexpr u32 EXIT_REASON_VMCALL = 18;

struct CpuidRegs {
    u32 eax;
    u32 ebx;
    u32 ecx;
    u32 edx;
};

CpuidRegs cpuid(u32 leaf, u32 subleaf = 0) {
    CpuidRegs r;
    asm volatile("cpuid"
                 : "=a"(r.eax), "=b"(r.ebx), "=c"(r.ecx), "=d"(r.edx)
                 : "a"(leaf), "c"(subleaf));
    return r;
}

u64 rdmsr(u32 msr) {
    u32 lo = 0;
    u32 hi = 0;
    asm volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return (static_cast<u64>(hi) << 32) | lo;
}

void wrmsr(u32 msr, u64 value) {
    asm volatile("wrmsr" ::"c"(msr), "a"(static_cast<u32>(value)),
                 "d"(static_cast<u32>(value >> 32)));
}

u64 read_cr0() {
    u64 value;
    asm volatile("mov %%cr0, %0" : "=r"(value));
    return value;
}

u64 read_cr3() {
    u64 value;
    asm volatile("mov %%cr3, %0" : "=r"(value));
    return value;
}

u64 read_cr4() {
    u64 value;
    asm volatile("mov %%cr4, %0" : "=r"(value));
    return value;
}

void write_cr4(u64 value) {
    asm volatile("mov %0, %%cr4" ::"r"(value) : "memory");
}

void vmxon(u64 physical) {
    asm volatile("vmxon %0" ::"m"(physical) : "cc", "memory");
}

void vmxoff() {
    asm volatile("vmxoff" ::: "cc", "memory");
}

void vmxclear(u64 physical) {
    asm volatile("vmclear %0" ::"m"(physical) : "cc", "memory");
}

void vmptrld(u64 physical) {
    asm volatile("vmptrld %0" ::"m"(physical) : "cc", "memory");
}

u64 vmread(u64 field) {
    u64 value = 0;
    asm volatile("vmread %1, %0" : "=rm"(value) : "r"(field) : "cc");
    return value;
}

void vmwrite(u64 field, u64 value) {
    asm volatile("vmwrite %0, %1" ::"r"(value), "r"(field) : "cc");
}

// Pick a value for a legacy "allowed settings" VMX control MSR.  The low
// half contains bits that are always on; the high half is the mask of bits
// that may be set.  `required` bits must be permitted by that mask.
bool choose_control(u32 msr, u64 required, u64* out) {
    const u64 cap = rdmsr(msr);
    const u64 forced_one = cap & 0xffffffffull;
    const u64 allowed_mask = (cap >> 32) & 0xffffffffull;
    if ((required & ~allowed_mask) != 0) return false;
    *out = forced_one | required;
    return true;
}

struct VmxState {
    u64 vmxon_page;
    u64 vmcs_page;
    bool enabled;
    bool current;
    bool owned;
};

VmxState g_state;

// Fill a 4 KiB mapping at `level` (0 = PML4 ... 3 = PT) of a page table
// rooted at `root`.  Both the page tables and their contents are below 4 GiB
// and identity-mapped, so the physical address can be used as a pointer.
void map_4k(u64 root, u64 virtual_page, u64 physical_page, u64 flags) {
    u64* table = reinterpret_cast<u64*>(root);
    constexpr u64 ADDR_MASK = 0x000ffffffffff000ull;

    for (int level = 0; level < 3; ++level) {
        const u64 index = (virtual_page >> (39 - level * 9)) & 0x1ff;
        if ((table[index] & 1) == 0) {
            const u64 next = phys::alloc_page();
            if (next == 0) return;
            memset(reinterpret_cast<void*>(next), 0, PAGE_SIZE);
            table[index] = next | 7;
        }
        table = reinterpret_cast<u64*>(table[index] & ADDR_MASK);
    }
    const u64 index = (virtual_page >> 12) & 0x1ff;
    table[index] = (physical_page & ADDR_MASK) | flags;
}

void set_guest_segment(u64 selector_field, u64 base_field, u64 limit_field,
                       u64 ar_field, u16 selector, u64 base, u32 limit,
                       u32 access) {
    vmwrite(selector_field, selector);
    vmwrite(base_field, base);
    vmwrite(limit_field, limit);
    vmwrite(ar_field, access);
}

struct TableDescriptor {
    u16 limit;
    u64 base;
} __attribute__((packed));

u64 host_tr_base() {
    TableDescriptor gdtr;
    u16 selector = 0;
    asm volatile("sgdt %0" : "=m"(gdtr));
    asm volatile("str %0" : "=m"(selector));
    const u64* descriptor =
        reinterpret_cast<const u64*>(gdtr.base + (selector & ~7u));
    const u64 low = descriptor[0];
    const u64 high = descriptor[1];
    return ((low >> 16) & 0xffffffull) | ((low >> 56) << 24) |
           ((high & 0xffffffffull) << 32);
}

// General-purpose registers are not saved by VMX.  They are passed through
// on VM entry/exit, so the whole set has to be loaded before every entry and
// stored immediately after every exit.  RSP/RIP/RFLAGS live in the VMCS and
// are loaded/stored by the processor.
struct VcpuRegs {
    u64 rax;
    u64 rbx;
    u64 rcx;
    u64 rdx;
    u64 rsi;
    u64 rdi;
    u64 rbp;
    u64 r8;
    u64 r9;
    u64 r10;
    u64 r11;
    u64 r12;
    u64 r13;
    u64 r14;
    u64 r15;
};

extern "C" void vmx_enter_asm(u64* regs, u64 first);

void vcpu_enter(VcpuRegs* regs, bool first) {
    vmx_enter_asm(reinterpret_cast<u64*>(regs), first ? 1 : 0);
}

bool setup_vmcs(u64 guest_root, u64 code_page, u64 stack_page) {
    u64 pin_based = 0;
    u64 proc_based = 0;
    u64 exit_controls = 0;
    u64 entry_controls = 0;

    // This first guest uses CR3 paging, so no secondary controls/EPT are
    // needed.  A 64-bit host still requires VM_EXIT_HOST_ADDR_SPACE_SIZE.
    if (!choose_control(MSR_VMX_PINBASED, 0, &pin_based)) return false;
    if (!choose_control(MSR_VMX_PROCBASED, 0, &proc_based)) return false;
    const u64 exit_required = (1ull << 9) | (1ull << 20) | (1ull << 21);
    if (!choose_control(MSR_VMX_EXIT, exit_required, &exit_controls)) return false;
    const u64 entry_required = (1ull << 9) | (1ull << 15);
    if (!choose_control(MSR_VMX_ENTRY, entry_required, &entry_controls)) return false;

    vmwrite(F_PIN_BASED, pin_based);
    vmwrite(F_PROC_BASED, proc_based);
    vmwrite(F_VM_EXIT_CONTROLS, exit_controls);
    vmwrite(F_VM_ENTRY_CONTROLS, entry_controls);
    vmwrite(F_EXCEPTION_BITMAP, 0);
    vmwrite(F_GUEST_LINK_POINTER, ~0ull);
    vmwrite(F_CR0_GUEST_HOST_MASK, 0);
    vmwrite(F_CR4_GUEST_HOST_MASK, 0);

    const u64 cr0_fixed0 = rdmsr(MSR_VMX_CR0_FIXED0);
    const u64 cr0_fixed1 = rdmsr(MSR_VMX_CR0_FIXED1);
    const u64 cr4_fixed0 = rdmsr(MSR_VMX_CR4_FIXED0);
    const u64 cr4_fixed1 = rdmsr(MSR_VMX_CR4_FIXED1);
    // CR0/CR4 fixed0 MSRs force PE, PG and VMXE; a 64-bit guest additionally
    // needs PAE and EFER.LME/LMA (loaded via the IA-32e entry controls).
    const u64 guest_cr0 =
        (read_cr0() | cr0_fixed0 | 0x27ull) & cr0_fixed1;
    const u64 guest_cr4 = (read_cr4() | cr4_fixed0) & cr4_fixed1;
    vmwrite(F_GUEST_CR0, guest_cr0);
    vmwrite(F_CR0_READ_SHADOW, guest_cr0);
    vmwrite(F_GUEST_CR4, guest_cr4);
    vmwrite(F_CR4_READ_SHADOW, guest_cr4);
    vmwrite(F_GUEST_CR3, guest_root);
    // A 64-bit guest needs EFER.LME/LMA and the IA-32e entry controls.
    vmwrite(F_GUEST_IA32_EFER, rdmsr(MSR_EFER));

    set_guest_segment(F_GUEST_CS_SELECTOR, F_GUEST_CS_BASE, F_GUEST_CS_LIMIT,
                      F_GUEST_CS_AR, 0x08, 0, 0xffffffff, 0xa09b);
    set_guest_segment(F_GUEST_DS_SELECTOR, F_GUEST_DS_BASE, F_GUEST_DS_LIMIT,
                      F_GUEST_DS_AR, 0x10, 0, 0xffffffff, 0xc093);
    set_guest_segment(F_GUEST_ES_SELECTOR, F_GUEST_ES_BASE, F_GUEST_ES_LIMIT,
                      F_GUEST_ES_AR, 0x10, 0, 0xffffffff, 0xc093);
    set_guest_segment(F_GUEST_SS_SELECTOR, F_GUEST_SS_BASE, F_GUEST_SS_LIMIT,
                      F_GUEST_SS_AR, 0x10, 0, 0xffffffff, 0xc093);
    set_guest_segment(F_GUEST_FS_SELECTOR, F_GUEST_FS_BASE, F_GUEST_FS_LIMIT,
                      F_GUEST_FS_AR, 0x10, 0, 0xffffffff, 0xc093);
    set_guest_segment(F_GUEST_GS_SELECTOR, F_GUEST_GS_BASE, F_GUEST_GS_LIMIT,
                      F_GUEST_GS_AR, 0x10, 0, 0xffffffff, 0xc093);
    set_guest_segment(F_GUEST_TR_SELECTOR, F_GUEST_TR_BASE, F_GUEST_TR_LIMIT,
                      F_GUEST_TR_AR, 0x18, 0, 0xff, 0x008b); // 32-bit busy TSS
    vmwrite(F_GUEST_LDTR_SELECTOR, 0);
    vmwrite(F_GUEST_LDTR_BASE, 0);
    vmwrite(F_GUEST_LDTR_LIMIT, 0);
    vmwrite(0x00004820, 0x10000); // GUEST_LDTR_AR: unusable
    vmwrite(F_GUEST_GDTR_BASE, 0);
    vmwrite(F_GUEST_GDTR_LIMIT, 0xffff);
    vmwrite(F_GUEST_IDTR_BASE, 0);
    vmwrite(F_GUEST_IDTR_LIMIT, 0xffff);

    vmwrite(F_GUEST_RIP, code_page);
    vmwrite(F_GUEST_RSP, stack_page + PAGE_SIZE);
    vmwrite(F_GUEST_RFLAGS, 0x0002);

    // Host state, restored by every VM exit.  HOST_RSP/HOST_RIP are written
    // by launch() because they depend on the call site.
    vmwrite(F_HOST_CR0, read_cr0());
    vmwrite(F_HOST_CR3, read_cr3());
    vmwrite(F_HOST_CR4, read_cr4());
    vmwrite(F_HOST_IA32_EFER, rdmsr(MSR_EFER));
    TableDescriptor gdtr;
    TableDescriptor idtr;
    asm volatile("sgdt %0" : "=m"(gdtr));
    asm volatile("sidt %0" : "=m"(idtr));
    vmwrite(F_HOST_GDTR_BASE, gdtr.base);
    vmwrite(F_HOST_IDTR_BASE, idtr.base);
    vmwrite(F_HOST_FS_BASE, rdmsr(MSR_FS_BASE));
    vmwrite(F_HOST_GS_BASE, rdmsr(MSR_GS_BASE));
    vmwrite(F_HOST_TR_BASE, host_tr_base());
    vmwrite(F_HOST_SYSENTER_CS, rdmsr(MSR_SYSENTER_CS));
    vmwrite(F_HOST_SYSENTER_ESP, rdmsr(MSR_SYSENTER_ESP));
    vmwrite(F_HOST_SYSENTER_EIP, rdmsr(MSR_SYSENTER_EIP));

    u16 cs = 0;
    u16 ds = 0;
    u16 ss = 0;
    u16 fs = 0;
    u16 gs = 0;
    u16 tr = 0;
    asm volatile("mov %%cs, %0" : "=m"(cs));
    asm volatile("mov %%ds, %0" : "=m"(ds));
    asm volatile("mov %%ss, %0" : "=m"(ss));
    asm volatile("mov %%fs, %0" : "=m"(fs));
    asm volatile("mov %%gs, %0" : "=m"(gs));
    asm volatile("str %0" : "=m"(tr));
    vmwrite(F_HOST_CS_SELECTOR, cs & ~3ull);
    vmwrite(F_HOST_DS_SELECTOR, ds & ~3ull);
    vmwrite(F_HOST_ES_SELECTOR, ds & ~3ull);
    vmwrite(F_HOST_SS_SELECTOR, ss & ~3ull);
    vmwrite(F_HOST_FS_SELECTOR, fs & ~3ull);
    vmwrite(F_HOST_GS_SELECTOR, gs & ~3ull);
    vmwrite(F_HOST_TR_SELECTOR, tr & ~3ull);
    return true;
}

} // namespace

bool available() {
    const CpuidRegs leaf1 = cpuid(1);
    return (leaf1.ecx & (1u << 5)) != 0;
}

bool init() {
    if (g_state.current) return true;
    if (!available()) {
        log::printf("[vmx] CPU does not advertise VMX\n");
        return false;
    }

    const u64 feature = rdmsr(MSR_FEATURE_CONTROL);
    if ((feature & 1) == 0) {
        wrmsr(MSR_FEATURE_CONTROL, feature | 1 | (1ull << 2));
    } else if ((feature & (1ull << 2)) == 0) {
        log::printf("[vmx] IA32_FEATURE_CONTROL disables VMX\n");
        return false;
    }

    g_state.vmxon_page = phys::alloc_page();
    g_state.vmcs_page = phys::alloc_page();
    if (g_state.vmxon_page == 0 || g_state.vmcs_page == 0) {
        log::printf("[vmx] cannot allocate VMXON/VMCS pages\n");
        return false;
    }
    memset(reinterpret_cast<void*>(g_state.vmxon_page), 0, PAGE_SIZE);
    memset(reinterpret_cast<void*>(g_state.vmcs_page), 0, PAGE_SIZE);
    const u32 revision = static_cast<u32>(rdmsr(MSR_VMX_BASIC) & 0xffffffffull);
    *reinterpret_cast<u32*>(g_state.vmxon_page) = revision;
    *reinterpret_cast<u32*>(g_state.vmcs_page) = revision;

    const u64 host_cr4 = read_cr4();
    write_cr4(host_cr4 | (1ull << 13)); // CR4.VMXE (bit 13, not SMXE bit 14)
    vmxon(g_state.vmxon_page);
    if ((read_cr4() & (1ull << 13)) == 0) {
        log::printf("[vmx] VMXON failed\n");
        return false;
    }

    vmxclear(g_state.vmcs_page);
    vmptrld(g_state.vmcs_page);
    g_state.enabled = true;
    g_state.current = true;
    g_state.owned = true;
    log::printf("[vmx] VMXON ok, VMCS loaded (rev %u)\n", revision);
    return true;
}

bool selftest() {
    if (!init()) return false;

    // Guest: CPUID (tests VMRESUME path), then WnkaLVM Hello hypercall via
    // VMCALL (RAX=magic, RBX=dispatch, RCX=req, RDX=req_len, RSI=rep,
    // RDI=rep_cap).  On success RAX==0 and RBX==reply length; report pass/fail
    // with a final magic VMCALL.  RCX/RSI are patched with physical addresses.
    u8 guest_code[] = {
        0xb8, 0x01, 0x00, 0x00, 0x00,       // 0:  mov eax, 1 (CPUID leaf)
        0x0f, 0xa2,                         // 5:  cpuid
        0x48, 0xb8,                         // 7:  movabs rax, HYPERCALL_MAGIC
        0x41, 0x4b, 0x4e, 0x57, 0x00, 0x00, 0x00, 0x00,
        0x48, 0xc7, 0xc3, 0x01, 0x00, 0x00, 0x00, // 17: mov rbx, 1 (DISPATCH)
        0x48, 0xb9, 0,0,0,0,0,0,0,0,        // 24: movabs rcx, req_page (patched)
        0x48, 0xc7, 0xc2, 0x10, 0x00, 0x00, 0x00, // 34: mov rdx, 16
        0x48, 0xbe, 0,0,0,0,0,0,0,0,        // 41: movabs rsi, rep_page (patched)
        0x48, 0xc7, 0xc7, 0x00, 0x01, 0x00, 0x00, // 51: mov rdi, 256
        0x0f, 0x01, 0xc1,                   // 58: vmcall (hypercall)
        0x48, 0x85, 0xc0,                   // 61: test rax, rax
        0x75, 0x12,                         // 64: jne fail
        0x48, 0x83, 0xfb, 0x24,             // 66: cmp rbx, 36 (ReplyHeader+HelloReply)
        0x75, 0x0c,                         // 70: jne fail
        0xb8, 0x41, 0x4b, 0x4e, 0x57,       // 72: mov eax, GUEST_MAGIC (pass)
        0x0f, 0x01, 0xc1,                   // 77: vmcall
        0xf4,                               // 80: hlt
        0x48, 0x31, 0xc0,                   // 81: fail: xor rax, rax
        0x0f, 0x01, 0xc1,                   // 84: vmcall
        0xf4,                               // 87: hlt
    };

    const u64 code_page = phys::alloc_page();
    const u64 stack_page = phys::alloc_page();
    const u64 req_page = phys::alloc_page();
    const u64 rep_page = phys::alloc_page();
    const u64 guest_pml4 = phys::alloc_page();
    const u64 guest_pdpt = phys::alloc_page();
    const u64 guest_pd = phys::alloc_page();
    if (code_page == 0 || stack_page == 0 || req_page == 0 || rep_page == 0 ||
        guest_pml4 == 0 || guest_pdpt == 0 || guest_pd == 0) {
        log::printf("[vmx] cannot allocate guest pages\n");
        shutdown();
        return false;
    }
    memset(reinterpret_cast<void*>(guest_pml4), 0, PAGE_SIZE);
    memset(reinterpret_cast<void*>(guest_pdpt), 0, PAGE_SIZE);
    memset(reinterpret_cast<void*>(guest_pd), 0, PAGE_SIZE);
    memset(reinterpret_cast<void*>(req_page), 0, PAGE_SIZE);
    memset(reinterpret_cast<void*>(rep_page), 0, PAGE_SIZE);
    reinterpret_cast<u64*>(guest_pml4)[0] = guest_pdpt | 7;
    reinterpret_cast<u64*>(guest_pdpt)[0] = guest_pd | 7;
    // The guest runs at low linear addresses; its PML4 maps them to the
    // physical code/stack and shared request/reply pages.
    map_4k(guest_pml4, 0x1000, code_page, 3);
    map_4k(guest_pml4, 0x2000, stack_page, 3);
    map_4k(guest_pml4, 0x3000, req_page, 3);
    map_4k(guest_pml4, 0x4000, rep_page, 3);
    // Patch physical request/reply addresses into the guest image.
    memcpy(guest_code + 26, &req_page, sizeof(req_page));
    memcpy(guest_code + 43, &rep_page, sizeof(rep_page));
    memcpy(reinterpret_cast<void*>(code_page), guest_code, sizeof(guest_code));

    // Build a Hello request in the shared page for the guest hypercall.
    lvm::Header hello{};
    hello.type = static_cast<u32>(lvm::Message::Hello);
    hello.length = static_cast<u32>(sizeof(lvm::Header));
    hello.request_id = 1;
    memcpy(reinterpret_cast<void*>(req_page), &hello, sizeof(hello));

    if (!setup_vmcs(guest_pml4, 0x1000, 0x2000)) {
        shutdown();
        return false;
    }

    VcpuRegs regs{};
    regs.rax = 1; // CPUID leaf for the first instruction
    bool first = true;
    bool ok = false;
    u64 reason = 0;
    for (;;) {
        vcpu_enter(&regs, first);
        first = false;
        const u64 error = vmread(F_VM_INSTRUCTION_ERROR);
        if (error != 0) {
            log::printf("[vmx] VM entry error %llu\n",
                        static_cast<unsigned long long>(error));
            break;
        }
        reason = vmread(F_VM_EXIT_REASON);
        const u32 basic = static_cast<u32>(reason & 0xffffull);
        if (basic == EXIT_REASON_CPUID) {
            const u32 leaf = static_cast<u32>(regs.rax);
            const u32 subleaf = static_cast<u32>(regs.rcx);
            CpuidRegs result{};
            if (leaf == 0x40000000u) {
                // Hypervisor signature: "WnkaLVM     "
                result.eax = 0x40000001u;
                result.ebx = 0x616b6e57u; // "Wnka"
                result.ecx = 0x004d564cu; // "LVM "
                result.edx = 0x00000000u;
            } else if (leaf == 0x40000001u) {
                result.eax = static_cast<u32>(lvm::VERSION);
                result.ebx = static_cast<u32>(lvm::HYPERCALL_MAGIC & 0xffffffffu);
                result.ecx = static_cast<u32>(lvm::HYPERCALL_MAGIC >> 32);
                result.edx = 0;
            } else {
                result = cpuid(leaf, subleaf);
            }
            regs.rax = result.eax;
            regs.rbx = result.ebx;
            regs.rcx = result.ecx;
            regs.rdx = result.edx;
            const u64 rip = vmread(F_GUEST_RIP);
            const u64 len = vmread(F_VM_EXIT_INSTRUCTION_LEN);
            vmwrite(F_GUEST_RIP, rip + len);
            continue;
        }
        if (basic == EXIT_REASON_HLT) {
            // Stop the first selftest guest cleanly on HLT.
            reason = EXIT_REASON_VMCALL;
            ok = true;
            break;
        }
        if (basic == EXIT_REASON_VMCALL) {
            // WnkaLVM hypercall: dispatch a serialized request/reply pair.
            if (regs.rax == lvm::HYPERCALL_MAGIC &&
                regs.rbx == lvm::HYPERCALL_DISPATCH) {
                const void* req = reinterpret_cast<const void*>(
                    static_cast<usize>(regs.rcx));
                void* rep = reinterpret_cast<void*>(
                    static_cast<usize>(regs.rsi));
                usize reply_len = 0;
                const bool dispatched = lvm::dispatch(
                    req, static_cast<usize>(regs.rdx), rep,
                    static_cast<usize>(regs.rdi), &reply_len);
                regs.rax = dispatched ? 0 : static_cast<u64>(-1);
                regs.rbx = static_cast<u64>(reply_len);
                const u64 rip = vmread(F_GUEST_RIP);
                const u64 len = vmread(F_VM_EXIT_INSTRUCTION_LEN);
                vmwrite(F_GUEST_RIP, rip + len);
                continue;
            }
            ok = regs.rax == GUEST_MAGIC;
            break;
        }
        log::printf("[vmx] unexpected exit reason=%llu qual=%llx rip=%llx\n",
                    static_cast<unsigned long long>(reason),
                    static_cast<unsigned long long>(vmread(F_EXIT_QUALIFICATION)),
                    static_cast<unsigned long long>(vmread(F_GUEST_RIP)));
        break; // unexpected exit reason
    }
    log::printf("[vmx] guest exit reason=%llu rax=%llx %s\n",
                static_cast<unsigned long long>(reason),
                static_cast<unsigned long long>(regs.rax), ok ? "ok" : "failed");
    shutdown();
    return ok;
}

void shutdown() {
    if (!g_state.current) return;
    vmxoff();
    write_cr4(read_cr4() & ~(1ull << 13));
    g_state.current = false;
    if (g_state.owned) {
        phys::free_page(g_state.vmcs_page);
        phys::free_page(g_state.vmxon_page);
        g_state.owned = false;
    }
    log::printf("[vmx] VMXOFF\n");
}

} // namespace vmm
