/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#ifndef WNKALVM_PROTO_H
#define WNKALVM_PROTO_H

#ifdef __KERNEL__
#include <linux/types.h>
typedef u32 uint32_t;
typedef int32_t int32_t;
typedef u64 uint64_t;
#else
#include <stdint.h>
#endif

/* Keep these definitions byte-identical to kernel/include/lvm/wnkalvm.h. */
#define WNKALVM_VENDOR_ID 0x574e
#define WNKALVM_DEVICE_ID 0x4b41
#define WNKALVM_VERSION 1
#define WNKALVM_MAX_MESSAGE 256

#define WNKALVM_HYPERCALL_MAGIC 0x574e4b41ull
#define WNKALVM_HYPERCALL_DISPATCH 1ull

enum wnkalvm_message {
    WNKALVM_HELLO = 1,
    WNKALVM_DEVICE_PROBE,
    WNKALVM_MMIO_READ,
    WNKALVM_MMIO_WRITE,
    WNKALVM_DMA_ALLOC,
    WNKALVM_DMA_MAP,
    WNKALVM_IRQ_ENABLE,
    WNKALVM_IRQ_ACK,
    WNKALVM_FRAME_READY,
    WNKALVM_SHUTDOWN,
};

struct wnkalvm_header {
    uint32_t type;
    uint32_t length;
    uint64_t request_id;
};

struct wnkalvm_reply_header {
    uint32_t type;
    uint32_t length;
    uint64_t request_id;
    int32_t status;
};

struct wnkalvm_hello_reply {
    uint32_t version;
    uint32_t max_message;
    uint16_t vendor;
    uint16_t device;
};

struct wnkalvm_device_probe_reply {
    uint16_t vendor;
    uint16_t device;
    uint32_t bar_size;
};

struct wnkalvm_mmio_request {
    uint64_t offset;
    uint32_t size;
    uint64_t value;
};

struct wnkalvm_mmio_reply {
    uint64_t value;
    uint32_t state;
};

struct wnkalvm_dma_request {
    uint64_t pages;
    uint64_t guest_pfn;
};

struct wnkalvm_dma_reply {
    uint64_t handle;
    uint64_t host_paddr;
};

struct wnkalvm_vector_request {
    uint32_t vector;
};

#define WNKALVM_REG_CTRL 0u
#define WNKALVM_REG_STATUS 4u
#define WNKALVM_REG_DATA 8u
#define WNKALVM_REG_IRQ_ACK 12u
#define WNKALVM_BAR_SIZE 16u

#define WNKALVM_STATUS_IRQ (1u << 0)
#define WNKALVM_STATUS_FRAME (1u << 1)
#define WNKALVM_CTRL_START (1u << 0)

_Static_assert(sizeof(struct wnkalvm_header) == 16,
               "WnkaLVM request header must match WKernel");
_Static_assert(sizeof(struct wnkalvm_reply_header) == 24,
               "WnkaLVM reply header must match WKernel");
_Static_assert(sizeof(struct wnkalvm_mmio_request) == 24,
               "WnkaLVM MMIO request must match WKernel");
_Static_assert(sizeof(struct wnkalvm_mmio_reply) == 16,
               "WnkaLVM MMIO reply must match WKernel");

#endif /* WNKALVM_PROTO_H */
