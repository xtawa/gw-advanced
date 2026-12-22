# GW-Advanced SM-L705F Recovery Web Portal (gw_httpd) Makefile
#
# Targets:
#   target  - 32-bit ARM EABI5 static binary for SM-L705F recovery (/system/bin/gw_httpd)
#   host    - Native x86_64 binary for localhost integration tests
#   all     - Build both target and host binaries

ARM_CC    ?= arm-linux-gnueabihf-gcc
ARM_STRIP ?= arm-linux-gnueabihf-strip
HOST_CC   ?= gcc

GW_VERSION ?= v1.0-rc1
CFLAGS_COMMON := -O2 -Wall -Wextra -std=gnu11 -D_FILE_OFFSET_BITS=64 -DGW_VERSION=\"$(GW_VERSION)\"
ARM_CFLAGS    := $(CFLAGS_COMMON) -march=armv7-a -mfpu=vfpv3-d16 -static
HOST_CFLAGS   := $(CFLAGS_COMMON) -DGW_HTTPD_HOST_TEST

BUILD_DIR ?= build
HEADERS   := sha256.h sparse_stream.h web_ui.h

.PHONY: all target host clean

all: target host

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

target: $(BUILD_DIR)/gw_httpd

$(BUILD_DIR)/gw_httpd: gw_httpd.c $(HEADERS) | $(BUILD_DIR)
	$(ARM_CC) $(ARM_CFLAGS) -o $(BUILD_DIR)/gw_httpd.unstripped gw_httpd.c
	$(ARM_STRIP) -o $@ $(BUILD_DIR)/gw_httpd.unstripped
	rm -f $(BUILD_DIR)/gw_httpd.unstripped

host: $(BUILD_DIR)/gw_httpd_host

$(BUILD_DIR)/gw_httpd_host: gw_httpd.c $(HEADERS) | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ gw_httpd.c

clean:
	rm -rf $(BUILD_DIR)
