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
 * @file    media_stereo.c
 * @brief   L2 media control layer - stereo depth frame fetch/inference and output thread implementation.
 *
 * Data flow:
 *   VIN left/right frames -> timestamp check -> sdk_hal_stereo_run() (scaling/GDC + NPU)
 *   -> convert float disparity to U16 -> 2-slot ring queue -> consumed by the output thread.
 *
 * Notes:
 * - stereo cameras take no part in the multimedia pipeline, so raw VIN frames are read directly here;
 * - frame fetch/release always go through the sdk_hal_sensor wrapper and this file never calls the SDK directly;
 * - inference results are consumed by a dedicated output thread, so a slow consumer never blocks inference.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>

#include "media_flow.h"
#include "media_stereo.h"
#include "sdk_hal_stereo.h"
#include "sdk_hal_sensor.h"
#include "com_stereo_tool.h"
#include "platform.h"

/* 64-bit physical/virtual address <-> pointer. AX615 is 32-bit, so the narrow
 * branch is explicit to keep -Wall clean; addresses above 4G only exist on 64-bit. */
static APP_VOID *media_stereo_u64_to_ptr(APP_U64 u64Addr)
{
#if UINTPTR_MAX < 0xFFFFFFFFFFFFFFFFULL
    return (APP_VOID *)(uintptr_t)(APP_U32)u64Addr;
#else
    return (APP_VOID *)(uintptr_t)u64Addr;
#endif
}



/**
 * @brief Allocate one visualization frame buffer (physically contiguous, readable by synchronous IVPS interfaces).
 *
 * @param[out] pFrame Frame descriptor; output.
 * @param[in]  u32W   Width; input.
 * @param[in]  u32H   Height; input.
 * @param[in]  bBgr   APP_TRUE for BGR888 (depth pseudo-color), otherwise NV12 (left eye thumbnail).
 * @param[in]  pName  Allocation tag; input.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note The memory must be physically contiguous: downstream TDP / VPP only accepts physical addresses.
 * @note BGR888 aligns the stride to 16 bytes and NV12 to 128 bytes, with the UV plane right after the Y plane.
 * @note The allocated memory must be returned by media_stereo_free_viz(); the two must be used as a strict pair.
 */
static APP_S32 media_stereo_alloc_viz(SDK_HAL_VIDEO_FRAME_S *pFrame, APP_U32 u32W, APP_U32 u32H,
                                     APP_BOOL bBgr, const APP_CHAR *pName)
{
    APP_U64   u64Phy = 0;
    APP_VOID *pVir   = NULL;
    APP_U32   u32Stride;

    memset(pFrame, 0, sizeof(*pFrame));
    /* The two formats need different stride alignment: TDP writes BGR888 at 16 bytes and the NV12 UV plane requires 128 bytes. */
    if (bBgr) {
        u32Stride = ALIGN_UP(u32W * 3u, 16);
        pFrame->u32FrameSize = u32Stride * u32H;
        pFrame->eImgFormat   = SDK_HAL_PIXEL_FORMAT_BGR888;
    } else {
        u32Stride = ALIGN_UP_128(u32W);
        pFrame->u32FrameSize = u32Stride * u32H * 3u / 2u;
        pFrame->eImgFormat   = SDK_HAL_PIXEL_FORMAT_YUV420_SEMIPLANAR;
    }
    pFrame->u32Width        = u32W;
    pFrame->u32Height       = u32H;
    pFrame->u32PicStride[0] = u32Stride;
    pFrame->u32PicStride[1] = bBgr ? 0 : u32Stride;
    pFrame->stCompressInfo.enCompressMode = SDK_HAL_COMPRESS_MODE_NONE;

    if (APP_SUCCESS != sdk_hal_base_memAlloc(&u64Phy, &pVir, pFrame->u32FrameSize, 128, pName)) {
        APP_LOG_ERR("stereo viz alloc(%s, %ux%u) failed", pName, u32W, u32H);
        memset(pFrame, 0, sizeof(*pFrame));
        return APP_ERR_MALLOC_FAILED;
    }
    pFrame->u64PhyAddr[0] = u64Phy;
    pFrame->u64VirAddr[0] = (APP_U64)(uintptr_t)pVir;
    if (!bBgr) {
        pFrame->u64PhyAddr[1] = u64Phy + u32Stride * u32H;
        pFrame->u64VirAddr[1] = (APP_U64)(uintptr_t)pVir + u32Stride * u32H;
    }
    return APP_SUCCESS;
}

/**
 * @brief Release the visualization frame memory.
 *
 * @param[in] pFrame Visualization frame descriptor; input (cleared before return, so it can be called repeatedly).
 *
 * @return None.
 *
 * @note Only the physical block of plane 0 is freed: the NV12 UV plane address is derived from the Y plane base,
 *       not allocated separately, and freeing it again trips an SDK assertion.
 */
static APP_VOID media_stereo_free_viz(SDK_HAL_VIDEO_FRAME_S *pFrame)
{
    if (pFrame->u64PhyAddr[0] && pFrame->u64VirAddr[0]) {
        (void)sdk_hal_base_memFree(pFrame->u64PhyAddr[0], media_stereo_u64_to_ptr(pFrame->u64VirAddr[0]));
    }
    memset(pFrame, 0, sizeof(*pFrame));
}

/**
 * @brief Update the visualization frames (left eye thumbnail / depth pseudo-color map).
 *
 * Called from the worker side; the lock is held while writing so the grid composition thread never reads a half frame.
 *
 * @param[in] pThread Thread context; input.
 * @param[in] pLeft   Left eye raw frame; NULL means no update this time; input.
 * @param[in] pDepth  Converted U16 depth map; NULL means no update this time; input.
 *
 * @return None.
 *
 * @note Called by the worker thread; internally protected by tVizLock, mutually exclusive with viz_lock in the grid composition thread.
 * @note The cache must be flushed after writing the pseudo-color map, otherwise TDP reads stale DDR data.
 */
static APP_VOID media_stereo_update_viz(MEDIA_STEREO_THREAD_S *pThread,
                                       const SDK_HAL_VIDEO_FRAME_INFO_S *pLeft, const APP_U16 *pDepth)
{
    pthread_mutex_lock(&pThread->tVizLock);

    if (pLeft) {
        /* A thumbnail failure does not affect the main depth flow; the next frame tries again.
         * The crop-resize goes through the HAL so L2 does not call the SDK directly.
         * APP_FALSE keeps the aspect ratio (letterbox), matching the previous behavior. */
        (void)sdk_hal_ivps_cropResize(&pLeft->stVFrame, &pThread->stVizLeft, APP_FALSE);
        /* The HAL does not carry u64PTS through; the composer matches tiles by PTS, so stamp it. */
        pThread->stVizLeft.u64PTS = pLeft->stVFrame.u64PTS;
        /* Lock-free copy for the composer's PTS match: it has to choose which
         * held tap frame to stitch before it takes tVizLock. */
        pThread->u64VizPtsUs = pThread->stVizLeft.u64PTS;
    }
    if (pDepth && pThread->stVizDepth.u64VirAddr[0]) {
        com_stereo_tool_depth_render(pDepth, pThread->u32OutW * pThread->u32OutH, 2048,
                                     (APP_U8 *)media_stereo_u64_to_ptr(pThread->stVizDepth.u64VirAddr[0]));
        sdk_hal_base_flushCache(pThread->stVizDepth.u64PhyAddr[0],
                                media_stereo_u64_to_ptr(pThread->stVizDepth.u64VirAddr[0]),
                                pThread->stVizDepth.u32FrameSize);
    }
    pThread->bVizReady = APP_TRUE;
    pthread_mutex_unlock(&pThread->tVizLock);
}

/**
 * @brief Read the monotonic clock and return microseconds.
 *
 * Uses CLOCK_MONOTONIC so system time adjustments do not affect frame rate statistics.
 *
 * @return Microseconds of the current monotonic clock.
 */
static APP_U64 media_stereo_now_us(APP_VOID)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (APP_U64)ts.tv_sec * 1000000ULL + (APP_U64)ts.tv_nsec / 1000ULL;
}

/**
 * @brief Convert the NPU float disparity map to U16 fixed point (U12.4).
 *
 * The conversion matches the reference sample: add a 0.3 bias, clamp to [0, 128],
 * then multiply by 16 to get 4 fractional bits; downstream value/16 restores the disparity pixel value.
 *
 * @param[in]  pDisp     Float disparity map; input.
 * @param[out] pOut      U16 output buffer; output.
 * @param[in]  u32Pixels Pixel count; input.
 *
 * @return None.
 *
 * @note The output format is U12.4: downstream value/16 gives the disparity pixel value; adding 0.5 rounds to nearest.
 */
static APP_VOID media_stereo_convert(const APP_F32 *pDisp, APP_U16 *pOut, APP_U32 u32Pixels)
{
    APP_U32 i;

    for (i = 0; i < u32Pixels; i++) {
        APP_F32 fValue = pDisp[i] + 0.3f;

        if (fValue < 0.0f) {
            fValue = 0.0f;
        } else if (fValue > 128.0f) {
            fValue = 128.0f;
        }
        pOut[i] = (APP_U16)(fValue * 16.0f + 0.5f);
    }
}

/**
 * @brief Push one depth result into the ring queue.
 *
 * When the queue is full the oldest frame is overwritten and the dropped counter is incremented, so the inference thread is never blocked by the consumer.
 * The lock is required: head/tail and slot contents are shared by the worker and output threads. The lock here only
 * protects one memcpy (640x384x2 is about 0.5MB and takes tens of microseconds), which is negligible compared with the hundred-millisecond
 * cost of inference, so the locking is not split further.
 *
 * @param[in] pThread Thread context; input.
 * @param[in] pDepth  U16 depth data; input.
 * @param[in] u64Pts  Timestamp of the frame (microseconds); input.
 *
 * @return None.
 *
 * @note A full queue overwrites the oldest frame instead of blocking, so the producer never stalls on a full queue.
 */
static APP_VOID media_stereo_push(MEDIA_STEREO_THREAD_S *pThread, const APP_U16 *pDepth, APP_U64 u64Pts)
{
    APP_U32 u32Pixels = pThread->u32OutW * pThread->u32OutH;
    APP_U32 u32Tail;

    pthread_mutex_lock(&pThread->tLock);

    u32Tail = pThread->u32Tail;
    if (((u32Tail + 1u) % MEDIA_STEREO_RESULT_SLOTS) == pThread->u32Head) {
        /* Queue full: drop the oldest frame so the inference side never stalls. */
        pThread->u32Head = (pThread->u32Head + 1u) % MEDIA_STEREO_RESULT_SLOTS;
        pThread->u64Dropped++;
    }
    memcpy(pThread->pResult[u32Tail], pDepth, (size_t)u32Pixels * sizeof(APP_U16));
    pThread->au64ResultPts[u32Tail] = u64Pts;
    pThread->u32Tail = (u32Tail + 1u) % MEDIA_STEREO_RESULT_SLOTS;

    pthread_cond_signal(&pThread->tCond);
    pthread_mutex_unlock(&pThread->tLock);
}

/**
 * @brief Worker thread body: fetch left/right frames -> timestamp check -> inference -> publish result.
 *
 * Per-round flow:
 *   1. Fetch the left and right VIN frames through the sdk_hal_sensor wrappers;
 *   2. Compare the left/right timestamps; an excessive difference only warns (multi-camera hardware sync is not supported yet) and inference continues;
 *   3. Call sdk_hal_stereo_run() to perform scaling/undistortion and NPU inference;
 *   4. Return the VIN frames, convert the float disparity to U16 and enqueue it;
 *   5. Throttle to the configured frame rate.
 *
 * @param[in] pArg MEDIA_STEREO_THREAD_S pointer; input.
 *
 * @return NULL when the thread exits.
 */
static APP_VOID *media_stereo_worker_thread(APP_VOID *pArg)
{
    MEDIA_STEREO_THREAD_S *pThread = (MEDIA_STEREO_THREAD_S *)pArg;
    SDK_HAL_STEREO_RESULT_S stResult;
    SDK_HAL_VIDEO_FRAME_INFO_S stLeft;
    SDK_HAL_VIDEO_FRAME_INFO_S stRight;
    APP_U16 *pDepth = NULL;
    APP_U32 u32Pixels = pThread->u32OutW * pThread->u32OutH;
    APP_U64 u64PeriodUs = pThread->u32Fps ? (1000000ULL / pThread->u32Fps) : 100000ULL;
    APP_U64 u64InferUs = 0;
    APP_U64 u64Count = 0;

    pDepth = (APP_U16 *)malloc((size_t)u32Pixels * sizeof(APP_U16));
    if (!pDepth) {
        APP_LOG_ERR("stereo worker: depth buffer allocation failed");
        return NULL;
    }

    APP_LOG("stereo worker started: pipes L=%u R=%u, fps=%u, pts_tol=%uus, out=%ux%u",
            pThread->u8LeftPipe, pThread->u8RightPipe, pThread->u32Fps,
            pThread->u32PtsTolUs, pThread->u32OutW, pThread->u32OutH);

    while (pThread->bRunning) {
        APP_U64 u64Begin = media_stereo_now_us();
        APP_U64 u64PtsL = 0;
        APP_U64 u64PtsR = 0;
        APP_S32 s32Ret;

        memset(&stLeft, 0, sizeof(stLeft));
        memset(&stRight, 0, sizeof(stRight));

        /* 1. Fetch the left eye raw frame; back off briefly when unavailable to avoid busy spinning. */
        s32Ret = sdk_hal_sensor_get_yuv_frame(pThread->hSensor, pThread->u8LeftPipe,
                                              SDK_HAL_VIN_CHN_ID_MAIN, &stLeft, 200);
        if (APP_SUCCESS != s32Ret) {
            /* Timeouts keep happening when there is no stream, so only the first is logged and later ones only increment the counter to avoid log flooding. */
            if (0 == pThread->u64TimeOut) {
                APP_LOG_WAR("stereo: left VIN fetch failed, pipe=%u ret=0x%x (further failures counted only)",
                            pThread->u8LeftPipe, s32Ret);
            }
            pThread->u64TimeOut++;
            usleep(2000);
            continue;
        }

        /* 2. Fetch the right eye raw frame; return the left frame first on failure so no VIN buffer is held. */
        s32Ret = sdk_hal_sensor_get_yuv_frame(pThread->hSensor, pThread->u8RightPipe,
                                              SDK_HAL_VIN_CHN_ID_MAIN, &stRight, 200);
        if (APP_SUCCESS != s32Ret) {
            if (0 == pThread->u64TimeOut) {
                APP_LOG_WAR("stereo: right VIN fetch failed, pipe=%u ret=0x%x (further failures counted only)",
                            pThread->u8RightPipe, s32Ret);
            }
            (void)sdk_hal_sensor_release_yuv_frame(pThread->hSensor, pThread->u8LeftPipe,
                                                   SDK_HAL_VIN_CHN_ID_MAIN, &stLeft);
            pThread->u64TimeOut++;
            usleep(2000);
            continue;
        }

        /* 3. Timestamp check: the left and right frames should come from the same moment. Multi-camera hardware sync is not supported yet,
         *    so free-running sensors have a fixed phase difference; an excessive difference only warns and inference still continues. */
        u64PtsL = stLeft.stVFrame.u64PTS;
        u64PtsR = stRight.stVFrame.u64PTS;
        {
            APP_U64 u64Diff = (u64PtsL > u64PtsR) ? (u64PtsL - u64PtsR) : (u64PtsR - u64PtsL);

            if (u64Diff > pThread->u32PtsTolUs) {
                pThread->u64PtsWarn++;
                if (pThread->u64PtsWarn <= 3) {
                    APP_LOG_WAR("stereo: PTS skew %lluus > %uus, depth still produced "
                                "(multi-sensor sync not enabled yet)",
                                (APP_U64)u64Diff, pThread->u32PtsTolUs);
                }
            }
        }

        /* 4. Scaling/undistortion + NPU inference. */
        memset(&stResult, 0, sizeof(stResult));
        s32Ret = sdk_hal_stereo_run(pThread->hStereo,
                                    &stLeft.stVFrame,
                                    &stRight.stVFrame,
                                    &stResult);

        /* 5. Generate the left eye thumbnail (must be done before returning the VIN frames). */
        if (pThread->bDisplay) {
            media_stereo_update_viz(pThread, &stLeft, NULL);
        }

        /* 5.1 Return both VIN frames as soon as inference ends. */
        (void)sdk_hal_sensor_release_yuv_frame(pThread->hSensor, pThread->u8LeftPipe,
                                               SDK_HAL_VIN_CHN_ID_MAIN, &stLeft);
        (void)sdk_hal_sensor_release_yuv_frame(pThread->hSensor, pThread->u8RightPipe,
                                               SDK_HAL_VIN_CHN_ID_MAIN, &stRight);

        if (APP_SUCCESS != s32Ret) {
            pThread->u64Fail++;
            usleep(10000);
            continue;
        }

        /* 6. Convert the float disparity to U16 and enqueue it. */
        if (stResult.pDisparity && stResult.u32DisparityBytes >= u32Pixels * sizeof(APP_F32)) {
            media_stereo_convert(stResult.pDisparity, pDepth, u32Pixels);
            if (pThread->bDisplay) {
                media_stereo_update_viz(pThread, NULL, pDepth);
            }
            media_stereo_push(pThread, pDepth, u64PtsL);
            pThread->u64Processed++;
        } else {
            pThread->u64Fail++;
        }
        (void)sdk_hal_stereo_release(pThread->hStereo, &stResult);

        u64Count++;
        u64InferUs += media_stereo_now_us() - u64Begin;

        /* 7. Throttle to the configured frame rate. */
        {
            APP_U64 u64Elapsed = media_stereo_now_us() - u64Begin;

            if (u64Elapsed < u64PeriodUs) {
                usleep((useconds_t)(u64PeriodUs - u64Elapsed));
            }
        }
    }

    /* Wake the output thread so it can exit. */
    pthread_mutex_lock(&pThread->tLock);
    pthread_cond_broadcast(&pThread->tCond);
    pthread_mutex_unlock(&pThread->tLock);

    if (u64Count && u64InferUs) {
        APP_LOG("stereo worker exit: iterations=%llu avg=%.2fms",
                (APP_U64)u64Count, (double)u64InferUs / 1000.0 / (double)u64Count);
    }
    free(pDepth);
    return NULL;
}

/**
 * @brief Output thread body: consumes depth results independently.
 *
 * Decoupled from the inference thread; handles statistics, first-frame file dump and possible future downstream work such as encoding/point clouds.
 *
 * @param[in] pArg MEDIA_STEREO_THREAD_S pointer; input.
 *
 * @return NULL when the thread exits.
 */
static APP_VOID *media_stereo_output_thread(APP_VOID *pArg)
{
    MEDIA_STEREO_THREAD_S *pThread = (MEDIA_STEREO_THREAD_S *)pArg;
    APP_U32 u32Pixels = pThread->u32OutW * pThread->u32OutH;
    APP_U64 u64Consumed = 0;
    APP_BOOL bDumped = APP_FALSE;

    APP_LOG("stereo output thread started");

    /* The exit condition includes head != tail: after stop, the remaining results in the queue are consumed before exit,
     * so the last frame is not lost from the statistics. */
    while (pThread->bRunning || (pThread->u32Head != pThread->u32Tail)) {
        APP_U16 *pDepth = NULL;

        pthread_mutex_lock(&pThread->tLock);
        /* Use timedwait instead of wait: even if the producer exits abnormally without signaling,
         * the loop periodically returns to the top to check bRunning, guaranteeing that stop can always exit. */
        while (pThread->bRunning && (pThread->u32Head == pThread->u32Tail)) {
            struct timespec ts;

            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 100 * 1000 * 1000;
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec += 1;
                ts.tv_nsec -= 1000000000L;
            }
            (void)pthread_cond_timedwait(&pThread->tCond, &pThread->tLock, &ts);
        }
        if (pThread->u32Head != pThread->u32Tail) {
            pDepth = pThread->pResult[pThread->u32Head];
            pThread->u32Head = (pThread->u32Head + 1u) % MEDIA_STEREO_RESULT_SLOTS;
        }
        pthread_mutex_unlock(&pThread->tLock);

        if (!pDepth) {
            continue;
        }

        /* Dump the first frame to a file to confirm the inference output is valid. */
        if (!bDumped) {
            char szPath[128];
            FILE *pFile;

            snprintf(szPath, sizeof(szPath), "/tmp/stereo_depth_%ux%u_u16.bin",
                     pThread->u32OutW, pThread->u32OutH);
            pFile = fopen(szPath, "wb");
            if (pFile) {
                (void)fwrite(pDepth, sizeof(APP_U16), (size_t)u32Pixels, pFile);
                fclose(pFile);
                APP_LOG("stereo first depth dumped to %s", szPath);
            }
            bDumped = APP_TRUE;
        }

        u64Consumed++;
        if (0 == (u64Consumed % MEDIA_STEREO_LOG_INTERVAL)) {
            APP_U64 u64ElapsedUs = media_stereo_now_us() - pThread->u64StartUs;

            APP_LOG("stereo depth: processed=%llu dropped=%llu timeout=%llu fail=%llu pts_warn=%llu fps=%.2f",
                    (APP_U64)pThread->u64Processed,
                    (APP_U64)pThread->u64Dropped,
                    (APP_U64)pThread->u64TimeOut,
                    (APP_U64)pThread->u64Fail,
                    (APP_U64)pThread->u64PtsWarn,
                    u64ElapsedUs ? (double)pThread->u64Processed * 1000000.0 / (double)u64ElapsedUs : 0.0);
        }
    }

    APP_LOG("stereo output thread exit: consumed=%llu", (APP_U64)u64Consumed);
    return NULL;
}

/**
 * @brief Start the stereo depth service.
 *
 * Checks the ini configuration, allocates the result buffers, creates the HAL handle and starts the worker/output threads;
 * any failing step rolls back the resources already allocated.
 *
 * @param[in] pstMediaCtx Media context; input.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note Must be called after sdk_hal_sensor_init(): the worker uses hSensor directly to fetch VIN frames.
 * @note Both threads are joined by media_stereo_stop(); bUsed is the idempotence criterion for stop.
 * @note Failure rollback has two levels: EXIT_TEARDOWN releases the thread synchronization primitives and the HAL handle, EXIT_FREE only handles heap memory,
 *       so the goto targets must not be swapped.
 */
APP_S32 media_stereo_start(MEDIA_CONTEXT_S *pstMediaCtx)
{
    MEDIA_STEREO_THREAD_S *pThread = NULL;
    const MEDIA_CFG_STEREO_S *pCfg = NULL;
    SDK_HAL_STEREO_SETUP_ARGS_S stArgs;
    APP_U32 i;
    APP_S32 s32Ret = APP_SUCCESS;

    SAMPLE_CHECK((!pstMediaCtx || !pstMediaCtx->pstMediaCfg), APP_ERR_POINTER_INVALID);

    pThread = &pstMediaCtx->stStereoThread;
    pCfg    = pstMediaCtx->pstMediaCfg->pstStereo;

    memset(pThread, 0, sizeof(*pThread));
    if (!pCfg->bEnable) {
        APP_LOG("stereo depth disabled");
        return APP_SUCCESS;
    }
    if (!pCfg->bHasLeft || !pCfg->bHasRight) {
        APP_LOG_ERR("stereo depth enabled but stereo_left/stereo_right is not configured");
        return APP_ERR_INVALID_PARAM;
    }

    /* 1. Cache the runtime parameters. */
    pThread->u8LeftPipe  = pCfg->u8LeftPipe;
    pThread->u8RightPipe = pCfg->u8RightPipe;
    pThread->u32PtsTolUs = pCfg->u32PtsTolMs * 1000u;
    pThread->u32Fps      = pCfg->u32Fps;
    pThread->u32OutW     = pCfg->u32OutWidth;
    pThread->u32OutH     = pCfg->u32OutHeight;
    pThread->hSensor     = pstMediaCtx->hSensor;
    pThread->bDisplay    = pCfg->bDisplay;
    pThread->u32Head     = 0;
    pThread->u32Tail     = 0;

    /* 1.1 Visualization frames: left eye thumbnail (NV12) + depth pseudo-color map (BGR888). */
    if (pThread->bDisplay) {
        s32Ret = media_stereo_alloc_viz(&pThread->stVizLeft,
                                        pCfg->u32VizWidth, pCfg->u32VizHeight,
                                        APP_FALSE, "stereo_viz_left");
        if (APP_SUCCESS != s32Ret) {
            goto EXIT_FREE;
        }
        s32Ret = media_stereo_alloc_viz(&pThread->stVizDepth,
                                        pThread->u32OutW, pThread->u32OutH,
                                        APP_TRUE, "stereo_viz_depth");
        if (APP_SUCCESS != s32Ret) {
            goto EXIT_FREE;
        }
    }

    /* 2. Allocate the slot buffers of the result ring queue. */
    for (i = 0; i < MEDIA_STEREO_RESULT_SLOTS; i++) {
        pThread->pResult[i] = (APP_U16 *)malloc((size_t)pThread->u32OutW * pThread->u32OutH * sizeof(APP_U16));
        if (!pThread->pResult[i]) {
            s32Ret = APP_ERR_MALLOC_FAILED;
            goto EXIT_FREE;
        }
    }

    /* 3. Create the GDC + NPU handle. */
    memset(&stArgs, 0, sizeof(stArgs));
    stArgs.bEnableGdc     = pCfg->bEnableGdc;
    stArgs.u32CalibWidth  = pCfg->u32CalibWidth;
    stArgs.u32CalibHeight = pCfg->u32CalibHeight;
    stArgs.u32OutWidth    = pCfg->u32OutWidth;
    stArgs.u32OutHeight   = pCfg->u32OutHeight;
    snprintf(stArgs.szModelPath, sizeof(stArgs.szModelPath), "%s", pCfg->szModelPath);
    snprintf(stArgs.szLeftMesh, sizeof(stArgs.szLeftMesh), "%s", pCfg->szLeftMesh);
    snprintf(stArgs.szRightMesh, sizeof(stArgs.szRightMesh), "%s", pCfg->szRightMesh);

    s32Ret = sdk_hal_stereo_setup(&stArgs, &pThread->hStereo);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("sdk_hal_stereo_setup failed, ret=0x%x", s32Ret);
        goto EXIT_FREE;
    }

    /* 4. Initialize the synchronization primitives and start the threads. */
    pthread_mutex_init(&pThread->tLock, NULL);
    pthread_cond_init(&pThread->tCond, NULL);
    pthread_mutex_init(&pThread->tVizLock, NULL);
    pThread->u64StartUs = media_stereo_now_us();
    pThread->bRunning   = APP_TRUE;

    if (0 != pthread_create(&pThread->tidWorker, NULL, media_stereo_worker_thread, pThread)) {
        APP_LOG_ERR("stereo worker thread create failed");
        s32Ret = APP_ERR_INIT_FAILED;
        goto EXIT_TEARDOWN;
    }
    if (0 != pthread_create(&pThread->tidOutput, NULL, media_stereo_output_thread, pThread)) {
        APP_LOG_ERR("stereo output thread create failed");
        pThread->bRunning = APP_FALSE;
        (void)pthread_join(pThread->tidWorker, NULL);
        s32Ret = APP_ERR_INIT_FAILED;
        goto EXIT_TEARDOWN;
    }
    pThread->bUsed = APP_TRUE;

    APP_LOG("stereo depth started: L(pipe=%u) R(pipe=%u) %ux%u @%ufps gdc=%d",
            pThread->u8LeftPipe, pThread->u8RightPipe, pThread->u32OutW, pThread->u32OutH,
            pThread->u32Fps, pCfg->bEnableGdc);
    return APP_SUCCESS;

EXIT_TEARDOWN:
    pthread_mutex_destroy(&pThread->tLock);
    pthread_cond_destroy(&pThread->tCond);
    pthread_mutex_destroy(&pThread->tVizLock);
    (void)sdk_hal_stereo_teardown(pThread->hStereo);
    pThread->hStereo = NULL;
EXIT_FREE:
    for (i = 0; i < MEDIA_STEREO_RESULT_SLOTS; i++) {
        free(pThread->pResult[i]);
        pThread->pResult[i] = NULL;
    }
    media_stereo_free_viz(&pThread->stVizLeft);
    media_stereo_free_viz(&pThread->stVizDepth);
    return s32Ret;
}

/**
 * @brief Stop the stereo depth service and release all resources.
 *
 * Clears the running flag, wakes the output thread and then joins both threads; safe to re-enter and returns directly when not started.
 *
 * @param[in] pstMediaCtx Media context; input.
 *
 * @return APP_SUCCESS on success.
 *
 * @note The join order is fixed as worker -> output: output uses the live pResult slots,
 *       so the ring queue may only be released after the producer has fully exited.
 * @note bRunning=APP_FALSE must be set before broadcast, otherwise the output thread keeps waiting on cond_timedwait
 *       for the remaining 100ms and needlessly lengthens teardown.
 */
APP_S32 media_stereo_stop(MEDIA_CONTEXT_S *pstMediaCtx)
{
    MEDIA_STEREO_THREAD_S *pThread = NULL;
    APP_U32 i;

    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);
    pThread = &pstMediaCtx->stStereoThread;

    if (!pThread->bUsed) {
        return APP_SUCCESS;
    }

    pThread->bRunning = APP_FALSE;
    pthread_mutex_lock(&pThread->tLock);
    pthread_cond_broadcast(&pThread->tCond);
    pthread_mutex_unlock(&pThread->tLock);

    (void)pthread_join(pThread->tidWorker, NULL);
    (void)pthread_join(pThread->tidOutput, NULL);

    pthread_mutex_destroy(&pThread->tLock);
    pthread_cond_destroy(&pThread->tCond);
    pthread_mutex_destroy(&pThread->tVizLock);
    media_stereo_free_viz(&pThread->stVizLeft);
    media_stereo_free_viz(&pThread->stVizDepth);
    if (pThread->hStereo) {
        (void)sdk_hal_stereo_teardown(pThread->hStereo);
        pThread->hStereo = NULL;
    }
    for (i = 0; i < MEDIA_STEREO_RESULT_SLOTS; i++) {
        free(pThread->pResult[i]);
        pThread->pResult[i] = NULL;
    }
    pThread->bUsed = APP_FALSE;

    APP_LOG("stereo depth stopped: processed=%llu dropped=%llu timeout=%llu fail=%llu pts_warn=%llu",
            (APP_U64)pThread->u64Processed, (APP_U64)pThread->u64Dropped,
            (APP_U64)pThread->u64TimeOut, (APP_U64)pThread->u64Fail, (APP_U64)pThread->u64PtsWarn);
    return APP_SUCCESS;
}


/**
 * @brief Try to lock the current visualization frames.
 *
 * The grid composition thread calls this interface and media_stereo_viz_unlock() around compose,
 * so the worker cannot rewrite the same memory during composition.
 *
 * @param[in]  pstMediaCtx Media context; input.
 * @param[out] ppLeft      Left eye NV12 thumbnail; output.
 * @param[out] ppDepth     Depth BGR888 pseudo-color map; output.
 *
 * @return APP_TRUE when locked and valid frames are returned; APP_FALSE when not locked (the caller must not unlock).
 *
 * @note Returns directly when bVizReady is false, avoiding an all-zero blank canvas in the grid.
 */
APP_BOOL media_stereo_viz_lock(MEDIA_CONTEXT_S *pstMediaCtx,
                              const SDK_HAL_VIDEO_FRAME_S **ppLeft,
                              const SDK_HAL_VIDEO_FRAME_S **ppDepth)
{
    MEDIA_STEREO_THREAD_S *pThread = NULL;

    if (!pstMediaCtx || !ppLeft || !ppDepth) {
        return APP_FALSE;
    }
    pThread = &pstMediaCtx->stStereoThread;
    if (!pThread->bUsed || !pThread->bDisplay || !pThread->bVizReady) {
        return APP_FALSE;
    }

    pthread_mutex_lock(&pThread->tVizLock);
    *ppLeft  = &pThread->stVizLeft;
    *ppDepth = &pThread->stVizDepth;
    return APP_TRUE;
}

/**
 * @brief Release the visualization frame lock.
 *
 * @param[in] pstMediaCtx Media context; input.
 *
 * @return None.
 *
 * @note May only be called after media_stereo_viz_lock() returns APP_TRUE, otherwise it unlocks a mutex that is not held.
 */
APP_VOID media_stereo_viz_unlock(MEDIA_CONTEXT_S *pstMediaCtx)
{
    if (!pstMediaCtx) {
        return;
    }
    pthread_mutex_unlock(&pstMediaCtx->stStereoThread.tVizLock);
}


