/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
/* Userspace smoke test for /dev/wnkalvm inside a Linux 6.x guest. */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "wnkalvm_proto.h"

static int send_request(int fd, uint32_t type, uint64_t request_id,
                        const void* body, size_t body_len, uint8_t* reply,
                        size_t* reply_len) {
    uint8_t request[WNKALVM_MAX_MESSAGE];
    struct wnkalvm_header header;
    struct wnkalvm_reply_header response;
    size_t total;

    if (body_len > sizeof(request) - sizeof(header)) return -1;
    header.type = type;
    header.length = (uint32_t)(sizeof(header) + body_len);
    header.request_id = request_id;
    memcpy(request, &header, sizeof(header));
    if (body_len != 0) memcpy(request + sizeof(header), body, body_len);
    total = sizeof(header) + body_len;

    if (write(fd, request, total) != (ssize_t)total) return -1;
    *reply_len = (size_t)read(fd, reply, WNKALVM_MAX_MESSAGE);
    if (*reply_len < sizeof(response)) return -1;
    memcpy(&response, reply, sizeof(response));
    if (response.type != type || response.request_id != request_id ||
        response.status != 0 || response.length != *reply_len) {
        return -1;
    }
    return 0;
}

static int expect_payload(const uint8_t* reply, size_t reply_len,
                          const void* expected, size_t expected_len) {
    if (reply_len != sizeof(struct wnkalvm_reply_header) + expected_len) {
        return -1;
    }
    return memcmp(reply + sizeof(struct wnkalvm_reply_header), expected,
                  expected_len) == 0 ? 0 : -1;
}

int main(void) {
    int fd;
    uint8_t reply[WNKALVM_MAX_MESSAGE];
    size_t reply_len;
    uint64_t id = 1;

    fd = open("/dev/wnkalvm", O_RDWR);
    if (fd < 0) {
        perror("open /dev/wnkalvm");
        return 1;
    }

    if (send_request(fd, WNKALVM_HELLO, id++, NULL, 0, reply, &reply_len) != 0) {
        puts("WNKALVM-GUEST-TEST FAIL hello");
        return 1;
    }
    {
        struct wnkalvm_hello_reply expected;
        expected.version = WNKALVM_VERSION;
        expected.max_message = WNKALVM_MAX_MESSAGE;
        expected.vendor = WNKALVM_VENDOR_ID;
        expected.device = WNKALVM_DEVICE_ID;
        if (expect_payload(reply, reply_len, &expected, sizeof(expected)) != 0) {
            puts("WNKALVM-GUEST-TEST FAIL hello payload");
            return 1;
        }
    }

    if (send_request(fd, WNKALVM_DEVICE_PROBE, id++, NULL, 0, reply,
                     &reply_len) != 0) {
        puts("WNKALVM-GUEST-TEST FAIL probe");
        return 1;
    }
    {
        struct wnkalvm_device_probe_reply expected;
        expected.vendor = WNKALVM_VENDOR_ID;
        expected.device = WNKALVM_DEVICE_ID;
        expected.bar_size = WNKALVM_BAR_SIZE;
        if (expect_payload(reply, reply_len, &expected, sizeof(expected)) != 0) {
            puts("WNKALVM-GUEST-TEST FAIL probe payload");
            return 1;
        }
    }

    {
        struct wnkalvm_mmio_request request;
        struct wnkalvm_mmio_reply result;
        memset(&request, 0, sizeof(request));
        request.offset = WNKALVM_REG_CTRL;
        request.size = 4;
        request.value = WNKALVM_CTRL_START;
        if (send_request(fd, WNKALVM_MMIO_WRITE, id++, &request,
                         sizeof(request), reply, &reply_len) != 0 ||
            reply_len != sizeof(struct wnkalvm_reply_header) + sizeof(result)) {
            puts("WNKALVM-GUEST-TEST FAIL mmio write");
            return 1;
        }
        memcpy(&result, reply + sizeof(struct wnkalvm_reply_header),
               sizeof(result));
        if (result.value != WNKALVM_CTRL_START ||
            (result.state & WNKALVM_STATUS_FRAME) == 0) {
            puts("WNKALVM-GUEST-TEST FAIL mmio state");
            return 1;
        }
    }

    {
        struct wnkalvm_dma_request request;
        struct wnkalvm_dma_reply result;
        memset(&request, 0, sizeof(request));
        request.pages = 1;
        if (send_request(fd, WNKALVM_DMA_ALLOC, id++, &request, sizeof(request),
                         reply, &reply_len) != 0 ||
            reply_len != sizeof(struct wnkalvm_reply_header) + sizeof(result)) {
            puts("WNKALVM-GUEST-TEST FAIL dma alloc");
            return 1;
        }
        memcpy(&result, reply + sizeof(struct wnkalvm_reply_header),
               sizeof(result));
        if (result.handle == 0 || result.host_paddr == 0) {
            puts("WNKALVM-GUEST-TEST FAIL dma payload");
            return 1;
        }
    }

    {
        struct wnkalvm_vector_request request;
        memset(&request, 0, sizeof(request));
        request.vector = 32;
        if (send_request(fd, WNKALVM_IRQ_ENABLE, id++, &request,
                         sizeof(request), reply, &reply_len) != 0 ||
            send_request(fd, WNKALVM_FRAME_READY, id++, NULL, 0, reply,
                         &reply_len) != 0) {
            puts("WNKALVM-GUEST-TEST FAIL irq/frame");
            return 1;
        }
    }

    {
        struct wnkalvm_mmio_request request;
        struct wnkalvm_mmio_reply result;
        memset(&request, 0, sizeof(request));
        request.offset = WNKALVM_REG_STATUS;
        request.size = 4;
        if (send_request(fd, WNKALVM_MMIO_READ, id++, &request,
                         sizeof(request), reply, &reply_len) != 0 ||
            reply_len != sizeof(struct wnkalvm_reply_header) + sizeof(result)) {
            puts("WNKALVM-GUEST-TEST FAIL mmio read");
            return 1;
        }
        memcpy(&result, reply + sizeof(struct wnkalvm_reply_header),
               sizeof(result));
        if ((result.state & (WNKALVM_STATUS_IRQ | WNKALVM_STATUS_FRAME)) !=
            (WNKALVM_STATUS_IRQ | WNKALVM_STATUS_FRAME)) {
            puts("WNKALVM-GUEST-TEST FAIL irq state");
            return 1;
        }
    }

    if (send_request(fd, WNKALVM_SHUTDOWN, id++, NULL, 0, reply, &reply_len) != 0) {
        puts("WNKALVM-GUEST-TEST FAIL shutdown");
        return 1;
    }

    close(fd);
    puts("WNKALVM-GUEST-TEST PASS");
    return 0;
}
