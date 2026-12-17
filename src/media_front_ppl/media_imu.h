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
 * @file    media_imu.h
 * @brief   L2 media control layer -- IMU capture thread interface declarations.
 *
 * The IMU is a data source independent of the video pipeline: driver -> /dev node -> com_imu_inf_read -> per-frame statistics.
 * Split out of media_thread_base so it can be started and stopped on its own.
 */
#ifndef _MEDIA_IMU_H_
#define _MEDIA_IMU_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <pthread.h>
#include "com_imu_inf.h"

/* Forward declaration; the full definition is in media_flow.h. */
typedef struct MEDIA_CONTEXT_S MEDIA_CONTEXT_S;

/* Maximum number of frames fetched by a single com_imu_inf_read */
#define MEDIA_IMU_BATCH_MAX             16
/* Read timeout (milliseconds) so exit requests are handled promptly */
#define MEDIA_IMU_READ_TIMEOUT_MS       200
/* Frame-rate evaluation window: 4000 frames is ~10 s at the default 400 Hz ODR.
 * Driven by the frame count rather than a timer, so a slower ODR simply makes the window
 * longer instead of reporting a rate over too few samples. */
#define MEDIA_IMU_FPS_WINDOW_FRAMES     4000
/* app_get_timer monitoring: one sub-window per second, max/min/real kept over 60 sub-windows
 * (one minute) and then restarted. */
#define MEDIA_IMU_APP_RATE_WINDOW_US    1000000ULL
#define MEDIA_IMU_APP_RATE_WINDOW_COUNT 60


/**
 * @brief App-side delivery rate: frames reaching this layer per 1 s sub-window.
 *
 * max/min/real are tracked over 60 sub-windows (one minute), then the cycle restarts. Kept per axis
 * so ACC and GYR can be compared against their own nominal ODR.
 */
typedef struct {
    APP_U64 u64SubStartUs ;          /* Start of the current 1 s sub-window (system time, microseconds) */
    APP_U32 u32Frames     ;          /* Frames of this axis delivered in the current sub-window */
    APP_U32 u32WinCount   ;          /* Completed sub-windows in the current 60 s cycle */
    APP_F32 fRealHz       ;          /* Rate of the latest completed sub-window */
    APP_F32 fMaxHz        ;          /* Max rate over the current 60 s cycle */
    APP_F32 fMinHz        ;          /* Min rate over the current 60 s cycle */
} MEDIA_IMU_APPRATE_S;

/**
 * @brief IMU standalone capture thread context.
 *
 * Design points:
 * - the thread only does read -> print, with no fusion with the video pipeline and no file output;
 * - no ring queue is allocated, avoiding extra memory and synchronization complexity;
 * - the sample rate is computed from frames within a window, so startup backlog does not skew it.
 */
typedef struct {
    volatile APP_BOOL bRunning;                  /* Thread running flag */
    pthread_t        tid;                       /* Thread handle */
    APP_U64           u64Total;                  /* Total captured frames */
    APP_U64           u64Errors;                 /* Read failure count */
    APP_U32           u32OdrFrames;              /* Frames in the current statistics window */
    APP_U32           u32AccOdrFrames;           /* ACC frames in the current statistics window (IRQ mode) */
    APP_U32           u32GyrOdrFrames;           /* GYR frames in the current statistics window (IRQ mode) */
    APP_F32           fMeasuredAccOdrHz;         /* Measured ACC rate (Hz); equals odr for paired frames */
    APP_F32           fMeasuredGyrOdrHz;         /* Measured GYR rate (Hz); equals odr for paired frames */
    APP_U64           u64OdrStartUs;             /* Start of the current statistics window (global PTS, microseconds) */
    APP_U64           u64LastFifoDrops;          /* BMI088 driver kfifo drop counter at the last window (loss monitor) */
    APP_F32           fMeasuredOdrHz;            /* Measured sample rate of the latest statistics window (Hz) */
    /* Two independent monitors, ACC and GYR reported separately:
     *   app_get_timer : system-time delivery rate, 1 s sub-windows, max/min/real over 60 of them;
     *   imu_write_pts : per-axis DRDY PTS period, 4000-sample windows, max/min/real. */
    MEDIA_IMU_APPRATE_S   stAppRateAcc;         /* app_get_timer: ACC */
    MEDIA_IMU_APPRATE_S   stAppRateGyr;         /* app_get_timer: GYR */
    APP_U64           u64LastPtsUs;              /* IMU timestamp of the latest frame (microseconds, global PTS domain) */
    APP_U64           u64PrevPtsUs;              /* IMU timestamp of the previous frame (microseconds, used to compute the sample period) */
    APP_U64           u64LastPeriodUs;           /* Latest sample period (microseconds, last - prev) */
    APP_S64           s64LastAgeUs;              /* Latest frame system time - IMU PTS (microseconds; positive means the PTS lags) */
    COM_IMU_FRAME_T  stLastFrame;               /* Latest frame data (used for status display, concurrent updates allowed) */
} MEDIA_IMU_THREAD_S;


/**
 * @brief  Start the IMU capture thread.
 *
 * @param[in] pstMediaCtx Media runtime context (contains the [IMU] configuration from the ini).
 *
 * @return APP_SUCCESS on success (also returned when disabled); APP_ERR_INIT_FAILED when create/start fails.
 *
 * @note  A failure at any of create/start/thread-create rolls back the resources already allocated, leaving no half-initialized instance.
 */
APP_S32 media_imu_getFrameStart(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief  Stop the IMU capture thread and destroy the instance (idempotent).
 *
 * @param[in] pstMediaCtx Media runtime context.
 *
 * @return APP_SUCCESS on success.
 */
APP_S32 media_imu_getFrameStop(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief  IMU capture thread body: reads continuously and prints every frame.
 *
 * @param[in] pArg MEDIA_CONTEXT_S pointer.
 *
 * @return Always returns NULL; exits after stImuThread.bRunning is cleared.
 */
APP_VOID *media_imu_getFrameThread(APP_VOID *pArg);

#ifdef __cplusplus
}
#endif

#endif /* _MEDIA_IMU_H_ */
