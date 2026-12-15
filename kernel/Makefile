# Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software
# Freestanding x86_64 kernel for the WnkaUBTM bootloader.
#
# The default compiler is the host g++ in -ffreestanding mode.  Override it
# with a cross compiler if you have one:
#   make CXX=x86_64-elf-g++

CXX      ?= g++
BUILD    ?= build
TARGET   := $(BUILD)/kernel.elf

CXXFLAGS := -std=c++20 -O2 -g \
            -ffreestanding -fno-exceptions -fno-rtti \
            -fno-pic -fno-pie -fno-plt \
            -fno-stack-protector -fno-omit-frame-pointer \
            -fno-asynchronous-unwind-tables -fno-unwind-tables \
            -fno-threadsafe-statics -fno-use-cxa-atexit \
            -mno-red-zone -mno-sse -mno-sse2 -mno-mmx -mno-80387 \
            -mno-avx -mno-avx2 -m64 -mcmodel=large \
            -Wall -Wextra -Werror \
            -MMD -MP \
            -Iinclude

LDFLAGS  := -nostdlib -static -no-pie -T linker.ld \
            -Wl,--build-id=none -Wl,-z,max-page-size=4096 \
            -Wl,--no-rosegment

SRC_CPP  := $(shell find src -name '*.cpp' | sort)
SRC_ASM  := $(shell find src -name '*.S' | sort)

OBJ      := $(patsubst src/%.cpp,$(BUILD)/obj/%.o,$(SRC_CPP)) \
            $(patsubst src/%.S,$(BUILD)/obj/%.o,$(SRC_ASM))
DEP      := $(OBJ:.o=.d)

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJ) linker.ld
	@mkdir -p $(dir $@)
	$(CXX) $(LDFLAGS) -o $@ $(OBJ)
	@echo "  LD      $@"

$(BUILD)/obj/%.o: src/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD)/obj/%.o: src/%.S
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

clean:
	rm -rf $(BUILD)

-include $(DEP)
