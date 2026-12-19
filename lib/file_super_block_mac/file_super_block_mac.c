/*
 * Copyright (c) 2026, Iscle. All rights reserved.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * File-backed external super block MAC device for the NyquistOS P30
 * (MediaTek MT6765 / zaqe). See file_super_block_mac.h for the design.
 */

#include <assert.h>
#include <file_super_block_mac.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <storage_internal/mac.h>
#include <storage_internal/super_block_mac_device.h>
#include <string.h>
#include <uapi/err.h>

#include "tipc_ns.h"

#define SS_ERR(args...) fprintf(stderr, "ss: " args)

/* MSB of the flags byte: set when the stored MAC is valid. */
#define SUPER_BLOCK_MAC_IS_SET_FLAG 0x80

/*
 * Backing files, under the Storage TA's storageproxyd data root. The TDP one
 * must be reachable as early as the TDP filesystem, so storageproxyd maps it
 * to a raw partition; the TD one lives on /data with the TD filesystem.
 */
static const char kFileNameTd[] = "superblockmac/td";
static const char kFileNameTdp[] = "superblockmac/tdp";

/* Identifies a valid record; the initial state of a fresh file is unknown. */
static const uint64_t kSuperBlockMacMagic = 0x43414d42464b544dULL; /* "MTKFBMAC" */

/**
 * struct file_super_block_mac_data - On-media record for one super block MAC.
 * @magic: Must be %kSuperBlockMacMagic for the record to be considered valid.
 * @flags: Caller flags; bit %SUPER_BLOCK_MAC_IS_SET_FLAG marks the MAC present.
 * @pad:   Alignment padding.
 * @mac:   The stored super block MAC.
 */
struct file_super_block_mac_data {
    uint64_t magic;
    uint8_t flags;
    uint8_t pad[7];
    struct mac mac;
};

/**
 * struct mac_file - A backing file, opened on first use on a connection.
 * @name:   File name relative to the storageproxyd data root.
 * @handle: Open file, valid while @open.
 * @open:   Whether @handle is open on the current storageproxyd connection.
 */
struct mac_file {
    const char* name;
    ns_handle_t handle;
    bool open;
};

/*
 * The Storage TA's storageproxyd connection, borrowed: the TA replaces the
 * handle when storageproxyd reconnects, and invalidates it on disconnect.
 */
static handle_t* ss_ipc_handle;
static struct mac_file td_file = {.name = kFileNameTd};
static struct mac_file tdp_file = {.name = kFileNameTdp};

static struct mac_file* super_block_dev_to_file(
        struct super_block_mac_device* dev);

/*
 * Open @file on the current connection if it is not open yet. A file that
 * cannot be opened (the TD one before /data is mounted) is a communication
 * error, never an empty file: that would make the filesystem start over.
 */
static int mac_file_get(struct mac_file* file, ns_handle_t* handle) {
    int ret;

    if (!ss_ipc_handle || *ss_ipc_handle == INVALID_IPC_HANDLE) {
        return SUPER_BLOCK_MAC_DEVICE_ERROR_COMMUNICATION;
    }

    if (!file->open) {
        ret = ns_open_file(*ss_ipc_handle, file->name, &file->handle,
                           /*create=*/true);
        if (ret < 0) {
            SS_ERR("%s: failed (%d) to open %s\n", __func__, ret, file->name);
            return SUPER_BLOCK_MAC_DEVICE_ERROR_COMMUNICATION;
        }
        file->open = true;
    }

    *handle = file->handle;
    return 0;
}

static int file_super_block_mac_get(struct super_block_mac_device* dev,
                                    uint8_t* flags,
                                    struct mac* mac) {
    ns_handle_t file;
    struct file_super_block_mac_data data;
    int ret;

    assert(flags);
    assert(mac);

    ret = mac_file_get(super_block_dev_to_file(dev), &file);
    if (ret < 0) {
        return ret;
    }

    ret = ns_read_pos(*ss_ipc_handle, file, 0, &data, sizeof(data));
    if (ret < 0) {
        SS_ERR("%s: failed (%d) to read super block mac\n", __func__, ret);
        return SUPER_BLOCK_MAC_DEVICE_ERROR_COMMUNICATION;
    }
    if (ret < (int)sizeof(data) || data.magic != kSuperBlockMacMagic) {
        /* Fresh file or blank partition: no MAC has been written yet. */
        *flags = 0;
        return SUPER_BLOCK_MAC_DEVICE_ERROR_NOT_INITIALIZED;
    }

    *flags = data.flags;
    if (data.flags & SUPER_BLOCK_MAC_IS_SET_FLAG) {
        memcpy(&mac->byte, &data.mac.byte, sizeof(struct mac));
        return 0;
    }

    return SUPER_BLOCK_MAC_DEVICE_ERROR_NOT_INITIALIZED;
}

static int file_super_block_mac_set(struct super_block_mac_device* dev,
                                    const uint8_t flags,
                                    const struct mac* mac) {
    ns_handle_t file;
    struct file_super_block_mac_data data = {
            .magic = kSuperBlockMacMagic,
            .flags = flags | SUPER_BLOCK_MAC_IS_SET_FLAG,
    };
    int ret;

    assert(mac);
    assert(!(flags & SUPER_BLOCK_MAC_IS_SET_FLAG));

    ret = mac_file_get(super_block_dev_to_file(dev), &file);
    if (ret < 0) {
        return ret;
    }

    memcpy(&data.mac.byte, &mac->byte, sizeof(struct mac));

    ret = ns_write_pos(*ss_ipc_handle, file, 0, &data, sizeof(data),
                       /*sync=*/true, /*ensure_no_checkpoint=*/false);
    if (ret < (int)sizeof(data)) {
        SS_ERR("%s: failed (%d) to write super block mac\n", __func__, ret);
        return SUPER_BLOCK_MAC_DEVICE_ERROR_COMMUNICATION;
    }

    return 0;
}

static int file_super_block_mac_delete(struct super_block_mac_device* dev) {
    ns_handle_t file;
    struct file_super_block_mac_data data;
    int ret;

    ret = mac_file_get(super_block_dev_to_file(dev), &file);
    if (ret < 0) {
        return ret;
    }

    ret = ns_read_pos(*ss_ipc_handle, file, 0, &data, sizeof(data));
    if (ret < 0) {
        SS_ERR("%s: failed (%d) to read super block mac\n", __func__, ret);
        return SUPER_BLOCK_MAC_DEVICE_ERROR_COMMUNICATION;
    }
    if (ret < (int)sizeof(data) || data.magic != kSuperBlockMacMagic) {
        /* Nothing stored yet: deletion is already satisfied. */
        return 0;
    }

    /* Keep the flags (super block version info); only clear the valid bit. */
    data.magic = kSuperBlockMacMagic;
    data.flags &= ~SUPER_BLOCK_MAC_IS_SET_FLAG;

    ret = ns_write_pos(*ss_ipc_handle, file, 0, &data, sizeof(data),
                       /*sync=*/true, /*ensure_no_checkpoint=*/false);
    if (ret < (int)sizeof(data)) {
        SS_ERR("%s: failed (%d) to clear super block mac\n", __func__, ret);
        return SUPER_BLOCK_MAC_DEVICE_ERROR_COMMUNICATION;
    }

    return 0;
}

/*
 * These are referenced by name from block_device_tipc.c and therefore cannot
 * be embedded into a wrapper struct that carries per-instance data; the file
 * handle is resolved from the instance pointer instead.
 */
struct super_block_mac_device super_block_mac_dev_td = {
        .get = file_super_block_mac_get,
        .set = file_super_block_mac_set,
        .delete_mac = file_super_block_mac_delete,
};

struct super_block_mac_device super_block_mac_dev_tdp = {
        .get = file_super_block_mac_get,
        .set = file_super_block_mac_set,
        .delete_mac = file_super_block_mac_delete,
};

static struct mac_file* super_block_dev_to_file(
        struct super_block_mac_device* dev) {
    if (dev == &super_block_mac_dev_td) {
        return &td_file;
    }
    assert(dev == &super_block_mac_dev_tdp);
    return &tdp_file;
}

int file_super_block_mac_init(handle_t* ipc_handle) {
    assert(ipc_handle);

    ss_ipc_handle = ipc_handle;
    td_file.open = false;
    tdp_file.open = false;

    return 0;
}

void file_super_block_mac_disconnect(void) {
    /* The connection is gone, and its open files with it */
    td_file.open = false;
    tdp_file.open = false;
}

void file_super_block_mac_uninit(void) {
    if (ss_ipc_handle && *ss_ipc_handle != INVALID_IPC_HANDLE) {
        if (tdp_file.open) {
            ns_close_file(*ss_ipc_handle, tdp_file.handle);
        }
        if (td_file.open) {
            ns_close_file(*ss_ipc_handle, td_file.handle);
        }
    }
    file_super_block_mac_disconnect();
    ss_ipc_handle = NULL;
}
