LOCAL_PATH := $(call my-dir)

include $(CLEAR_VARS)
LOCAL_MODULE    := b2erootexec
LOCAL_SRC_FILES := b2e_rootexec.c
LOCAL_CFLAGS    := -Os -Wall -Wextra -fvisibility=default
LOCAL_LDLIBS    := -ldl
include $(BUILD_SHARED_LIBRARY)
