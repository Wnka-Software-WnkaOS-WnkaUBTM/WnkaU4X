/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* Guest-side WnkaLVM protocol endpoint for Linux 6.x.
 *
 * This is the guest half of the synthetic-device test loop: the guest writes
 * a serialized WnkaLVM request to /dev/wnkalvm, the module validates it and
 * answers with the same synthetic device the WKernel backend implements.  A
 * future VT-x gateway will replace the local backend with a hypercall, but
 * the wire format and request validation are already shared with WKernel. */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/string.h>
#include <linux/pci.h>

#include "wnkalvm_proto.h"

MODULE_LICENSE("MIT");
MODULE_AUTHOR("Wnka-Software");
MODULE_DESCRIPTION("WnkaLVM guest protocol endpoint");

#define WNKALVM_HYPERCALL_MAGIC 0x574e4b41ull
#define WNKALVM_HYPERCALL_DISPATCH 1ull

struct wnkalvm_guest_state {
    struct mutex lock;
    uint32_t reg[4];
    bool irq_enabled;
    uint64_t next_handle;
    bool ready;
    bool hypercall;
    uint8_t reply[WNKALVM_MAX_MESSAGE];
    size_t reply_len;
};

static struct wnkalvm_guest_state guest_state;

static int reply_begin(struct wnkalvm_guest_state* state, uint32_t type,
                       uint64_t request_id, int status, const void* payload,
                       size_t payload_len) {
    struct wnkalvm_reply_header header;
    size_t total;

    if (payload_len > WNKALVM_MAX_MESSAGE - sizeof(header)) return -EINVAL;
    total = sizeof(header) + payload_len;
    header.type = type;
    header.length = (uint32_t)total;
    header.request_id = request_id;
    header.status = status;
    memcpy(state->reply, &header, sizeof(header));
    if (payload_len != 0) memcpy(state->reply + sizeof(header), payload, payload_len);
    state->reply_len = total;
    return 0;
}

static int reply_error(struct wnkalvm_guest_state* state, uint32_t type,
                       uint64_t request_id) {
    return reply_begin(state, type, request_id, -1, NULL, 0);
}

static int dispatch_request(struct wnkalvm_guest_state* state,
                            const uint8_t* buffer, size_t length) {
    struct wnkalvm_header header;
    const uint8_t* body;
    size_t body_len;

    if (!state->ready || length < sizeof(header) ||
        length > WNKALVM_MAX_MESSAGE) {
        return -EINVAL;
    }
    memcpy(&header, buffer, sizeof(header));
    if (header.length != length) return -EINVAL;
    body = buffer + sizeof(header);
    body_len = length - sizeof(header);

    switch (header.type) {
    case WNKALVM_HELLO: {
        struct wnkalvm_hello_reply reply;
        reply.version = WNKALVM_VERSION;
        reply.max_message = WNKALVM_MAX_MESSAGE;
        reply.vendor = WNKALVM_VENDOR_ID;
        reply.device = WNKALVM_DEVICE_ID;
        return reply_begin(state, header.type, header.request_id, 0, &reply,
                           sizeof(reply));
    }
    case WNKALVM_DEVICE_PROBE: {
        struct wnkalvm_device_probe_reply reply;
        reply.vendor = WNKALVM_VENDOR_ID;
        reply.device = WNKALVM_DEVICE_ID;
        reply.bar_size = WNKALVM_BAR_SIZE;
        return reply_begin(state, header.type, header.request_id, 0, &reply,
                           sizeof(reply));
    }
    case WNKALVM_MMIO_READ:
    case WNKALVM_MMIO_WRITE: {
        struct wnkalvm_mmio_request request;
        struct wnkalvm_mmio_reply reply;
        uint32_t index;

        if (body_len < sizeof(request)) return reply_error(state, header.type,
                                                           header.request_id);
        memcpy(&request, body, sizeof(request));
        if (request.offset >= WNKALVM_BAR_SIZE || request.size == 0 ||
            request.size > 8 || (request.offset % 4) != 0) {
            return reply_error(state, header.type, header.request_id);
        }
        index = (uint32_t)(request.offset / 4);
        if (header.type == WNKALVM_MMIO_WRITE) {
            state->reg[index] = (uint32_t)request.value;
            if (index == WNKALVM_REG_CTRL / 4 &&
                (request.value & WNKALVM_CTRL_START) != 0) {
                state->reg[WNKALVM_REG_DATA / 4] = 0xa5a5u;
                state->reg[WNKALVM_REG_STATUS / 4] |= WNKALVM_STATUS_FRAME;
                if (state->irq_enabled) {
                    state->reg[WNKALVM_REG_STATUS / 4] |= WNKALVM_STATUS_IRQ;
                }
            } else if (index == WNKALVM_REG_IRQ_ACK / 4) {
                state->reg[WNKALVM_REG_STATUS / 4] &= ~WNKALVM_STATUS_IRQ;
            }
        }
        reply.value = state->reg[index];
        reply.state = state->reg[WNKALVM_REG_STATUS / 4];
        return reply_begin(state, header.type, header.request_id, 0, &reply,
                           sizeof(reply));
    }
    case WNKALVM_DMA_ALLOC:
    case WNKALVM_DMA_MAP: {
        struct wnkalvm_dma_request request;
        struct wnkalvm_dma_reply reply;

        if (body_len < sizeof(request)) {
            return reply_error(state, header.type, header.request_id);
        }
        memcpy(&request, body, sizeof(request));
        if (request.pages == 0) return reply_error(state, header.type,
                                                   header.request_id);
        reply.handle = state->next_handle++;
        reply.host_paddr = reply.handle * 4096u;
        return reply_begin(state, header.type, header.request_id, 0, &reply,
                           sizeof(reply));
    }
    case WNKALVM_IRQ_ENABLE: {
        struct wnkalvm_vector_request request;
        if (body_len < sizeof(request)) return reply_error(state, header.type,
                                                           header.request_id);
        memcpy(&request, body, sizeof(request));
        state->irq_enabled = request.vector != 0;
        return reply_begin(state, header.type, header.request_id, 0, NULL, 0);
    }
    case WNKALVM_IRQ_ACK:
        state->reg[WNKALVM_REG_STATUS / 4] &= ~WNKALVM_STATUS_IRQ;
        return reply_begin(state, header.type, header.request_id, 0, NULL, 0);
    case WNKALVM_FRAME_READY:
        state->reg[WNKALVM_REG_STATUS / 4] |= WNKALVM_STATUS_FRAME;
        if (state->irq_enabled) {
            state->reg[WNKALVM_REG_STATUS / 4] |= WNKALVM_STATUS_IRQ;
        }
        return reply_begin(state, header.type, header.request_id, 0, NULL, 0);
    case WNKALVM_SHUTDOWN:
        state->ready = false;
        return reply_begin(state, header.type, header.request_id, 0, NULL, 0);
    default:
        return reply_error(state, header.type, header.request_id);
    }
}

static bool wnkalvm_detect_hypercall(void) {
    uint32_t eax, ebx, ecx, edx;
    eax = 0x40000000u;
    ecx = 0;
    asm volatile("cpuid"
                 : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                 : "a"(eax), "c"(ecx));
    return eax >= 0x40000001u && ebx == 0x616b6e57u && ecx == 0x004d564cu;
}

static int wnkalvm_hypercall(const uint8_t* request, size_t request_len,
                             uint8_t* reply, size_t reply_cap,
                             size_t* reply_len) {
    register unsigned long rax asm("rax") = WNKALVM_HYPERCALL_MAGIC;
    register unsigned long rbx asm("rbx") = WNKALVM_HYPERCALL_DISPATCH;
    register unsigned long rcx asm("rcx") = (unsigned long)request;
    register unsigned long rdx asm("rdx") = request_len;
    register unsigned long rsi asm("rsi") = (unsigned long)reply;
    register unsigned long rdi asm("rdi") = reply_cap;
    asm volatile("vmcall"
                 : "+a"(rax), "+b"(rbx)
                 : "c"(rcx), "d"(rdx), "S"(rsi), "D"(rdi)
                 : "memory");
    if ((long)rax < 0) return -EIO;
    *reply_len = (size_t)rbx;
    return 0;
}

static ssize_t wnkalvm_read(struct file* file, char __user* buffer,
                            size_t count, loff_t* pos) {
    struct wnkalvm_guest_state* state = &guest_state;
    ssize_t result;

    (void)file;
    mutex_lock(&state->lock);
    if (count < state->reply_len) {
        result = -EINVAL;
    } else if (copy_to_user(buffer, state->reply, state->reply_len) != 0) {
        result = -EFAULT;
    } else {
        result = (ssize_t)state->reply_len;
        state->reply_len = 0;
    }
    /* Each write starts a new message, so the reply is not a seekable file. */
    *pos = 0;
    mutex_unlock(&state->lock);
    return result;
}

static ssize_t wnkalvm_write(struct file* file, const char __user* buffer,
                             size_t count, loff_t* pos) {
    struct wnkalvm_guest_state* state = &guest_state;
    uint8_t request[WNKALVM_MAX_MESSAGE];
    int result;

    (void)file;
    if (count > sizeof(request)) return -EINVAL;
    if (copy_from_user(request, buffer, count) != 0) return -EFAULT;
    mutex_lock(&state->lock);
    state->reply_len = 0;
    if (state->hypercall) {
        result = wnkalvm_hypercall(request, count, state->reply,
                                   sizeof(state->reply), &state->reply_len);
    } else {
        result = dispatch_request(state, request, count);
    }
    mutex_unlock(&state->lock);
    *pos = 0;
    return result == 0 ? (ssize_t)count : result;
}

static const struct file_operations wnkalvm_fops = {
    .owner = THIS_MODULE,
    .read = wnkalvm_read,
    .write = wnkalvm_write,
};

static struct miscdevice wnkalvm_device = {
    .minor = MISC_DYNAMIC_MINOR,
    .name = "wnkalvm",
    .fops = &wnkalvm_fops,
    .mode = 0666,
};

static const struct pci_device_id wnkalvm_pci_ids[] = {
    { PCI_DEVICE(WNKALVM_VENDOR_ID, WNKALVM_DEVICE_ID) },
    { 0, },
};
MODULE_DEVICE_TABLE(pci, wnkalvm_pci_ids);

static int wnkalvm_pci_probe(struct pci_dev* pdev,
                             const struct pci_device_id* id) {
    void __iomem* bar;

    (void)id;
    bar = pcim_iomap(pdev, 0, WNKALVM_BAR_SIZE);
    if (bar == NULL) return -ENODEV;
    pci_set_drvdata(pdev, bar);
    pr_info("[wnkalvm] guest PCI device %04x:%04x mapped\n",
            WNKALVM_VENDOR_ID, WNKALVM_DEVICE_ID);
    return 0;
}

static void wnkalvm_pci_remove(struct pci_dev* pdev) {
    pci_set_drvdata(pdev, NULL);
}

static struct pci_driver wnkalvm_pci_driver = {
    .name = "wnkalvm_guest",
    .id_table = wnkalvm_pci_ids,
    .probe = wnkalvm_pci_probe,
    .remove = wnkalvm_pci_remove,
};

static int __init wnkalvm_guest_init(void) {
    int result;

    memset(&guest_state, 0, sizeof(guest_state));
    mutex_init(&guest_state.lock);
    guest_state.next_handle = 1;
    guest_state.ready = true;
    guest_state.hypercall = wnkalvm_detect_hypercall();
    if (guest_state.hypercall)
        pr_info("[wnkalvm] hypercall transport detected\n");
    else
        pr_info("[wnkalvm] local loopback transport\n");

    result = misc_register(&wnkalvm_device);
    if (result != 0) return result;
    result = pci_register_driver(&wnkalvm_pci_driver);
    if (result != 0) {
        misc_deregister(&wnkalvm_device);
        return result;
    }
    pr_info("[wnkalvm] guest protocol endpoint ready (/dev/wnkalvm)\n");
    return 0;
}

static void __exit wnkalvm_guest_exit(void) {
    pci_unregister_driver(&wnkalvm_pci_driver);
    misc_deregister(&wnkalvm_device);
}

module_init(wnkalvm_guest_init);
module_exit(wnkalvm_guest_exit);
