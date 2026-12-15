/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "mm/mm.h"
#include "core/panic.h"
#include "core/spinlock.h"
#include "core/string.h"

namespace {

constexpr usize HEAP_SIZE = 32 * 1024 * 1024;
constexpr u32 BLOCK_MAGIC = 0x574E4B48; // "WNKH"
constexpr usize ALIGNMENT = 16;

struct alignas(ALIGNMENT) Block {
    usize size;
    Block* next;
    u32 magic;
    u32 free;
};

static_assert(sizeof(Block) % ALIGNMENT == 0);

alignas(ALIGNMENT) u8 g_heap[HEAP_SIZE];
Block* g_first = nullptr;
// Every CPU allocates kernel stacks, process records and command copies while
// starting background programs, so the free list must be serialized.
SpinLock g_heap_lock;

usize align_up(usize value) {
    return (value + (ALIGNMENT - 1)) & ~(ALIGNMENT - 1);
}

} // namespace

namespace heap {

void init() {
    g_first = reinterpret_cast<Block*>(g_heap);
    g_first->size = HEAP_SIZE - sizeof(Block);
    g_first->next = nullptr;
    g_first->magic = BLOCK_MAGIC;
    g_first->free = 1;
}

void* kmalloc(usize size) {
    if (size == 0) return nullptr;
    size = align_up(size);

    spinlock_lock(&g_heap_lock);
    for (Block* block = g_first; block != nullptr; block = block->next) {
        if (block->magic != BLOCK_MAGIC) panic("heap corruption detected");
        if (!block->free || block->size < size) continue;

        if (block->size >= size + sizeof(Block) + ALIGNMENT) {
            auto* next = reinterpret_cast<Block*>(reinterpret_cast<u8*>(block + 1) + size);
            next->size = block->size - size - sizeof(Block);
            next->next = block->next;
            next->magic = BLOCK_MAGIC;
            next->free = 1;
            block->next = next;
            block->size = size;
        }

        block->free = 0;
        spinlock_unlock(&g_heap_lock);
        return block + 1;
    }
    spinlock_unlock(&g_heap_lock);
    return nullptr;
}

void* kzalloc(usize size) {
    void* memory = kmalloc(size);
    if (memory != nullptr) memset(memory, 0, size);
    return memory;
}

void kfree(void* pointer) {
    if (pointer == nullptr) return;

    spinlock_lock(&g_heap_lock);
    auto* block = reinterpret_cast<Block*>(pointer) - 1;
    if (block->magic != BLOCK_MAGIC) panic("kfree: invalid block");
    if (block->free) panic("kfree: double free");

    block->free = 1;

    // Coalesce adjacent free blocks.
    Block* current = g_first;
    while (current != nullptr && current->next != nullptr) {
        if (current->free && current->next->free) {
            current->size += sizeof(Block) + current->next->size;
            current->next = current->next->next;
        } else {
            current = current->next;
        }
    }
    spinlock_unlock(&g_heap_lock);
}

Stats stats() {
    Stats result{HEAP_SIZE, 0, 0};
    spinlock_lock(&g_heap_lock);
    for (Block* block = g_first; block != nullptr; block = block->next) {
        if (block->free) result.free += block->size;
        else result.used += block->size;
    }
    spinlock_unlock(&g_heap_lock);
    return result;
}

} // namespace heap
