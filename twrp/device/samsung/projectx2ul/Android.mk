LOCAL_PATH := $(call my-dir)

ifeq ($(TARGET_DEVICE),projectx2ul)
include $(call all-subdir-makefiles,$(LOCAL_PATH))
endif
