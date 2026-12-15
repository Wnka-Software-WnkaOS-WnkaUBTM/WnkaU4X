/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#pragma once

#include "boot/bootinfo.h"

namespace phys {

void init(const wnk::BootInfo& bi);

u64 alloc_page();
u64 alloc_pages(usize count);
void free_page(u64 address);
usize free_pages(u64 address, usize count); // returns pages released

usize total_pages();
usize free_pages();
usize used_pages();

const char* type_name(u32 type);

} // namespace phys

namespace heap {

void init();
void* kmalloc(usize size);
void* kzalloc(usize size);
void kfree(void* pointer);

struct Stats {
    usize total;
    usize used;
    usize free;
};

Stats stats();

} // namespace heap
