#
# Copyright (c) 2026, Iscle. All rights reserved.
#
# SPDX-License-Identifier: BSD-3-Clause
#
# File-backed external super block MAC device for the NyquistOS P30
# (MediaTek MT6765 / zaqe). Linked into the Secure Storage TA when
# STORAGE_HAS_RPMB is false, so it can reuse the TA's storageproxyd
# connection (the ns_* helpers in tipc_ns.c) and its internal headers.

LOCAL_DIR := $(GET_LOCAL_DIR)

MODULE := $(LOCAL_DIR)

MODULE_SRCS := \
	$(LOCAL_DIR)/file_super_block_mac.c \

# tipc_ns.h (and the block_device.h / checkpoint_state.h it pulls in) live in
# the Storage TA's own directory; the ns_* symbols are provided by the TA.
MODULE_INCLUDES := \
	trusty/user/app/storage \

MODULE_LIBRARY_DEPS := \
	trusty/user/app/storage/lib_internal \
	trusty/user/base/lib/libc-trusty \
	trusty/user/base/lib/tipc \

MODULE_EXPORT_INCLUDES := \
	$(LOCAL_DIR)/include \

include make/library.mk
