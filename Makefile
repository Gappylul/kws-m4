BUILD_DIR      ?= build
BUILD_TYPE     ?= Debug
TOOLCHAIN_FILE := cmake/arm-none-eabi.cmake
ELF            := $(BUILD_DIR)/firmware.elf

OPENOCD        := openocd
OPENOCD_FLAGS  := -f interface/stlink.cfg -f target/stm32f4x.cfg \
                  -c "reset_config srst_only srst_nogate connect_assert_srst"

CMSIS_HEADER := third_party/CMSIS_6/CMSIS/Core/Include/core_cm4.h

.PHONY: all deps build flash debug-server size clean

all: build

deps:
	@if [ ! -f "$(CMSIS_HEADER)" ]; then \
		git submodule update --init --recursive; \
	fi

build: deps
	cmake -B $(BUILD_DIR) -DCMAKE_TOOLCHAIN_FILE=$(TOOLCHAIN_FILE) -DCMAKE_BUILD_TYPE=$(BUILD_TYPE)
	cmake --build $(BUILD_DIR)

flash: build
	$(OPENOCD) $(OPENOCD_FLAGS) -c "program $(ELF) verify reset exit"

debug-server: build
	$(OPENOCD) $(OPENOCD_FLAGS)

size: build
	arm-none-eabi-size -A $(ELF)

clean:
	rm -rf $(BUILD_DIR)