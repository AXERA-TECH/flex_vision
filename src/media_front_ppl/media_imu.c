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
 * @file    media_imu.c
 * @brief   L2 media control layer -- IMU capture thread implementation.
 *
 * Data flow:
 *   IMU driver -> /dev node -> com_imu_inf_read (this thread) -> per-frame printing
 *
 * Design constraints:
 *   1. Only capture and print, with no fusion with the video pipeline and no file output;
 *   2. No thread is created when [IMU] enable=0 and ppl_type is not 5;
 *   3. The measured sample rate is computed every 5s (not printed, queried by cmd status).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>

#include "com_imu_inf.h"
#include "com_imu_display.h"
#include "sdk_hal_base.h"
#include "media_imu.h"
#include "media_flow.h"

/*==============================================================================
 * IMU capture thread implementation
 *============================================================================*/

/**
 * @brief Close one 1 s app-rate sub-window when due.
 *
 * The rate of a sub-window is frames / actual elapsed time, so a late wake-up does not bias it.
 * max/min are tracked over MEDIA_IMU_APP_RATE_WINDOW_COUNT sub-windows (one minute) and the
 * cycle restarts afterwards; real always keeps the latest completed sub-window.
 */
static APP_VOID media_imu_app_rate_window(MEDIA_IMU_APPRATE_S *pRate, APP_U64 u64NowUs)
{
    APP_U64 u64ElapsedUs;
    APP_F32 fFps;

    if (0 == pRate->u64SubStartUs) {
        pRate->u64SubStartUs = u64NowUs;
        return;
    }
    u64ElapsedUs = u64NowUs - pRate->u64SubStartUs;
    if (u64ElapsedUs < (APP_U64)MEDIA_IMU_APP_RATE_WINDOW_US) {
        return;
    }

    fFps = (APP_F32)((double)pRate->u32Frames * 1000000.0 / (double)u64ElapsedUs);
    pRate->fRealHz = fFps;
    if (0 == pRate->u32WinCount) {
        pRate->fMaxHz = fFps;
        pRate->fMinHz = fFps;
    } else {
        if (fFps > pRate->fMaxHz) {
            pRate->fMaxHz = fFps;
        }
        if (fFps < pRate->fMinHz) {
            pRate->fMinHz = fFps;
        }
    }

    pRate->u32Frames    = 0;
    pRate->u64SubStartUs = u64NowUs;
    pRate->u32WinCount++;
    if (pRate->u32WinCount >= MEDIA_IMU_APP_RATE_WINDOW_COUNT) {
        /* One-minute cycle finished: keep real, restart max/min accumulation */
        pRate->u32WinCount = 0;
        pRate->fMaxHz = 0.0f;
        pRate->fMinHz = 0.0f;
    }
}

/**
 * @brief  IMU capture thread: reads continuously and prints every frame.
 *
 * @param  pArg  MEDIA_CONTEXT_S pointer (stImuThread and hImu are taken from it)
 *
 * @return Always returns NULL; exits after stImuThread.bRunning is cleared.
 *
 * @note   A read timeout (returns 0) is normal and the loop continues; only a read failure backs off for 100ms,
 *         avoiding log flooding on driver errors. This thread only captures and prints and takes no part in the video pipeline.
 */
APP_VOID *media_imu_getFrameThread(APP_VOID *pArg)
{
    MEDIA_CONTEXT_S    *pstMediaCtx = (MEDIA_CONTEXT_S *)pArg;
    MEDIA_IMU_THREAD_S *pstImu = NULL;
    COM_IMU_FRAME_T     astFrames[MEDIA_IMU_BATCH_MAX];
    APP_S32              nRet;
    APP_S32              i;
    APP_U64              u64NowUs;
    APP_U64              u64LastFifoCheckUs = 0;   /* last driver-drop check time (time-based) */

    if (!pstMediaCtx || !pstMediaCtx->hImu) {
        APP_LOG_ERR("IMU thread: invalid context");
        return NULL;
    }

    pstImu = &pstMediaCtx->stImuThread;
    pthread_setname_np(pthread_self(), "IMU_str");
    /* The statistics window start uses the global PTS (microseconds) and shares its time base with the IMU frame PTS (ax_sys_get_current_us),
     * avoiding the fixed offset between clock_gettime(CLOCK_MONOTONIC) and Timer64 disturbing the period/difference calculations. */
    (void)sdk_hal_base_getCurPts(&pstImu->u64OdrStartUs);

    while (pstImu->bRunning) {
        /* 1. Blocking read of a batch (at most 16 frames) */
        nRet = com_imu_inf_read(pstMediaCtx->hImu, astFrames, MEDIA_IMU_BATCH_MAX,
                            MEDIA_IMU_READ_TIMEOUT_MS);
        if (nRet > 0) {
            for (i = 0; i < nRet; i++) {
                COM_IMU_FRAME_T *pstFrame = &astFrames[i];

                /* Sample period: difference of two consecutive IMU PTS values (the PTS is the DRDY interrupt time, reflecting the real sample period) */
                if (pstImu->u64PrevPtsUs != 0 && pstFrame->u64PtsUs > pstImu->u64PrevPtsUs) {
                    pstImu->u64LastPeriodUs = pstFrame->u64PtsUs - pstImu->u64PrevPtsUs;
                }
                pstImu->u64PrevPtsUs = pstFrame->u64PtsUs;

                pstImu->u64LastPtsUs = pstFrame->u64PtsUs;
                pstImu->stLastFrame = *pstFrame;   /* Latest frame for cmd status display */
                /* Feed the IMU CDC bridge; BMI088 samples are paired there. */
                (void)com_imu_display_push_auto(pstFrame);
                pstImu->u64Total++;
                pstImu->u32OdrFrames++;
                if (pstFrame->u32Status & COM_IMU_STATUS_RAW_ACC) {
                    pstImu->u32AccOdrFrames++;
                }
                if (pstFrame->u32Status & COM_IMU_STATUS_RAW_GYR) {
                    pstImu->u32GyrOdrFrames++;
                }

                /* Per-axis presence: a paired frame carries both axes; diagnostic mode tags single-axis
                 * frames with RAW_ACC/RAW_GYR. A frame without RAW_GYR carries ACC, and vice versa. */
                {
                    const APP_BOOL bOnlyAcc = (0 != (pstFrame->u32Status & COM_IMU_STATUS_RAW_ACC));
                    const APP_BOOL bOnlyGyr = (0 != (pstFrame->u32Status & COM_IMU_STATUS_RAW_GYR));
                    const APP_BOOL bHasAcc  = bOnlyAcc || !bOnlyGyr;
                    const APP_BOOL bHasGyr  = bOnlyGyr || !bOnlyAcc;

                    /* app_get_timer: delivery rate measured on the system clock; 1 s sub-windows */
                    {
                        APP_U64 u64SysUs = 0;
                        if (APP_SUCCESS == sdk_hal_base_getCurPts(&u64SysUs)) {
                            pstImu->s64LastAgeUs = (APP_S64)(u64SysUs - pstFrame->u64PtsUs);
                            if (bHasAcc) {
                                pstImu->stAppRateAcc.u32Frames++;
                            }
                            if (bHasGyr) {
                                pstImu->stAppRateGyr.u32Frames++;
                            }
                            media_imu_app_rate_window(&pstImu->stAppRateAcc, u64SysUs);
                            media_imu_app_rate_window(&pstImu->stAppRateGyr, u64SysUs);
                        }
                    }
                }
            }
        } else if (nRet < 0) {
            /* Read failure: count it and back off briefly to avoid log flooding */
            pstImu->u64Errors++;
            APP_LOG_ERR("IMU read failed, ret=%d", nRet);
            usleep(100 * 1000);
        }
        /* nRet == 0 is a timeout, which is normal, so keep looping */

        (void)sdk_hal_base_getCurPts(&u64NowUs);

        /* 1b. Driver-side loss monitor, TIME-based (independent of output frames): if the BMI088
         * kfifo drop counter grew in the last second the reader fell behind and the driver
         * overwrote the oldest samples. Runs even when com_imu_inf_read() keeps returning 0, so a
         * "no data / low rate" symptom can still be attributed to the driver. A failed query
         * (bFifoStatsValid=0) does NOT move the baseline, avoiding spurious "recovered" alarms. */
        if (u64NowUs >= u64LastFifoCheckUs &&
            u64NowUs - u64LastFifoCheckUs >= 1000000ULL) {
            COM_IMU_STATS_T stDrvStats;

            u64LastFifoCheckUs = u64NowUs;
            if (APP_SUCCESS == com_imu_inf_get_stats(pstMediaCtx->hImu, &stDrvStats) &&
                stDrvStats.bFifoStatsValid) {
                if (stDrvStats.u64FifoDrops > pstImu->u64LastFifoDrops) {
                    APP_LOG_WAR("IMU driver kfifo OVERRUN: drops=%llu (+%llu since last check), "
                                "app read is behind",
                                (APP_U64)stDrvStats.u64FifoDrops,
                                (APP_U64)(stDrvStats.u64FifoDrops - pstImu->u64LastFifoDrops));
                }
                pstImu->u64LastFifoDrops = stDrvStats.u64FifoDrops;
            }
        }

        /* 2. Sample-rate window: closes on MEDIA_IMU_FPS_WINDOW_FRAMES frames (~10 s at 400 Hz),
         *    not printed to avoid log flooding; queried through cmd status. */
        if (pstImu->u32OdrFrames >= (APP_U32)MEDIA_IMU_FPS_WINDOW_FRAMES) {
            APP_U64 u64ElapsedUs = u64NowUs - pstImu->u64OdrStartUs;
            double dOdr = (u64ElapsedUs > 0) ?
                          (double)pstImu->u32OdrFrames * 1000000.0 / (double)u64ElapsedUs : 0.0;
            double dAcc = dOdr;
            double dGyr = dOdr;

            /* IRQ mode returns one single-axis frame per DRDY, so the total frame rate is
             * ACC + GYR. Report the two axes separately; FIFO/paired frames count once. */
            if (u64ElapsedUs > 0 &&
                (pstImu->u32AccOdrFrames + pstImu->u32GyrOdrFrames) > 0) {
                dAcc = (double)pstImu->u32AccOdrFrames * 1000000.0 / (double)u64ElapsedUs;
                dGyr = (double)pstImu->u32GyrOdrFrames * 1000000.0 / (double)u64ElapsedUs;
            }

            pstImu->fMeasuredOdrHz = (APP_F32)dOdr;
            pstImu->fMeasuredAccOdrHz = (APP_F32)dAcc;
            pstImu->fMeasuredGyrOdrHz = (APP_F32)dGyr;

            pstImu->u32OdrFrames = 0;
            pstImu->u32AccOdrFrames = 0;
            pstImu->u32GyrOdrFrames = 0;

            pstImu->u64OdrStartUs = u64NowUs;
        }
    }

    APP_LOG("IMU thread exiting, total=%llu errors=%llu",
            (APP_U64)pstImu->u64Total, (APP_U64)pstImu->u64Errors);
    return NULL;
}

/**
 * @brief  Start the IMU capture thread.
 *
 * @param  pstMediaCtx  Media runtime context (contains the [IMU] configuration from the ini).
 *
 * @return APP_SUCCESS on success (also returned when disabled); APP_ERR_INIT_FAILED when create
 *         or start fails.
 *
 * @note  A failure at any of create/start/thread-create rolls back the resources already allocated, leaving no half-initialized
 *        instance; no resource is created when disabled.
 */
APP_S32 media_imu_getFrameStart(MEDIA_CONTEXT_S *pstMediaCtx)
{
    const COM_CFG_IMU_S *pstCfg = NULL;
    MEDIA_IMU_THREAD_S  *pstImu = NULL;
    COM_IMU_ATTR_T       stAttr;

    SAMPLE_CHECK((!pstMediaCtx || !pstMediaCtx->pstComCfgIni), APP_ERR_POINTER_INVALID);

    pstCfg = &pstMediaCtx->pstComCfgIni->stImu;
    pstImu = &pstMediaCtx->stImuThread;

    /* 1. Return directly when disabled, creating no resource */
    if (!pstCfg->bEnable) {
        APP_LOG("[IMU] disabled by ini, skip IMU acquisition");
        return APP_SUCCESS;
    }

    /* 2. Create the IMU instance from the ini */
    memset(pstImu, 0, sizeof(*pstImu));

    com_imu_inf_attr_init(&stAttr, (COM_IMU_TYPE_E)pstCfg->s32Type);
    stAttr.eMode = (COM_IMU_MODE_E)pstCfg->s32Mode;
    if (pstCfg->szDevPath[0]) {
        snprintf(stAttr.szDevPath, sizeof(stAttr.szDevPath), "%s", pstCfg->szDevPath);
    }
    stAttr.nAccOdrReg = pstCfg->s32AccOdr;
    stAttr.nGyrOdrReg = pstCfg->s32GyrOdr;
    stAttr.u32TsTickHz = pstCfg->u32TsTickHz;

    if (APP_SUCCESS != com_imu_inf_create(&stAttr, &pstMediaCtx->hImu)) {
        APP_LOG_ERR("[IMU] create failed, chip=%s dev=%s mode=%d",
                    com_imu_inf_type_str((COM_IMU_TYPE_E)pstCfg->s32Type),
                    pstCfg->szDevPath[0] ? pstCfg->szDevPath : "(default)",
                    pstCfg->s32Mode);
        /* The IMU is only an optional data source: when the device is missing or the driver
         * is not loaded, warn and skip so video profiles keep streaming on boards without an IMU. */
        APP_LOG_WAR("[IMU] acquisition skipped, video pipeline continues");
        return APP_SUCCESS;
    }
    if (com_imu_inf_start(pstMediaCtx->hImu) != 0) {
        APP_LOG_ERR("[IMU] start failed");
        com_imu_inf_destroy(pstMediaCtx->hImu);
        pstMediaCtx->hImu = NULL;
        APP_LOG_WAR("[IMU] acquisition skipped, video pipeline continues");
        return APP_SUCCESS;
    }

    /* 3. Start the standalone capture thread */
    pstImu->bRunning = APP_TRUE;
    if (pthread_create(&pstImu->tid, NULL, media_imu_getFrameThread, pstMediaCtx) != 0) {
        APP_LOG_ERR("[IMU] thread create failed");
        pstImu->bRunning = APP_FALSE;
        com_imu_inf_destroy(pstMediaCtx->hImu);
        pstMediaCtx->hImu = NULL;
        APP_LOG_WAR("[IMU] acquisition skipped, video pipeline continues");
        return APP_SUCCESS;
    }

    /* 4. Start the IMU CDC bridge; failure is non-fatal. */
    if (pstMediaCtx->pstMediaCfg &&
        APP_SUCCESS != com_imu_display_auto_start()) {
        APP_LOG_WAR("[IMU] CDC display bridge init failed, IMU CDC unavailable");
    }

    APP_LOG("[IMU] acquisition started: chip=%s mode=%d",
            com_imu_inf_type_str((COM_IMU_TYPE_E)pstCfg->s32Type),
            (APP_S32)stAttr.eMode);
    return APP_SUCCESS;
}

/**
 * @brief  Stop the IMU capture thread and destroy the instance.
 *
 * @param  pstMediaCtx  Media runtime context.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure (null context).
 *
 * @note  The order must not be reversed: stop the thread before destroying the instance, otherwise the thread may still be blocked in read
 *        and access a closed fd.
 */
APP_S32 media_imu_getFrameStop(MEDIA_CONTEXT_S *pstMediaCtx)
{
    MEDIA_IMU_THREAD_S *pstImu = NULL;

    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);

    pstImu = &pstMediaCtx->stImuThread;

    /* 1. Let the thread exit before destroying the instance, so the fd is not closed while the thread is still in read */
    if (pstImu->bRunning) {
        pstImu->bRunning = APP_FALSE;
        (void)pthread_join(pstImu->tid, NULL);
    }

    /* 2. Stop the CDC writer after the IMU reader thread exits. */
    (void)com_imu_display_auto_stop();

    if (pstMediaCtx->hImu) {
        com_imu_inf_destroy(pstMediaCtx->hImu);
        pstMediaCtx->hImu = NULL;
    }

    APP_LOG("[IMU] acquisition stopped, total=%llu errors=%llu",
            (APP_U64)pstImu->u64Total, (APP_U64)pstImu->u64Errors);
    return APP_SUCCESS;
}
