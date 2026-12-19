#
# Copyright (c) 2026, Iscle. All rights reserved.
#
# SPDX-License-Identifier: BSD-3-Clause
#
# Root of trust provider for the KeyMint TA on the NyquistOS P30 (MediaTek
# MT6765 / zaqe). The bootloader hands the root of trust of the slot it boots
# to BL31; this reads it back through the Trusty kernel smc service. Selected
# with TRUSTY_KM_BOOT_INFO_PROVIDER (see trusty/user/app/keymint/rules.mk).

LOCAL_DIR := $(GET_LOCAL_DIR)

MODULE := $(LOCAL_DIR)

MODULE_SRCS += \
	$(LOCAL_DIR)/lib.rs \

MODULE_CRATE_NAME := keymint_boot_info_provider

MODULE_LIBRARY_DEPS += \
	trusty/user/base/lib/keymint-rust/common \
	trusty/user/base/lib/keymint-rust/wire \
	trusty/user/base/lib/tipc/rust \

MODULE_RUST_USE_CLIPPY := true

include make/library.mk
