#
# Copyright (C) 2026 GW-Advanced Project
# SPDX-License-Identifier: Apache-2.0
#

LOCAL_PATH := device/samsung/projectx2ul

# Dynamic partitions (super = 6123683840 B, group_basic)
PRODUCT_USE_DYNAMIC_PARTITIONS := true

# Copy all stock SM-L705F recovery kernel modules (205 .ko + modules.load.recovery),
# Zinitix touch firmware (ztm730_projectx2.bin), Samsung SCSC Wi-Fi firmware,
# and ABI-isolated Android 16 stock binaries/libs (/system/stock16/{bin,lib})
# extracted by twrp/tools/extract_stock_blobs.sh into $(LOCAL_PATH)/prebuilt/blobs/
ifneq ($(wildcard $(LOCAL_PATH)/prebuilt/blobs/lib/modules),)
PRODUCT_COPY_FILES += \
    $(call find-copy-subdir-files,*,$(LOCAL_PATH)/prebuilt/blobs/lib/modules,$(TARGET_COPY_OUT_RECOVERY)/root/lib/modules)
endif

ifneq ($(wildcard $(LOCAL_PATH)/prebuilt/blobs/system/lib/modules/rfkill.ko),)
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/prebuilt/blobs/system/lib/modules/rfkill.ko:$(TARGET_COPY_OUT_RECOVERY)/root/system/lib/modules/rfkill.ko
endif

ifneq ($(wildcard $(LOCAL_PATH)/prebuilt/blobs/vendor/firmware),)
PRODUCT_COPY_FILES += \
    $(call find-copy-subdir-files,*,$(LOCAL_PATH)/prebuilt/blobs/vendor/firmware,$(TARGET_COPY_OUT_RECOVERY)/root/vendor/firmware)
endif

ifneq ($(wildcard $(LOCAL_PATH)/prebuilt/blobs/vendor/etc),)
PRODUCT_COPY_FILES += \
    $(call find-copy-subdir-files,*,$(LOCAL_PATH)/prebuilt/blobs/vendor/etc,$(TARGET_COPY_OUT_RECOVERY)/root/vendor/etc)
endif

# ABI-isolated Android 16 stock userspace (/system/stock16/{bin,lib}):
# Holds Samsung wirelessd (NetOdin), stock recovery, LPM charger, mf_supplicant,
# mf_cli, hostapd, dhcp, dhcpd, wifimftest + their Android 16 shared libs (minus
# libc/libm/libdl so TWRP 12.1 Bionic linker stays ABI-clean; verified <= LIBC_R).
ifneq ($(wildcard $(LOCAL_PATH)/prebuilt/blobs/system/stock16),)
PRODUCT_COPY_FILES += \
    $(call find-copy-subdir-files,*,$(LOCAL_PATH)/prebuilt/blobs/system/stock16,$(TARGET_COPY_OUT_RECOVERY)/root/system/stock16)
endif

# GW-Advanced Wi-Fi supervisor, DHCP/AP configs, power monitor, and static ARMv7 :8080 Web Flash portal
ifneq ($(wildcard $(LOCAL_PATH)/prebuilt/gw/gw_wifiadb.sh),)
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/prebuilt/gw/gw_wifiadb.sh:$(TARGET_COPY_OUT_RECOVERY)/root/system/bin/gw_wifiadb.sh \
    $(LOCAL_PATH)/prebuilt/gw/gw_udhcp.sh:$(TARGET_COPY_OUT_RECOVERY)/root/system/bin/gw_udhcp.sh \
    $(LOCAL_PATH)/prebuilt/gw/gw_powerd.sh:$(TARGET_COPY_OUT_RECOVERY)/root/system/bin/gw_powerd.sh \
    $(LOCAL_PATH)/prebuilt/gw/gw_httpd:$(TARGET_COPY_OUT_RECOVERY)/root/system/bin/gw_httpd \
    $(LOCAL_PATH)/prebuilt/gw/gw_ap.conf:$(TARGET_COPY_OUT_RECOVERY)/root/vendor/etc/wifi/gw_ap.conf \
    $(LOCAL_PATH)/prebuilt/gw/gw_dhcpd.conf:$(TARGET_COPY_OUT_RECOVERY)/root/vendor/etc/wifi/gw_dhcpd.conf
endif
