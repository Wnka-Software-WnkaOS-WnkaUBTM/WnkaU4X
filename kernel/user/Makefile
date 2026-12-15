# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# User program build for the Wnka kernel.

CXX      ?= g++
BUILD    ?= build

CXXFLAGS := -std=c++20 -O2 -g \
             -ffreestanding -fno-exceptions -fno-rtti \
             -fno-pic -fno-pie -fno-plt \
             -fno-stack-protector -fno-omit-frame-pointer \
             -fno-asynchronous-unwind-tables -fno-unwind-tables \
             -fno-threadsafe-statics -fno-use-cxa-atexit \
             -mno-red-zone -mno-sse -mno-sse2 -mno-mmx -mno-80387 \
             -mno-avx -mno-avx2 -m64 \
             -mcmodel=large \
             -Wall -Wextra -Werror \
             -MMD -MP \
             -Iinclude -I../include \
             -fno-common

LDFLAGS  := -nostdlib -static -no-pie -T linker.ld \
             -Wl,--build-id=none -Wl,-z,max-page-size=4096 \
             -Wl,--no-rosegment

SRC      := $(wildcard src/*.cpp)
TARGETS  := $(patsubst src/%.cpp,$(BUILD)/%,$(SRC))

OBJ      := $(patsubst src/%.cpp,$(BUILD)/obj/%.o,$(SRC))
DEP      := $(OBJ:.o=.d)

.PHONY: all clean
.SECONDARY: $(OBJ)

all: $(TARGETS)

$(BUILD)/%: $(BUILD)/obj/%.o linker.ld
	@mkdir -p $(dir $@)
	$(CXX) $(LDFLAGS) -o $@ $<
	@echo "  LD      $@"

$(BUILD)/obj/%.o: src/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

clean:
	rm -rf $(BUILD)

-include $(DEP)
