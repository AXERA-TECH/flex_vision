/**************************************************************************************************
 *
 * Copyright (c) 2024-2025 Axera Semiconductor Co., Ltd. All Rights Reserved.
 *
 * This source file is the property of Axera Semiconductor Co., Ltd. and
 * may not be copied or distributed in any isomorphic form without the prior
 * written consent of Axera Semiconductor Co., Ltd.
 *
 **************************************************************************************************/

/**
 * @file    com_imu_display.h
 * @brief   L4 common support layer - IMU data bridge to the USB CDC ACM port.
 *
 * Wire format:
 *   packet : 0xAA 0x55 | u16 payload_len (LE) | payload | CRC8
 *   payload: N x 20-byte group (LE):
 *            u64 timestamp, s16 acc_x/y/z, s16 gyr_x/y/z
 *   CRC8   : polynomial 0x07 over length + payload
 *
 * Frame flow:
 *   media IMU thread --com_imu_display_push()--> ring --> writer thread --> /dev/ttyGSx
 *
 * BMI088 ACC and GYR single-channel samples are paired by nearest timestamp;
 * combined ACC+GYR frames (SCS3302 / ICM45686) are forwarded as-is. Frames are
 * dropped when the CDC device or USB host is unavailable.
 */
#ifndef _COM_IMU_DISPLAY_H_
#define _COM_IMU_DISPLAY_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_define.h"
#include "com_imu_inf.h"

/*==============================================================================
 * Macro definitions
 *============================================================================*/
#define COM_IMU_DISPLAY_DEV_NAME_LEN      64
/* Ring depth for frames waiting to be written to the CDC port. */
#define COM_IMU_DISPLAY_RING_CNT          64
/* Default ODR used to derive the batch size. */
#define COM_IMU_DISPLAY_DEFAULT_ODR_HZ    100
/* Batching window in milliseconds. */
#define COM_IMU_DISPLAY_BATCH_WINDOW_MS   30
/* Maximum groups per packet. */
#define COM_IMU_DISPLAY_MAX_BATCH         16
/* Pending single-channel samples kept for BMI088 ACC/GYR pairing. */
#define COM_IMU_DISPLAY_PENDING_MAX       8
/* Samples drained per writer iteration. */
#define COM_IMU_DISPLAY_POP_MAX           16
/* POLLOUT wait before dropping a packet (ms). */
#define COM_IMU_DISPLAY_WRITE_POLL_MS     100

/**
 * @brief IMU display bridge configuration.
 *
 * @note Zero selects the default: 100 Hz, 30 ms batching, ttyGS auto-probe.
 */
typedef struct {
    APP_CHAR szDevPath[COM_IMU_DISPLAY_DEV_NAME_LEN]; /**< CDC device path; empty = auto probe /dev/ttyGS0..3. */
    APP_U32  u32OdrHz;                                /**< Nominal IMU ODR in Hz; 0 = 100. */
    APP_U32  u32BatchGroups;                          /**< Groups per packet; 0 = derive from ODR and 30 ms. */
} COM_IMU_DISPLAY_CFG_S;

/**
 * @brief IMU display bridge handle (opaque).
 */
typedef APP_VOID *COM_IMU_DISPLAY_HANDLE;

/*==============================================================================
 * Interface declarations
 *============================================================================*/

/**
 * @brief   Start the IMU display bridge.
 *
 * @note    Tolerates a missing CDC device and retries until deinit.
 *
 * @param[in]  pCfg       Configuration; NULL selects all defaults.
 * @param[out] phDisplay  Bridge handle.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on invalid arguments or thread failure.
 */
APP_S32 com_imu_display_init(const COM_IMU_DISPLAY_CFG_S *pCfg, COM_IMU_DISPLAY_HANDLE *phDisplay);

/**
 * @brief   Queue one IMU frame for the PC viewer.
 *
 * @note    Non-blocking. Pairs BMI088 single-channel samples; combined frames
 *          are forwarded unchanged. A NULL handle is a no-op.
 *
 * @param[in] hDisplay  Bridge handle, may be NULL.
 * @param[in] pstFrame  IMU frame (raw ACC/GYR values are sent unchanged).
 *
 * @return APP_SUCCESS or APP_ERR_POINTER_INVALID.
 */
APP_S32 com_imu_display_push(COM_IMU_DISPLAY_HANDLE hDisplay, const COM_IMU_FRAME_T *pstFrame);

/**
 * @brief   Add the CDC ACM function to the gadget being built by com_uvcg.
 *
 * @note    Call after configs/c.1 exists and before binding the UDC.
 *
 * @param[in] pszGadgetDir configfs gadget directory, e.g. /etc/configfs/usb_gadget/flex_vision_uvc.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 */
APP_S32 com_imu_display_gadget_attach(const APP_CHAR *pszGadgetDir);

/**
 * @brief   Start the process-wide IMU display bridge with default settings.
 *
 * @note    Idempotent; uses default settings and an internal handle.
 *
 * @return APP_SUCCESS on success (also when already started); APP_ERR_* on failure.
 */
APP_S32 com_imu_display_auto_start(APP_VOID);

/**
 * @brief   Queue one frame on the process-wide bridge.
 *
 * @note    No-op when the bridge was not started.
 *
 * @param[in] pstFrame IMU frame (single-channel or combined).
 *
 * @return APP_SUCCESS or APP_ERR_INVALID_PARAM.
 */
APP_S32 com_imu_display_push_auto(const COM_IMU_FRAME_T *pstFrame);

/**
 * @brief   Stop the process-wide bridge.
 *
 * @note    Idempotent.
 *
 * @return APP_SUCCESS always.
 */
APP_S32 com_imu_display_auto_stop(APP_VOID);

/**
 * @brief   Stop the writer thread, close the CDC port, and release the handle.
 *
 * @param[in] hDisplay Bridge handle, may be NULL.
 *
 * @return APP_SUCCESS always.
 */
APP_S32 com_imu_display_deinit(COM_IMU_DISPLAY_HANDLE hDisplay);

#ifdef __cplusplus
}
#endif

#endif /* _COM_IMU_DISPLAY_H_ */
