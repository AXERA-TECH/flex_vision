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
 * @file    media_stereo.h
 * @brief   L2 media control layer - stereo depth frame fetch/inference and output thread interfaces.
 *
 * Thread model:
 *   worker thread: fetch raw frames from the left and right VIN channels -> timestamp check -> GDC/scaling -> NPU inference
 *                  -> convert float disparity to U16 -> push into the result ring queue;
 *   output thread: consumes the result queue independently and does downstream work such as statistics and file output.
 *
 * Design notes:
 * - the stereo camera does not take part in the multimedia pipeline (IVPS/VENC/SKEL/IVES) and only reads raw VIN frames;
 * - inference results are handed to the output thread through a 2-slot ring queue, so the inference thread is never blocked by a slow consumer.
 */
#ifndef _MEDIA_STEREO_H_
#define _MEDIA_STEREO_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <pthread.h>
#include "sdk_hal_base.h"
#include "com_uvc.h"

/* Forward declaration; the full definition is in media_flow.h. */
typedef struct MEDIA_CONTEXT_S MEDIA_CONTEXT_S;

/** Print interval of the result statistics log (counted by consumed frames). */
#define MEDIA_STEREO_LOG_INTERVAL     100


/**
 * @brief Stereo depth worker + output thread context.
 *
 * Two threads:
 * - worker : fetch VIN frames (left/right) -> PTS check -> GDC + NPU -> convert to U16
 * - output : consumes the result ring independently, so a slow consumer never blocks inference
 */
#define MEDIA_STEREO_RESULT_SLOTS 2

typedef struct {
    volatile APP_BOOL bRunning       ;           /* Thread running flag */
    APP_BOOL          bUsed          ;           /* Whether the feature is enabled */
    pthread_t        tidWorker      ;           /* Frame fetch + inference thread */
    pthread_t        tidOutput      ;           /* Result consumer thread */
    APP_U8            u8LeftPipe     ;           /* Left eye VIN pipe */
    APP_U8            u8RightPipe    ;           /* Right eye VIN pipe */
    APP_U32           u32PtsTolUs    ;           /* Maximum left/right PTS difference (microseconds) */
    APP_U32           u32Fps         ;           /* Inference frame rate limit */
    APP_U32           u32OutW        ;           /* Disparity map width */
    APP_U32           u32OutH        ;           /* Disparity map height */
    APP_VOID         *hStereo        ;           /* sdk_hal_stereo handle */
    APP_VOID         *hSensor        ;           /* sdk_hal_sensor handle (for VIN frame fetch) */
    COM_UVC_HANDLE   hUvc           ;           /* UVC depth channel handle (NULL when UVC output is off) */
    pthread_mutex_t  tLock          ;           /* Protects the result ring and counters */
    pthread_cond_t   tCond          ;           /* Wakes up when a result is queued */
    APP_U16          *pResult[MEDIA_STEREO_RESULT_SLOTS];  /* U16 disparity map of each slot */
    APP_U64           au64ResultPts[MEDIA_STEREO_RESULT_SLOTS]; /* Timestamp of each slot */
    APP_U32           u32Head        ;           /* Ring head (consumer side) */
    APP_U32           u32Tail        ;           /* Ring tail (producer side) */
    APP_U64           u64Processed   ;           /* Number of produced results */
    APP_U64           u64Dropped     ;           /* Number of results overwritten when the ring was full */
    APP_U64           u64TimeOut     ;           /* Frame fetch timeout count */
    APP_U64           u64PtsWarn     ;           /* Number of frames with left/right PTS deviation */
    APP_U64           u64Fail        ;           /* Inference failure count */
    APP_U64           u64StartUs     ;           /* Worker start timestamp */

    /* ---------- Depth visualization (grid display) ---------- */
    APP_BOOL          bDisplay       ;           /* Whether to send visualization frames into the grid */
    SDK_HAL_VIDEO_FRAME_S stVizLeft ;           /* Left eye visualization (rectified NV12 in AX_STEREO mode) */
    SDK_HAL_VIDEO_FRAME_S stVizRight;           /* Right eye visualization (rectified NV12 in AX_STEREO mode) */
    SDK_HAL_VIDEO_FRAME_S stVizDepth;           /* Depth pseudo-color map (BGR888), RTSP depth channel only */
    APP_BOOL          bVizReady      ;           /* At least one frame of visualization data exists */
    volatile APP_U64  u64VizPtsUs    ;           /* VIN PTS of the published eye pair, 0 = none yet */
    volatile APP_U64  u64VizLagUs    ;           /* Age of the tile vs. the newest canvas (0 = unknown) */
    volatile APP_U64  u64LastDepthPtsUs;         /* PTS of the most recent depth frame handed to UVC */
    APP_U64           u64TileSkip    ;           /* Canvases the tile was left out of (PTS outside the match window) */
    APP_U64           u64VizLagMaxUs ;           /* Worst tile age observed */
    pthread_mutex_t  tVizLock       ;           /* Visualization frame lock (worker writes, merge reads) */
} MEDIA_STEREO_THREAD_S;


/**
 * @brief Start the stereo depth threads.
 *
 * Threads are created only when [StereoDepth] enable=1 and stereo_left/stereo_right are configured validly;
 * otherwise it returns success directly and creates no thread.
 *
 * @param[in] pstMediaCtx Media context; input.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 */
APP_S32 media_stereo_start(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief Stop the stereo depth threads and release resources.
 *
 * @param[in] pstMediaCtx Media context; input.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 */
APP_S32 media_stereo_stop(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief Try to lock the current visualization frames (left/right eye images).
 *
 * Called by the grid composition thread: APP_TRUE means valid data was obtained, and the caller must call
 * media_stereo_viz_unlock() after use (when CropResize is done).
 *
 * @param[in]  pstMediaCtx Media context; input.
 * @param[out] ppLeft      Left eye NV12 image (rectified in APP_STEREO mode); output.
 * @param[out] ppRight     Right eye NV12 image (rectified in APP_STEREO mode); output.
 *
 * @return APP_TRUE on success; APP_FALSE when there is no visualization frame or display is disabled.
 *
 * @note The lock is only really held when APP_TRUE is returned; the caller must not call unlock after APP_FALSE.
 * @note This interface may block on tVizLock; do not perform time-consuming work while holding it (unlock after CropResize).
 */
APP_BOOL media_stereo_viz_lock(MEDIA_CONTEXT_S *pstMediaCtx,
                              const SDK_HAL_VIDEO_FRAME_S **ppLeft,
                              const SDK_HAL_VIDEO_FRAME_S **ppDepth);

/**
 * @brief Release the visualization frame lock.
 *
 * @param[in] pstMediaCtx Media context; input.
 *
 * @return None.
 *
 * @note Must be paired with media_stereo_viz_lock(); a missed unlock blocks the worker thread forever.
 */
APP_VOID media_stereo_viz_unlock(MEDIA_CONTEXT_S *pstMediaCtx);

#ifdef __cplusplus
}
#endif

#endif /* _MEDIA_STEREO_H_ */
