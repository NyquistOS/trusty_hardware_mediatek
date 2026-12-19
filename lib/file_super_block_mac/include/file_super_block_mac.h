/*
 * Copyright (c) 2026, Iscle. All rights reserved.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include <trusty_ipc.h>

/*
 * File-backed external super block MAC device for the NyquistOS P30
 * (MediaTek MT6765 / zaqe).
 *
 * The device has no hardware replay-protected store (no usable RPMB), so the
 * Secure Storage TA runs with STORAGE_HAS_RPMB=false and keeps each
 * filesystem's super block inline in its normal-world backing file. The super
 * block MAC itself is stored here, in a dedicated file reached over the same
 * storageproxyd connection the Storage TA already holds. The MAC is computed
 * by the Storage TA with a device-key-derived filesystem key, so the
 * normal world cannot forge a valid (super block, MAC) pair: tampering is
 * detected. Because the MAC file lives in rewritable normal-world storage,
 * rollback to an older valid pair is not prevented (Tamper-Detect, not
 * Tamper-Proof-at-Rest).
 *
 * file_super_block_mac_init() must be called with the Storage TA's
 * storageproxyd ipc handle before the first filesystem is initialized, and
 * file_super_block_mac_disconnect() when storageproxyd goes away; both are
 * wired into block_device_tipc.c under WITH_FILE_SUPER_BLOCK_MAC. The MAC
 * files are opened on first use on each connection: the TDP one on its raw
 * partition at once, the TD one once /data is there.
 */

/**
 * file_super_block_mac_init() - Bind the MAC device to a storageproxyd handle.
 * @ipc_handle: Pointer to the Storage TA's storageproxyd connection handle,
 *              which the TA updates when storageproxyd reconnects. Borrowed,
 *              not owned.
 *
 * Return: 0 on success, negative error code otherwise.
 */
int file_super_block_mac_init(handle_t* ipc_handle);

/**
 * file_super_block_mac_disconnect() - Forget the files of a lost connection.
 *
 * Called when the storageproxyd connection is closed; the files are opened
 * again on the next connection.
 */
void file_super_block_mac_disconnect(void);

/**
 * file_super_block_mac_uninit() - Release the MAC device's open files.
 */
void file_super_block_mac_uninit(void);
