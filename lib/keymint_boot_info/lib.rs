/*
 * Copyright (c) 2026, Iscle. All rights reserved.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

//! Root of trust for the KeyMint TA on the MediaTek MT6765.
//!
//! Trusty starts before the bootloader, so the bootloader cannot hand KeyMint
//! the root of trust over IPC. Instead it hands the root of trust of the slot
//! it boots to BL31 right before it starts the OS, and commits it there: from
//! then on BL31 refuses to change it, and gives it to the secure world only.
//! This reads it back with the SiP call MT6765_SIP_TEE_GET_BOOT_INFO, which the
//! kernel smc service makes on behalf of the KeyMint TA only (see
//! trusty/kernel/platform/generic-arm64/smc_service_access_policy.c).

#![no_std]

use core::ffi::CStr;
use kmr_common::{km_err, try_to_vec, Error};
use kmr_wire::keymint::{BootInfo, VerifiedBootState};
use tipc::{Deserialize, Handle, Serialize, Serializer, TipcError};

/// Port of the Trusty kernel smc service.
const SMC_SERVICE_PORT: &[u8] = b"com.android.trusty.kernel.smc\0";

/// Secure-world SiP call that returns the committed root of trust: x1 is a
/// byte offset into the record; returns its size in x0 and up to 24 bytes of
/// it in x1 - x3, or a negative error in x0.
const MT6765_SIP_TEE_GET_BOOT_INFO: u64 = 0xc200_0603;
/// Returned before the bootloader committed the root of trust.
const MTK_SIP_E_NOT_SUPPORTED: i64 = -2;

/// The BL31 record (struct mt6765_boot_info), little endian:
/// u32 version, u32 verified boot state, u32 device locked, u32 boot patch
/// level, then the 32-byte verified boot key and the 32-byte vbmeta digest.
const BOOT_INFO_VERSION: u32 = 1;
const BOOT_INFO_SIZE: usize = 80;
const BOOT_INFO_KEY: core::ops::Range<usize> = 16..48;
const BOOT_INFO_HASH: core::ops::Range<usize> = 48..80;
/// Record bytes returned per call, in x1 - x3.
const BOOT_INFO_BYTES_PER_CALL: usize = 24;

/// struct smc_msg: the SMC function ID and arguments, or the results.
const SMC_MSG_NUM_PARAMS: usize = 4;
const SMC_MSG_SIZE: usize = SMC_MSG_NUM_PARAMS * 8;

struct SmcRequest([u8; SMC_MSG_SIZE]);

impl SmcRequest {
    fn new(params: [u64; SMC_MSG_NUM_PARAMS]) -> Self {
        let mut bytes = [0u8; SMC_MSG_SIZE];
        for (chunk, param) in bytes.chunks_exact_mut(8).zip(params) {
            chunk.copy_from_slice(&param.to_ne_bytes());
        }
        SmcRequest(bytes)
    }
}

impl<'s> Serialize<'s> for SmcRequest {
    fn serialize<'a: 's, S: Serializer<'s>>(
        &'a self,
        serializer: &mut S,
    ) -> Result<S::Ok, S::Error> {
        serializer.serialize_bytes(&self.0)
    }
}

/// struct smc_response: the results, then the smc service's own status.
struct SmcResponse {
    params: [u64; SMC_MSG_NUM_PARAMS],
    rc: i32,
}

impl Deserialize for SmcResponse {
    type Error = TipcError;
    const MAX_SERIALIZED_SIZE: usize = SMC_MSG_SIZE + 4;

    fn deserialize(bytes: &[u8], _handles: &mut [Option<Handle>]) -> tipc::Result<Self> {
        if bytes.len() != Self::MAX_SERIALIZED_SIZE {
            return Err(TipcError::InvalidData);
        }
        let mut params = [0u64; SMC_MSG_NUM_PARAMS];
        for (param, chunk) in params.iter_mut().zip(bytes[..SMC_MSG_SIZE].chunks_exact(8)) {
            *param = u64::from_ne_bytes(chunk.try_into().map_err(|_| TipcError::InvalidData)?);
        }
        let rc = i32::from_ne_bytes(
            bytes[SMC_MSG_SIZE..].try_into().map_err(|_| TipcError::InvalidData)?,
        );
        Ok(SmcResponse { params, rc })
    }
}

/// Make an SMC through the kernel smc service.
fn smc(chan: &Handle, params: [u64; SMC_MSG_NUM_PARAMS]) -> Result<[u64; SMC_MSG_NUM_PARAMS], Error> {
    chan.send(&SmcRequest::new(params))
        .map_err(|e| km_err!(SecureHwCommunicationFailed, "failed to send SMC request: {e:?}"))?;
    let mut buf = [0u8; SmcResponse::MAX_SERIALIZED_SIZE];
    let rsp: SmcResponse = chan
        .recv(&mut buf)
        .map_err(|e| km_err!(SecureHwCommunicationFailed, "failed to read SMC response: {e:?}"))?;
    if rsp.rc != 0 {
        return Err(km_err!(SecureHwCommunicationFailed, "smc service refused the SMC: {}", rsp.rc));
    }
    Ok(rsp.params)
}

fn le_u32(rec: &[u8; BOOT_INFO_SIZE], offset: usize) -> u32 {
    u32::from_le_bytes([rec[offset], rec[offset + 1], rec[offset + 2], rec[offset + 3]])
}

/// Read the root of trust the bootloader committed to BL31.
///
/// Returns `None` if the bootloader has not committed one; it always does
/// before it starts the OS, so the normal world never sees that.
pub fn boot_info() -> Result<Option<BootInfo>, Error> {
    let port = CStr::from_bytes_with_nul(SMC_SERVICE_PORT)
        .map_err(|_| km_err!(UnknownError, "smc service port name not terminated"))?;
    let chan = Handle::connect(port)
        .map_err(|e| km_err!(SecureHwCommunicationFailed, "failed to connect to smc service: {e:?}"))?;

    let mut rec = [0u8; BOOT_INFO_SIZE];
    for offset in (0..BOOT_INFO_SIZE).step_by(BOOT_INFO_BYTES_PER_CALL) {
        let rsp = smc(&chan, [MT6765_SIP_TEE_GET_BOOT_INFO, offset as u64, 0, 0])?;
        let ret = rsp[0] as i64;
        if ret == MTK_SIP_E_NOT_SUPPORTED {
            return Ok(None);
        }
        if ret != BOOT_INFO_SIZE as i64 {
            return Err(km_err!(SecureHwCommunicationFailed, "BL31 returned {ret} for the root of trust"));
        }
        let end = core::cmp::min(offset + BOOT_INFO_BYTES_PER_CALL, BOOT_INFO_SIZE);
        for (chunk, word) in rec[offset..end].chunks_mut(8).zip(&rsp[1..]) {
            chunk.copy_from_slice(&word.to_le_bytes()[..chunk.len()]);
        }
    }

    let version = le_u32(&rec, 0);
    if version != BOOT_INFO_VERSION {
        return Err(km_err!(InvalidArgument, "unknown root of trust version {version}"));
    }
    let verified_boot_state = match le_u32(&rec, 4) {
        0 => VerifiedBootState::Verified,
        1 => VerifiedBootState::SelfSigned,
        2 => VerifiedBootState::Unverified,
        3 => VerifiedBootState::Failed,
        s => return Err(km_err!(InvalidArgument, "unknown verified boot state {s}")),
    };
    let device_boot_locked = match le_u32(&rec, 8) {
        0 => false,
        1 => true,
        l => return Err(km_err!(InvalidArgument, "bad lock state {l}")),
    };

    Ok(Some(BootInfo {
        verified_boot_key: try_to_vec(&rec[BOOT_INFO_KEY])?,
        device_boot_locked,
        verified_boot_state,
        verified_boot_hash: try_to_vec(&rec[BOOT_INFO_HASH])?,
        boot_patchlevel: le_u32(&rec, 12),
    }))
}
