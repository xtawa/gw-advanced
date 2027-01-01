#
# Copyright (C) 2026 GW-Advanced Project
# SPDX-License-Identifier: Apache-2.0
#
# TWRP Device Tree BoardConfig for Samsung Galaxy Watch Ultra
# Hardware: SM-L705U / SM-L705F (projectx2ul, Exynos W1000 / s5e5535 / erd5535)
# Firmware baseline: L705FXXS3BZF4 (Android 16 / Watch OS 16, Linux 6.1.134)
#

DEVICE_PATH := device/samsung/projectx2ul

# Minimal TWRP manifest compatibility
ALLOW_MISSING_DEPENDENCIES := true
BUILD_BROKEN_ELF_PREBUILT_PRODUCT_COPY_FILES := true

# Architecture: ARM64 kernel (6.1.134) + pure 32-bit armeabi-v7a recovery userspace
# Matches stock SM-L705F /system/bin/wirelessd (NetOdin), /system/bin/charger, /vendor/bin/mf_cli
TARGET_ARCH := arm
TARGET_ARCH_VARIANT := armv7-a-neon
TARGET_CPU_ABI := armeabi-v7a
TARGET_CPU_ABI2 := armeabi
TARGET_CPU_VARIANT := generic
TARGET_CPU_VARIANT_RUNTIME := cortex-a55
TARGET_KERNEL_ARCH := arm64
TARGET_USES_64_BIT_BINDER := true

# APEX
OVERRIDE_TARGET_FLATTEN_APEX := true

# Bootloader & Platform
TARGET_BOOTLOADER_BOARD_NAME := s5e5535
TARGET_BOARD_PLATFORM := erd5535
TARGET_NO_BOOTLOADER := true

# Display: 480x480 circular Super AMOLED (lx83805 / lx83806 via exynos-drm.ko, 340 dpi)
TARGET_SCREEN_WIDTH := 480
TARGET_SCREEN_HEIGHT := 480
TARGET_SCREEN_DENSITY := 340
TARGET_RECOVERY_PIXEL_FORMAT := RGBX_8888

# Kernel & Boot Image v2 (exact SM-L705F L705FXXS3BZF4 header layout)
# IMPORTANT: Populate prebuilt/kernel with the DEFEX-free 6.1.134 kernel (bakasu_Image)
# extracted via twrp/tools/extract_stock_blobs.sh so CONFIG_SECURITY_DEFEX does not kill TWRP.
BOARD_BOOTIMG_HEADER_VERSION := 2
BOARD_KERNEL_BASE := 0x10000000
BOARD_KERNEL_OFFSET := 0x00008000
BOARD_RAMDISK_OFFSET := 0x00000000
BOARD_KERNEL_TAGS_OFFSET := 0x00000000
BOARD_KERNEL_PAGESIZE := 2048
BOARD_KERNEL_CMDLINE := bootconfig buildtime_bootconfig=enable androidboot.serialconsole=0 loop.max_part=7
BOARD_KERNEL_IMAGE_NAME := Image
TARGET_FORCE_PREBUILT_KERNEL := true
TARGET_PREBUILT_KERNEL := $(DEVICE_PATH)/prebuilt/kernel
TARGET_PREBUILT_DTB := $(DEVICE_PATH)/prebuilt/dtb.img
BOARD_PREBUILT_DTBOIMAGE := $(DEVICE_PATH)/prebuilt/dtbo.img
BOARD_INCLUDE_RECOVERY_DTBO := true
BOARD_MKBOOTIMG_ARGS += --header_version $(BOARD_BOOTIMG_HEADER_VERSION)
BOARD_MKBOOTIMG_ARGS += --kernel_offset $(BOARD_KERNEL_OFFSET)
BOARD_MKBOOTIMG_ARGS += --ramdisk_offset $(BOARD_RAMDISK_OFFSET)
BOARD_MKBOOTIMG_ARGS += --tags_offset $(BOARD_KERNEL_TAGS_OFFSET)
BOARD_MKBOOTIMG_ARGS += --dtb $(TARGET_PREBUILT_DTB)
BOARD_MKBOOTIMG_ARGS += --board SRPXC18C003

# Partitions (exact SM-L705F PIT & super metadata bytes)
BOARD_FLASH_BLOCK_SIZE := 131072
BOARD_RECOVERYIMAGE_PARTITION_SIZE := 117440512
BOARD_HAS_LARGE_FILESYSTEM := true
BOARD_SYSTEMIMAGE_PARTITION_TYPE := erofs
BOARD_VENDORIMAGE_FILE_SYSTEM_TYPE := erofs
BOARD_PRODUCTIMAGE_FILE_SYSTEM_TYPE := erofs
BOARD_SYSTEM_EXTIMAGE_FILE_SYSTEM_TYPE := erofs
BOARD_ODMIMAGE_FILE_SYSTEM_TYPE := erofs
BOARD_USERDATAIMAGE_FILE_SYSTEM_TYPE := f2fs
BOARD_CACHEIMAGE_FILE_SYSTEM_TYPE := ext4
TARGET_COPY_OUT_VENDOR := vendor
TARGET_COPY_OUT_PRODUCT := product
TARGET_COPY_OUT_SYSTEM_EXT := system_ext
TARGET_COPY_OUT_ODM := odm
TARGET_USERIMAGES_USE_EXT4 := true
TARGET_USERIMAGES_USE_F2FS := true
TARGET_USES_MKE2FS := true

# Dynamic Partitions (exact lpdump from SM-L705F L705FXXS3BZF4)
BOARD_SUPER_PARTITION_SIZE := 6123683840
BOARD_SUPER_PARTITION_GROUPS := group_basic
BOARD_GROUP_BASIC_SIZE := 6119489536
# Android 12.1 build config validates against {system vendor product system_ext odm vendor_dlkm odm_dlkm};
# runtime liblp still reads system_dlkm dynamically from super metadata via recovery.fstab.
BOARD_GROUP_BASIC_PARTITION_LIST := system vendor vendor_dlkm system_ext product odm
TW_INCLUDE_LPTOOLS := true
TW_INCLUDE_REPACKTOOLS := true

# Root mount points (real /cache partition — never symlink to /data/cache)
BOARD_ROOT_EXTRA_FOLDERS := cache carrier data_mirror debug_ramdisk efs keydata keyrefuge linkerconfig metadata odm_dlkm omr optics postinstall prism sec_efs system_dlkm system_ext vendor_dlkm
BOARD_SUPPRESS_SECURE_ERASE := true

# Recovery FSTAB
TARGET_RECOVERY_FSTAB := $(DEVICE_PATH)/recovery.fstab

# Verified Boot (unlocked bootloader signs recovery with RSA-4096 testkey)
BOARD_AVB_ENABLE := true
BOARD_AVB_MAKE_VBMETA_IMAGE_ARGS += --flags 3
BOARD_AVB_RECOVERY_KEY_PATH := external/avb/test/data/testkey_rsa4096.pem
BOARD_AVB_RECOVERY_ALGORITHM := SHA256_RSA4096
BOARD_AVB_RECOVERY_ROLLBACK_INDEX := 0
BOARD_AVB_RECOVERY_ROLLBACK_INDEX_LOCATION := 1

# Encryption / Decryption (honest Android 16 Samsung Exynos KeyMint V4 boundary)
# SM-L705F uses proprietary vendor.samsung.hardware.keymint-V3 + AIDL KeyMint V4 + tzdaemon
# + Samsung ODE (/keydata, /keyrefuge) + F2FS inlinecrypt/fscompress; upstream TWRP 12.1
# does not support Samsung KeyMint V4 decryption yet. Keep false so TWRP boots cleanly
# without hanging on vold/keymint; raw partition backup/flash + /cache + Wi-Fi/Web work 100%.
PLATFORM_VERSION := 16.1.0
PLATFORM_SECURITY_PATCH := 2099-12-31
VENDOR_SECURITY_PATCH := 2099-12-31
BOARD_USES_METADATA_PARTITION := true
# Optional lab build for a pre-mapped Android 11 DSU volume only.
# A dedicated fstab prevents the crypto build from targeting Samsung userdata.
ifneq ($(wildcard $(DEVICE_PATH)/dsu-fbe.fstab),)
TARGET_RECOVERY_FSTAB := $(DEVICE_PATH)/dsu-fbe.fstab
TW_INCLUDE_CRYPTO := true
TW_INCLUDE_CRYPTO_FBE := true
TW_USE_FSCRYPT_POLICY := 2
else
TW_INCLUDE_CRYPTO := false
TW_INCLUDE_CRYPTO_FBE := false
TW_INCLUDE_FBE_METADATA_DECRYPT := false
endif

# ============================================================================
# TWRP Circular Watch UI, Touch Ergonomics & Samsung WPC Wireless Charging
# ============================================================================
# Native 480x480 circular theme (requires twrp/patches/0001..0005 + theme/watch_round480)
TW_THEME := watch_round480
TW_ROUND_SCREEN := true
TW_EXTRA_LANGUAGES := true

# Touchscreen (zinitix_ts_ztm730.ko + /vendor/firmware/ztm730_projectx2.bin):
# Blacklist LPM_MOTION, ssp_hotkey, and detent_bezel (which registers EV_ABS and would
# otherwise inject ghost coordinates whenever the user's finger brushes the outer bezel!).
# Comma-separated format (parsed by Patch 0002) avoids Android 12.1 Soong EXPAND() \x0a corruption.
TW_INPUT_BLACKLIST := "LPM_MOTION,ssp_hotkey,detent_bezel,hbtp_vm"
TW_IGNORE_MAJOR_AXIS_0 := true

# Display & Brightness (verified from vendor/etc/init/init.projectx2ul.rc:86)
# TW_NO_SCREEN_BLANK prevents Exynos DPU atomic CRTC teardown black-screen deadlock on wake.
TW_BRIGHTNESS_PATH := "/sys/class/backlight/panel/brightness"
TW_MAX_BRIGHTNESS := 255
TW_DEFAULT_BRIGHTNESS := 140
TW_NO_SCREEN_BLANK := true

# Battery & WPC Wireless Charging (cps4019-charger.ko + sec-battery.ko + s2mpw05-*):
# MUST use legacy sysfs monitor + patch 0004 (HIDL health@2.0 is absent on Android 16 SM-L705F).
TW_USE_LEGACY_BATTERY_SERVICES := true
TW_CUSTOM_BATTERY_PATH := "/sys/class/power_supply/battery"
TW_NO_CPU_TEMP := true

# Kernel Module Loading (205 stock .ko modules from /lib/modules/modules.load.recovery)
TW_LOAD_VENDOR_BOOT_MODULES := true
TW_LOAD_VENDOR_MODULES_EXCLUDE_GKI := true

# Samsung / Watch specifics (USB-less wireless watch!)
TW_NO_REBOOT_BOOTLOADER := true
TW_HAS_DOWNLOAD_MODE := true
TW_NO_USB_STORAGE := true
TW_EXCLUDE_DEFAULT_USB_INIT := true
TW_EXCLUDE_TWRPAPP := true
TW_EXCLUDE_APEX := true
TW_USE_TOOLBOX := true
TW_USE_NEW_MINADBD := true
TW_USE_SAMSUNG_HAPTICS := true
TARGET_USES_LOGD := true
TWRP_INCLUDE_LOGCAT := true
TWRP_EVENT_LOGGING := true

# Props
TW_INCLUDE_LIBRESETPROP := true
TW_INCLUDE_RESETPROP := true
TARGET_SYSTEM_PROP += $(DEVICE_PATH)/system.prop
TW_DEVICE_VERSION := GW-Ultra-v1.0
