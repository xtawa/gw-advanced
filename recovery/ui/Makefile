# GW-Advanced SM-L705F Recovery UI Makefile (v1.0-rc1)
#
# Targets:
#   target  - 32-bit ARM EABI5 static binary for SM-L705F recovery (/system/bin/gw_ui)
#   host    - Native x86_64 simulator binary for offline UI tests & PNG rendering
#   all     - Build both target and host binaries

ARM_CC    ?= arm-linux-gnueabihf-gcc
ARM_STRIP ?= arm-linux-gnueabihf-strip
HOST_CC   ?= gcc

GW_VERSION ?= v1.0-rc1
CFLAGS_COMMON := -O2 -Wall -Wextra -std=gnu11 -D_FILE_OFFSET_BITS=64 -DGW_VERSION=\"$(GW_VERSION)\"
ARM_CFLAGS    := $(CFLAGS_COMMON) -march=armv7-a -mfpu=vfpv3-d16 -static
HOST_CFLAGS   := $(CFLAGS_COMMON) -DGW_UI_HOST_TEST

BUILD_DIR ?= build
HEADERS   := font.h md5_b64.h twrp_gfx.h

.PHONY: all target host clean

all: target host

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

font.h: ../../tools/gen_font.py
	python3 ../../tools/gen_font.py font.h

target: $(BUILD_DIR)/gw_ui

$(BUILD_DIR)/gw_ui: gw_ui.c $(HEADERS) | $(BUILD_DIR)
	$(ARM_CC) $(ARM_CFLAGS) -o $(BUILD_DIR)/gw_ui.unstripped gw_ui.c -lm
	$(ARM_STRIP) -o $@ $(BUILD_DIR)/gw_ui.unstripped
	rm -f $(BUILD_DIR)/gw_ui.unstripped

host: $(BUILD_DIR)/gw_ui_host

$(BUILD_DIR)/gw_ui_host: gw_ui.c $(HEADERS) | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ gw_ui.c -lm

clean:
	rm -rf $(BUILD_DIR)
