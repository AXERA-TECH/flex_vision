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
 * @file    com_imu_inf.c
 * @brief   IMU driver interface layer implementation.
 *
 * Main responsibilities of this file:
 *   1. Use one ops table to reduce 'chip differences' to 3 small functions per chip (open/read/set_odr);
 *   2. Use a handle to store each instance's fd, range, timestamp unit, and statistics, ensuring instances do not interfere;
 *   3. Convert raw data from each chip uniformly into COM_IMU_FRAME_T (g / dps / degrees Celsius / microseconds);
 *   4. Capture model: single-frame chips (SCS3302 / BMI088) obtain one frame per read / ioctl,
 *      while the ICM45686 driver returns 'several 32-byte v2 samples' per read, and this layer outputs them after pairing ACC/GYR;
 *   5. Timestamp alignment: the driver may provide microseconds / nanoseconds / raw Timer64 ticks; this layer converts all to microseconds
 *      and marks the conversion source with COM_IMU_STATUS_* so upper layers can judge time precision;
 *   6. Thread model: this layer takes no locks; only one thread may read a given handle, and concurrent channels require separate handles.
 *
 * Does not depend on flex_vision modules such as media, sdk_hal, or com_define, and can be compiled and reused independently.
 */

/*==============================================================================
 * Header files
 *============================================================================*/
#include "com_imu_inf.h"
#include "com_define.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

/*==============================================================================
 * Compile-time ABI checks
 *
 * Driver ABI structures, adapter types, and the internal context are centralized in com_imu_inf.h; only structure
 * size checks are kept here to prevent drift from the kernel driver definitions.
 *============================================================================*/
typedef char com_imu_scs3302_frame_size_check[(sizeof(struct com_imu_scs3302_frame) == 40) ? 1 : -1];
typedef char com_imu_bmi088_frame_size_check[(sizeof(struct com_imu_bmi088_frame) == 40) ? 1 : -1];
typedef char com_imu_bmi088_sample_size_check[(sizeof(struct com_imu_bmi088_sample_v2) == 32) ? 1 : -1];
typedef char com_imu_icm45686_sample_size_check[(sizeof(struct com_imu_icm45686_sample) == 32) ? 1 : -1];
typedef char com_imu_icm45686_conf_size_check[(sizeof(struct com_imu_icm45686_conf) == 20) ? 1 : -1];

/* Default chip table: array indices correspond one-to-one with COM_IMU_TYPE_E; append in sync when adding a chip */
static const COM_IMU_OPS_T g_astImuOps[COM_IMU_TYPE_BUTT] = {
    {
        /* 0: NONE, reserved placeholder; instance creation is not allowed */
        .pszName        = "none",
        .pszDefPath     = "",
        .fDefAccScale   = 1.0f,
        .fDefGyrScale   = 1.0f,
        .u32DefTickHz   = 0,
        .pfnOpen        = NULL,
        .pfnRead        = NULL,
        .pfnSetOdr      = NULL,
    },
    {
        /* 1: SCS3302 */
        .pszName        = "scs3302",
        .pszDefPath     = "/dev/ax_scs3302",
        /* ±16 g: 16 / 32768 = 0.00048828125 g/LSB */
        .fDefAccScale   = 16.0f / 32768.0f,
        /* ±1000 dps: 1000 / 32768 = 0.03051758 dps/LSB */
        .fDefGyrScale   = 1000.0f / 32768.0f,
        /* The current in-kernel driver on the board outputs raw Timer64 ticks, converted at 24 MHz; change to 0 after switching to the new ext_drv driver */
        .u32DefTickHz   = COM_IMU_DEFAULT_TICK_HZ,
        .pfnOpen        = NULL,
        .pfnRead        = NULL,             /* Filled in after the implementation below */
        .pfnSetOdr      = NULL,
    },
    {
        /* 2: BMI088 */
        .pszName        = "bmi088",
        .pszDefPath     = "/dev/ax_imu",
        /* Driver default ±3 g: 3 / 32768 = 0.00009155 g/LSB */
        .fDefAccScale   = 3.0f / 32768.0f,
        /* ±2000 dps */
        .fDefGyrScale   = 2000.0f / 32768.0f,
        .u32DefTickHz   = 0,                /* Driver outputs microseconds (global PTS domain) */
        .pfnOpen        = NULL,
        .pfnRead        = NULL,
        .pfnSetOdr      = NULL,
    },
    {
        /* 3: ICM45686: the driver outputs a v2 sample stream (one ACC/GYR pair per DRDY, 32 bytes/sample),
         * with the same node name as BMI088; only one of the two chips can be loaded at a time */
        .pszName        = "icm45686",
        .pszDefPath     = "/dev/ax_imu",
        /* Driver default ACCEL_UI_FS_SEL=1: ±16 g, 2048 LSB/g */
        .fDefAccScale   = 16.0f / 32768.0f,
        /* Driver default GYRO_UI_FS_SEL=2: ±1000 dps, 32.8 LSB/dps */
        .fDefGyrScale   = 1000.0f / 32768.0f,
        .u32DefTickHz   = 0,                /* Driver already outputs microseconds (DRDY interrupt top-half PTS) */
        .pfnOpen        = NULL,
        .pfnRead        = NULL,
        .pfnSetOdr      = NULL,
    },
};

/*==============================================================================
 * Internal utility functions
 *============================================================================*/

/**
 * @brief  Convert raw values into physical quantities and fill the unified frame structure.
 *
 * @param  pstCtx   [in]     Context (provides range factors)
 * @param  pstFrame [in,out] Frame whose raw values and timestamp are already filled
 *
 * @return No return value.
 *
 * @note   Writes only the f* physical quantity fields and leaves the s16* raw values untouched, so upper layers can calibrate or compare with the datasheet;
 *         conversion factors are fixed at com_imu_inf_create time and do not change at runtime.
 */
static void com_imu_inf_fill_phys(com_imu_ctx_t *pstCtx, COM_IMU_FRAME_T *pstFrame)
{
    /* Acceleration raw -> g, gyroscope raw -> dps; the factors already include range information (see the ops table) */
    pstFrame->fAccX = (APP_F32)pstFrame->s16AccX * pstCtx->fAccScale;
    pstFrame->fAccY = (APP_F32)pstFrame->s16AccY * pstCtx->fAccScale;
    pstFrame->fAccZ = (APP_F32)pstFrame->s16AccZ * pstCtx->fAccScale;
    pstFrame->fGyrX = (APP_F32)pstFrame->s16GyrX * pstCtx->fGyrScale;
    pstFrame->fGyrY = (APP_F32)pstFrame->s16GyrY * pstCtx->fGyrScale;
    pstFrame->fGyrZ = (APP_F32)pstFrame->s16GyrZ * pstCtx->fGyrScale;
    /* All chips represent raw temperature in 0.01 degrees Celsius; reduce by one order of magnitude to degrees Celsius here */
    pstFrame->fTempC = (APP_F32)pstFrame->s16TempCenti / 100.0f;
}

/**
 * @brief  Wait for the device to become readable.
 *
 * @param  pstCtx     [in] Context (uses its nFd)
 * @param  nTimeoutMs [in] Timeout in milliseconds; <0 means block forever
 *
 * @return 1 readable; 0 timeout; <0 failure (negative errno)
 *
 * @note   Waits only for POLLIN and does not distinguish error bits in revents; actual read errors are reported by the subsequent read/ioctl;
 *         EINTR is treated as a timeout so the upper layer can return to its own loop and check the exit flag after a signal interruption.
 */
static APP_S32 com_imu_inf_wait_readable(com_imu_ctx_t *pstCtx, APP_S32 nTimeoutMs)
{
    struct pollfd stPollFd;
    APP_S32 nRet;

    stPollFd.fd = pstCtx->nFd;
    stPollFd.events = POLLIN;
    stPollFd.revents = 0;

    /* poll returning 0 means timeout; interruption by a signal returns -1/EINTR, also treated as a timeout here */
    nRet = poll(&stPollFd, 1, nTimeoutMs);
    if (nRet > 0) {
        return 1;
    }
    if (nRet == 0) {
        return 0;
    }
    if (errno == EINTR) {
        return 0;
    }
    return -errno;
}

/*==============================================================================
 * SCS3302 adapter
 *============================================================================*/

/**
 * @brief  Read one SCS3302 frame.
 *
 * The driver supports read(), returning one complete ACC+GYR frame (40 bytes) each time,
 * so no ioctl is needed here, avoiding ioctl number drift caused by structure size mismatch.
 *
 * @param  pstCtx     [in]  Context (fd, timestamp configuration, sequence number)
 * @param  pstOut     [out] Output unified frame (at least 1 element)
 * @param  nMax       [in]  Output frame capacity; SCS3302 produces only one frame per call, so it must be >= 1
 * @param  nTimeoutMs [in]  Wait timeout in milliseconds; <0 means block forever
 *
 * @return 1 frame read successfully; 0 timeout/no data; <0 failure (negative errno)
 *
 * @note   This function supports only a single frame and writes at most pstOut[0] per call;
 *         the number of bytes read must equal the structure size, otherwise -EIO is returned to avoid parsing dirty half-frames.
 */
static APP_S32 com_imu_inf_scs3302_read(com_imu_ctx_t *pstCtx, COM_IMU_FRAME_T *pstOut,
                                    APP_S32 nMax, APP_S32 nTimeoutMs)
{
    struct com_imu_scs3302_frame stRaw;
    APP_S32 nRet;
    APP_S32 nReady;

    if (nMax < 1) {
        return -EINVAL;
    }

    /* 1. Wait for data to be ready first, avoiding indefinite blocking in read that cannot respond to exit */
    nReady = com_imu_inf_wait_readable(pstCtx, nTimeoutMs);
    if (nReady <= 0) {
        return nReady;
    }

    /* 2. Read one frame; the driver returns EAGAIN when there is no data in non-blocking mode */
    memset(&stRaw, 0, sizeof(stRaw));
    nRet = (APP_S32)read(pstCtx->nFd, &stRaw, sizeof(stRaw));
    if (nRet < 0) {
        if (errno == EAGAIN || errno == EINTR) {
            return 0;
        }
        return -errno;
    }
    if (nRet != (APP_S32)sizeof(stRaw)) {
        /* The driver should return the whole frame atomically; a short read means an ABI mismatch or misaligned data, so report an error instead of guessing and padding */
        return -EIO;
    }

    /* 3. Timestamp: the driver may provide microseconds or raw Timer64 ticks; the attribute decides the conversion */
    memset(pstOut, 0, sizeof(*pstOut));
    if (pstCtx->stAttr.u32TsTickHz > 0U) {
        /* tick -> microseconds: multiply by 1e6 first, then divide by the frequency, avoiding integer division truncating away the fraction */
        pstOut->u64PtsUs = (APP_U64)((double)stRaw.u64Timestamp * 1000000.0 /
                                      (double)pstCtx->stAttr.u32TsTickHz);
        pstOut->u32Status |= COM_IMU_STATUS_TS_TICK;
    } else {
        pstOut->u64PtsUs = stRaw.u64Timestamp;
    }
    /* Single-frame path: the driver reports one stamp for both axes */
    pstOut->u64AccPtsUs = pstOut->u64PtsUs;
    pstOut->u64GyrPtsUs = pstOut->u64PtsUs;

    /* 4. Driver status bits are passed through in the low 8 bits; bit0 indicates the frame carries a DEN (FSIN) timestamp */
    pstOut->u32Status |= (stRaw.u32Status & 0xFFU);
    if ((stRaw.u32Status & 0x1U) != 0U) {
        pstOut->u32Status |= COM_IMU_STATUS_DEN;
    }

    /* 5. Raw values and temperature */
    pstOut->s16AccX = stRaw.s16AccX;
    pstOut->s16AccY = stRaw.s16AccY;
    pstOut->s16AccZ = stRaw.s16AccZ;
    pstOut->s16GyrX = stRaw.s16GyroX;
    pstOut->s16GyrY = stRaw.s16GyroY;
    pstOut->s16GyrZ = stRaw.s16GyroZ;
    pstOut->s16TempCenti = stRaw.s16TempCenti;
    pstOut->u32Seq = ++pstCtx->u32Seq;

    com_imu_inf_fill_phys(pstCtx, pstOut);

    return 1;
}

/**
 * @brief  Change the SCS3302 ODR at runtime.
 *
 * The driver provides SCS3302_IOC_SET_ODR with two raw register values as parameters.
 *
 * @param  pstCtx [in] Context (fd must be open)
 * @param  nAcc   [in] Accelerometer ODR register value; <0 means leave unchanged
 * @param  nGyr   [in] Gyroscope ODR register value; <0 means leave unchanged
 *
 * @return 0 on success (including 'both unchanged'); <0 failure (negative errno)
 *
 * @note   Register values are passed through to the driver as-is; this layer does no level mapping; refer to the chip datasheet for the encoding.
 */
static APP_S32 com_imu_inf_scs3302_set_odr(com_imu_ctx_t *pstCtx, APP_S32 nAcc, APP_S32 nGyr)
{
    struct com_imu_odr_cfg stCfg;

    if (pstCtx->nFd < 0) {
        return -ENODEV;
    }
    if (nAcc < 0 || nGyr < 0) {
        return 0;                           /* Negative values mean unchanged; return success directly */
    }

    stCfg.u32AccOdr = (APP_U32)nAcc;
    stCfg.u32GyrOdr = (APP_U32)nGyr;

    if (ioctl(pstCtx->nFd, COM_IMU_IOC_SET_ODR, &stCfg) != 0) {
        return -errno;
    }
    return 0;
}

/*==============================================================================
 * BMI088 adapter
 *============================================================================*/

/**
 * @brief  Read one frame in BMI088 legacy mode (synchronous ioctl).
 *
 * The driver returns paired ACC+GYR frames through ioctl GET_FRAME, with timestamps in microseconds (global PTS domain).
 * The timestamp is the midpoint of the whole SPI transaction, with lower precision than the interrupt mode; suitable only for bring-up / comparison.
 *
 * @param  pstCtx     [in]  Context (fd, sequence number)
 * @param  pstOut     [out] Output unified frame (at least 1 element)
 * @param  nMax       [in]  Output frame capacity, must be >= 1
 * @param  nTimeoutMs [in]  Wait timeout in milliseconds; <0 means block forever
 *
 * @return 1 frame read successfully; 0 timeout/no data; <0 failure (negative errno)
 */
static APP_S32 com_imu_inf_bmi088_legacy_read(com_imu_ctx_t *pstCtx, COM_IMU_FRAME_T *pstOut,
                                          APP_S32 nMax, APP_S32 nTimeoutMs)
{
    struct com_imu_bmi088_frame stRaw;
    APP_S32 nReady;

    if (nMax < 1) {
        return -EINVAL;
    }

    /* 1. Wait for data to be ready */
    nReady = com_imu_inf_wait_readable(pstCtx, nTimeoutMs);
    if (nReady <= 0) {
        return nReady;
    }

    /* 2. Fetch one frame */
    memset(&stRaw, 0, sizeof(stRaw));
    if (ioctl(pstCtx->nFd, COM_IMU_BMI088_IOC_GET_FRAME, &stRaw) != 0) {
        /* The driver returns EAGAIN when there is no data; return 0 with timeout semantics; other errors are raised as negative errno */
        if (errno == EAGAIN || errno == EINTR) {
            return 0;
        }
        return -errno;
    }

    /* 3. The driver already provides a microsecond timestamp; use it directly */
    memset(pstOut, 0, sizeof(*pstOut));
    pstOut->u64PtsUs = stRaw.u64TimestampUs;
    pstOut->u64AccPtsUs = pstOut->u64PtsUs;
    pstOut->u64GyrPtsUs = pstOut->u64PtsUs;
    pstOut->u32Status = stRaw.u32Status & 0xFFU;

    /* 4. Raw values and temperature */
    pstOut->s16AccX = stRaw.s16AccX;
    pstOut->s16AccY = stRaw.s16AccY;
    pstOut->s16AccZ = stRaw.s16AccZ;
    pstOut->s16GyrX = stRaw.s16GyroX;
    pstOut->s16GyrY = stRaw.s16GyroY;
    pstOut->s16GyrZ = stRaw.s16GyroZ;
    pstOut->s16TempCenti = stRaw.s16TempCenti;
    pstOut->u32Seq = ++pstCtx->u32Seq;

    com_imu_inf_fill_phys(pstCtx, pstOut);

    return 1;
}

/*==============================================================================
 * BMI088 IRQ capture diagnostic switch (used only by this function)
 *
 *   READ_DATA_OUT_IMD = 1:
 *     Output and return each ACC/GYR sample immediately on read, without waiting for the other channel to pair.
 *     The PTS uses the sample's own DRDY timestamp, for measuring the us-level latency of a single channel
 *     from 'DRDY interrupt -> user-space read() return'.
 *     Note: in this mode two samples are output every 5ms, so the upper layer's ODR shows about 400Hz.
 *
 *   READ_DATA_OUT_IMD = 0: normal paired output (default, production behavior).
 *============================================================================*/
#ifndef READ_DATA_OUT_IMD
/* Production default: pair ACC/GYR into one frame per DRDY. Set to 1 only for
 * single-channel latency debugging (that mode emits RAW_ACC/RAW_GYR frames and
 * doubles the apparent ODR: ACC 400Hz + GYR 400Hz -> 800 frames/s). */
#define READ_DATA_OUT_IMD   0
#endif

/**
 * @brief  BMI088 interrupt-mode read: poll + read single-channel samples, output one frame after a pair is complete.
 *
 * The driver records the PTS in the top half of each DRDY interrupt and reads that channel in the bottom half into a kfifo;
 * read() returns one 32-byte sample each time, type distinguishes accelerometer / gyroscope, and each channel carries its own timestamp.
 * Samples are queued per axis (COM_IMU_IRQ_PENDING_MAX each) and paired by nearest timestamp: the head ACC sample is the
 * reference, and it is paired with the head GYR sample when |gyr_pts - acc_pts| <= u32IrqMatchTolUs (half a sample period,
 * 1250us at 400Hz). A sample that can no longer fall inside that window is dropped and pairing continues. The output frame
 * PTS is the ACC DRDY instant, so the frame timeline does not depend on the DRDY phase difference between the two axes.
 *
 * @param  pstCtx     [in]  Context (fd, pending per-axis sample queues, sequence number)
 * @param  pstOut     [out] Frame array, length at least nMax
 * @param  nMax       [in]  Maximum frames to output this time, >0
 * @param  nTimeoutMs [in]  First-frame wait timeout in milliseconds; <0 means block forever
 *
 * @return >0 actual number of pairs output; 0 timeout/no data; <0 failure (negative errno)
 *
 * @note   Only the first frame waits with nTimeoutMs; afterwards samples already in the FIFO are drained with a 0 timeout
 *         as much as possible, preventing a batch of backlog data from being fragmented by timeouts;
 *         a full per-axis queue drops its oldest sample instead of blocking, and the drop is counted in pair_drops.
 */
/* After the FIFO is drained, wait this long (milliseconds) for the partner axis so a pair is
 * completed inside the same call instead of across calls; a cross-call pair shows up as one
 * extra sample period of ACC/GYR offset. */
#define COM_IMU_PAIR_WAIT_MS   3

/* Raw per-axis PTS period accounting, called on every sample the driver delivers.
 * Pairing may drop surplus ACC samples afterwards; they still count here, so the reported
 * period reflects the sensor timing rather than the pairing decisions. */
static APP_VOID com_imu_inf_pts_period_update(COM_IMU_PTS_PERIOD_T *pstPeriod,
                                         APP_U64 *pu64PrevUs, APP_U64 u64PtsUs)
{
    APP_U64 u64DtUs;

    if (0 == u64PtsUs) {
        return;
    }
    if (0 != *pu64PrevUs && u64PtsUs > *pu64PrevUs) {
        u64DtUs = u64PtsUs - *pu64PrevUs;
        if (u64DtUs > 0xFFFFFFFFULL) {
            u64DtUs = 0xFFFFFFFFULL;
        }
        pstPeriod->u32LastUs = (APP_U32)u64DtUs;
        if (0 == pstPeriod->u32Samples || (APP_U32)u64DtUs < pstPeriod->u32MinUs) {
            pstPeriod->u32MinUs = (APP_U32)u64DtUs;
        }
        if ((APP_U32)u64DtUs > pstPeriod->u32MaxUs) {
            pstPeriod->u32MaxUs = (APP_U32)u64DtUs;
        }
        pstPeriod->u32Samples++;
        if (pstPeriod->u32Samples >= COM_IMU_PTS_PERIOD_WINDOW) {
            pstPeriod->u32LastCount = pstPeriod->u32Samples;
            pstPeriod->u32LastMinUs = pstPeriod->u32MinUs;
            pstPeriod->u32LastMaxUs = pstPeriod->u32MaxUs;
            pstPeriod->u32Samples   = 0;
            pstPeriod->u32MinUs     = 0;
            pstPeriod->u32MaxUs     = 0;
        }
    }
    *pu64PrevUs = u64PtsUs;
}
/*==============================================================================
 * BMI088 IRQ-mode helpers: per-axis queues and frame assembly
 *============================================================================*/

/**
 * @brief Push one single-axis sample into its per-axis queue.
 *
 * A full queue drops its oldest sample instead of blocking the reader. The raw PTS period is
 * accounted here, before pairing may drop the sample, so the reported period reflects the
 * sensor timing rather than the pairing decisions.
 */
static APP_VOID com_imu_inf_irq_push(com_imu_ctx_t *pstCtx, APP_BOOL bAcc,
                                const struct com_imu_bmi088_sample_v2 *pstSample)
{
    com_imu_irq_item_t *pQueue  = bAcc ? pstCtx->u.irq.astAcc : pstCtx->u.irq.astGyr;
    APP_U32             *pu32Cnt = bAcc ? &pstCtx->u.irq.u32AccCnt : &pstCtx->u.irq.u32GyrCnt;

    if (*pu32Cnt >= (APP_U32)COM_IMU_IRQ_PENDING_MAX) {
        (void)memmove(&pQueue[0], &pQueue[1],
                      sizeof(pQueue[0]) * (COM_IMU_IRQ_PENDING_MAX - 1));
        (*pu32Cnt)--;
        pstCtx->u64IrqPairDrops++;
    }

    pQueue[*pu32Cnt].u64TsUs      = pstSample->u64TimestampUs;
    pQueue[*pu32Cnt].s16X         = pstSample->s16X;
    pQueue[*pu32Cnt].s16Y         = pstSample->s16Y;
    pQueue[*pu32Cnt].s16Z         = pstSample->s16Z;
    pQueue[*pu32Cnt].s16TempCenti = bAcc ? pstSample->s16TempCenti : 0;
    (*pu32Cnt)++;

    if (bAcc) {
        com_imu_inf_pts_period_update(&pstCtx->stAccPeriod, &pstCtx->u64AccPrevPtsUs,
                                  pstSample->u64TimestampUs);
    } else {
        com_imu_inf_pts_period_update(&pstCtx->stGyrPeriod, &pstCtx->u64GyrPrevPtsUs,
                                  pstSample->u64TimestampUs);
    }
}

/**
 * @brief Pop the oldest sample of one axis.
 */
static APP_VOID com_imu_inf_irq_pop(com_imu_ctx_t *pstCtx, APP_BOOL bAcc)
{
    com_imu_irq_item_t *pQueue  = bAcc ? pstCtx->u.irq.astAcc : pstCtx->u.irq.astGyr;
    APP_U32             *pu32Cnt = bAcc ? &pstCtx->u.irq.u32AccCnt : &pstCtx->u.irq.u32GyrCnt;

    if (*pu32Cnt > 0) {
        (void)memmove(&pQueue[0], &pQueue[1],
                      sizeof(pQueue[0]) * (COM_IMU_IRQ_PENDING_MAX - 1));
        (*pu32Cnt)--;
    }
}

/**
 * @brief Fill one output frame from a matched ACC/GYR pair.
 *
 * The frame timestamp is the ACC DRDY instant (the pairing reference); the raw per-axis instants
 * are kept in u64AccPtsUs/u64GyrPtsUs for the upper-layer monitors. The pairing deviation is
 * recorded here so callers do not have to repeat the bookkeeping.
 */
static APP_VOID com_imu_inf_irq_emit(com_imu_ctx_t *pstCtx,
                                const com_imu_irq_item_t *pstAcc,
                                const com_imu_irq_item_t *pstGyr,
                                COM_IMU_FRAME_T *pstOut)
{
    const APP_S64 s64Delta    = (APP_S64)pstAcc->u64TsUs - (APP_S64)pstGyr->u64TsUs;
    const APP_S64 s64AbsDelta = (s64Delta < 0) ? -s64Delta : s64Delta;

    if (s64AbsDelta > (APP_S64)pstCtx->u32IrqPairDeltaMaxUs) {
        pstCtx->u32IrqPairDeltaMaxUs = (APP_U32)s64AbsDelta;
    }
    pstCtx->u32IrqPairDeltaLastUs = (APP_U32)s64AbsDelta;

    memset(pstOut, 0, sizeof(*pstOut));
    /* Output PTS uses GYR (the slower/reference axis), consistent with FIFO mode. */
    pstOut->u64PtsUs     = pstGyr->u64TsUs;
    pstOut->u64AccPtsUs  = pstAcc->u64TsUs;
    pstOut->u64GyrPtsUs  = pstGyr->u64TsUs;
    pstOut->u32Status    = COM_IMU_STATUS_TS_IRQ;
    pstOut->s16AccX      = pstAcc->s16X;
    pstOut->s16AccY      = pstAcc->s16Y;
    pstOut->s16AccZ      = pstAcc->s16Z;
    pstOut->s16GyrX      = pstGyr->s16X;
    pstOut->s16GyrY      = pstGyr->s16Y;
    pstOut->s16GyrZ      = pstGyr->s16Z;
    pstOut->s16TempCenti = pstAcc->s16TempCenti;
    pstOut->u32Seq       = ++pstCtx->u32Seq;

    com_imu_inf_fill_phys(pstCtx, pstOut);
}

#if READ_DATA_OUT_IMD
/**
 * @brief Single-channel diagnostic output: one sample per call, no ACC/GYR pairing.
 *
 * The PTS is the sample's own DRDY instant, directly reflecting single-channel
 * interrupt-to-read latency.
 */
static APP_S32 com_imu_inf_irq_emit_single(com_imu_ctx_t *pstCtx,
                                      const struct com_imu_bmi088_sample_v2 *pstSample,
                                      COM_IMU_FRAME_T *pstOut)
{
    memset(pstOut, 0, sizeof(*pstOut));
    pstOut->u64PtsUs    = pstSample->u64TimestampUs;
    pstOut->u64AccPtsUs = pstSample->u64TimestampUs;
    pstOut->u64GyrPtsUs = pstSample->u64TimestampUs;
    pstOut->u32Seq      = ++pstCtx->u32Seq;

    if (COM_IMU_BMI088_SAMPLE_TYPE_ACCEL == pstSample->u32Type) {
        pstOut->s16AccX      = pstSample->s16X;
        pstOut->s16AccY      = pstSample->s16Y;
        pstOut->s16AccZ      = pstSample->s16Z;
        pstOut->s16TempCenti = pstSample->s16TempCenti;
        pstOut->u32Status    = COM_IMU_STATUS_TS_IRQ | COM_IMU_STATUS_RAW_ACC;
    } else {
        pstOut->s16GyrX   = pstSample->s16X;
        pstOut->s16GyrY   = pstSample->s16Y;
        pstOut->s16GyrZ   = pstSample->s16Z;
        pstOut->u32Status = COM_IMU_STATUS_TS_IRQ | COM_IMU_STATUS_RAW_GYR;
    }

    com_imu_inf_fill_phys(pstCtx, pstOut);
    return 1;
}
#endif


static APP_S32 com_imu_inf_bmi088_irq_read(com_imu_ctx_t *pstCtx, COM_IMU_FRAME_T *pstOut,
                                       APP_S32 nMax, APP_S32 nTimeoutMs)
{
    struct com_imu_bmi088_sample_v2 stSample;
    APP_S32 nOut         = 0;
    APP_S32 nReady;
    APP_S32 nRet;
    APP_S32 nEmptyPolls  = 0;
    APP_U32 u32Collected = 0;

    if (nMax < 1) {
        return -EINVAL;
    }

    /* Phase 1: collect every readable sample into the per-axis queues.
     * Pairing is deferred to phase 2 so a sample left over at the end of one call is never
     * matched against the partner of the next call (that showed up as a one-call-interval offset). */
    for (;;) {
        /* First sample of the call waits for the caller's timeout. Afterwards wait only when
         * exactly one axis still holds samples (its partner is missing); a fixed wait here would
         * cap the consumer at the producer rate and a backlog could never be worked off. */
        const APP_BOOL bWaitingPartner =
            (0 == pstCtx->u.irq.u32AccCnt) != (0 == pstCtx->u.irq.u32GyrCnt);
        const APP_S32 s32WaitMs = (0 == u32Collected) ? nTimeoutMs
                                                     : (bWaitingPartner ? COM_IMU_PAIR_WAIT_MS : 0);

        nReady = com_imu_inf_wait_readable(pstCtx, s32WaitMs);
        if (nReady <= 0) {
            break;
        }

        memset(&stSample, 0, sizeof(stSample));
        nRet = (APP_S32)read(pstCtx->nFd, &stSample, sizeof(stSample));
        if (nRet < 0) {
            if (errno == EAGAIN || errno == EINTR) {
                if (++nEmptyPolls > 2) {
                    break;
                }
                continue;
            }
            if (0 == pstCtx->u.irq.u32AccCnt && 0 == pstCtx->u.irq.u32GyrCnt) {
                return -errno;
            }
            break;
        }
        nEmptyPolls = 0;
        u32Collected++;
        if (nRet != (APP_S32)sizeof(stSample)) {
            /* The driver guarantees whole-sample returns; a short read means an ABI mismatch. */
            break;
        }

#if READ_DATA_OUT_IMD
        if (stSample.u32Type == COM_IMU_BMI088_SAMPLE_TYPE_ACCEL ||
            stSample.u32Type == COM_IMU_BMI088_SAMPLE_TYPE_GYRO) {
            return com_imu_inf_irq_emit_single(pstCtx, &stSample, &pstOut[0]);
        }
#else
        if (stSample.u32Type == COM_IMU_BMI088_SAMPLE_TYPE_ACCEL) {
            com_imu_inf_irq_push(pstCtx, APP_TRUE, &stSample);
        } else if (stSample.u32Type == COM_IMU_BMI088_SAMPLE_TYPE_GYRO) {
            com_imu_inf_irq_push(pstCtx, APP_FALSE, &stSample);
        } else {
            continue;   /* Unknown type: ignore without touching the queues */
        }

        /* Stop collecting once either queue is full: phase 2 makes room. */
        if (pstCtx->u.irq.u32AccCnt >= (APP_U32)COM_IMU_IRQ_PENDING_MAX ||
            pstCtx->u.irq.u32GyrCnt >= (APP_U32)COM_IMU_IRQ_PENDING_MAX) {
            break;
        }
#endif
    }

    /* Phase 2: pair with GYR as the reference. Both queues are time-ordered, so the head pair
     * is the nearest available pair. GYR is the slower axis (measured ~399Hz vs ~404Hz for ACC),
     * so dropping the surplus ACC keeps every GYR sample used. A sample outside the window can
     * never match a later sample of the other axis and is dropped; leftovers stay queued for the
     * next call instead of being paired across calls. */
    while (nOut < nMax && pstCtx->u.irq.u32AccCnt > 0 && pstCtx->u.irq.u32GyrCnt > 0) {
        const APP_S64 s64Delta = (APP_S64)pstCtx->u.irq.astAcc[0].u64TsUs -
                                (APP_S64)pstCtx->u.irq.astGyr[0].u64TsUs;
        const APP_S64 s64Tol   = (APP_S64)pstCtx->u32IrqMatchTolUs;

        if (s64Tol > 0 && s64Delta < -s64Tol) {
            com_imu_inf_irq_pop(pstCtx, APP_TRUE);       /* Surplus ACC: nothing can match it */
            pstCtx->u64IrqPairDrops++;
            continue;
        }
        if (s64Tol > 0 && s64Delta > s64Tol) {
            com_imu_inf_irq_pop(pstCtx, APP_FALSE);      /* GYR is older than any pending ACC */
            pstCtx->u64IrqPairDrops++;
            continue;
        }

        /* ODR query succeeded but returned zero: the driver data is not trustworthy. */
        if (pstCtx->bOdrQueried && !pstCtx->bOdrValid) {
            pstCtx->u64OdrInvalidFrames++;
            com_imu_inf_irq_pop(pstCtx, APP_TRUE);
            com_imu_inf_irq_pop(pstCtx, APP_FALSE);
            continue;
        }

        /* All-zero filter: count each axis, drop the pair only when both are zero.
         * A single-axis zero can be legitimate (stationary gyro, quantized axis). */
        {
            const com_imu_irq_item_t *pstAcc = &pstCtx->u.irq.astAcc[0];
            const com_imu_irq_item_t *pstGyr = &pstCtx->u.irq.astGyr[0];
            const APP_BOOL bAccZero = (0 == pstAcc->s16X && 0 == pstAcc->s16Y && 0 == pstAcc->s16Z);
            const APP_BOOL bGyrZero = (0 == pstGyr->s16X && 0 == pstGyr->s16Y && 0 == pstGyr->s16Z);

            if (bAccZero) {
                pstCtx->u64ZeroAccFrames++;
            }
            if (bGyrZero) {
                pstCtx->u64ZeroGyrFrames++;
            }
            if (bAccZero && bGyrZero) {
                pstCtx->u64ZeroFilteredFrames++;
                com_imu_inf_irq_pop(pstCtx, APP_TRUE);
                com_imu_inf_irq_pop(pstCtx, APP_FALSE);
                continue;
            }
        }

        com_imu_inf_irq_emit(pstCtx, &pstCtx->u.irq.astAcc[0], &pstCtx->u.irq.astGyr[0], &pstOut[nOut]);
        com_imu_inf_irq_pop(pstCtx, APP_TRUE);
        com_imu_inf_irq_pop(pstCtx, APP_FALSE);
        nOut++;
    }

    return nOut;
}

/**
 * @brief  Sort FIFO samples by timestamp in ascending order (insertion sort; the sample count is small).
 *
 * @param  pstItem [in,out] Sample array
 * @param  nCount  [in]     Number of samples
 *
 * @return No return value.
 */
static void com_imu_inf_fifo_sort(com_imu_fifo_item_t *pstItem, APP_U32 nCount)
{
    APP_U32 i;
    APP_U32 j;

    for (i = 1; i < nCount; i++) {
        com_imu_fifo_item_t stTmp = pstItem[i];

        j = i;
        while (j > 0 && pstItem[j - 1].u64TsUs > stTmp.u64TsUs) {
            pstItem[j] = pstItem[j - 1];
            j--;
        }
        pstItem[j] = stTmp;
    }
}

/**
 * @brief  BMI088 FIFO-mode read: fetch single-channel samples in batches, separate by type, and pair by timestamp.
 *
 * The driver pushes samples produced by each DRDY interrupt (ACC or GYR, each with its own timestamp) into a kfifo.
 * This function reads multiple frames at once, first splits them into ACC/GYR groups by type, sorts each by timestamp,
 * and then pairs nearest neighbors with two pointers: only a time difference within u32IrqMatchTolUs
 * (one ODR period, same window as IRQ) is considered a pair from the same instant; unmatched old
 * samples are counted in pair_drops and dropped, and unpaired samples at the tail are cached for the next batch.
 *
 * @param  pstCtx     [in]  Context (fd, cross-batch cache, sequence number)
 * @param  pstOut     [out] Frame array, length at least nMax
 * @param  nMax       [in]  Maximum number of pairs to output this time, >0
 * @param  nTimeoutMs [in]  Wait timeout in milliseconds; <0 means block forever
 *
 * @return >0 actual number of pairs output; 0 timeout/no pairable samples in this batch; <0 failure (negative errno)
 */
static APP_S32 com_imu_inf_bmi088_fifo_read(com_imu_ctx_t *pstCtx, COM_IMU_FRAME_T *pstOut,
                                        APP_S32 nMax, APP_S32 nTimeoutMs)
{
    com_imu_fifo_item_t astAcc[COM_IMU_FIFO_BATCH_MAX + COM_IMU_FIFO_PENDING_MAX];
    com_imu_fifo_item_t astGyr[COM_IMU_FIFO_BATCH_MAX + COM_IMU_FIFO_PENDING_MAX];
    const struct com_imu_bmi088_sample_v2 *pstSamples;
    APP_U32 u32AccCnt;
    APP_U32 u32GyrCnt;
    APP_U32 u32SampleCnt;
    APP_U32 u32Idx;
    APP_U32 u32ReadMax;
    APP_U32 u32Keep;
    APP_S32  nReady;
    APP_S32  nRet;
    APP_S32  nOut = 0;
    APP_BOOL bPairCached = APP_FALSE;
    APP_U32  u32NewAccStart;
    APP_U32  u32NewGyrStart;

    if (nMax < 1) {
        return -EINVAL;
    }
    if (nMax > COM_IMU_FRAME_MAX) {
        nMax = COM_IMU_FRAME_MAX;
    }

    /* 1. Load the cached unpaired samples first. When BOTH axes already hold samples we pair and
     *    return WITHOUT waiting for new driver data — otherwise a cache that already contains complete
     *    pairs would block/timeout until the driver produces more. Only when nothing is pairable do we
     *    fall through to the driver wait/read path. */
load_pending:
    u32AccCnt = pstCtx->u.fifo.u32AccCnt;
    u32GyrCnt = pstCtx->u.fifo.u32GyrCnt;
    if (u32AccCnt > COM_IMU_FIFO_PENDING_MAX) {
        u32AccCnt = COM_IMU_FIFO_PENDING_MAX;
    }
    if (u32GyrCnt > COM_IMU_FIFO_PENDING_MAX) {
        u32GyrCnt = COM_IMU_FIFO_PENDING_MAX;
    }
    memcpy(astAcc, pstCtx->u.fifo.astAcc, u32AccCnt * sizeof(astAcc[0]));
    memcpy(astGyr, pstCtx->u.fifo.astGyr, u32GyrCnt * sizeof(astGyr[0]));
    u32NewAccStart = u32AccCnt;      /* freshly-read samples start here (period stats range) */
    u32NewGyrStart = u32GyrCnt;

    bPairCached = (u32AccCnt > 0 && u32GyrCnt > 0);
    if (bPairCached) {
        goto pair_samples;           /* pair the cache now, do not wait for the driver */
    }

    /* 2. Wait for the first batch of data to be ready */
    nReady = com_imu_inf_wait_readable(pstCtx, nTimeoutMs);
    if (nReady <= 0) {
        return nReady;
    }

    /* 3. Drain the FIFO in a single batch. The driver returns as many whole v2 samples as the buffer holds
     *    (up to nMax*2 single-channel samples, just enough for nMax pairs), so one read() clears the backlog
     *    accumulated since the last poll instead of fetching one sample at a time. */
    if (pstCtx->pu8ReadBuf == NULL || pstCtx->u32ReadBufSize < sizeof(struct com_imu_bmi088_sample_v2)) {
        return -ENOMEM;
    }
    u32ReadMax = (APP_U32)nMax * 2U;
    if (u32ReadMax > COM_IMU_FIFO_BATCH_MAX) {
        u32ReadMax = COM_IMU_FIFO_BATCH_MAX;
    }
    if (u32ReadMax * (APP_U32)sizeof(struct com_imu_bmi088_sample_v2) > pstCtx->u32ReadBufSize) {
        u32ReadMax = pstCtx->u32ReadBufSize / (APP_U32)sizeof(struct com_imu_bmi088_sample_v2);
    }
    if (0 == u32ReadMax) {
        return -ENOMEM;
    }

    memset(pstCtx->pu8ReadBuf, 0, pstCtx->u32ReadBufSize);
    nRet = (APP_S32)read(pstCtx->nFd, pstCtx->pu8ReadBuf,
                        (size_t)u32ReadMax * sizeof(struct com_imu_bmi088_sample_v2));
    if (nRet < 0) {
        if (errno == EAGAIN || errno == EINTR) {
            return 0;
        }
        return -errno;
    }
    if (nRet == 0) {
        /* poll reports readable but read has no data (taken by another consumer): no frame this round */
        return 0;
    }
    if ((nRet % (APP_S32)sizeof(struct com_imu_bmi088_sample_v2)) != 0) {
        /* The driver returns whole samples; a short read means the ABI and the user-space structure disagree */
        return -EIO;
    }

    pstSamples = (const struct com_imu_bmi088_sample_v2 *)pstCtx->pu8ReadBuf;
    u32SampleCnt = (APP_U32)nRet / (APP_U32)sizeof(struct com_imu_bmi088_sample_v2);
    for (u32Idx = 0; u32Idx < u32SampleCnt; u32Idx++) {
        const struct com_imu_bmi088_sample_v2 *pstSample = &pstSamples[u32Idx];

        if (pstSample->u32Type == COM_IMU_BMI088_SAMPLE_TYPE_ACCEL) {
            if (u32AccCnt >= (APP_U32)(sizeof(astAcc) / sizeof(astAcc[0]))) {
                break;
            }
            astAcc[u32AccCnt].u64TsUs       = pstSample->u64TimestampUs;
            astAcc[u32AccCnt].s16X          = pstSample->s16X;
            astAcc[u32AccCnt].s16Y          = pstSample->s16Y;
            astAcc[u32AccCnt].s16Z          = pstSample->s16Z;
            astAcc[u32AccCnt].s16TempCenti  = pstSample->s16TempCenti;
            u32AccCnt++;
        } else if (pstSample->u32Type == COM_IMU_BMI088_SAMPLE_TYPE_GYRO) {
            if (u32GyrCnt >= (APP_U32)(sizeof(astGyr) / sizeof(astGyr[0]))) {
                break;
            }
            astGyr[u32GyrCnt].u64TsUs       = pstSample->u64TimestampUs;
            astGyr[u32GyrCnt].s16X          = pstSample->s16X;
            astGyr[u32GyrCnt].s16Y          = pstSample->s16Y;
            astGyr[u32GyrCnt].s16Z          = pstSample->s16Z;
            astGyr[u32GyrCnt].s16TempCenti  = 0;
            u32GyrCnt++;
        } else {
            /* Unknown type: skip */
            continue;
        }
    }

    /* 4. Sort the two channels by timestamp and then perform nearest-neighbor pairing */
pair_samples:
    com_imu_inf_fifo_sort(astAcc, u32AccCnt);
    com_imu_inf_fifo_sort(astGyr, u32GyrCnt);

    /* Raw per-axis PTS period for imu_write_pts, computed AFTER sorting so an out-of-order batch
     * still reports the true sampling interval. Only the freshly read range [start,cnt) is counted,
     * so cached tail samples are never double-counted. */
    for (u32Idx = u32NewAccStart; u32Idx < u32AccCnt; u32Idx++) {
        if (astAcc[u32Idx].u64TsUs > pstCtx->u64AccPrevPtsUs) {
            com_imu_inf_pts_period_update(&pstCtx->stAccPeriod, &pstCtx->u64AccPrevPtsUs,
                                      astAcc[u32Idx].u64TsUs);
        }
    }
    for (u32Idx = u32NewGyrStart; u32Idx < u32GyrCnt; u32Idx++) {
        if (astGyr[u32Idx].u64TsUs > pstCtx->u64GyrPrevPtsUs) {
            com_imu_inf_pts_period_update(&pstCtx->stGyrPeriod, &pstCtx->u64GyrPrevPtsUs,
                                      astGyr[u32Idx].u64TsUs);
        }
    }

    {
        APP_U32 i = 0;
        APP_U32 j = 0;

        while (i < u32AccCnt && j < u32GyrCnt && nOut < nMax) {
            APP_S64 s64Delta = (APP_S64)astAcc[i].u64TsUs - (APP_S64)astGyr[j].u64TsUs;
            APP_S64 s64Tol   = (APP_S64)pstCtx->u32IrqMatchTolUs;   /* one period, same as IRQ */

            if (s64Tol > 0 && s64Delta < -s64Tol) {
                /* ACC older than any pending GYR: can never be paired */
                i++;
                pstCtx->u64IrqPairDrops++;
                continue;
            }
            if (s64Tol > 0 && s64Delta > s64Tol) {
                /* GYR older than any pending ACC: can never be paired */
                j++;
                pstCtx->u64IrqPairDrops++;
                continue;
            }

            /* All-zero filter (same rule as IRQ): count each axis, drop the pair only when BOTH
             * are zero (a single zero axis is legitimate, e.g. a stationary gyro). */
            {
                const com_imu_fifo_item_t *pstAcc = &astAcc[i];
                const com_imu_fifo_item_t *pstGyr = &astGyr[j];
                const APP_BOOL bAccZero = (0 == pstAcc->s16X && 0 == pstAcc->s16Y && 0 == pstAcc->s16Z);
                const APP_BOOL bGyrZero = (0 == pstGyr->s16X && 0 == pstGyr->s16Y && 0 == pstGyr->s16Z);

                if (bAccZero) {
                    pstCtx->u64ZeroAccFrames++;
                }
                if (bGyrZero) {
                    pstCtx->u64ZeroGyrFrames++;
                }
                if (bAccZero && bGyrZero) {
                    pstCtx->u64ZeroFilteredFrames++;
                    i++;
                    j++;
                    continue;
                }
            }

            /* ACC/GYR PTS delta statistics (same as IRQ). */
            {
                APP_U32 u32Abs = (APP_U32)((s64Delta < 0) ? -s64Delta : s64Delta);

                if (u32Abs > pstCtx->u32IrqPairDeltaMaxUs) {
                    pstCtx->u32IrqPairDeltaMaxUs = u32Abs;
                }
                pstCtx->u32IrqPairDeltaLastUs = u32Abs;
            }

            memset(&pstOut[nOut], 0, sizeof(pstOut[nOut]));
            /* Use GYR as the frame PTS (slower/reference axis) rather than averaging ACC+GYR. */
            pstOut[nOut].u64PtsUs      = astGyr[j].u64TsUs;
            pstOut[nOut].u64AccPtsUs   = astAcc[i].u64TsUs;
            pstOut[nOut].u64GyrPtsUs   = astGyr[j].u64TsUs;
            pstOut[nOut].u32Status     = COM_IMU_STATUS_TS_FIFO;
            pstOut[nOut].s16AccX       = astAcc[i].s16X;
            pstOut[nOut].s16AccY       = astAcc[i].s16Y;
            pstOut[nOut].s16AccZ       = astAcc[i].s16Z;
            pstOut[nOut].s16GyrX       = astGyr[j].s16X;
            pstOut[nOut].s16GyrY       = astGyr[j].s16Y;
            pstOut[nOut].s16GyrZ       = astGyr[j].s16Z;
            pstOut[nOut].s16TempCenti  = astAcc[i].s16TempCenti;
            pstOut[nOut].u32Seq        = ++pstCtx->u32Seq;

            com_imu_inf_fill_phys(pstCtx, &pstOut[nOut]);
            nOut++;
            i++;
            j++;
        }

        /* 5. Cache unpaired tail samples for the next batch; when the cache limit is exceeded, keep the oldest frames */
        u32Keep = u32AccCnt - i;
        if (u32Keep > COM_IMU_FIFO_PENDING_MAX) {
            u32Keep = COM_IMU_FIFO_PENDING_MAX;
        }
        pstCtx->u.fifo.u32AccCnt = u32Keep;
        memcpy(pstCtx->u.fifo.astAcc, &astAcc[i], u32Keep * sizeof(astAcc[0]));

        u32Keep = u32GyrCnt - j;
        if (u32Keep > COM_IMU_FIFO_PENDING_MAX) {
            u32Keep = COM_IMU_FIFO_PENDING_MAX;
        }
        pstCtx->u.fifo.u32GyrCnt = u32Keep;
        memcpy(pstCtx->u.fifo.astGyr, &astGyr[j], u32Keep * sizeof(astGyr[0]));
    }

    /* Entered from the cached path but paired nothing (all dropped by window/zero filter): the cache
     * shrank, so fall through to the normal driver wait/read path instead of returning empty. */
    if (bPairCached && nOut == 0) {
        goto load_pending;
    }

    return nOut;
}

/**
 * @brief  BMI088 unified read entry: dispatch according to the capture method in the attributes.
 *
 * @param  pstCtx     [in] Context
 * @param  pstOut     [out] Frame array
 * @param  nMax       [in] Output capacity
 * @param  nTimeoutMs [in] First-frame wait timeout
 *
 * @return Same as the corresponding concrete implementation.
 */
static APP_S32 com_imu_inf_bmi088_read(com_imu_ctx_t *pstCtx, COM_IMU_FRAME_T *pstOut,
                                  APP_S32 nMax, APP_S32 nTimeoutMs)
{
    if (pstCtx->stAttr.eMode == COM_IMU_MODE_FIFO) {
        return com_imu_inf_bmi088_fifo_read(pstCtx, pstOut, nMax, nTimeoutMs);
    }
    if (pstCtx->stAttr.eMode == COM_IMU_MODE_IRQ) {
        return com_imu_inf_bmi088_irq_read(pstCtx, pstOut, nMax, nTimeoutMs);
    }
    return com_imu_inf_bmi088_legacy_read(pstCtx, pstOut, nMax, nTimeoutMs);
}

/**
 * @brief  Change the BMI088 ODR at runtime.
 *
 * The driver provides BMI088_IOC_SET_ODR with parameters consistent with SCS3302 (two u32).
 *
 * @param  pstCtx [in] Context (fd must be open)
 * @param  nAcc   [in] Accelerometer ODR register value; <0 means leave unchanged
 * @param  nGyr   [in] Gyroscope ODR register value; <0 means leave unchanged
 *
 * @return 0 on success (including 'both unchanged'); <0 failure (negative errno)
 *
 * @note   BMI088 and SCS3302 share the same ioctl number and parameter structure, so com_imu_odr_cfg is shared.
 */
static APP_S32 com_imu_inf_bmi088_set_odr(com_imu_ctx_t *pstCtx, APP_S32 nAcc, APP_S32 nGyr)
{
    struct com_imu_odr_cfg stCfg;

    if (pstCtx->nFd < 0) {
        return -ENODEV;
    }

    /* FIFO mode: the driver programs the ODR at insmod time (fifo_acc_odr_hz / fifo_gyr_odr_hz) and rejects SET_ODR
     * with EBUSY. Report ENOTSUP so com_imu_inf_start keeps the driver configuration instead of failing. */
    if (pstCtx->stAttr.eMode == COM_IMU_MODE_FIFO) {
        APP_LOG_WAR("[%s] FIFO mode: ODR is fixed by the ax_bmi088_spi module parameters, ini ODR ignored",
                    COM_IMU_NAME(pstCtx));
        return -ENOTSUP;
    }

    if (nAcc < 0 || nGyr < 0) {
        return 0;                           /* Negative values mean unchanged; return success directly */
    }

    stCfg.u32AccOdr = (APP_U32)nAcc;
    stCfg.u32GyrOdr = (APP_U32)nGyr;

    if (ioctl(pstCtx->nFd, COM_IMU_IOC_SET_ODR, &stCfg) != 0) {
        return -errno;
    }
    return 0;
}

/* BMI088 full scale by GET_CONF code: acc_fs 5..8 = 3/6/12/24 g, gyr_fs 1..5 = 2000..125 dps.
 * Index 0..4 are the ICM45686 acc codes, kept here so one table covers the shared numbering. */
static const APP_F32 g_afBmi088AccFsG[] = { 32.0f, 16.0f, 8.0f, 4.0f, 2.0f, 3.0f, 6.0f, 12.0f, 24.0f };
static const APP_F32 g_afBmi088GyrFsDps[] = { 0.0f, 2000.0f, 1000.0f, 500.0f, 250.0f, 125.0f };

/* LEGACY fallback tables. Used only when the driver lacks BMI088_IOC_GET_RATES, i.e. on AXPs whose
 * ax_bmi088_spi.ko predates the real-rate ioctl. Register-code ordering matches the BMI088 ACC_CONF /
 * GYRO_BANDWIDTH fields and the values mirror the driver's micro-Hz tables, so the fallback agrees
 * with GET_RATES (12.5 Hz shows as 12 after integer truncation).
 *
 * TODO(cleanup): remove these two helpers together with the GET_STATS fallback in
 * com_imu_inf_bmi088_open() once every supported AXP ships a driver that implements GET_RATES. */
static APP_U32 com_imu_inf_bmi088_acc_odr_hz(APP_U32 u32Reg)
{
    switch (u32Reg) {
    case 0x05: return 13;   /* 12.5 Hz, rounded as in GET_RATES (12500000 uHz -> 13) */
    case 0x06: return 25;
    case 0x07: return 50;
    case 0x08: return 100;
    case 0x09: return 200;
    case 0x0A: return 400;
    case 0x0B: return 800;
    case 0x0C: return 1600;
    default:   return 0;
    }
}

static APP_U32 com_imu_inf_bmi088_gyr_odr_hz(APP_U32 u32Reg)
{
    static const APP_U32 au32Hz[] = { 2000, 2000, 1000, 400, 200, 100, 200, 100 };

    return (u32Reg < (APP_U32)(sizeof(au32Hz) / sizeof(au32Hz[0]))) ? au32Hz[u32Reg] : 0;
}

/**
 * @brief  Read the BMI088 runtime range and correct the conversion factors.
 *
 * @param  pstCtx [in] Context (fd already open)
 *
 * @return 0 on success (including the non-fatal case where the driver has no GET_CONF)
 *
 * @note   FIFO mode lets the driver program the range at insmod time (fifo_acc_range_g / fifo_gyr_range_dps),
 *         so the ops table default (±3 g / ±2000 dps) may not match the hardware; reading GET_CONF keeps the
 *         g / dps values reported to upper layers correct. Explicit factors in the attributes (>0) are not overwritten.
 *         BMI088_IOC_GET_CONF shares the ioctl number and struct layout with ICM45686.
 */
static APP_S32 com_imu_inf_bmi088_open(com_imu_ctx_t *pstCtx)
{
    struct com_imu_icm45686_conf stConf;
    struct com_imu_bmi088_stats stStats;
    APP_F32 fAccG;
    APP_F32 fGyrDps;

    /* Output data rate, in priority order:
     *   1) BMI088_IOC_GET_RATES -> real micro-Hz (current driver; works for IRQ and FIFO).
     *   2) BMI088_IOC_GET_STATS  -> register codes + local table. LEGACY fallback for older AXPs
     *      whose ko predates GET_RATES (IRQ-only in practice). Delete this branch (and the
     *      com_imu_bmi088_*_odr_hz helpers) once all boards run a GET_RATES-capable driver. */
    {
        struct com_imu_bmi088_rate_cfg stRates;
        APP_BOOL bGotOdr = APP_FALSE;
        const char *pszSrc = "none";

        memset(&stRates, 0, sizeof(stRates));
        if (0 == ioctl(pstCtx->nFd, COM_IMU_BMI088_IOC_GET_RATES, &stRates)) {
            /* Round to the nearest Hz; integer ODRs such as 400 Hz come out exact. A successful
             * query is recorded as queried even if it returns zero (bOdrValid stays false). */
            pstCtx->u32AccOdrHz = (APP_U32)((stRates.u64AccOdrUhz + 500000ULL) / 1000000ULL);
            pstCtx->u32GyrOdrHz = (APP_U32)((stRates.u64GyrOdrUhz + 500000ULL) / 1000000ULL);
            bGotOdr = APP_TRUE;
            pszSrc = "GET_RATES";
        } else {
            /* LEGACY fallback: older AXP driver without GET_RATES. Decode GET_STATS register
             * codes; remove together with the helpers above once GET_RATES is universal. */
            memset(&stStats, 0, sizeof(stStats));
            if (0 == ioctl(pstCtx->nFd, COM_IMU_BMI088_IOC_GET_STATS, &stStats)) {
                pstCtx->u32AccOdrHz = com_imu_inf_bmi088_acc_odr_hz(stStats.u32AccOdrReg);
                pstCtx->u32GyrOdrHz = com_imu_inf_bmi088_gyr_odr_hz(stStats.u32GyrBwReg);
                bGotOdr = APP_TRUE;
                pszSrc = "GET_STATS(reg)";
            }
        }

        /* bOdrQueried = the ioctl succeeded; bOdrValid = the rates are usable (both non-zero). */
        pstCtx->bOdrQueried = bGotOdr;
        pstCtx->bOdrValid = (pstCtx->u32AccOdrHz > 0 && pstCtx->u32GyrOdrHz > 0);

        /* FIFO fill level for the log (GET_STATS works in both modes when available). */
        memset(&stStats, 0, sizeof(stStats));
        if (0 == ioctl(pstCtx->nFd, COM_IMU_BMI088_IOC_GET_STATS, &stStats)) {
            APP_LOG("[%s] driver rates: acc=%uHz gyr=%uHz (%s) fifo=%u/%u",
                    COM_IMU_NAME(pstCtx), pstCtx->u32AccOdrHz, pstCtx->u32GyrOdrHz, pszSrc,
                    stStats.u32FifoLen, stStats.u32FifoCapacity);
        } else {
            APP_LOG("[%s] driver rates: acc=%uHz gyr=%uHz (%s)",
                    COM_IMU_NAME(pstCtx), pstCtx->u32AccOdrHz, pstCtx->u32GyrOdrHz, pszSrc);
        }
        if (!pstCtx->bOdrValid) {
            APP_LOG_WAR("[%s] ODR query unavailable (GET_RATES and GET_STATS both failed)",
                        COM_IMU_NAME(pstCtx));
        }

        /* Pairing tolerance = one period of the slower axis (400Hz -> 2500us). Computed for BOTH
         * IRQ and FIFO so the two modes share the same ACC/GYR match window. */
        {
            APP_U32 u32MinHz = 0;

            if (pstCtx->u32AccOdrHz && pstCtx->u32GyrOdrHz) {
                u32MinHz = (pstCtx->u32AccOdrHz < pstCtx->u32GyrOdrHz)
                               ? pstCtx->u32AccOdrHz : pstCtx->u32GyrOdrHz;
            }
            if (0 == u32MinHz) {
                /* Rate unknown: keep the mode-specific legacy window (FIFO used 7500us before the
                 * unified dynamic window; IRQ used 3750us). */
                pstCtx->u32IrqMatchTolUs = (COM_IMU_MODE_FIFO == pstCtx->stAttr.eMode)
                                               ? 7500U : 3750U;
            } else {
                pstCtx->u32IrqMatchTolUs = 1000000U / u32MinHz;
                if (pstCtx->u32IrqMatchTolUs < 250U) {
                    pstCtx->u32IrqMatchTolUs = 250U;
                }
                if (pstCtx->u32IrqMatchTolUs > 5000U) {
                    pstCtx->u32IrqMatchTolUs = 5000U;
                }
            }
        }
    }

    memset(&stConf, 0, sizeof(stConf));
    if (ioctl(pstCtx->nFd, COM_IMU_ICM45686_IOC_GET_CONF, &stConf) != 0) {
        APP_LOG_WAR("[%s] GET_CONF failed(%s), using default ranges acc=%.8f gyr=%.8f",
                    COM_IMU_NAME(pstCtx), strerror(errno),
                    (double)pstCtx->fAccScale, (double)pstCtx->fGyrScale);
        return 0;
    }

    if (stConf.u32AccFs < (APP_U32)(sizeof(g_afBmi088AccFsG) / sizeof(g_afBmi088AccFsG[0])) &&
        stConf.u32AccFs >= 5U && pstCtx->stAttr.fAccScale <= 0.0f) {
        pstCtx->fAccScale = g_afBmi088AccFsG[stConf.u32AccFs] / 32768.0f;
    }
    if (stConf.u32GyrFs >= 1U &&
        stConf.u32GyrFs < (APP_U32)(sizeof(g_afBmi088GyrFsDps) / sizeof(g_afBmi088GyrFsDps[0])) &&
        pstCtx->stAttr.fGyrScale <= 0.0f) {
        pstCtx->fGyrScale = g_afBmi088GyrFsDps[stConf.u32GyrFs] / 32768.0f;
    }

    fAccG = pstCtx->fAccScale * 32768.0f;
    fGyrDps = pstCtx->fGyrScale * 32768.0f;
    APP_LOG("[%s] runtime config: odr=0x%x/0x%x fs=acc%u(±%.4g g) gyr%u(±%.5g dps) pwr=0x%02x",
            COM_IMU_NAME(pstCtx), stConf.u32AccOdr, stConf.u32GyrOdr,
            stConf.u32AccFs, (double)fAccG, stConf.u32GyrFs, (double)fGyrDps,
            stConf.u32PwrMgmt0);

    return 0;
}

/*==============================================================================
 * ICM45686 adapter
 *
 * Unlike the SCS3302/BMI088 'read one 40/32-byte frame at a time' model, the ICM45686 driver
 * (osdrv/ext_drv/icm45686_spi/axera_icm45686_spi.c) uses a v2 sample stream:
 *   - each DRDY interrupt produces two 32-byte samples (ACC first, then GYR) with identical timestamps;
 *   - read() takes multiple samples at once according to the user buffer capacity (returns EINVAL if smaller than one sample);
 *   - the timestamp is the global PTS captured in the DRDY interrupt top half, in microseconds.
 *============================================================================*/

/* Range code -> physical full scale; the index is the acc_fs / gyr_fs returned by the driver GET_CONF */
static const APP_F32 g_afIcm45686AccFsG[] = { 32.0f, 16.0f, 8.0f, 4.0f, 2.0f };
static const APP_F32 g_afIcm45686GyrFsDps[] = { 4000.0f, 2000.0f, 1000.0f, 500.0f, 250.0f,
                                               125.0f, 62.5f, 31.25f, 15.625f };

/**
 * @brief  Read the ICM45686 driver runtime configuration and correct the conversion factors by the actual range.
 *
 * @param  pstCtx [in] Context (fd already open)
 *
 * @return 0 on success (including the non-fatal case where the driver does not support GET_CONF)
 *
 * @note   The driver hardcodes ±16 g / ±1000 dps at initialization, but the runtime range can be changed with SET_RANGE;
 *         the real range is read back here to ensure the g / dps values seen by upper layers match the hardware configuration.
 *         Explicit conversion factors in the attributes (>0) are not overwritten.
 */
static APP_S32 com_imu_inf_icm45686_open(com_imu_ctx_t *pstCtx)
{
    struct com_imu_icm45686_conf stConf;

    memset(&stConf, 0, sizeof(stConf));
    if (ioctl(pstCtx->nFd, COM_IMU_ICM45686_IOC_GET_CONF, &stConf) != 0) {
        /* Older drivers have no GET_CONF: keep the ops table default range and do not block capture */
        APP_LOG_WAR("[%s] GET_CONF failed(%s), using default ranges acc=%.8f gyr=%.8f",
                    COM_IMU_NAME(pstCtx), strerror(errno),
                    (double)pstCtx->fAccScale, (double)pstCtx->fGyrScale);
        return 0;
    }

    if (stConf.u32AccFs < (APP_U32)(sizeof(g_afIcm45686AccFsG) / sizeof(g_afIcm45686AccFsG[0])) &&
        pstCtx->stAttr.fAccScale <= 0.0f) {
        pstCtx->fAccScale = g_afIcm45686AccFsG[stConf.u32AccFs] / 32768.0f;
    }
    if (stConf.u32GyrFs < (APP_U32)(sizeof(g_afIcm45686GyrFsDps) / sizeof(g_afIcm45686GyrFsDps[0])) &&
        pstCtx->stAttr.fGyrScale <= 0.0f) {
        pstCtx->fGyrScale = g_afIcm45686GyrFsDps[stConf.u32GyrFs] / 32768.0f;
    }

    APP_LOG("[%s] runtime config: odr=0x%x/0x%x fs=acc%u(±%.4g g) gyr%u(±%.5g dps) pwr=0x%02x",
            COM_IMU_NAME(pstCtx), stConf.u32AccOdr, stConf.u32GyrOdr,
            stConf.u32AccFs,
            (stConf.u32AccFs < (APP_U32)(sizeof(g_afIcm45686AccFsG) / sizeof(g_afIcm45686AccFsG[0])))
                ? (double)g_afIcm45686AccFsG[stConf.u32AccFs] : 0.0,
            stConf.u32GyrFs,
            (stConf.u32GyrFs < (APP_U32)(sizeof(g_afIcm45686GyrFsDps) / sizeof(g_afIcm45686GyrFsDps[0])))
                ? (double)g_afIcm45686GyrFsDps[stConf.u32GyrFs] : 0.0,
            stConf.u32PwrMgmt0);

    return 0;
}

/**
 * @brief  Batch read the ICM45686 v2 sample stream and pair ACC/GYR into unified frames.
 *
 * @param  pstCtx     [in]  Context (fd, batch buffer, half-pair cache)
 * @param  pstOut     [out] Frame array, length at least nMax
 * @param  nMax       [in]  Maximum number of frames (pairs) to output this time
 * @param  nTimeoutMs [in]  First-frame wait timeout in milliseconds; <0 means block forever
 *
 * @return >0 number of pairs output; 0 timeout/no data; <0 failure (negative errno)
 *
 * @note   One read() takes multiple samples according to the buffer capacity and the driver guarantees whole-sample returns; a short read is handled as -EIO;
 *         samples appear in 'ACC first, GYR second' pairs with identical timestamps, but this function still pairs via the cache
 *         (using the average of the two timestamps) to avoid frame loss when one read cuts exactly between a pair.
 */
static APP_S32 com_imu_inf_icm45686_read(com_imu_ctx_t *pstCtx, COM_IMU_FRAME_T *pstOut,
                                    APP_S32 nMax, APP_S32 nTimeoutMs)
{
    struct com_imu_icm45686_sample *pstSamples;
    APP_S32 nReady;
    APP_S32 nRet;
    APP_S32 i;
    APP_S32 nOut = 0;
    APP_S32 nWant;

    if (nMax < 1) {
        return -EINVAL;
    }
    if (nMax > COM_IMU_FRAME_MAX) {
        nMax = COM_IMU_FRAME_MAX;
    }
    if (pstCtx->pu8ReadBuf == NULL) {
        return -ENOMEM;
    }

    /* 1. Wait for data to be ready */
    nReady = com_imu_inf_wait_readable(pstCtx, nTimeoutMs);
    if (nReady <= 0) {
        return nReady;
    }

    /* 2. Read enough samples for nMax pairs at once; truncate to the buffer when capacity is insufficient */
    nWant = nMax * 2;
    if ((APP_U32)(nWant * (APP_S32)sizeof(struct com_imu_icm45686_sample)) > pstCtx->u32ReadBufSize) {
        nWant = (APP_S32)(pstCtx->u32ReadBufSize / sizeof(struct com_imu_icm45686_sample));
    }
    memset(pstCtx->pu8ReadBuf, 0, pstCtx->u32ReadBufSize);
    nRet = (APP_S32)read(pstCtx->nFd, pstCtx->pu8ReadBuf,
                        (size_t)nWant * sizeof(struct com_imu_icm45686_sample));
    if (nRet < 0) {
        if (errno == EAGAIN || errno == EINTR) {
            return 0;
        }
        return -errno;
    }
    if (nRet == 0) {
        return 0;
    }
    if ((nRet % (APP_S32)sizeof(struct com_imu_icm45686_sample)) != 0) {
        /* The driver returns whole samples; a short read means the ABI and the user-space structure disagree */
        return -EIO;
    }

    /* 3. Pair sample by sample: stage ACC and form a frame when GYR arrives */
    pstSamples = (struct com_imu_icm45686_sample *)pstCtx->pu8ReadBuf;
    for (i = 0; i < nRet / (APP_S32)sizeof(struct com_imu_icm45686_sample); i++) {
        const struct com_imu_icm45686_sample *pstSample = &pstSamples[i];

        if (pstSample->u32Type == COM_IMU_ICM45686_SAMPLE_TYPE_ACCEL) {
            /* The previous pair never got its GYR (normally only at the beginning): drop the stale cache directly */
            pstCtx->u.icm.as16Acc[0]     = pstSample->s16X;
            pstCtx->u.icm.as16Acc[1]     = pstSample->s16Y;
            pstCtx->u.icm.as16Acc[2]     = pstSample->s16Z;
            pstCtx->u.icm.s16AccTemp     = pstSample->s16TempCenti;
            pstCtx->u.icm.u64AccTsUs     = pstSample->u64TimestampUs;
            pstCtx->u.icm.u8AccValid     = 1;
            continue;
        }
        if (pstSample->u32Type != COM_IMU_ICM45686_SAMPLE_TYPE_GYRO) {
            continue;                       /* Unknown type: skip without affecting pairing state */
        }
        if (!pstCtx->u.icm.u8AccValid) {
            continue;                       /* Gyroscope sample with no ACC to pair: drop it */
        }
        if (nOut >= nMax) {
            /* Output is full: keep the staged ACC for the next round to avoid frame loss */
            break;
        }

        memset(&pstOut[nOut], 0, sizeof(pstOut[nOut]));
        pstOut[nOut].u64PtsUs      = (pstCtx->u.icm.u64AccTsUs + pstSample->u64TimestampUs) / 2ULL;
        pstOut[nOut].u64AccPtsUs   = pstCtx->u.icm.u64AccTsUs;
        pstOut[nOut].u64GyrPtsUs   = pstSample->u64TimestampUs;
        pstOut[nOut].u32Status     = COM_IMU_STATUS_TS_IRQ;
        pstOut[nOut].s16AccX       = pstCtx->u.icm.as16Acc[0];
        pstOut[nOut].s16AccY       = pstCtx->u.icm.as16Acc[1];
        pstOut[nOut].s16AccZ       = pstCtx->u.icm.as16Acc[2];
        pstOut[nOut].s16GyrX       = pstSample->s16X;
        pstOut[nOut].s16GyrY       = pstSample->s16Y;
        pstOut[nOut].s16GyrZ       = pstSample->s16Z;
        pstOut[nOut].s16TempCenti  = pstCtx->u.icm.s16AccTemp;
        pstOut[nOut].u32Seq        = ++pstCtx->u32Seq;

        com_imu_inf_fill_phys(pstCtx, &pstOut[nOut]);
        pstCtx->u.icm.u8AccValid = 0;
        nOut++;
    }

    return nOut;
}

/**
 * @brief  Change the ICM45686 ODR at runtime.
 *
 * @param  pstCtx [in] Context (fd must be open)
 * @param  nAcc   [in] Accelerometer ODR code (0x3=6400Hz ... 0x8=200Hz ... 0xf=1.5625Hz); <0 means use the other item
 * @param  nGyr   [in] Gyroscope ODR code; <0 means use the other item
 *
 * @return 0 on success; <0 failure (negative errno; -EINVAL when the parameters differ)
 *
 * @note   This chip's acc and gyro share the same UI DRDY source, and the driver requires identical code values;
 *         when only one item is specified, this layer mirrors it to the other; if both are specified and differ, an error is returned directly.
 */
static APP_S32 com_imu_inf_icm45686_set_odr(com_imu_ctx_t *pstCtx, APP_S32 nAcc, APP_S32 nGyr)
{
    struct com_imu_odr_cfg stCfg;

    if (pstCtx->nFd < 0) {
        return -ENODEV;
    }
    if (nAcc < 0 && nGyr < 0) {
        return 0;                           /* Both unchanged */
    }
    if (nAcc < 0) {
        nAcc = nGyr;
    }
    if (nGyr < 0) {
        nGyr = nAcc;
    }
    if (nAcc != nGyr) {
        APP_LOG_ERR("[%s] acc/gyr ODR must be identical (0x%x vs 0x%x)",
                    COM_IMU_NAME(pstCtx), nAcc, nGyr);
        return -EINVAL;
    }

    stCfg.u32AccOdr = (APP_U32)nAcc;
    stCfg.u32GyrOdr = (APP_U32)nGyr;

    if (ioctl(pstCtx->nFd, COM_IMU_IOC_SET_ODR, &stCfg) != 0) {
        return -errno;
    }
    return 0;
}

/*==============================================================================
 * Adapter table initialization (attach the implementations above to g_astImuOps)
 *
 * Because the ops table is a const array, function pointers cannot reference functions defined later at compile time;
 * instead, the table is filled in at its definition site; for readability, the actual assignment is placed in com_imu_inf_ops_init(),
 * using one-time initialization to work around the const table limitation.
 *============================================================================*/

/* Writable copy of the ops table: filled by com_imu_inf_ops_init() on first call */
static COM_IMU_OPS_T g_astImuOpsWritable[COM_IMU_TYPE_BUTT];
static APP_S32 g_bOpsInited = 0;

/**
 * @brief  Initialize the adapter table (idempotent, may be called repeatedly).
 *
 * This fills function pointers into the writable table, avoiding coupling between the const table and function definition order.
 *
 * @return No return value.
 *
 * @note   Called by com_imu_inf_create before creating an instance; not thread-safe,
 *         and relies on the caller ensuring single-threaded access before the first creation (usually the process initialization stage).
 */
static void com_imu_inf_ops_init(void)
{
    if (g_bOpsInited) {
        return;
    }

    /* Copy the default parameters as a whole first, then override only the function pointers, avoiding per-field maintenance */
    memcpy(g_astImuOpsWritable, g_astImuOps, sizeof(g_astImuOps));

    /* SCS3302 */
    g_astImuOpsWritable[COM_IMU_TYPE_SCS3302].pfnRead = com_imu_inf_scs3302_read;
    g_astImuOpsWritable[COM_IMU_TYPE_SCS3302].pfnSetOdr = com_imu_inf_scs3302_set_odr;

    /* ICM45686: v2 sample stream (one ACC/GYR pair per DRDY), with independent read/ODR/configuration implementations */
    g_astImuOpsWritable[COM_IMU_TYPE_ICM45686].pfnOpen   = com_imu_inf_icm45686_open;
    g_astImuOpsWritable[COM_IMU_TYPE_ICM45686].pfnRead   = com_imu_inf_icm45686_read;
    g_astImuOpsWritable[COM_IMU_TYPE_ICM45686].pfnSetOdr = com_imu_inf_icm45686_set_odr;

    /* BMI088: IRQ/FIFO differ in pfnRead; pfnOpen re-reads the runtime range (FIFO mode programs it at insmod) */
    g_astImuOpsWritable[COM_IMU_TYPE_BMI088].pfnOpen   = com_imu_inf_bmi088_open;
    g_astImuOpsWritable[COM_IMU_TYPE_BMI088].pfnRead = com_imu_inf_bmi088_read;
    g_astImuOpsWritable[COM_IMU_TYPE_BMI088].pfnSetOdr = com_imu_inf_bmi088_set_odr;

    g_bOpsInited = 1;
}

/*==============================================================================
 * Public interface implementation
 *============================================================================*/

/**
 * @brief  Convert the chip type to a string.
 *
 * @param  eType [in] Chip type, see COM_IMU_TYPE_E
 *
 * @return A constant pointer to a static string in the ops table; invalid types return "unknown"
 *
 * @note   Returns a constant string; the caller must not free or modify it;
 *         this interface does not access a handle and can be used for parameter printing before creating an instance.
 */
const char *com_imu_inf_type_str(COM_IMU_TYPE_E eType)
{
    /* BUTT and out-of-range values are both mapped to unknown to avoid out-of-bounds array reads */
    if (eType < COM_IMU_TYPE_BUTT) {
        return g_astImuOps[eType].pszName;
    }
    return "unknown";
}

/**
 * @brief  Fill attributes with chip defaults.
 *
 * @param  pstAttr [out] Attribute structure to fill
 * @param  eType   [in]  Chip type, which determines the default timestamp unit
 *
 * @return 0 on success; -1 for invalid parameters (NULL pointer or out-of-range type)
 *
 * @note   The device node is left empty and filled in by com_imu_inf_create according to the ops table,
 *         so the caller only overrides the fields it cares about; a range factor of 0 also means use the chip default.
 */
APP_S32 com_imu_inf_attr_init(COM_IMU_ATTR_T *pstAttr, COM_IMU_TYPE_E eType)
{
    if (pstAttr == NULL || eType <= COM_IMU_TYPE_NONE || eType >= COM_IMU_TYPE_BUTT) {
        return -1;
    }

    memset(pstAttr, 0, sizeof(*pstAttr));
    pstAttr->eType = eType;
    pstAttr->eMode = COM_IMU_MODE_DEFAULT;

    /* The device node is left empty by default and filled in at create time from the ops table, so callers override only what they need */
    pstAttr->szDevPath[0] = '\0';
    pstAttr->nAccOdrReg = -1;               /* Do not change ODR by default */
    pstAttr->nGyrOdrReg = -1;
    pstAttr->fAccScale = 0.0f;              /* Use the chip default range by default */
    pstAttr->fGyrScale = 0.0f;
    pstAttr->u32TsTickHz = g_astImuOps[eType].u32DefTickHz;

    return 0;
}

/**
 * @brief  Create one IMU instance.
 *
 * @param  pstAttr [in]  Attributes, must be non-NULL; call com_imu_inf_attr_init() for defaults, then override.
 * @param  phImu   [out] Handle output; a valid handle is written on success and NULL on failure.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure (NULL pointer, invalid chip type, insufficient memory,
 *         device open failure, or chip initialization failure)
 *
 * @note   Multiple instances can be created in the same process; each holds an independent fd, conversion factors, and statistics and shares nothing;
 *         failure paths release resources in the order 'buffer -> context', leaving no fd or memory behind.
 */
APP_S32 com_imu_inf_create(const COM_IMU_ATTR_T *pstAttr, COM_IMU_HANDLE *phImu)
{
    com_imu_ctx_t *pstCtx = NULL;

    if (phImu == NULL) {
        APP_LOG_ERR("[imu] phImu is NULL");
        return APP_ERR_POINTER_INVALID;
    }
    *phImu = NULL;

    com_imu_inf_ops_init();

    /* 1. Attributes must be supplied by the caller; do not implicitly fall back to a chip's default parameters */
    if (pstAttr == NULL) {
        APP_LOG_ERR("[imu] pstAttr is NULL");
        return APP_ERR_POINTER_INVALID;
    }

    /* 2. Parameter validation */
    if (pstAttr->eType <= COM_IMU_TYPE_NONE || pstAttr->eType >= COM_IMU_TYPE_BUTT) {
        APP_LOG_ERR("[imu] invalid chip type %d", (int)pstAttr->eType);
        return APP_ERR_INVALID_PARAM;
    }

    /* 3. Allocate the context */
    pstCtx = (com_imu_ctx_t *)calloc(1, sizeof(*pstCtx));
    if (pstCtx == NULL) {
        APP_LOG_ERR("[imu] context allocation failed");
        return APP_ERR_MALLOC_FAILED;
    }

    /* 4. Save attributes and bind the adapter */
    pstCtx->stAttr = *pstAttr;
    pstCtx->pstOps = &g_astImuOpsWritable[pstAttr->eType];
    pstCtx->nFd = -1;

    /* 4.1 The capture method is interpreted by each chip adapter: all models support IRQ/FIFO by default.
     * Only out-of-range values fall back to the default method; the actual behavior is decided by pfnRead (BMI088 distinguishes
     * interrupt / FIFO, while other models use their own read/FIFO batch implementations). */
    if (pstCtx->stAttr.eMode >= COM_IMU_MODE_BUTT) {
        pstCtx->stAttr.eMode = COM_IMU_MODE_DEFAULT;
    }

    /* 5. Device node: use the chip default node when the attribute is empty */
    if (pstCtx->stAttr.szDevPath[0] == '\0') {
        /* snprintf still guarantees '\0' termination when truncating, so the subsequent open receives a valid string */
        (void)snprintf(pstCtx->stAttr.szDevPath, sizeof(pstCtx->stAttr.szDevPath), "%s",
                       pstCtx->pstOps->pszDefPath);
    }

    /* 6. Range factors: use chip defaults when not specified in the attributes (<=0) */
    pstCtx->fAccScale = (pstCtx->stAttr.fAccScale > 0.0f) ?
                        pstCtx->stAttr.fAccScale : pstCtx->pstOps->fDefAccScale;
    pstCtx->fGyrScale = (pstCtx->stAttr.fGyrScale > 0.0f) ?
                        pstCtx->stAttr.fGyrScale : pstCtx->pstOps->fDefGyrScale;

    /* 7. Builds that read a batch of samples need a pre-allocated buffer: ICM45686 always streams v2 samples,
     *    BMI088 only in FIFO mode (IRQ/legacy read one frame at a time) */
    if (pstCtx->stAttr.eType == COM_IMU_TYPE_ICM45686 ||
        (pstCtx->stAttr.eType == COM_IMU_TYPE_BMI088 &&
         pstCtx->stAttr.eMode == COM_IMU_MODE_FIFO)) {
        pstCtx->u32ReadBufSize = (pstCtx->stAttr.eType == COM_IMU_TYPE_ICM45686)
                                 ? COM_IMU_ICM45686_BUF_SIZE
                                 : COM_IMU_BMI088_FIFO_BUF_SIZE;
        pstCtx->pu8ReadBuf = (APP_U8 *)calloc(1, pstCtx->u32ReadBufSize);
        if (pstCtx->pu8ReadBuf == NULL) {
            APP_LOG_ERR("[%s] read buffer allocation failed", pstCtx->pstOps->pszName);
            free(pstCtx);
            return APP_ERR_MALLOC_FAILED;
        }
    }

    /* 8. Open the device node */
    /* O_CLOEXEC: prevent the fd from leaking into child processes spawned by exec; the driver is read-only, so O_RDONLY is used.
     * Interrupt/FIFO modes need poll + non-blocking read to drain the FIFO, so O_NONBLOCK is added;
     * the ICM45686 v2 sample stream also uses poll + read, and the driver's read() returns multiple samples,
     * so non-blocking is required to prevent a race between poll and read from hanging the capture thread in read. */
    {
        APP_S32 nOpenFlags = O_RDONLY | O_CLOEXEC;

        if (pstCtx->stAttr.eMode == COM_IMU_MODE_IRQ ||
            pstCtx->stAttr.eMode == COM_IMU_MODE_FIFO ||
            pstCtx->stAttr.eType == COM_IMU_TYPE_ICM45686) {
            nOpenFlags |= O_NONBLOCK;
        }
        pstCtx->nFd = open(pstCtx->stAttr.szDevPath, nOpenFlags);
    }
    if (pstCtx->nFd < 0) {
        APP_LOG_ERR("[%s] failed to open %s: %s", pstCtx->pstOps->pszName,
                    pstCtx->stAttr.szDevPath, strerror(errno));
        free(pstCtx->pu8ReadBuf);
        free(pstCtx);
        return APP_ERR_INIT_FAILED;
    }

    /* 9. Chip-specific initialization (currently no extra action for any chip; kept as an extension point) */
    if (pstCtx->pstOps->pfnOpen != NULL) {
        if (pstCtx->pstOps->pfnOpen(pstCtx) != 0) {
            APP_LOG_ERR("[%s] chip initialization failed", pstCtx->pstOps->pszName);
            (void)close(pstCtx->nFd);
            free(pstCtx->pu8ReadBuf);
            free(pstCtx);
            return APP_ERR_INIT_FAILED;
        }
    }

    APP_LOG("[%s] created: dev=%s mode=%d acc_scale=%.8f g/LSB gyr_scale=%.8f dps/LSB ts_tick_hz=%u",
            pstCtx->pstOps->pszName, pstCtx->stAttr.szDevPath,
            (APP_S32)pstCtx->stAttr.eMode,
            (double)pstCtx->fAccScale, (double)pstCtx->fGyrScale,
            pstCtx->stAttr.u32TsTickHz);

    *phImu = (COM_IMU_HANDLE)pstCtx;
    return APP_SUCCESS;
}

/**
 * @brief  Start capture: apply the ODR (if specified) and clear statistics.
 *
 * @param  hImu [in] Handle returned by com_imu_inf_create
 *
 * @return 0 on success; <0 failure (-EINVAL when the handle is NULL or the fd is invalid; otherwise the negative errno of applying ODR)
 *
 * @note   Must be called after com_imu_inf_create and before com_imu_inf_read;
 *         when the chip does not support runtime ODR (-ENOTSUP), it is not a failure and the driver default configuration is kept;
 *         on start, historical frames queued in the device FIFO before start are dropped and the frame sequence number is reset.
 */
APP_S32 com_imu_inf_start(COM_IMU_HANDLE hImu)
{
    com_imu_ctx_t *pstCtx = (com_imu_ctx_t *)hImu;
    APP_S32 nRet;

    if (pstCtx == NULL || pstCtx->nFd < 0) {
        return -EINVAL;
    }

    /* 1. Apply the ODR only if explicitly specified in the attributes; negative values mean keep the driver default */
    if (pstCtx->stAttr.nAccOdrReg >= 0 || pstCtx->stAttr.nGyrOdrReg >= 0) {
        nRet = com_imu_inf_set_odr(hImu, pstCtx->stAttr.nAccOdrReg, pstCtx->stAttr.nGyrOdrReg);
        if (nRet < 0 && nRet != -ENOTSUP) {
            APP_LOG_ERR("[%s] failed to set ODR: %d", COM_IMU_NAME(pstCtx), nRet);
            return nRet;
        }
    }

    /* 2. Reset this layer's statistics and sequence number on every start for segmented observation */
    memset(&pstCtx->stStats, 0, sizeof(pstCtx->stStats));
    pstCtx->u32Seq = 0;
    pstCtx->bStarted = 1;

    /*
     * 3. Drain old frames queued before start.
     *
     * Once the device node is created by the driver, the interrupt thread keeps pushing data into the FIFO;
     * if the process starts after the driver is loaded, the FIFO (256 deep for SCS3302) already holds a batch of historical frames.
     * Without draining, hundreds of frames are emitted at once in the first second, inflating the measured ODR and looking like overclocking.
     * Here a non-blocking read with 0 timeout discards old data, dropping at most 512 frames to avoid an infinite loop in abnormal cases.
     */
    if (pstCtx->pstOps->pfnRead != NULL) {
        COM_IMU_FRAME_T astDrop[16];
        APP_S32 nDrain = 0;
        APP_S32 nDrop;
        APP_S32 nEmpty = 0;

        /* The driver keeps filling its FIFO from the moment the module is loaded, so the backlog
         * can be far larger than the old 512-frame cap (512 samples at 400Hz is only 1.28s and the
         * FIFO itself already holds that much). Drain until it is really empty: two consecutive
         * empty reads in a row, with a generous hard limit that only guards against a stuck driver. */
        do {
            nDrop = pstCtx->pstOps->pfnRead(pstCtx, astDrop,
                                            (APP_S32)(sizeof(astDrop) / sizeof(astDrop[0])), 0);
            if (nDrop > 0) {
                nDrain += nDrop;
                nEmpty = 0;
            } else {
                nEmpty++;
            }
        } while (nEmpty < 2 && nDrain < 65536);

        if (nDrain > 0) {
            APP_LOG("[%s] dropped %d backlog frames before start", COM_IMU_NAME(pstCtx), nDrain);
        }
        /* The drain itself must not count toward the frame sequence number; reset once so the upper layer starts from seq=1 */
        pstCtx->u32Seq = 0;
        /* In FIFO mode, clear the cross-batch cache after draining to avoid carrying old samples from before start */
        pstCtx->u.fifo.u32AccCnt = 0;
        pstCtx->u.fifo.u32GyrCnt = 0;
        /* IRQ mode has its own per-axis queues and period history: old samples must not leak into
         * the first frames of this run either. */
        pstCtx->u.irq.u32AccCnt = 0;
        pstCtx->u.irq.u32GyrCnt = 0;
        pstCtx->u64AccPrevPtsUs = 0;
        pstCtx->u64GyrPrevPtsUs = 0;
        memset(&pstCtx->stAccPeriod, 0, sizeof(pstCtx->stAccPeriod));
        memset(&pstCtx->stGyrPeriod, 0, sizeof(pstCtx->stGyrPeriod));
        pstCtx->u32IrqPairDeltaMaxUs = 0;
        pstCtx->u32IrqPairDeltaLastUs = 0;
        pstCtx->u64IrqPairDrops = 0;
    }

    APP_LOG("[%s] capture started", COM_IMU_NAME(pstCtx));
    return 0;
}

/**
 * @brief  Unified read entry.
 *
 * @param  hImu       [in]  Handle; must be an instance that has been started
 * @param  pstFrames  [out] Frame array, length at least nMaxFrames
 * @param  nMaxFrames [in]  Maximum frames to fetch this time, >0; truncated to the upper limit when exceeding COM_IMU_FRAME_MAX
 * @param  nTimeoutMs [in]  Wait timeout in milliseconds; <0 means block forever
 *
 * @return >0 actual frame count; 0 timeout with no data; <0 failure (-EINVAL for invalid parameters or not started, -ENOTSUP when the chip has no read implementation)
 *
 * @note   This function updates statistics (call count, frame count, timeouts, errors); the caller need not accumulate them;
 *         timeouts (0) and read failures (<0) are counted separately so upper layers can distinguish 'no data' from 'device error'.
 */
APP_S32 com_imu_inf_read(COM_IMU_HANDLE hImu, COM_IMU_FRAME_T *pstFrames, APP_S32 nMaxFrames,
                     APP_S32 nTimeoutMs)
{
    com_imu_ctx_t *pstCtx = (com_imu_ctx_t *)hImu;
    APP_S32 nRet;

    if (pstCtx == NULL || pstFrames == NULL || nMaxFrames <= 0) {
        return -EINVAL;
    }
    /* Reads are not allowed before start, avoiding inconsistent statistics when the upper layer misses the start step */
    if (!pstCtx->bStarted) {
        return -EINVAL;
    }
    if (nMaxFrames > COM_IMU_FRAME_MAX) {
        /* Silently truncate instead of reporting an error: passing a large array should not fail, and the adapter always writes within the frame array bound */
        nMaxFrames = COM_IMU_FRAME_MAX;
    }
    if (pstCtx->pstOps->pfnRead == NULL) {
        /* Defensive check: all current ops rows have a read function; kept to avoid missing configuration when adding chips */
        return -ENOTSUP;
    }

    pstCtx->stStats.u64ReadCalls++;

    /* 1. Hand over to the chip adapter for reading */
    nRet = pstCtx->pstOps->pfnRead(pstCtx, pstFrames, nMaxFrames, nTimeoutMs);

    /* 2. Update statistics: count timeouts separately to distinguish 'no data' from 'read failure' */
    if (nRet > 0) {
        pstCtx->stStats.u64Frames += (APP_U64)nRet;
        /* Record the distribution of frames returned per call (nRet): each chip adapter has different batching capability,
         * and this distribution directly shows whether the upper layer gets per-frame or batched data. */
        pstCtx->stStats.u32LastBatch = (APP_U32)nRet;
        if ((APP_U32)nRet > pstCtx->stStats.u32MaxBatch) {
            pstCtx->stStats.u32MaxBatch = (APP_U32)nRet;
        }
        if (1 == nRet) {
            pstCtx->stStats.u64Batch1++;
        } else if (nRet <= 4) {
            pstCtx->stStats.u64Batch2To4++;
        } else if (nRet <= 8) {
            pstCtx->stStats.u64Batch5To8++;
        } else {
            pstCtx->stStats.u64BatchGt8++;
        }
    } else if (nRet == 0) {
        pstCtx->stStats.u64Timeouts++;
    } else {
        pstCtx->stStats.u64Errors++;
    }

    return nRet;
}

/**
 * @brief  Change the ODR at runtime.
 *
 * @param  hImu    [in] Handle
 * @param  nAccOdr [in] Raw accelerometer ODR register value; <0 means unchanged
 * @param  nGyrOdr [in] Raw gyroscope ODR register value; <0 means unchanged
 *
 * @return 0 on success; <0 failure (-EINVAL for an invalid handle, -ENOTSUP when the chip has no runtime ODR interface, otherwise a negative errno)
 *
 * @note   Can be called after start to change the rate dynamically; register values are passed directly to the driver and this layer does no range checking.
 */
APP_S32 com_imu_inf_set_odr(COM_IMU_HANDLE hImu, APP_S32 nAccOdr, APP_S32 nGyrOdr)
{
    com_imu_ctx_t *pstCtx = (com_imu_ctx_t *)hImu;

    if (pstCtx == NULL || pstCtx->nFd < 0) {
        return -EINVAL;
    }
    if (pstCtx->pstOps->pfnSetOdr == NULL) {
        return -ENOTSUP;                    /* This chip has no runtime ODR interface */
    }
    return pstCtx->pstOps->pfnSetOdr(pstCtx, nAccOdr, nGyrOdr);
}

/**
 * @brief  Get statistics.
 *
 * @param  hImu     [in]  Handle
 * @param  pstStats [out] Copy of the statistics result
 *
 * @return 0 on success; -EINVAL when a parameter is NULL
 *
 * @note   The whole structure is assigned at once without locking, so the result is an approximate snapshot at one moment;
 *         the caller must serialize when strict consistency with reads in other threads is required.
 */
APP_S32 com_imu_inf_get_stats(COM_IMU_HANDLE hImu, COM_IMU_STATS_T *pstStats)
{
    com_imu_ctx_t *pstCtx = (com_imu_ctx_t *)hImu;

    if (pstCtx == NULL || pstStats == NULL) {
        return -EINVAL;
    }
    *pstStats = pstCtx->stStats;
    /* BMI088: refresh the driver kfifo drop/occupancy counters so a slow reader (driver-side
     * overwrite loss) is visible in status. The driver drops the OLDEST sample when full. A failed
     * query leaves bFifoStatsValid=0 so callers do not mistake "unknown" for "zero drops". */
    pstStats->bFifoStatsValid = APP_FALSE;
    if (COM_IMU_TYPE_BMI088 == pstCtx->stAttr.eType && pstCtx->nFd >= 0) {
        struct com_imu_bmi088_stats stDrv;

        memset(&stDrv, 0, sizeof(stDrv));
        if (0 == ioctl(pstCtx->nFd, COM_IMU_BMI088_IOC_GET_STATS, &stDrv)) {
            pstStats->u64FifoDrops = stDrv.u64FifoDrops;
            pstStats->u32FifoLen = stDrv.u32FifoLen;
            pstStats->u32FifoCapacity = stDrv.u32FifoCapacity;
            pstStats->bFifoStatsValid = APP_TRUE;
        }
    }
    pstStats->u32AccOdrHz = pstCtx->u32AccOdrHz;
    pstStats->u32GyrOdrHz = pstCtx->u32GyrOdrHz;
    pstStats->u64IrqPairDrops = pstCtx->u64IrqPairDrops;
    pstStats->u32IrqPairDeltaMaxUs = pstCtx->u32IrqPairDeltaMaxUs;
    pstStats->stAccPeriod = pstCtx->stAccPeriod;
    pstStats->stGyrPeriod = pstCtx->stGyrPeriod;
    pstStats->u32IrqPairDeltaLastUs = pstCtx->u32IrqPairDeltaLastUs;
    pstStats->u64ZeroAccFrames = pstCtx->u64ZeroAccFrames;
    pstStats->u64ZeroGyrFrames = pstCtx->u64ZeroGyrFrames;
    pstStats->u64ZeroFilteredFrames = pstCtx->u64ZeroFilteredFrames;
    pstStats->u64OdrInvalidFrames = pstCtx->u64OdrInvalidFrames;
    pstStats->u32IrqMatchTolUs = pstCtx->u32IrqMatchTolUs;
    pstStats->u32OdrQueried = pstCtx->bOdrQueried ? 1U : 0U;
    pstStats->u32OdrValid = pstCtx->bOdrValid ? 1U : 0U;
    return 0;
}

/**
 * @brief  Clear statistics.
 *
 * @param  hImu [in] Handle
 *
 * @return 0 on success; -EINVAL when the handle is NULL
 *
 * @note   Clears only statistics; does not affect the frame sequence number or running state; can be called after com_imu_inf_get_stats for segmented observation.
 */
APP_S32 com_imu_inf_clr_stats(COM_IMU_HANDLE hImu)
{
    com_imu_ctx_t *pstCtx = (com_imu_ctx_t *)hImu;

    if (pstCtx == NULL) {
        return -EINVAL;
    }
    memset(&pstCtx->stStats, 0, sizeof(pstCtx->stStats));
    pstCtx->u64IrqPairDrops = 0;
    pstCtx->u32IrqPairDeltaMaxUs = 0;
    pstCtx->u32IrqPairDeltaLastUs = 0;
    memset(&pstCtx->stAccPeriod, 0, sizeof(pstCtx->stAccPeriod));
    memset(&pstCtx->stGyrPeriod, 0, sizeof(pstCtx->stGyrPeriod));
    pstCtx->u64AccPrevPtsUs = 0;
    pstCtx->u64GyrPrevPtsUs = 0;
    return 0;
}

/**
 * @brief  Stop capture (does not close the fd, making another start easy).
 *
 * @param  hImu [in] Handle
 *
 * @return 0 on success; -EINVAL when the handle is NULL
 *
 * @note   Only toggles the internal running flag; does not drain the driver FIFO or modify the ODR;
 *         repeated calls are idempotent, and a log is printed only when transitioning from running to stopped.
 */
APP_S32 com_imu_inf_stop(COM_IMU_HANDLE hImu)
{
    com_imu_ctx_t *pstCtx = (com_imu_ctx_t *)hImu;

    if (pstCtx == NULL) {
        return -EINVAL;
    }
    if (pstCtx->bStarted) {
        /* Print only when actually running, avoiding two logs when destroy calls this internally */
        pstCtx->bStarted = 0;
        APP_LOG("[%s] capture stopped", COM_IMU_NAME(pstCtx));
    }
    return 0;
}

/**
 * @brief  Destroy the instance.
 *
 * @param  hImu [in] Handle; returns success directly when NULL
 *
 * @return 0 on success (also returns 0 when hImu is NULL, making cleanup straightforward for callers)
 *
 * @note   Internally releases in the order 'stop capture -> close device -> free buffer -> free context';
 *         the handle becomes invalid immediately after returning and must not be used again; repeated calls would double free, so external code must call it only once.
 */
APP_S32 com_imu_inf_destroy(COM_IMU_HANDLE hImu)
{
    com_imu_ctx_t *pstCtx = (com_imu_ctx_t *)hImu;

    if (pstCtx == NULL) {
        return 0;
    }

    /* 1. Stop capture first */
    (void)com_imu_inf_stop(hImu);

    /* 2. Close the device */
    if (pstCtx->nFd >= 0) {
        (void)close(pstCtx->nFd);
        pstCtx->nFd = -1;
    }

    /* 3. Free the buffer and context */
    free(pstCtx->pu8ReadBuf);
    free(pstCtx);

    return 0;
}
