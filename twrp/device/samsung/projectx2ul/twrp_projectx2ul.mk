#
# Copyright (C) 2026 GW-Advanced Project
# SPDX-License-Identifier: Apache-2.0
#

# Inherit from generic 32-bit TWRP product (matches SM-L705F pure armeabi-v7a userspace)
$(call inherit-product, $(SRC_TARGET_DIR)/product/base.mk)
$(call inherit-product, vendor/twrp/config/common.mk)
$(call inherit-product, device/samsung/projectx2ul/device.mk)

PRODUCT_DEVICE := projectx2ul
PRODUCT_NAME := twrp_projectx2ul
PRODUCT_BRAND := samsung
PRODUCT_MODEL := SM-L705F
PRODUCT_MANUFACTURER := samsung

PRODUCT_GMS_CLIENTID_BASE := android-samsung-ss
