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
 * @file    media_thread_base.c
 * @brief   L2 media control layer -- bitstream/frame capture thread implementation.
 *
 * Responsibilities:
 *   - orchestrate VENC/JPEG bitstream capture, IVES/SKEL frame fetch, Audio AI/AO,
 *     RGN timestamp refresh, grid composition (IVPS merge) and on-demand JPEG snapshot at channel granularity;
 *   - provide unified thread start/stop interfaces and runtime statistics, hiding pthread and SDK handle details
 *     from the upper layers media_flow / media_cmd.
 *
 * Key design points:
 *   - one thread per slot: each SDK channel has its own MEDIA_*_CHN_THREAD_S,
 *     bUsed means the slot is taken and bRunning means the thread should keep running; at runtime a single
 *     channel can be stopped and rebuilt, which supports online switch_res / switch_rot;
 *   - exit convention: the stopper sets bRunning=APP_FALSE before pthread_join, and every blocking call in the thread
 *     has a bounded timeout so join returns in finite time;
 *   - frame release: fetch threads must releaseFrame on both success and failure paths, otherwise
 *     VB blocks are gradually exhausted;
 *   - counters (loop/fail/timeout) are diagnostic only and take no part in control logic.
 */

#include "media_thread_base.h"
#include "media_flow.h"
#include "platform.h"
#include "media_stereo.h"
#include "sdk_hal_ivps.h"
#include "sdk_hal_venc.h"
#include "sdk_hal_ives.h"
#include "sdk_hal_skel.h"
#include "sdk_hal_audio.h"
#include "sdk_hal_rgn.h"
#include "sdk_hal_sensor.h"
#include "sdk_hal_base.h"
#include "com_bitmap_gen.h"
#include "com_file_opt.h"
#include "com_rtsp.h"
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <stdlib.h>
#include <stdint.h>
#include <math.h>
#include <time.h>

/* All tunables of this module (grid tile OSD geometry, snapshot retention, PTS
 * thresholds, channel upper bounds) live in media_thread_base.h, so a scene can
 * adjust them without touching the implementation. */

/**
 * @brief   Start the RGN timestamp refresh threads.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (context or RGN handle is NULL).
 *
 * @note    Threads are created only for enabled handles whose canvas source is TYPE (built-in bitmap generation);
 *          a failure for one handle only skips that handle and does not interrupt the overall startup.
 */
APP_S32 media_rgn_timeUpdateStart(MEDIA_CONTEXT_S *pstMediaCtx)
{
    APP_U32 u32CreatedThreads = 0;
    APP_BOOL bHasTimeOsd = APP_FALSE;

    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstMediaCtx->hRgn), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((!pstMediaCtx->pstMediaCfg->pstRgnArgs->pHandleCfg), APP_ERR_INVALID_PARAM);

    /* Handle index i is also the RGN handle id, and the thread slots correspond one to one */
    for (APP_U32 i = 0; i < pstMediaCtx->pstMediaCfg->stOutput.u32RgnHandleCnt; i++) {
        const SDK_HAL_RGN_HANDLE_CFG_S *pCfg = &pstMediaCtx->pstMediaCfg->pstRgnArgs->pHandleCfg[i];
        MEDIA_RGN_TIME_THREAD_S *pThread = &pstMediaCtx->stRgnTimeThreads[i];

        if (APP_TRUE != pCfg->bEnable) {
            continue;
        }

        /* Only timestamp handles need periodic refresh. Static text such as the grid camera-id is generated
         * once during setup, and FILE type Logo is updated once by the load flow. */
        if (SDK_HAL_RGN_CANVAS_SOURCE_TYPE != pCfg->enCanvasSource ||
            COM_BITMAP_GEN_TYPE_TIME_STAMP != pCfg->stBitmapAttr.eType) {
            continue;
        }
        bHasTimeOsd = APP_TRUE;

        /* Do not create a thread for an already running slot, keeping repeated start calls idempotent */
        if (pThread->bRunning) {
            continue;
        }

        memset(pThread, 0, sizeof(MEDIA_RGN_TIME_THREAD_S));
        pThread->bRunning    = APP_TRUE;
        pThread->bUsed       = APP_TRUE;
        pThread->u32HandleId = i;
        pThread->hRgn        = pstMediaCtx->hRgn;
        pThread->eFormat     = pCfg->eFormat;
        pThread->stBitmapAttr = pCfg->stBitmapAttr;

        /* On creation failure roll back the slot, avoiding a zombie state with bUsed set but no thread */
        if (pthread_create(&pThread->tid, NULL, media_rgn_timeUpdateThread, pThread) != 0) {
            APP_LOG_ERR("Failed to create RGN time update thread, handle=%u", i);
            memset(pThread, 0, sizeof(MEDIA_RGN_TIME_THREAD_S));
            continue;
        }

        u32CreatedThreads++;
        APP_LOG("RGN thread started, handle=%u", i);
    }

    if (0 == u32CreatedThreads && bHasTimeOsd) {
        APP_LOG_WAR("No RGN time update thread started");
    }

    return APP_SUCCESS;
}

/**
 * @brief   RGN timestamp refresh thread: generates the timestamp bitmap periodically and refreshes the matching handle.
 *
 * @param[in] pArg  MEDIA_RGN_TIME_THREAD_S pointer (pre-filled by the start interface).
 *
 * @return  Always returns NULL; exits when bRunning is cleared, canvas info cannot be obtained or the size check fails.
 *
 * @note    The total refresh and failure counts are printed before exit; the thread does not destroy the RGN handle,
 *          whose release is handled by the media_flow teardown flow.
 */
APP_VOID *media_rgn_timeUpdateThread(APP_VOID *pArg)
{
    MEDIA_RGN_TIME_THREAD_S *pThread = (MEDIA_RGN_TIME_THREAD_S *)pArg;
    SDK_HAL_OSD_BITMAP_S stCanvas = {0};
    APP_S32 s32Ret = APP_SUCCESS;

    if (!pThread || !pThread->bUsed) {
        APP_LOG_ERR("Invalid RGN time thread context");
        return NULL;
    }

    {
        /* Thread names are limited by kernel TASK_COMM_LEN(16), so the formatted name must not be too long */
        APP_CHAR szName[16];
        snprintf(szName, sizeof(szName), "RGN_upd_h%u", pThread->u32HandleId);
        pthread_setname_np(pthread_self(), szName);
    }

    /* Get the canvas info once: it validates the handle and provides the stride for clearing the buffer */
    s32Ret = sdk_hal_rgn_get_canvasinfo(pThread->hRgn, pThread->u32HandleId, &stCanvas);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("sdk_hal_rgn_get_canvasinfo failed, handle=%u, ret=0x%x",
                    pThread->u32HandleId, s32Ret);
        pThread->bRunning = APP_FALSE;
        return NULL;
    }

    /* The RGN canvas only supports downscaling: it cannot be redrawn when the OSD size exceeds the allocated canvas */
    if (pThread->stBitmapAttr.u32OsdWidth > stCanvas.u16Width ||
        pThread->stBitmapAttr.u32OsdHeight > stCanvas.u16Height) {
        APP_LOG_ERR("RGN time canvas only supports downscale, handle=%u, cfg=%ux%u canvas=%ux%u",
                    pThread->u32HandleId,
                    pThread->stBitmapAttr.u32OsdWidth, pThread->stBitmapAttr.u32OsdHeight,
                    stCanvas.u16Width, stCanvas.u16Height);
        pThread->bRunning = APP_FALSE;
        return NULL;
    }
    /* Periodic refresh: render the timestamp into the RGN canvas (the HAL expands the
     * 1bpp glyphs into the canvas pixel format), then push it to the SDK. */
    while (pThread->bRunning) {
        s32Ret = sdk_hal_rgn_fill_text_canvas(pThread->hRgn, pThread->u32HandleId,
                                              &pThread->stBitmapAttr);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_rgn_fill_text_canvas failed, handle=%u, ret=0x%x",
                        pThread->u32HandleId, s32Ret);
            pThread->u64FailCount++;
        } else {
            s32Ret = sdk_hal_rgn_update(pThread->hRgn, pThread->u32HandleId, NULL);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("sdk_hal_rgn_update failed, handle=%u, ret=0x%x",
                            pThread->u32HandleId, s32Ret);
                pThread->u64FailCount++;
            } else {
                pThread->u64LoopCount++;
            }
        }

        usleep(MEDIA_RGN_TIME_UPDATE_INTERVAL_US);
    }

    APP_LOG("RGN time update thread exiting, handle=%u, total=%llu, fail=%llu",
            pThread->u32HandleId, pThread->u64LoopCount, pThread->u64FailCount);
    return NULL;
}

/**
 * @brief   Restart the RGN timestamp refresh thread with a new configuration.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 * @param[in] u32HandleId  RGN handle ID.
 * @param[in] pCfg         New configuration of the handle (bitmap attributes and pixel format).
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (handle ID out of range or thread rebuild failed).
 *
 * @note    Returns success directly when the slot is unused, avoiding a thread for handles without a periodic refresh task;
 *          it must be called after a resolution switch, otherwise the timestamp keeps using the old font/canvas size.
 */
APP_S32 media_rgn_updateTimeThreadAttr(MEDIA_CONTEXT_S *pstMediaCtx, APP_U32 u32HandleId,
                                      const SDK_HAL_RGN_HANDLE_CFG_S *pCfg)
{
    MEDIA_RGN_TIME_THREAD_S *pThread = NULL;

    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((u32HandleId >= MEDIA_RGN_TIME_CHN_NUM), APP_ERR_INVALID_PARAM);

    pThread = &pstMediaCtx->stRgnTimeThreads[u32HandleId];
    /* An unused slot means the handle has no periodic refresh task and needs no restart */
    if (!pThread->bUsed) {
        return APP_SUCCESS;
    }

    /* Stop the old thread and join first: the old configuration may still be writing the canvas, so rebuild only after it exits */
    if (pThread->bRunning) {
        pThread->bRunning = APP_FALSE;
        if (pThread->tid != 0) {
            pthread_join(pThread->tid, NULL);
            pThread->tid = 0;
        }
    }

    pThread->stBitmapAttr = pCfg->stBitmapAttr;
    pThread->eFormat = pCfg->eFormat;
    pThread->bRunning = APP_TRUE;
    if (pthread_create(&pThread->tid, NULL, media_rgn_timeUpdateThread, pThread) != 0) {
        APP_LOG_ERR("Failed to restart RGN time update thread, handle=%u", u32HandleId);
        pThread->bRunning = APP_FALSE;
        return APP_ERR_INIT_FAILED;
    }

    return APP_SUCCESS;
}

/**
 * @brief   Stop the RGN timestamp refresh threads.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (null context).
 *
 * @note    Walks all timestamp thread slots, setting the exit flag, joining and clearing each slot.
 */
APP_S32 media_rgn_timeUpdateStop(MEDIA_CONTEXT_S *pstMediaCtx)
{
    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);

    for (APP_U32 i = 0; i < MEDIA_RGN_TIME_CHN_NUM; i++) {
        MEDIA_RGN_TIME_THREAD_S *pThread = &pstMediaCtx->stRgnTimeThreads[i];

        /* Skip unused or already stopped slots, making repeated calls safe */
        if (!pThread->bUsed || !pThread->bRunning) {
            continue;
        }

        pThread->bRunning = APP_FALSE;
        if (pThread->tid != 0) {
            pthread_join(pThread->tid, NULL);
            pThread->tid = 0;
        }

        APP_LOG("RGN time update thread stopped, handle=%u", pThread->u32HandleId);
        memset(pThread, 0, sizeof(MEDIA_RGN_TIME_THREAD_S));
    }

    return APP_SUCCESS;
}

/**
 * @brief   Start the bitstream capture threads of all enabled streamable VENC channels (H.264/H.265/MJPEG).
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (NULL handle/configuration, channel count out of range,
 *          or no streamable video channel enabled).
 *
 * @note    One independent thread per streamable channel, so a stall on one channel does not hold up the others;
 *          PT_JPEG channels are handled separately by media_jpeg_getStreamStart().
 */
APP_S32 media_venc_getStreamStart(MEDIA_CONTEXT_S *pstMediaCtx)
{
    APP_S32 s32Ret = APP_SUCCESS;

    /*============================================================================
     * Step 1: Check the input arguments
     *============================================================================*/
    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstMediaCtx->hVenc), APP_ERR_INVALID_PARAM);
    /* The output backend is selected by ini stream_out_mode: RTSP or UVC;
     * having no RTSP handle in UVC mode is normal and is not treated as an error */
    SAMPLE_CHECK((!pstMediaCtx->hRtsp && COM_CFG_STREAM_OUT_UVC != pstMediaCtx->eStreamOutMode),
                 APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((!pstMediaCtx->pstMediaCfg->pstVencArgs->pChnCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((pstMediaCtx->pstMediaCfg->stOutput.u32VencChnCnt == 0 || pstMediaCtx->pstMediaCfg->stOutput.u32VencChnCnt > APP_VENC_CHN_NUM),
                 APP_ERR_INVALID_PARAM);

    /* Clear the thread slots to remove flags and counters left by a previous run */
    memset(pstMediaCtx->stVencChnThreads, 0, sizeof(pstMediaCtx->stVencChnThreads));

    APP_U32 u32CreatedThreads = 0;
    /* The VENC table is indexed by channel number and disabled slots stay zeroed, so the scan must
     * cover the whole table: a sparse layout (e.g. MJPEG on chn0 + H.26x on chn2) has enabled
     * channels past the last enabled slot index. */
    const APP_U32 u32VencTblCnt = pstMediaCtx->pstMediaCfg->pstVencArgs->u32ChnCnt;
    for (APP_U32 i = 0; i < u32VencTblCnt; i++) {
        const SDK_HAL_VENC_CHN_CFG_S *pChnCfg = pstMediaCtx->pstMediaCfg->pstVencArgs->pChnCfg + i;
        /* Only streamable video channels are handled: disabled and PT_JPEG snapshot channels are skipped.
         * MJPEG is a video payload and uses the same GetStream + RTSP/UVC path as H.264/H.265. */
        if (!pChnCfg->bChnEnable ||
            (pChnCfg->eType != SDK_HAL_VENC_PAYLOAD_H264 &&
             pChnCfg->eType != SDK_HAL_VENC_PAYLOAD_H265 &&
             pChnCfg->eType != SDK_HAL_VENC_PAYLOAD_MJPEG))
            continue;
        /* The thread slot array has a fixed size; exceeding it is a configuration error and prevents out-of-bounds writes */
        if (u32CreatedThreads >= MEDIA_VENC_CHN_NUM) {
            APP_LOG_ERR("Too many streamable channels, max=%u, skip chn=%d", MEDIA_VENC_CHN_NUM, pChnCfg->s32VeChn);
            return APP_ERR_INVALID_PARAM;
        }
        MEDIA_VENC_CHN_THREAD_S *pstChnThread = &pstMediaCtx->stVencChnThreads[u32CreatedThreads];
        s32Ret = media_venc_chn_getStreamStart(pstMediaCtx, pstChnThread, pChnCfg);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("Chn%d: failed to start, ret=0x%x", pChnCfg->s32VeChn, s32Ret);
            memset(pstChnThread, 0, sizeof(*pstChnThread));
            continue;
        }
        u32CreatedThreads++;
    }
    if (0 == u32CreatedThreads) {
        APP_LOG_ERR("No streamable video channels found");
        return APP_ERR_INVALID_PARAM;
    }
    APP_LOG("VENC threads started: %u chn%s", u32CreatedThreads, u32CreatedThreads > 1 ? "s" : "");
    return APP_SUCCESS;
}

/**
 * @brief   Start the JPEG snapshot bitstream capture thread.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (no JPEG channel or thread creation failed).
 *
 * @note    Multiple JPEG channels share one thread slot, so it is created only once here; scanning stops at
 *          the first JPEG channel, and the chn printed in the log is only a hint.
 */
APP_S32 media_jpeg_getStreamStart(MEDIA_CONTEXT_S *pstMediaCtx)
{
    APP_U32 i;
    APP_S32 jpegChn = -1;

    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstMediaCtx->hVenc), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((!pstMediaCtx->pstMediaCfg->pstVencArgs->pChnCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((pstMediaCtx->pstMediaCfg->stOutput.u32VencChnCnt == 0 || pstMediaCtx->pstMediaCfg->stOutput.u32VencChnCnt > APP_VENC_CHN_NUM),
                 APP_ERR_INVALID_PARAM);

    /* Symmetric with media_jpeg_getStreamStop(): callers iterating over multiple JPEG channels
     * (e.g. media_cmd_switchRot) must not spawn a second shared thread and overwrite tid. */
    if (pstMediaCtx->stJpegThread.bRunning) {
        return APP_SUCCESS;
    }

    for (i = 0; i < pstMediaCtx->pstMediaCfg->pstVencArgs->u32ChnCnt; i++) {
        const SDK_HAL_VENC_CHN_CFG_S *pVencChnCfg = pstMediaCtx->pstMediaCfg->pstVencArgs->pChnCfg + i;
        if (pVencChnCfg->bChnEnable && pVencChnCfg->eType == SDK_HAL_VENC_PAYLOAD_JPEG) {
            jpegChn = pVencChnCfg->s32VeChn;
            break;
        }
    }

    if (i >= pstMediaCtx->pstMediaCfg->pstVencArgs->u32ChnCnt) {
        APP_LOG_ERR("No JPEG channels configured");
        return APP_ERR_INVALID_PARAM;
    }

    /* Multiple JPEG channels share one thread, created once here; inside, the thread loops over each channel */
    pstMediaCtx->stJpegThread.bRunning = APP_TRUE;
    if (pthread_create(&pstMediaCtx->stJpegThread.tid, NULL, media_jpeg_getStreamThread, pstMediaCtx) != 0) {
        APP_LOG_ERR("Failed to create GetStream thread");
        pstMediaCtx->stJpegThread.bRunning = APP_FALSE;
        pstMediaCtx->stJpegThread.tid = 0;
        return APP_ERR_INIT_FAILED;
    }

    APP_LOG("JPEG thread started (chn=%d)", jpegChn);
    return APP_SUCCESS;
}

/**
 * @brief   JPEG bitstream capture and file output thread.
 *
 * @param[in] pArg  Thread argument (MEDIA_CONTEXT_S pointer).
 *
 * @return  Always returns NULL; exits when stJpegThread.bRunning is cleared or the VENC stream ends.
 *
 * @note    The flow is fetch stream -> write to file on demand -> return bitstream. The dumpjpeg command captures only once;
 *          each JPEG channel also keeps the first few frames in the working directory to confirm streaming;
 *          releaseStream is mandatory regardless of the file output, otherwise the VENC output buffers fill up.
 */
APP_VOID *media_jpeg_getStreamThread(APP_VOID *pArg)
{
    APP_S32 s32Ret;
    SDK_HAL_VENC_STREAM_S stStream;
    MEDIA_CONTEXT_S *pstMediaCtx = (MEDIA_CONTEXT_S *)pArg;
    APP_S32 i;
    APP_S32 nInputFps;
    APP_S32 syncType;

    if (!pstMediaCtx || !pstMediaCtx->pstMediaCfg ||
        !pstMediaCtx->pstMediaCfg->pstVencArgs ||
        !pstMediaCtx->pstMediaCfg->pstVencArgs->pChnCfg || !pstMediaCtx->hVenc) {
        APP_LOG_ERR("Invalid JPEG thread context");
        return NULL;
    }

    pthread_setname_np(pthread_self(), "JPEG_str");

    memset(&stStream, 0, sizeof(stStream));


    while (pstMediaCtx->stJpegThread.bRunning) {
        /* Walk all enabled VENC channels and pick only the JPEG type */
        for (i = 0; i < pstMediaCtx->pstMediaCfg->pstVencArgs->u32ChnCnt; i++) {
            if (!pstMediaCtx->stJpegThread.bRunning) {
                break;
            }
            const SDK_HAL_VENC_CHN_CFG_S *pChnCfg = pstMediaCtx->pstMediaCfg->pstVencArgs->pChnCfg + i;
            APP_S32 VeChn = pChnCfg->s32VeChn;

            if (!pChnCfg->bChnEnable) {
                continue;
            }

            /* Non-JPEG channels are handled by the VENC capture threads and skipped here */
            if (pChnCfg->eType != SDK_HAL_VENC_PAYLOAD_JPEG) {
                continue;
            }

            /* Fetch the stream through the HAL layer with a timeout derived from the frame rate to avoid busy spinning */
            memset(&stStream, 0, sizeof(stStream));
            /* The timeout follows the actual frame arrival rate: the snapshot channel uses the DEST frame rate
             * (1fps -> 2000ms). Using an 80ms timeout derived from a 25fps source frame rate would make the thread
             * spin and time out forever. */
            nInputFps = (pChnCfg->u32DstFrameRate > 0) ? (APP_S32)pChnCfg->u32DstFrameRate : 30;
            if (nInputFps <= 0) {
                nInputFps = 30;
            }
            syncType = 2000 / nInputFps;
            if (syncType <= 0) {
                syncType = 1;
            }
            s32Ret = sdk_hal_venc_getStream(pstMediaCtx->hVenc, VeChn, &stStream, syncType);

            if (APP_SUCCESS == s32Ret) {
                /* dumpjpeg command: write the current frame to
                 * dump_jpeg_chn<VeChn>_w<width>_h<height>_seq<seq>_pts<PTS>.jpg */
                if (pstMediaCtx->stCmd.bDumpJpeg) {
                    APP_CHAR szDumpName[256] = {0};
                    APP_U32 nWritten = 0;
                    snprintf(szDumpName, sizeof(szDumpName),
                             "dump_jpeg_chn%d_w%u_h%u_seq%llu_pts%llu.jpg",
                             VeChn, pChnCfg->u32Width, pChnCfg->u32Height,
                             (APP_U64)stStream.u64SeqNum,
                             (APP_U64)stStream.u64PTS);
                    FILE *fp = com_file_open(szDumpName, "wb");
                    if (fp) {
                        s32Ret = com_file_write(fp, stStream.pu8Addr,
                                                stStream.u32Len, &nWritten);
                        if (APP_SUCCESS == s32Ret) {
                            APP_LOG("Chn%d: dumpjpeg -> %s (%u bytes)", VeChn, szDumpName, nWritten);
                        } else {
                            APP_LOG_ERR("Chn%d: dumpjpeg write %s failed, ret=0x%x",
                                        VeChn, szDumpName, s32Ret);
                        }
                        com_file_close(fp);
                    } else {
                        APP_LOG_ERR("Chn%d: dumpjpeg open %s failed", VeChn, szDumpName);
                    }
                    pstMediaCtx->stCmd.bDumpJpeg = APP_FALSE;
                }

                /* Each JPEG channel keeps only the first few frames in the program working directory: only the first frames are needed
                 * to confirm streaming, without continuously writing the whole 1fps bitstream. */
                {
                    static APP_U32 s_au32JpegSaved[MEDIA_VENC_CHN_NUM] = {0};
                    const APP_U32 u32Ve = (APP_U32)VeChn;

                    if (u32Ve < MEDIA_VENC_CHN_NUM && s_au32JpegSaved[u32Ve] < MEDIA_JPEG_SAVE_FRAMES) {
                        APP_CHAR szName[128] = {0};
                        APP_U32 nWritten = 0;

                        snprintf(szName, sizeof(szName), "snapshot_chn%d_%u.jpg",
                                 VeChn, s_au32JpegSaved[u32Ve]);
                        FILE *fp = com_file_open(szName, "wb");
                        if (fp) {
                            if (APP_SUCCESS != com_file_write(fp, stStream.pu8Addr,
                                                              stStream.u32Len, &nWritten)) {
                                APP_LOG_ERR("Chn%d: snapshot write %s failed", VeChn, szName);
                            } else {
                                APP_LOG("Chn%d: snapshot -> %s (%u bytes)", VeChn, szName, nWritten);
                            }
                            com_file_close(fp);
                        } else {
                            APP_LOG_ERR("Chn%d: snapshot open %s failed", VeChn, szName);
                        }
                        s_au32JpegSaved[u32Ve]++;
                    }
                }

                /* Return the bitstream: VENC output buffers are limited, so release it promptly */
                sdk_hal_venc_releaseStream(pstMediaCtx->hVenc, VeChn, &stStream);
                pstMediaCtx->stJpegThread.u64LoopCount++;

                /* Diagnostic: print the first 10 frames (used by flex_vision UT to detect streaming) */
                if (pstMediaCtx->stJpegThread.u64LoopCount <= 10) {
                    APP_LOG("JPEG Chn%d: GetStream frame[%llu] OK, len=%u, pts=%llu",
                            VeChn, pstMediaCtx->stJpegThread.u64LoopCount,
                            stStream.u32Len, stStream.u64PTS);
                }
            } else if (APP_ERR_TIMEOUT == s32Ret) {
                pstMediaCtx->stJpegThread.u64TimeOutCount++;
                /* A timeout is normal (low snapshot frame rate); continue with the next round */
                /* Diagnostic: print only the first 10 timeouts, disabled by default, enable #if 0 when needed */
#if 0
                if (pstMediaCtx->stJpegThread.u64TimeOutCount <= 10) {
                    APP_LOG("JPEG Chn%d: GetStream timeout[%llu], ret=0x%x",
                            VeChn, pstMediaCtx->stJpegThread.u64TimeOutCount, s32Ret);
                }
#endif
            } else if (APP_ERR_FLOW_END == s32Ret) {
                /* The VENC stream is gone: end the whole thread instead of polling the other channels */
                APP_LOG("Chn%d: VENC flow end, exit get stream", VeChn);
                pstMediaCtx->stJpegThread.bRunning = APP_FALSE;
                break;
            } else {
                APP_LOG_ERR("Chn%d: GetStream failed, ret=0x%x", VeChn, s32Ret);
                pstMediaCtx->stJpegThread.u64FailCount++;
            }
        }
    }

    APP_LOG("JPEG GetStream thread exiting, total=%llu, fail=%llu",
            pstMediaCtx->stJpegThread.u64LoopCount, pstMediaCtx->stJpegThread.u64FailCount);
    return NULL;
}

/**
 * @brief   VENC H26x single-channel bitstream capture thread.
 *
 * @param[in] pArg  MEDIA_VENC_CHN_THREAD_S pointer (channel number and backend handles).
 *
 * @return  Always returns NULL; exits when bRunning is cleared or the VENC stream ends (FLOW_END).
 *
 * @note    Each channel has its own decoupled thread: switching the resolution or stopping one channel does not affect
 *          the others. After fetching, the stream is dispatched by output backend (RTSP first, then UVC), and the dispatch
 *          result does not affect returning the bitstream.
 */
APP_VOID *media_venc_chn_getStreamThread(APP_VOID *pArg)
{
    APP_S32 s32Ret;
    SDK_HAL_VENC_STREAM_S stStream;
    MEDIA_VENC_CHN_THREAD_S *pstChnThread = (MEDIA_VENC_CHN_THREAD_S *)pArg;
    APP_S32 s32VeChn;
    VENC_HANDLE hVenc;
    RTSP_HANDLE hRtsp;
    COM_UVC_HANDLE hUvc;
    APP_S32 nInputFps;
    APP_S32 nTimeoutMs;
    APP_U32 u32ConsecutiveFail = 0;   /* Consecutive fetch failure count; a system status dump is triggered when the threshold is reached */
    APP_BOOL bUvcStreamingPrev = APP_FALSE;  /* Previous UVC streaming state (edges request an IDR) */

    /*============================================================================
     * Step 1: Check the input arguments
     *============================================================================*/
    if (!pstChnThread || !pstChnThread->bUsed) {
        APP_LOG_ERR("Invalid channel thread context");
        return NULL;
    }

    s32VeChn = pstChnThread->s32VeChn;
    hVenc    = pstChnThread->hVenc;
    hRtsp    = pstChnThread->hRtsp;
    hUvc     = pstChnThread->hUvc;

    {
        APP_CHAR szName[16];
        snprintf(szName, sizeof(szName), "VENC_str_chn%d", s32VeChn);
        pthread_setname_np(pthread_self(), szName);
    }

    APP_LOG("Chn%d: GetStream thread started", s32VeChn);

    /*============================================================================
     * Step 2: Main loop
     *============================================================================*/
    while (pstChnThread->bRunning) {
        /* Use the configuration copy in the thread slot so runtime ini re-parsing cannot change it */
        SDK_HAL_VENC_CHN_CFG_S *pChnCfg = &pstChnThread->stVencChnCfg;

        /* UVC edge detection: when the host (re)opens the preview, force an IDR so the new session
         * starts at a random-access point. com_uvc_sendFrame() drops frames until that IDR arrives. */
        if (hUvc) {
            APP_BOOL bNow = com_uvc_isStreaming(hUvc, s32VeChn);

            if (bNow && !bUvcStreamingPrev) {
                /* Only H.26x has the concept of an IDR; APP_VENC_RequestIDR fails on MJPEG channels. */
                if (SDK_HAL_VENC_PAYLOAD_H264 == pChnCfg->eType ||
                    SDK_HAL_VENC_PAYLOAD_H265 == pChnCfg->eType) {
                    (void)sdk_hal_venc_requestIdr(s32VeChn, APP_TRUE);
                    APP_LOG("Chn%d: UVC host started streaming, IDR requested", s32VeChn);
                }
            }
            bUvcStreamingPrev = bNow;
        }

        /* The timeout is two frame periods of the source frame rate (2000/fps, in ms) */
        nInputFps = (pChnCfg->u32SrcFrameRate > 0) ? (APP_S32)pChnCfg->u32SrcFrameRate : 30;
        nTimeoutMs = 2000 / nInputFps;
        if (nTimeoutMs <= 0) {
            nTimeoutMs = 1;
        }

        /* Fetch one encoded frame; the exit flag is re-checked after a timeout return */
        memset(&stStream, 0, sizeof(stStream));
        s32Ret = sdk_hal_venc_getStream(hVenc, s32VeChn, &stStream, nTimeoutMs);

        if (APP_SUCCESS == s32Ret) {
            APP_BOOL bIFrame = stStream.bIntra;

            /* Record the latest bitstream PTS for IMU timestamp sync checks (single word write, atomic on arm64) */
            if (pstChnThread->pu64LastPts) {
                *pstChnThread->pu64LastPts = stStream.u64PTS;
            }

            {
                /* The HAL always hands back one contiguous buffer, joining the packs of a ring-wrap
                 * frame itself, so RTSP and UVC can consume pu8Addr/u32Len directly. */
                const APP_U8 *pu8SendData = stStream.pu8Addr;
                APP_U32 u32SendLen = stStream.u32Len;

                if (hRtsp) {
                    /* stream_out_mode=0: distribute the encoded bitstream over RTSP */
                    RTSP_STREAM_S stRtspStream = {
                        .bIFrame   = bIFrame,
                        .ulPhyAddr = stStream.u64PhyAddr,
                        .pu8Addr   = (APP_U8 *)pu8SendData,
                        .u32Len    = u32SendLen,
                        .u64PTS    = stStream.u64PTS,
                        .u32Chn    = (APP_U32)s32VeChn,
                    };

                    s32Ret = com_rtsp_SendVideo(hRtsp, &stRtspStream);
                    if (s32Ret != 0) {
                        APP_LOG_ERR("Chn%d: SendVideo failed, ret=0x%x", s32VeChn, s32Ret);
                    }
                } else if (hUvc) {
                    /* stream_out_mode=1: push the encoded bitstream over USB (UVC) */
                    /* Latch the stereo tile PTS together with the frame PTS: both describe one canvas,
                     * and reading the live value picked up the next canvas and showed a one-frame gap. */
                    APP_U64 u64StereoTs = (pstChnThread->pu64StereoPts && *pstChnThread->pu64StereoPts)
                                          ? *pstChnThread->pu64StereoPts : 0;

                    if (0 != u64StereoTs && 0 != stStream.u64PTS && u64StereoTs > stStream.u64PTS) {
                        u64StereoTs = stStream.u64PTS;
                    }
                    s32Ret = com_uvc_sendFrame(hUvc, s32VeChn, pu8SendData,
                                               u32SendLen, stStream.u64PTS, u64StereoTs, bIFrame);
                    if (APP_SUCCESS != s32Ret) {
                        APP_LOG_ERR("Chn%d: UVC sendFrame failed, ret=0x%x", s32VeChn, s32Ret);
                    }
                }
            }

            /* Return the bitstream: VENC output buffers are limited, so release it promptly */
            sdk_hal_venc_releaseStream(hVenc, s32VeChn, &stStream);
            pstChnThread->u64LoopCount++;
            u32ConsecutiveFail = 0;   /* Fetch succeeded, clear the consecutive failure count */

            /* Diagnostic: print the first 10 frames (used by flex_vision UT to detect streaming) */
            if (pstChnThread->u64LoopCount <= 10) {
                APP_LOG("Chn%d: GetStream frame[%llu] OK, len=%u, pts=%llu",
                        s32VeChn, pstChnThread->u64LoopCount,
                        stStream.u32Len, stStream.u64PTS);
            }

            /* Note: this used to trigger a venc status dump on frame 10 of Chn0, but running
             * "cat /proc/ax_proc/venc" synchronously competed with the GetStream threads and caused Chn2
             * to lose its frame 10 (the "venc frame[10] not
             * reached" issue in FLEXVISION_0002/0003). It now runs once in main.c before media_flow_teardown;
             * enable the #if 0 diagnostic log above temporarily to confirm per channel. */

        } else if (APP_ERR_TIMEOUT == s32Ret) {
            pstChnThread->u64TimeOutCount++;
            u32ConsecutiveFail++;
            /* A timeout is normal (the source has no frame for now); continue with the next round */
            /* Diagnostic: print only the first 10 timeouts, disabled by default, enable #if 0 when needed */
#if 0
            if (pstChnThread->u64TimeOutCount <= 10) {
                APP_LOG("Chn%d: GetStream timeout[%llu], ret=0x%x",
                        s32VeChn, pstChnThread->u64TimeOutCount, s32Ret);
            }
#endif

            /* Only one warning is kept when consecutive failures reach the threshold; the system proc dump is commented out:
             * com_cmd_dump_proc() reads proc nodes under ax_proc synchronously and, with concurrent fetch threads,
             * it interferes with the pipeline (and has caused frame loss before); cat proc manually when needed. */
            if (100 == u32ConsecutiveFail) {
                APP_LOG("Chn%d: %u consecutive GetStream failures, check VIN/IVPS upstream",
                        s32VeChn, u32ConsecutiveFail);
                if (pstChnThread->pMediaCtx && pstChnThread->pMediaCtx->pstComCfgIni &&
                    pstChnThread->pMediaCtx->pstComCfgIni->stWirelessSync.bEnable) {
                    MEDIA_TSYNC_SNAPSHOT_S stSnap;
                    media_tsync_get_snapshot(pstChnThread->pMediaCtx, &stSnap);
                    APP_LOG_WAR("Chn%d: [wireless_sync] state=%s open_ret=%d run_ret=%d frames=%llu "
                                "rate=%.2fHz trigger=%d ref_lost=%d fault=%d(errno=%d)",
                                s32VeChn, media_tsync_state_str(stSnap.eState),
                                stSnap.s32OpenRet, stSnap.s32RunRet,
                                (unsigned long long)stSnap.stHal.u64Frames, (double)stSnap.fPulseHz,
                                (APP_S32)stSnap.stHal.bTrigger, (APP_S32)stSnap.stHal.bRefLost,
                                stSnap.stHal.s32Fault, stSnap.stHal.s32FaultErrno);
                }
                /*
                COM_CMD_DUMP_PROC_CFG_S stDumpCfg = {0};
                stDumpCfg.bVenc = APP_TRUE;
                com_cmd_dump_proc(&stDumpCfg);
                */
            }
        } else if (APP_ERR_FLOW_END == s32Ret) {
            APP_LOG("Chn%d: VENC flow end, exit get stream", s32VeChn);
            break;
        } else {
            APP_LOG_ERR("Chn%d: GetStream failed, ret=0x%x", s32VeChn, s32Ret);
            pstChnThread->u64FailCount++;
            u32ConsecutiveFail++;

            /* Same as above: only the warning log is kept and the system proc dump is commented out. */
            if (100 == u32ConsecutiveFail) {
                APP_LOG("Chn%d: %u consecutive GetStream failures, check VIN/IVPS upstream",
                        s32VeChn, u32ConsecutiveFail);
                if (pstChnThread->pMediaCtx && pstChnThread->pMediaCtx->pstComCfgIni &&
                    pstChnThread->pMediaCtx->pstComCfgIni->stWirelessSync.bEnable) {
                    MEDIA_TSYNC_SNAPSHOT_S stSnap;
                    media_tsync_get_snapshot(pstChnThread->pMediaCtx, &stSnap);
                    APP_LOG_WAR("Chn%d: [wireless_sync] state=%s open_ret=%d run_ret=%d frames=%llu "
                                "rate=%.2fHz trigger=%d ref_lost=%d fault=%d(errno=%d)",
                                s32VeChn, media_tsync_state_str(stSnap.eState),
                                stSnap.s32OpenRet, stSnap.s32RunRet,
                                (unsigned long long)stSnap.stHal.u64Frames, (double)stSnap.fPulseHz,
                                (APP_S32)stSnap.stHal.bTrigger, (APP_S32)stSnap.stHal.bRefLost,
                                stSnap.stHal.s32Fault, stSnap.stHal.s32FaultErrno);
                }
                /*
                COM_CMD_DUMP_PROC_CFG_S stDumpCfg = {0};
                stDumpCfg.bVenc = APP_TRUE;
                com_cmd_dump_proc(&stDumpCfg);
                */
            }
        }
    }

    APP_LOG("Chn%d: GetStream thread exiting, total=%llu, fail=%llu",
            s32VeChn, pstChnThread->u64LoopCount, pstChnThread->u64FailCount);
    return NULL;
}

/**
 * @brief   Stop the bitstream capture threads of all H26x VENC channels.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (null context).
 *
 * @note    Clears bRunning per slot and joins, accumulates and prints the counters, then clears the slots;
 *          it must be called before the VENC channels are destroyed, otherwise the threads access destroyed handles.
 */
APP_S32 media_venc_getStreamStop(MEDIA_CONTEXT_S *pstMediaCtx)
{
    /*============================================================================
     * Step 1: Check the input arguments
     *============================================================================*/
    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);

    APP_LOG("VENC GetStream stop");

    /*============================================================================
     * Step 2: Stop each channel thread
     *============================================================================*/
    APP_U64 nTotalLoopCount = 0;
    APP_U64 nTotalFailCount = 0;

    for (APP_U32 i = 0; i < MEDIA_VENC_CHN_NUM; i++) {
        MEDIA_VENC_CHN_THREAD_S *pstChnThread = &pstMediaCtx->stVencChnThreads[i];

        /* Skip unused slots (no capture thread was started for that channel) */
        if (!pstMediaCtx->stVencChnThreads[i].bUsed) {
            continue;
        }

        /* Set the exit flag first; the thread leaves the loop after the current fetch returns on timeout */
        pstChnThread->bRunning = APP_FALSE;

        /* The slot and downstream SDK resources may only be released after join returns successfully */
        if (pstChnThread->tid != 0) {
            pthread_join(pstChnThread->tid, NULL);
            pstChnThread->tid = 0;
        }

        /* Accumulate the counters before clearing the slot so the totals in the log are complete */
        nTotalLoopCount += pstChnThread->u64LoopCount;
        nTotalFailCount += pstChnThread->u64FailCount;

        /* Reset the slot: after bUsed is cleared the index can be reused by a later start */
        memset(pstChnThread, 0, sizeof(MEDIA_VENC_CHN_THREAD_S));
    }

    APP_LOG("VENC GetStream threads stopped, total=%llu, fail=%llu", nTotalLoopCount, nTotalFailCount);
    return APP_SUCCESS;
}

/*==============================================================================
 * Single-channel start/stop interfaces
 *============================================================================*/

/**
 * @brief  Find the thread slot index for a VENC channel number.
 *
 * @param[in] pstMediaCtx  Media context.
 * @param[in] nVencChn     Target VENC channel number.
 *
 * @return >=0 slot index; -1 means not found.
 *
 * @note  This helper is no longer exported separately; the lookup logic is inlined in
 *        media_venc_chn_getStreamStop(), and this comment keeps the original design note.
 */
/**
 * @brief   Start the bitstream capture thread of the specified VENC channel (lightweight version called by the batch start interface).
 *
 * @param[in] pstMediaCtx   Media context.
 * @param[in] pstChnThread  Pre-allocated thread slot whose lifetime is managed by the caller.
 * @param[in] pChnCfg       VENC configuration of the channel, copied into the slot.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (NULL argument or thread creation failed).
 *
 * @note    The slot is cleared and refilled as a whole, so the same slot must not be started twice;
 *          RTSP mode requires a valid hRtsp, while UVC mode allows a degraded start without a host.
 */
APP_S32 media_venc_chn_getStreamStart(MEDIA_CONTEXT_S *pstMediaCtx,
                                      MEDIA_VENC_CHN_THREAD_S *pstChnThread,
                                      const SDK_HAL_VENC_CHN_CFG_S *pChnCfg)
{
    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstChnThread), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pChnCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstMediaCtx->hVenc), APP_ERR_INVALID_PARAM);
    /* At least one output backend must exist. RTSP mode needs a usable handle; UVC mode still allows
     * degraded operation when no USB host is attached, but the per-camera RTSP side may also exist. */
    SAMPLE_CHECK((!pstMediaCtx->hRtsp && !pstMediaCtx->hUvc), APP_ERR_INVALID_PARAM);

    memset(pstChnThread, 0, sizeof(MEDIA_VENC_CHN_THREAD_S));
    pstChnThread->bRunning  = APP_TRUE;
    pstChnThread->bUsed     = APP_TRUE;
    pstChnThread->s32VeChn  = pChnCfg->s32VeChn;
    pstChnThread->hVenc     = pstMediaCtx->hVenc;
    pstChnThread->pMediaCtx = pstMediaCtx;
    /* Output backend selection, snapshotted at start:
     *   - channels listed in the UVC table (the grid canvas) go to UVC;
     *   - every other H26x channel goes to RTSP.
     * The two backends therefore coexist: UVC shows the stitched grid while each single camera
     * remains reachable over RTSP. */
    pstChnThread->hRtsp = pstMediaCtx->hRtsp;
    pstChnThread->hUvc  = NULL;
    if (pstMediaCtx->pstMediaCfg && pstMediaCtx->pstMediaCfg->stUvcTable.pstCfgs) {
        APP_U32 u32Idx;

        for (u32Idx = 0; u32Idx < pstMediaCtx->pstMediaCfg->stUvcTable.u32ChnCnt; u32Idx++) {
            if (pstMediaCtx->pstMediaCfg->stUvcTable.pstCfgs[u32Idx].s32VeChn == pChnCfg->s32VeChn) {
                pstChnThread->hUvc  = pstMediaCtx->hUvc;
                pstChnThread->hRtsp = NULL;
                break;
            }
        }
    }
    /* Shared latest bitstream PTS: one slot per VENC channel number, for multi-camera sync and IMU timestamp checks.
     * The pointer is not attached when the channel number is out of array range; this only affects diagnostics, not streaming. */
    pstChnThread->pu64LastPts = (pChnCfg->s32VeChn >= 0 &&
                                 pChnCfg->s32VeChn < (APP_S32)APP_VENC_CHN_NUM)
                                ? &pstMediaCtx->au64LastVencPtsUs[pChnCfg->s32VeChn]
                                : NULL;
    /* Grid-canvas channel detection.  Derived from the main camera count, the
     * same way media_cfg_uvc_init() does: this runs before
     * media_griddisp_thread() has assigned its own s32VencChn, so reading
     * that field here would always see 0 while the canvas channel is 8. */
    pstChnThread->pu64ScenePts =
        (pstMediaCtx->pstMediaCfg && pstMediaCtx->pstMediaCfg->pstGridDispCfg &&
         pstMediaCtx->pstComCfgIni &&
         pChnCfg->s32VeChn >= 0 &&
         pChnCfg->s32VeChn ==
             (APP_S32)pstMediaCtx->pstComCfgIni->u8CamCnt)
        ? &pstMediaCtx->u64GridScenePtsUs
        : NULL;
    pstChnThread->pu64StereoPts = pstChnThread->pu64ScenePts
        ? &pstMediaCtx->u64StereoTilePtsUs
        : NULL;
    memcpy(&pstChnThread->stVencChnCfg, pChnCfg, sizeof(SDK_HAL_VENC_CHN_CFG_S));

    if (pthread_create(&pstChnThread->tid, NULL, media_venc_chn_getStreamThread, pstChnThread) != 0) {
        APP_LOG_ERR("Chn%d: Failed to create GetStream thread", pChnCfg->s32VeChn);
        pstChnThread->bRunning = APP_FALSE;
        pstChnThread->bUsed    = APP_FALSE;
        return APP_ERR_INIT_FAILED;
    }

    return APP_SUCCESS;
}

/**
 * @brief   Stop the bitstream capture thread of the specified VENC channel.
 *
 * @param[in] pstMediaCtx  Media context.
 * @param[in] s32VeChn     Target VENC channel number.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (no matching thread slot).
 *
 * @note    Supports stopping a single H26x channel at runtime; it is called to stop the stream before a resolution switch,
 *          so no thread is still fetching when the SDK channel is destroyed.
 */
APP_S32 media_venc_chn_getStreamStop(MEDIA_CONTEXT_S *pstMediaCtx, APP_S32 s32VeChn)
{
    MEDIA_VENC_CHN_THREAD_S *pstChnThread = NULL;

    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);

    /* Locate the slot by channel number: the slot index is not equal to the channel number, so direct indexing is wrong */
    for (APP_U32 i = 0; i < MEDIA_VENC_CHN_NUM; i++) {
        if (pstMediaCtx->stVencChnThreads[i].bUsed &&
            pstMediaCtx->stVencChnThreads[i].s32VeChn == s32VeChn) {
            pstChnThread = &pstMediaCtx->stVencChnThreads[i];
            break;
        }
    }

    if (!pstChnThread) {
        APP_LOG_WAR("Chn%d: thread not found", s32VeChn);
        return APP_ERR_INVALID_PARAM;
    }

    APP_LOG("Chn%d: stopping GetStream thread", s32VeChn);

    if (pstChnThread->bRunning) {
        pstChnThread->bRunning = APP_FALSE;
        if (pstChnThread->tid != 0) {
            pthread_join(pstChnThread->tid, NULL);
        }
        APP_LOG("Chn%d: GetStream thread stopped (total=%llu, fail=%llu)",
                s32VeChn, pstChnThread->u64LoopCount, pstChnThread->u64FailCount);
    }

    memset(pstChnThread, 0, sizeof(MEDIA_VENC_CHN_THREAD_S));
    return APP_SUCCESS;
}

/**
 * @brief   Stop the JPEG bitstream capture and file output thread.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success (returns directly when the thread is not running); APP_ERR_* on failure.
 *
 * @note    The thread may be blocked in a VENC fetch, so join only returns after that call times out.
 */
APP_S32 media_jpeg_getStreamStop(MEDIA_CONTEXT_S *pstMediaCtx)
{
    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);

    if (!pstMediaCtx->stJpegThread.bRunning) {
        return APP_SUCCESS;
    }

    /* Set the exit flag first; the thread leaves the loop after the current fetch returns on timeout */
    pstMediaCtx->stJpegThread.bRunning = APP_FALSE;

    /* The thread may be blocked in getStream, so join only after that call times out */
    if (pstMediaCtx->stJpegThread.tid != 0) {
        pthread_join(pstMediaCtx->stJpegThread.tid, NULL);
        pstMediaCtx->stJpegThread.tid = 0;
    }

    APP_LOG("JPEG GetStream thread stopped");
    return APP_SUCCESS;
}



/**
 * @brief   Single-channel thread for IVPS frame fetch -> IVES motion detection.
 *
 * @param[in] pArg  Thread argument (actual type is MEDIA_IVES_CHN_THREAD_S pointer).
 *
 * @return  Always returns NULL; after bRunning is cleared it exits when the current round finishes.
 *
 * ======================================
 * Processing flow:
 * ======================================
 *   Step 1: Check the arguments and fetch the channel context
 *   Step 2: Fetch one frame from the associated IVPS channel
 *   Step 3: Run motion detection through sdk_hal_ives_process (L2 never calls the SDK directly, everything goes through HAL)
 *   Step 4: Count the motion macroblocks
 *   Step 5: Return the IVPS frame
 *
 * @note    Step 5 must also run when detection fails, otherwise VB blocks leak; the frame is only used
 *          inside this thread and never passed across threads.
 */
APP_VOID *media_ives_ivps_chn_getFrameThread(APP_VOID *pArg)
{
    /*============================================================================
     * Step 1: Check the input arguments
     *============================================================================*/
    MEDIA_IVES_CHN_THREAD_S *pstChnThread = (MEDIA_IVES_CHN_THREAD_S *)pArg;
    if (!pstChnThread || !pstChnThread->bUsed) {
        APP_LOG_ERR("Invalid IVES channel thread context");
        return NULL;
    }

    {
        APP_CHAR szName[16];
        snprintf(szName, sizeof(szName), "IVES_frm_c%d", pstChnThread->s32IvesChnIdx);
        pthread_setname_np(pthread_self(), szName);
    }

    /*============================================================================
     * Local variable definitions
     *============================================================================*/
    SDK_HAL_VIDEO_FRAME_S  stFrame   = {0};
    SDK_HAL_IVES_MB_THR_S stResult = {0};
    SDK_HAL_IVES_CCBLOB_S stBlob   = {0};
    APP_S32            s32Ret    = 0;


    /*============================================================================
     * Step 2: Main loop -- this thread only handles its own channel
     *============================================================================*/
    while (pstChnThread->bRunning) {
        /*============================================================================
         * Step 2: Check whether the IVPS handle is ready
         *============================================================================
         * During initialization or a resolution switch hIvps may be momentarily NULL. Skip the fetch and
         * sleep for 300ms to avoid busy-wait log flooding, then retry.
         *============================================================================*/
        if (!pstChnThread->pIvps || !*pstChnThread->pIvps) {
            APP_LOG("IVES chn%u: hIvps not ready, retry after 300ms",
                         pstChnThread->s32IvesChnIdx);
            usleep(300 * 1000);
            continue;
        }

        /*============================================================================
         * Step 3: Fetch the IVPS frame
         *============================================================================*/
        memset(&stFrame, 0, sizeof(stFrame));
        s32Ret = sdk_hal_ivps_getFrame(*pstChnThread->pIvps, pstChnThread->s32IvpsGrp,
                                       pstChnThread->s32IvpsChn, &stFrame, 500);

        if (APP_SUCCESS == s32Ret) {
            /*============================================================================
             * Step 3: Motion detection processing (wrapped in the HAL layer, L2 does not call the SDK directly)
             *============================================================================*/
            s32Ret = sdk_hal_ives_process(pstChnThread->hIves,
                                          pstChnThread->mdChn,
                                          &stFrame,
                                          &stResult, &stBlob);
            if (APP_SUCCESS == s32Ret) {
                /*============================================================================
                 * Step 4: Count the motion macroblocks
                 *
                 * No per-detection log: MD runs at only 5fps per sensor and the result is only used internally.
                 * Cumulative counts can be queried through the thread statistics.
                 *============================================================================*/
                APP_U32 nMotionMbCount = 0;
                (void)sdk_hal_ives_md_countMotionMb(pstChnThread->hIves, &stResult, &nMotionMbCount);
                pstChnThread->u64LoopCount++;

                {
                    const APP_BOOL bMotion = (nMotionMbCount > 0 || stBlob.u32RegionNum > 0) ? APP_TRUE : APP_FALSE;

                    if (bMotion) {
                        pstChnThread->u64MotionFrames++;
                    }
                    pstChnThread->bMotionActive = bMotion;
                }
            } else {
                APP_LOG_ERR("IVES chn%u: sdk_hal_ives_process failed, ret=0x%x",
                             pstChnThread->s32IvesChnIdx, s32Ret);
                pstChnThread->u64FailCount++;
            }

            /*============================================================================
             * Step 5: Return the IVPS frame
             *============================================================================*/
            s32Ret = sdk_hal_ivps_releaseFrame(*pstChnThread->pIvps, pstChnThread->s32IvpsGrp,
                                                pstChnThread->s32IvpsChn, &stFrame);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("IVES chn%u: sdk_hal_ivps_releaseFrame failed, ret=0x%x",
                             pstChnThread->s32IvpsChn, s32Ret);
                pstChnThread->u64FailCount++;
            }

        } else if (APP_ERR_BUF_EMPTY == s32Ret) {
            pstChnThread->u64TimeOutCount++;
            /* An empty queue is normal (low upstream frame rate); continue with the next round */
        } else {
            APP_LOG_ERR("IVES chn%u: sdk_hal_ivps_getFrame (grp=%d chn=%d) failed, ret=0x%x",
                         pstChnThread->s32IvesChnIdx, pstChnThread->s32IvpsGrp,
                         pstChnThread->s32IvpsChn, s32Ret);
            pstChnThread->u64FailCount++;
        }
    }

    APP_LOG("IVES chn%u: GetFrame thread exiting, total=%llu, motion=%llu, fail=%llu",
             pstChnThread->s32IvesChnIdx, pstChnThread->u64LoopCount,
             pstChnThread->u64MotionFrames, pstChnThread->u64FailCount);
    return NULL;
}

/**
 * @brief   Single-channel thread for IVPS frame fetch -> SKEL inference.
 *
 * @param[in] pArg  Thread argument (actual type is MEDIA_SKEL_CHN_THREAD_S pointer).
 *
 * @return  Always returns NULL; after bRunning is cleared it exits when the current round finishes.
 *
 * ======================================
 * Processing flow:
 * ======================================
 *   Step 1: Check the arguments and fetch the channel context
 *   Step 2: Check whether the IVPS handle is ready
 *   Step 3: Fetch one IVPS image
 *   Step 4: Send the frame to the NPU (SKEL)
 *   Step 5: Return the IVPS frame
 *
 * @note    A full inference queue drops frames instead of raising an error; the frame is returned regardless of the send result.
 */
APP_VOID *media_skel_ivps_chn_getFrameThread(APP_VOID *pArg)
{
    /*============================================================================
     * Step 1: Check the input arguments
     *============================================================================*/
    MEDIA_SKEL_CHN_THREAD_S *pstChnThread = (MEDIA_SKEL_CHN_THREAD_S *)pArg;
    if (!pstChnThread || !pstChnThread->bUsed) {
        APP_LOG_ERR("Invalid SKEL channel thread context");
        return NULL;
    }

    {
        APP_CHAR szName[16];
        snprintf(szName, sizeof(szName), "SKEL_frm_c%d", pstChnThread->s32SkelChnIdx);
        pthread_setname_np(pthread_self(), szName);
    }

    /*============================================================================
     * Local variable definitions
     *============================================================================*/
    SDK_HAL_VIDEO_FRAME_S  stFrame   = {0};
    APP_S32            s32Ret    = 0;


    /*============================================================================
     * Step 2: Main loop -- this thread only handles its own channel
     *============================================================================*/
    while (pstChnThread->bRunning) {
        /*============================================================================
         * Step 2: Check whether the IVPS handle is ready
         *============================================================================
         * During initialization or a resolution switch hIvps may be momentarily NULL. Skip the fetch and
         * sleep for 300ms to avoid busy-wait log flooding, then retry.
         *============================================================================*/
        if (!pstChnThread->pIvps || !*pstChnThread->pIvps) {
            usleep(300 * 1000);
            continue;
        }

        /*============================================================================
         * Step 3: Fetch the IVPS frame
         *============================================================================*/
        memset(&stFrame, 0, sizeof(stFrame));
        s32Ret = sdk_hal_ivps_getFrame(*pstChnThread->pIvps, pstChnThread->s32IvpsGrp,
                                       pstChnThread->s32IvpsChn, &stFrame, 500);

        if (APP_SUCCESS == s32Ret) {
            /*============================================================================
             * Step 4: Send to NPU inference
             *============================================================================*/
            s32Ret = sdk_hal_skel_sendFrame(pstChnThread->hSkel, (APP_S32)pstChnThread->s32SkelChnIdx, &stFrame);
            if (APP_SUCCESS == s32Ret) {
                pstChnThread->u64LoopCount++;
            } else if (APP_ERR_BUF_FULL == s32Ret) {
                /* The inference thread of this channel is still processing the previous frame, so this frame is dropped rather than treated as a hard error:
                 * the tap sends at 13fps, and treating a persistently full queue as an error would flood the log. */
                static APP_U32 s_u32SkelQueueFullLog = 0;
                if (s_u32SkelQueueFullLog < 5) {
                    APP_LOG_WAR("SKEL chn%u: send queue full, dropping frame", pstChnThread->s32SkelChnIdx);
                    s_u32SkelQueueFullLog++;
                }
                pstChnThread->u64FailCount++;
            } else {
                APP_LOG_ERR("SKEL chn%u: sdk_hal_skel_sendFrame failed, ret=0x%x",
                             pstChnThread->s32SkelChnIdx, s32Ret);
                pstChnThread->u64FailCount++;
            }

            /*============================================================================
             * Step 5: Return the IVPS frame
             *============================================================================*/
            s32Ret = sdk_hal_ivps_releaseFrame(*pstChnThread->pIvps, pstChnThread->s32IvpsGrp,
                                                pstChnThread->s32IvpsChn, &stFrame);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("SKEL chn%u: sdk_hal_ivps_releaseFrame failed, ret=0x%x",
                             pstChnThread->s32IvpsChn, s32Ret);
                pstChnThread->u64FailCount++;
            }

        } else if (APP_ERR_BUF_EMPTY == s32Ret) {
            pstChnThread->u64TimeOutCount++;
            /* An empty queue is normal (low upstream frame rate); continue with the next round */
        } else {
            APP_LOG_ERR("SKEL chn%u: sdk_hal_ivps_getFrame (grp=%d chn=%d) failed, ret=0x%x",
                         pstChnThread->s32SkelChnIdx, pstChnThread->s32IvpsGrp,
                         pstChnThread->s32IvpsChn, s32Ret);
            pstChnThread->u64FailCount++;
        }
    }

    APP_LOG("SKEL chn%u: GetFrame thread exiting, total=%llu, fail=%llu",
             pstChnThread->s32SkelChnIdx, pstChnThread->u64LoopCount, pstChnThread->u64FailCount);
    return NULL;
}

/*==============================================================================
 * IVES single-channel thread slot helper interfaces
 *============================================================================*/

/**
 * @brief  Find the thread slot index for an IVES channel index.
 *
 * @param[in] pstMediaCtx    Media context.
 * @param[in] s32IvesChnIdx  IVES MD channel index.
 *
 * @return >=0 slot index; -1 means not found.
 *
 * @note  This helper is no longer exported separately; the lookup logic is inlined in
 *        media_ives_ivps_chn_getFrameStop(), and this comment keeps the original design note.
 */

/**
 * @brief   Start the frame fetch thread of the specified IVES MD channel.
 *
 * @param[in] pstMediaCtx    Media context.
 * @param[in] pstChnThread   Pre-allocated thread slot.
 * @param[in] s32IvesChnIdx  IVES MD channel index (corresponds to pIvesMdChnCfg[]).
 * @param[in] s32IvpsGrp     IVPS group number used for frame fetch.
 * @param[in] s32IvpsChn     IVPS channel number used for frame fetch.
 * @param[in] pMdCfg         MD configuration of the IVES channel.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (NULL argument or thread creation failed).
 *
 * @note    One independent thread per channel, supporting dynamic start/stop at runtime for resolution switching;
 *          the IVPS handle is stored as a pointer to pointer, so a momentarily NULL handle during a switch is safe.
 */
APP_S32 media_ives_ivps_chn_getFrameStart(MEDIA_CONTEXT_S *pstMediaCtx,
                                          MEDIA_IVES_CHN_THREAD_S *pstChnThread,
                                          APP_S32 s32IvesChnIdx,
                                          APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn,
                                          const SDK_HAL_IVES_MD_CHN_CFG_S *pMdCfg)
{
    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstChnThread), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pMdCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstMediaCtx->hIves), APP_ERR_INVALID_PARAM);

    memset(pstChnThread, 0, sizeof(MEDIA_IVES_CHN_THREAD_S));
    pstChnThread->bRunning      = APP_TRUE;
    pstChnThread->bUsed         = APP_TRUE;
    pstChnThread->s32IvesChnIdx = s32IvesChnIdx;
    pstChnThread->s32IvpsGrp    = s32IvpsGrp;
    pstChnThread->s32IvpsChn    = s32IvpsChn;
    pstChnThread->mdChn         = pMdCfg->mdChn;
    pstChnThread->u32MdWidth    = pMdCfg->u32Width;
    pstChnThread->u32MdHeight   = pMdCfg->u32Height;
    pstChnThread->u32MbSize     = pMdCfg->u32MbSize;
    pstChnThread->hIves         = pstMediaCtx->hIves;
    pstChnThread->pIvps         = &pstMediaCtx->hIvps;

    if (pthread_create(&pstChnThread->tid, NULL, media_ives_ivps_chn_getFrameThread, pstChnThread) != 0) {
        APP_LOG_ERR("IVES chn%u: Failed to create GetFrame thread", s32IvesChnIdx);
        pstChnThread->bRunning = APP_FALSE;
        pstChnThread->bUsed    = APP_FALSE;
        return APP_ERR_INIT_FAILED;
    }

    return APP_SUCCESS;
}

/**
 * @brief   Stop the frame fetch thread of the specified IVES MD channel.
 *
 * @param[in] pstMediaCtx    Media context.
 * @param[in] s32IvesChnIdx  IVES MD channel index.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (no matching thread slot).
 *
 * @note    Supports stopping a single IVES channel at runtime; it is called to stop fetching before a resolution switch,
 *          so no thread is still fetching when the SDK channel is destroyed.
 */
APP_S32 media_ives_ivps_chn_getFrameStop(MEDIA_CONTEXT_S *pstMediaCtx, APP_S32 s32IvesChnIdx)
{
    MEDIA_IVES_CHN_THREAD_S *pstChnThread = NULL;

    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);

    /* Slot indices do not map directly to IVES channel numbers, so a linear search by s32IvesChnIdx is required */
    for (APP_U32 i = 0; i < MEDIA_IVES_CHN_NUM; i++) {
        if (pstMediaCtx->stIvesChnThreads[i].bUsed &&
            pstMediaCtx->stIvesChnThreads[i].s32IvesChnIdx == s32IvesChnIdx) {
            pstChnThread = &pstMediaCtx->stIvesChnThreads[i];
            break;
        }
    }

    if (!pstChnThread) {
        APP_LOG_WAR("IVES chn%u: thread not found", s32IvesChnIdx);
        return APP_ERR_INVALID_PARAM;
    }

    APP_LOG("IVES chn%u: stopping GetFrame thread", s32IvesChnIdx);

    if (pstChnThread->bRunning) {
        pstChnThread->bRunning = APP_FALSE;
        if (pstChnThread->tid != 0) {
            pthread_join(pstChnThread->tid, NULL);
        }
        APP_LOG("IVES chn%u: GetFrame thread stopped (total=%llu, fail=%llu)",
                s32IvesChnIdx, pstChnThread->u64LoopCount, pstChnThread->u64FailCount);
    }

    memset(pstChnThread, 0, sizeof(MEDIA_IVES_CHN_THREAD_S));
    return APP_SUCCESS;
}

/**
 * @brief   Start the IVPS frame fetch to IVES MD threads in batch (per-channel mode).
 *
 * @param[in] pstMediaCtx  Media context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_POINTER_INVALID when an argument is NULL;
 *          APP_ERR_INVALID_PARAM when the channel count is out of range or no channel started successfully.
 *
 * ======================================
 * Processing flow:
 * ======================================
 *   Step 1: Check the input arguments
 *   Step 2: Check whether the IVES module is enabled (returns success directly when no MD channel is configured)
 *   Step 3: Clear the thread slots
 *   Step 4: Walk the IVES channels and create an independent thread for each
 */
APP_S32 media_ives_ivps_getFrameStart(MEDIA_CONTEXT_S *pstMediaCtx)
{
    /*============================================================================
     * Step 1: Check the input arguments
     *============================================================================*/
    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstMediaCtx->pstMediaCfg->pIvpsChnCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((pstMediaCtx->pstMediaCfg->stOutput.u32IvpsChnCnt > MEDIA_IVPS_CHN_NUM), APP_ERR_INVALID_PARAM);

    if (pstMediaCtx->pstMediaCfg->stOutput.u32IvesMdChnCnt == 0) {
        APP_LOG_WAR("No IVES MD channels configured, skip IVES GetFrame thread");
        return APP_SUCCESS;
    }

    /*============================================================================
     * Step 3: Clear the thread slots
     *============================================================================*/
    memset(pstMediaCtx->stIvesChnThreads, 0, sizeof(pstMediaCtx->stIvesChnThreads));

    /*============================================================================
     * Step 4: Create an independent thread for each IVES channel
     *============================================================================*/
    APP_U32 u32CreatedThreads = 0;

    for (APP_U32 i = 0; i < pstMediaCtx->pstMediaCfg->stOutput.u32IvesMdChnCnt; i++) {
        APP_U32 u32IvpsFound = 0;
        APP_S32 s32IvpsGrp = -1, s32IvpsChn = -1;

        /* The i-th IVES channel corresponds to the i-th enabled IVPS channel with eFunc==IVES:
         * they are not one-to-one by index, so they are paired in function-tag order. */
        for (APP_U32 j = 0; j < pstMediaCtx->pstMediaCfg->stOutput.u32IvpsChnCnt; j++) {
            MEIDA_CFG_IVPS_CHN_CFG_S *pCfg = &pstMediaCtx->pstMediaCfg->pIvpsChnCfg[j];
            if (!pCfg->stIvpsFilter[0].bChnEnable) continue;
            if (pCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_IVES) {
                if (u32IvpsFound == i) {
                    s32IvpsGrp = pCfg->stIvpsFilter[0].s32IvpsGrp;
                    s32IvpsChn = pCfg->stIvpsFilter[0].s32IvpsChn;
                    break;
                }
                u32IvpsFound++;
            }
        }
        if (s32IvpsGrp < 0) {
            APP_LOG_ERR("IVES chn%u: no matching IVPS channel", i);
            continue;
        }

        MEDIA_IVES_CHN_THREAD_S *pstChnThread = &pstMediaCtx->stIvesChnThreads[u32CreatedThreads];
        /* The IVES channel table is indexed by camera, and the IVPS group number is the camera index:
         * the i-th enabled IVPS tap need not be the i-th table entry when a stereo camera is present. */
        const SDK_HAL_IVES_MD_CHN_CFG_S *pMdCfg =
            &pstMediaCtx->pstMediaCfg->pstIvesMdArgs->pChnCfg[s32IvpsGrp];

        if (APP_SUCCESS == media_ives_ivps_chn_getFrameStart(pstMediaCtx, pstChnThread, pMdCfg->mdChn,
                                                              s32IvpsGrp, s32IvpsChn, pMdCfg)) {
            u32CreatedThreads++;
        } else {
            APP_LOG_ERR("IVES chn%u: failed to start GetFrame thread", i);
        }
    }

    /*============================================================================
     * Step 5: Make sure at least one thread was created
     *============================================================================*/
    if (0 == u32CreatedThreads) {
        APP_LOG_ERR("No IVES channels started");
        return APP_ERR_INVALID_PARAM;
    }

    APP_LOG("IVES threads started: %u chn%s", u32CreatedThreads, u32CreatedThreads > 1 ? "s" : "");
    return APP_SUCCESS;
}

/*==============================================================================
 * SKEL single-channel thread slot helper interfaces
 *============================================================================*/

/**
 * @brief  Find the thread slot index for a SKEL channel index.
 *
 * @param[in] pstMediaCtx    Media context.
 * @param[in] s32SkelChnIdx  SKEL channel index.
 *
 * @return >=0 slot index; -1 means not found.
 *
 * @note  This helper is no longer exported separately; the lookup logic is inlined in
 *        media_skel_ivps_chn_getFrameStop(), and this comment keeps the original design note.
 */

/**
 * @brief   Start the frame fetch thread of the specified SKEL channel.
 *
 * @param[in] pstMediaCtx    Media context.
 * @param[in] pstChnThread   Pre-allocated thread slot.
 * @param[in] s32SkelChnIdx  SKEL channel index.
 * @param[in] s32IvpsGrp     IVPS group number used for frame fetch.
 * @param[in] s32IvpsChn     IVPS channel number used for frame fetch.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (NULL argument or thread creation failed).
 *
 * @note    One independent thread per channel, supporting dynamic start/stop at runtime for resolution switching.
 */
APP_S32 media_skel_ivps_chn_getFrameStart(MEDIA_CONTEXT_S *pstMediaCtx,
                                          MEDIA_SKEL_CHN_THREAD_S *pstChnThread,
                                          APP_S32 s32SkelChnIdx,
                                          APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn)
{
    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstChnThread), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstMediaCtx->hSkel), APP_ERR_INVALID_PARAM);

    memset(pstChnThread, 0, sizeof(MEDIA_SKEL_CHN_THREAD_S));
    pstChnThread->bRunning      = APP_TRUE;
    pstChnThread->bUsed         = APP_TRUE;
    pstChnThread->s32SkelChnIdx = s32SkelChnIdx;
    pstChnThread->s32IvpsGrp    = s32IvpsGrp;
    pstChnThread->s32IvpsChn    = s32IvpsChn;
    pstChnThread->hSkel         = pstMediaCtx->hSkel;
    pstChnThread->pIvps         = &pstMediaCtx->hIvps;

    if (pthread_create(&pstChnThread->tid, NULL, media_skel_ivps_chn_getFrameThread, pstChnThread) != 0) {
        APP_LOG_ERR("SKEL chn%u: Failed to create GetFrame thread", s32SkelChnIdx);
        pstChnThread->bRunning = APP_FALSE;
        pstChnThread->bUsed    = APP_FALSE;
        return APP_ERR_INIT_FAILED;
    }

    return APP_SUCCESS;
}

/**
 * @brief   Stop the frame fetch thread of the specified SKEL channel.
 *
 * @param[in] pstMediaCtx    Media context.
 * @param[in] s32SkelChnIdx  SKEL channel index.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (no matching thread slot).
 *
 * @note    Finds the slot by channel index, joins and then clears the slot.
 */
APP_S32 media_skel_ivps_chn_getFrameStop(MEDIA_CONTEXT_S *pstMediaCtx, APP_S32 s32SkelChnIdx)
{
    MEDIA_SKEL_CHN_THREAD_S *pstChnThread = NULL;

    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);

    for (APP_U32 i = 0; i < MEDIA_SKEL_CHN_NUM; i++) {
        if (pstMediaCtx->stSkelChnThreads[i].bUsed &&
            pstMediaCtx->stSkelChnThreads[i].s32SkelChnIdx == s32SkelChnIdx) {
            pstChnThread = &pstMediaCtx->stSkelChnThreads[i];
            break;
        }
    }

    if (!pstChnThread) {
        APP_LOG_WAR("SKEL chn%u: thread not found", s32SkelChnIdx);
        return APP_ERR_INVALID_PARAM;
    }

    APP_LOG("SKEL chn%u: stopping GetFrame thread", s32SkelChnIdx);

    if (pstChnThread->bRunning) {
        pstChnThread->bRunning = APP_FALSE;
        if (pstChnThread->tid != 0) {
            pthread_join(pstChnThread->tid, NULL);
        }
        APP_LOG("SKEL chn%u: GetFrame thread stopped (total=%llu, fail=%llu)",
                s32SkelChnIdx, pstChnThread->u64LoopCount, pstChnThread->u64FailCount);
    }

    memset(pstChnThread, 0, sizeof(MEDIA_SKEL_CHN_THREAD_S));
    return APP_SUCCESS;
}

/**
 * @brief   Start the IVPS frame fetch to SKEL NPU threads in batch (per-channel mode).
 *
 * @param[in] pstMediaCtx  Media context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_POINTER_INVALID when an argument is NULL;
 *          APP_ERR_INVALID_PARAM when the channel count is out of range or no channel started successfully.
 *
 * ======================================
 * Processing flow:
 * ======================================
 *   Step 1: Check the input arguments
 *   Step 2: Check whether the SKEL module is enabled (returns success directly when no channel is configured)
 *   Step 3: Clear the thread slots
 *   Step 4: Walk the SKEL channels and create an independent thread for each
 */
APP_S32 media_skel_ivps_getFrameStart(MEDIA_CONTEXT_S *pstMediaCtx)
{
    /*============================================================================
     * Step 1: Check the input arguments
     *============================================================================*/
    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstMediaCtx->pstMediaCfg->pIvpsChnCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((pstMediaCtx->pstMediaCfg->stOutput.u32IvpsChnCnt > MEDIA_IVPS_CHN_NUM), APP_ERR_INVALID_PARAM);


    /*============================================================================
     * Step 2: Check whether the SKEL module is enabled
     *============================================================================*/
    if (pstMediaCtx->pstMediaCfg->stOutput.u32SkelChnCnt == 0) {
        APP_LOG_WAR("No SKEL channels configured, skip SKEL GetFrame thread");
        return APP_SUCCESS;
    }

    /*============================================================================
     * Step 3: Clear the thread slots
     *============================================================================*/
    memset(pstMediaCtx->stSkelChnThreads, 0, sizeof(pstMediaCtx->stSkelChnThreads));

    /*============================================================================
     * Step 4: Create an independent thread for each SKEL channel
     *============================================================================*/
    APP_U32 u32CreatedThreads = 0;

    for (APP_U32 i = 0; i < pstMediaCtx->pstMediaCfg->stOutput.u32SkelChnCnt; i++) {
        APP_U32 u32IvpsFound = 0;
        APP_S32 s32IvpsGrp = -1, s32IvpsChn = -1;

        /* The i-th SKEL channel corresponds to the i-th enabled IVPS channel with eFunc==SKEL */
        for (APP_U32 j = 0; j < pstMediaCtx->pstMediaCfg->stOutput.u32IvpsChnCnt; j++) {
            MEIDA_CFG_IVPS_CHN_CFG_S *pCfg = &pstMediaCtx->pstMediaCfg->pIvpsChnCfg[j];
            if (!pCfg->stIvpsFilter[0].bChnEnable) continue;
            if (pCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_SKEL) {
                if (u32IvpsFound == i) {
                    s32IvpsGrp = pCfg->stIvpsFilter[0].s32IvpsGrp;
                    s32IvpsChn = pCfg->stIvpsFilter[0].s32IvpsChn;
                    break;
                }
                u32IvpsFound++;
            }
        }
        if (s32IvpsGrp < 0) {
            APP_LOG_ERR("SKEL chn%u: no matching IVPS channel", i);
            continue;
        }

        MEDIA_SKEL_CHN_THREAD_S *pstChnThread = &pstMediaCtx->stSkelChnThreads[u32CreatedThreads];
        /* Same camera-indexed table as IVES: the SDK SKEL channel must be the one configured for
         * this camera, not the i-th enabled entry. */
        const SDK_HAL_SKEL_CHN_CFG_S *pSkelCfg =
            &pstMediaCtx->pstMediaCfg->pstSkelArgs->pChnCfg[s32IvpsGrp];

        if (APP_SUCCESS == media_skel_ivps_chn_getFrameStart(pstMediaCtx, pstChnThread, pSkelCfg->s32SkelChn,
                                                              s32IvpsGrp, s32IvpsChn)) {
            u32CreatedThreads++;
        } else {
            APP_LOG_ERR("SKEL chn%u: failed to start GetFrame thread", i);
        }
    }

    /*============================================================================
     * Step 5: Make sure at least one thread was created
     *============================================================================*/
    if (0 == u32CreatedThreads) {
        APP_LOG_ERR("No SKEL channels started");
        return APP_ERR_INVALID_PARAM;
    }

    APP_LOG("SKEL threads started: %u chn%s", u32CreatedThreads, u32CreatedThreads > 1 ? "s" : "");
    return APP_SUCCESS;
}


/**
 * @brief   Stop the IVES frame fetch threads in batch (per-channel mode).
 *
 * @param[in] pstMediaCtx  Media context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_POINTER_INVALID when an argument is NULL.
 *
 * ======================================
 * Processing flow:
 * ======================================
 *   Step 1: Check the input arguments
 *   Step 2: Walk all channel slots and stop them one by one
 */
APP_S32 media_ives_ivps_getFrameStop(MEDIA_CONTEXT_S *pstMediaCtx)
{
    /*============================================================================
     * Step 1: Check the input arguments
     *============================================================================*/
    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);

    APP_LOG("IVES GetFrame stop");

    /*============================================================================
     * Step 2: Stop each channel thread
     *============================================================================*/
    APP_U64 nTotalLoop = 0, nTotalFail = 0;

    for (APP_U32 i = 0; i < MEDIA_IVES_CHN_NUM; i++) {
        MEDIA_IVES_CHN_THREAD_S *pstChnThread = &pstMediaCtx->stIvesChnThreads[i];

        if (!pstChnThread->bUsed) {
            continue;
        }

        /* Set the exit flag first; the thread leaves the loop after the current fetch returns on timeout */
        pstChnThread->bRunning = APP_FALSE;

        /* The slot and downstream SDK resources may only be released after join returns successfully */
        if (pstChnThread->tid != 0) {
            pthread_join(pstChnThread->tid, NULL);
            pstChnThread->tid = 0;
        }

        nTotalLoop += pstChnThread->u64LoopCount;
        nTotalFail += pstChnThread->u64FailCount;

        APP_LOG("IVES chn%u: GetFrame thread stopped (total=%llu, fail=%llu)",
                 pstChnThread->s32IvesChnIdx, pstChnThread->u64LoopCount, pstChnThread->u64FailCount);

        /* Reset the slot: after bUsed is cleared the index can be reused by a later start */
        memset(pstChnThread, 0, sizeof(MEDIA_IVES_CHN_THREAD_S));
    }

    APP_LOG("IVES GetFrame threads all stopped, total=%llu, fail=%llu", nTotalLoop, nTotalFail);
    return APP_SUCCESS;
}

/**
 * @brief   Stop the SKEL frame fetch threads in batch (per-channel mode).
 *
 * @param[in] pstMediaCtx  Media context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_POINTER_INVALID when an argument is NULL.
 *
 * ======================================
 * Processing flow:
 * ======================================
 *   Step 1: Check the input arguments
 *   Step 2: Walk all channel slots and stop them one by one
 */
APP_S32 media_skel_ivps_getFrameStop(MEDIA_CONTEXT_S *pstMediaCtx)
{
    /*============================================================================
     * Step 1: Check the input arguments
     *============================================================================*/
    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);

    APP_LOG("SKEL GetFrame stop");

    /*============================================================================
     * Step 2: Stop each channel thread
     *============================================================================*/
    APP_U64 nTotalLoop = 0, nTotalFail = 0;

    for (APP_U32 i = 0; i < MEDIA_SKEL_CHN_NUM; i++) {
        MEDIA_SKEL_CHN_THREAD_S *pstChnThread = &pstMediaCtx->stSkelChnThreads[i];

        if (!pstChnThread->bUsed) {
            continue;
        }

        /* Set the exit flag first; the thread leaves the loop after the current fetch returns on timeout */
        pstChnThread->bRunning = APP_FALSE;

        /* The slot and downstream SDK resources may only be released after join returns successfully */
        if (pstChnThread->tid != 0) {
            pthread_join(pstChnThread->tid, NULL);
            pstChnThread->tid = 0;
        }

        nTotalLoop += pstChnThread->u64LoopCount;
        nTotalFail += pstChnThread->u64FailCount;

        APP_LOG("SKEL chn%u: GetFrame thread stopped (total=%llu, fail=%llu)",
                 pstChnThread->s32SkelChnIdx, pstChnThread->u64LoopCount, pstChnThread->u64FailCount);

        /* Reset the slot: after bUsed is cleared the index can be reused by a later start */
        memset(pstChnThread, 0, sizeof(MEDIA_SKEL_CHN_THREAD_S));
    }

    APP_LOG("SKEL GetFrame threads all stopped, total=%llu, fail=%llu", nTotalLoop, nTotalFail);
    return APP_SUCCESS;
}

/**
 * @brief   Stop the Audio AI bitstream capture thread.
 *
 * @param[in] pstMediaCtx  Media context.
 *
 * @return  APP_SUCCESS on success (returns directly when the thread is not running); APP_ERR_POINTER_INVALID
 *          when an argument is NULL.
 *
 * ======================================
 * Processing flow:
 * ======================================
 *   Step 1: Check the input arguments
 *   Step 2: Check whether the thread is running
 *   Step 3: Set the exit flag and wait for the thread to end
 */
APP_S32 media_audio_getStreamStop(MEDIA_CONTEXT_S *pstMediaCtx)
{
    /*============================================================================
     * Step 1: Check the input arguments
     *============================================================================*/
    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);

    APP_LOG("Audio GetStream stop");

    /*============================================================================
     * Step 2: Check whether the thread is running
     *============================================================================*/
    if (!pstMediaCtx->stAudioThread.bRunning) {
        return APP_SUCCESS;
    }

    /*============================================================================
     * Step 3: Stop the thread
     *============================================================================*/
    pstMediaCtx->stAudioThread.bRunning = APP_FALSE;

    if (pstMediaCtx->stAudioThread.tid != 0) {
        pthread_join(pstMediaCtx->stAudioThread.tid, NULL);
        pstMediaCtx->stAudioThread.tid = 0;
    }

    APP_LOG("Audio GetStream thread stopped (total=%llu, fail=%llu)",
            pstMediaCtx->stAudioThread.u64LoopCount, pstMediaCtx->stAudioThread.u64FailCount);

    return APP_SUCCESS;
}



/**
 * @brief   Audio AI bitstream capture thread.
 *
 * @param[in] pArg  Thread argument (actual type is MEDIA_CONTEXT_S pointer).
 *
 * @return  Always returns NULL; exits after stAudioThread.bRunning is cleared.
 *
 * ======================================
 * Processing flow:
 * ======================================
 *   Step 1: Check the arguments and fetch the media context
 *   Step 2: Main loop -- fetch one audio frame from Audio AI and process it
 *   Step 3: Distribute downstream (RTSP; without an RTSP handle only fetch and return)
 *
 * @note    release_stream is mandatory after a successful fetch, otherwise the AI buffers fill up.
 */
APP_VOID *media_audio_getStreamThread(APP_VOID *pArg)
{
    /*============================================================================
     * Step 1: Check the input arguments
     *============================================================================*/
    MEDIA_CONTEXT_S *pstMediaCtx = (MEDIA_CONTEXT_S *)pArg;
    if (!pstMediaCtx) {
        return NULL;
    }

    pthread_setname_np(pthread_self(), "Audio_get_str");

    /*============================================================================
     * Local variable definitions
     *============================================================================*/
    SDK_HAL_AUDIO_STREAM_S  stStream  = {0};
    APP_S32            s32Ret    = 0;

    APP_LOG("Audio GetStream thread started");

    /*============================================================================
     * Step 2: Main loop
     *============================================================================*/
    while (pstMediaCtx->stAudioThread.bRunning) {
        /* Fetch one audio frame with a 100ms timeout so the exit flag is handled promptly */
        memset(&stStream, 0, sizeof(stStream));
        s32Ret = sdk_hal_audio_getstream(pstMediaCtx->hAudioAi, &stStream, 100);

        if (APP_SUCCESS == s32Ret) {
            /* The same audio frame is distributed to all configured RTSP channels.
             * Iterate pstRtspTable->u32ChnCnt (not u32H26xChnCnt): in UVC mode the RTSP table excludes the
             * grid canvas, so the two counts differ and indexing by H26x count would read past
             * pstRtspTable->pstChnCfg[]. */
            if (pstMediaCtx->hRtsp && pstMediaCtx->pstMediaCfg->pstRtspTable->pstChnCfg) {
                for (APP_U32 i = 0; i < pstMediaCtx->pstMediaCfg->pstRtspTable->u32ChnCnt; i++) {
                    com_rtsp_SendAudio(pstMediaCtx->hRtsp, (APP_U8)pstMediaCtx->pstMediaCfg->pstRtspTable->pstChnCfg[i].u32VencChn,
                                       stStream.pStream, stStream.u32Len,
                                       stStream.u64TimeStamp);
                }
            }
            pstMediaCtx->stAudioThread.u64LoopCount++;

            /* Return the audio frame: AI buffers are limited, so release it as soon as possible */
            s32Ret = sdk_hal_audio_release_stream(pstMediaCtx->hAudioAi, &stStream);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("Audio: sdk_hal_audio_ai_releaseStream failed, ret=0x%x", s32Ret);
                pstMediaCtx->stAudioThread.u64FailCount++;
            }

        } else if (APP_ERR_BUF_EMPTY == s32Ret) {
            pstMediaCtx->stAudioThread.u64TimeOutCount++;
            if (1 == pstMediaCtx->stAudioThread.u64TimeOutCount) {
                APP_LOG("Audio first timeout ret=0x%x", s32Ret);
            }
        } else {
            APP_LOG_ERR("Audio: sdk_hal_audio_ai_getStream failed, ret=0x%x", s32Ret);
            pstMediaCtx->stAudioThread.u64FailCount++;
        }
    }

    APP_LOG("Audio GetStream thread exiting, total=%llu, fail=%llu",
            pstMediaCtx->stAudioThread.u64LoopCount, pstMediaCtx->stAudioThread.u64FailCount);
    return NULL;
}

/**
 * @brief   Start the Audio AI bitstream capture thread.
 *
 * @param[in] pstMediaCtx  Media context.
 *
 * @return  APP_SUCCESS on success (also returned when already running or audio is not initialized);
 *          APP_ERR_POINTER_INVALID when an argument is NULL;
 *          APP_ERR_INIT_FAILED when thread creation fails.
 *
 * ======================================
 * Processing flow:
 * ======================================
 *   Step 1: Check the input arguments
 *   Step 2: Check whether the thread is already running (idempotent)
 *   Step 3: Check whether the Audio module is initialized
 *   Step 4: Initialize the thread context and create the thread
 */
APP_S32 media_audio_getStreamStart(MEDIA_CONTEXT_S *pstMediaCtx)
{
    /*============================================================================
     * Step 1: Check the input arguments
     *============================================================================*/
    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);


    /*============================================================================
     * Step 2: Check whether the thread is already running
     *============================================================================*/
    if (pstMediaCtx->stAudioThread.bRunning) {
        APP_LOG_WAR("Audio GetStream thread already running");
        return APP_SUCCESS;
    }

    /*============================================================================
     * Step 3: Check whether the Audio module is initialized
     *============================================================================*/
    if (!pstMediaCtx->hAudioAi) {
        APP_LOG_WAR("Audio AI not initialized, skip Audio GetStream thread");
        return APP_SUCCESS;
    }

    /*============================================================================
     * Step 4: Initialize the thread context and create the thread
     *============================================================================*/
    pstMediaCtx->stAudioThread.bRunning  = APP_TRUE;
    pstMediaCtx->stAudioThread.u64LoopCount = 0;
    pstMediaCtx->stAudioThread.u64FailCount = 0;

    if (pthread_create(&pstMediaCtx->stAudioThread.tid, NULL,
                       media_audio_getStreamThread, pstMediaCtx) != 0) {
        APP_LOG_ERR("Audio: Failed to create GetStream thread");
        pstMediaCtx->stAudioThread.bRunning = APP_FALSE;
        pstMediaCtx->stAudioThread.tid = 0;
        return APP_ERR_INIT_FAILED;
    }

    APP_LOG("Audio thread started");
    return APP_SUCCESS;
}



/*==============================================================================
 * AO push playback external interfaces
 *============================================================================*/

/**
 * @brief   Start the Audio AO push/playback thread.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success (also returned when AO is not initialized or the thread is already running);
 *          APP_ERR_* on failure (thread creation failed).
 *
 * @note    Only reuses the AO handle established by media_flow; on creation failure the running flag is rolled back,
 *          so the upper layer does not assume the thread started.
 */
APP_S32 media_audio_pushStreamStart(MEDIA_CONTEXT_S *pstMediaCtx)
{
    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);

    if (!pstMediaCtx->hAudioAo) {
        APP_LOG_WAR("Audio AO not initialized, skip AO push stream thread");
        return APP_SUCCESS;
    }

    if (pstMediaCtx->stAudioPushThread.bRunning) {
        APP_LOG("AO push stream already running, skip");
        return APP_SUCCESS;
    }

    pstMediaCtx->stAudioPushThread.bRunning = APP_TRUE;
    if (pthread_create(&pstMediaCtx->stAudioPushThread.tid, NULL,
                       (APP_VOID *(*)(APP_VOID *))media_audio_pushStreamThread, pstMediaCtx) != 0) {
        APP_LOG_ERR("failed to create AO push stream thread");
        pstMediaCtx->stAudioPushThread.bRunning = APP_FALSE;
        pstMediaCtx->stAudioPushThread.tid = 0;
        return APP_ERR_INIT_FAILED;
    }

    APP_LOG("AO push stream thread started");
    return APP_SUCCESS;
}

/**
 * @brief   AO prompt tone playback thread, reusing the AO handle established by media_flow.
 *
 * @param[in] pArg  Thread argument (MEDIA_CONTEXT_S pointer).
 *
 * @return  Always returns NULL; returns after the prompt tone finishes and the exit signal is received.
 *
 * @note    The flow is wav_play_open -> push loop -> wait_ao_idle -> wav_play_close;
 *          ao_setup/ao_teardown are not called and the AO lifecycle is managed by media_flow.
 */
APP_VOID *media_audio_pushStreamThread(APP_VOID *pArg)
{
    MEDIA_CONTEXT_S *pstMediaCtx = (MEDIA_CONTEXT_S *)pArg;
    APP_S32           ret = APP_SUCCESS;

    if (!pstMediaCtx) {
        APP_LOG_ERR("AO push stream thread: null context");
        return NULL;
    }

    pthread_setname_np(pthread_self(), "Audio_psh_str");
    APP_LOG("AO push stream thread started");

    /* Play the startup prompt tone once: uses the same G711A resource as FRTDemo,
     * output through the ADEC -> AO pipeline */
    {
        /* The install path depends on the deployment location; fall back to the copy next to the executable. */
        static const APP_CHAR *apPromptPaths[] = {
            AO_PROMPT_G711A_PATH,
            "./res/welcome.g711a",
        };
        FILE *fp = NULL;
        APP_U8 buf[960];
        APP_U32 seq = 0;

        for (APP_U32 i = 0; i < sizeof(apPromptPaths) / sizeof(apPromptPaths[0]); i++) {
            fp = fopen(apPromptPaths[i], "rb");
            if (fp) {
                break;
            }
        }

        if (!fp) {
            APP_LOG_ERR("open AO prompt failed: %s", AO_PROMPT_G711A_PATH);
            pstMediaCtx->stAudioPushThread.bRunning = APP_FALSE;
            return NULL;
        }

        while (pstMediaCtx->stAudioPushThread.bRunning) {
            SDK_HAL_AUDIO_STREAM_S stStream = {0};
            size_t nRead = fread(buf, 1, sizeof(buf), fp);
            if (nRead == 0) {
                ret = APP_SUCCESS;
                break;
            }

            stStream.pStream = buf;
            stStream.u32Len = (APP_U32)nRead;
            stStream.u32Seq = ++seq;
            stStream.bEof = APP_FALSE;

            ret = sdk_hal_audio_pushstream(pstMediaCtx->hAudioAo, &stStream, -1);
            if (ret != APP_SUCCESS) {
                APP_LOG_ERR("AO prompt push failed, ret=0x%x", ret);
                break;
            }

            /* Rate limit: a 960-byte G711A frame is about 120ms of audio, so wait for AO to consume it before sending the next frame,
             * otherwise the ADEC buffers fill up */
            usleep(120 * 1000);
        }

        fclose(fp);
    }

    if (ret == APP_SUCCESS) {
        (void)sdk_hal_audio_wait_ao_idle(pstMediaCtx->hAudioAo, 10000);
        APP_LOG("AO push stream done, waiting for exit or replay signal...");
        while (pstMediaCtx->stAudioPushThread.bRunning) {
            sleep(1);
        }
    } else {
        APP_LOG_ERR("AO prompt playback failed, ret=0x%x", ret);
    }

    pstMediaCtx->stAudioPushThread.bRunning = APP_FALSE;
    APP_LOG("AO push stream thread exit, ret=0x%x", ret);
    return NULL;
}

/**
 * @brief   Stop the Audio AO push/playback thread.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success (returns directly when the thread is not running); APP_ERR_* on failure.
 *
 * @note    Sets the exit flag and joins; the thread notices it at the 1s polling point and exits.
 */
APP_S32 media_audio_pushStreamStop(MEDIA_CONTEXT_S *pstMediaCtx)
{
    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);

    APP_LOG("AO Push Stream stop");

    if (!pstMediaCtx->stAudioPushThread.bRunning) {
        return APP_SUCCESS;
    }

    pstMediaCtx->stAudioPushThread.bRunning = APP_FALSE;
    if (pstMediaCtx->stAudioPushThread.tid != 0) {
        pthread_join(pstMediaCtx->stAudioPushThread.tid, NULL);
        pstMediaCtx->stAudioPushThread.tid = 0;
    }

    APP_LOG("AO push stream thread stopped");
    return APP_SUCCESS;
}

/*==============================================================================
 * Grid composition thread (media_front_ppl)
 *
 * Fetch one frame from each tile tap (IVPS grp(3c+2)/chn1 of each camera), scale it into the matching grid cell
 * of the shared canvas with sdk_hal_multigridedisp_compose, then send the canvas to VENC chn4 for encoding in UNLINK mode.
 * This is multiple pictures tiled into one buffer, not AVS stitching.
 *============================================================================*/

/**
 * @brief   Grid composition thread: fetch each tap frame -> scale and stitch -> send to VENC for encoding.
 *
 * @param[in] pArg  MEDIA_GRIDDISP_THREAD_S pointer.
 *
 * @return  Always returns NULL; after bRunning is cleared it exits when the current composition round ends.
 *
 * @note    Composition waits until every tap frame is available; if one is missing the whole round is abandoned and the fetched frames are returned,
 *          avoiding a torn canvas mixing old and new data; tap frames are also returned when composition fails.
 */
/* Defined below with the other OSD helpers. */
static APP_VOID media_griddisp_pts_update(MEDIA_GRIDDISP_THREAD_S *pstThread,
                                           APP_U32 u32TileIdx, APP_U64 u64PtsUs);

APP_VOID *media_griddisp_thread(APP_VOID *pArg)
{
    MEDIA_GRIDDISP_THREAD_S *pstThread   = (MEDIA_GRIDDISP_THREAD_S *)pArg;
    MEDIA_CONTEXT_S       *pstMediaCtx = pstThread->pstMediaCtx;
    SDK_HAL_VIDEO_FRAME_S       astSrc[MEDIA_GRIDDISP_MAX_TILE] = {{0}};
    const SDK_HAL_VIDEO_FRAME_S *apstSrc[MEDIA_GRIDDISP_MAX_TILE] = {0};
    SDK_HAL_VIDEO_FRAME_S       stCanvas = {0};
    SDK_HAL_VIDEO_FRAME_INFO_S  stFrameInfo = {0};
    APP_S32                 s32Ret = 0;
    APP_U32                 i;

    pthread_setname_np(pthread_self(), "griddisp_comp");

    /* Drain the frames queued on each tap during startup: channels start streaming at different times and the queue depths differ,
     * and without draining every later round would fetch data 1~2 frames apart, so the PTS check would never pass. */
    if (pstThread->ppIvps && *pstThread->ppIvps) {
        for (i = 0; i < pstThread->u32TapNum && i < MEDIA_GRIDDISP_MAX_TILE; i++) {
            SDK_HAL_VIDEO_FRAME_S stDrop;
            APP_U32 u32Drain = 0;

            while (u32Drain < 8) {
                memset(&stDrop, 0, sizeof(stDrop));
                if (APP_SUCCESS != sdk_hal_ivps_getFrame(*pstThread->ppIvps, pstThread->as32IvpsGrp[i],
                                                        pstThread->as32IvpsChn[i], &stDrop, 0)) {
                    break;
                }
                (void)sdk_hal_ivps_releaseFrame(*pstThread->ppIvps, pstThread->as32IvpsGrp[i],
                                                pstThread->as32IvpsChn[i], &stDrop);
                u32Drain++;
            }
        }
    }

    /* Cadence counters were removed together with the periodic log line: the FPS window
     * reported through cmd status covers the same ground without flooding the console. */

    while (pstThread->bRunning) {
        APP_U32 u32Got = 0;
        APP_U32 u32SrcNum = 0;
        APP_U32 u32VizNum = 0;
        APP_U64 u64CanvasPts = 0;
        APP_BOOL bVizLocked = APP_FALSE;
        APP_BOOL bLagBorrowed = APP_FALSE;   /* astSrc[] points into the lag ring when set */
        const SDK_HAL_VIDEO_FRAME_S *pVizLeft = NULL;
        const SDK_HAL_VIDEO_FRAME_S *pVizDepth = NULL;

        /* The IVPS handle may be NULL during initialization or a switch: back off 100ms and retry,
         * avoiding pointless polling that saturates the CPU */
        if (!pstThread->hGridDisp || !pstMediaCtx->pstMediaCfg ||
            !pstThread->ppIvps || !*pstThread->ppIvps) {
            usleep(100 * 1000);
            continue;
        }
        if (!pstMediaCtx->pstMediaCfg->pstGridDispCfg) {
            usleep(100 * 1000);
            continue;
        }

        /* 0. Frame-rate evaluation window boundary: snapshot the completed window and restart
         *    the counters, so cmd status always reports a full MEDIA_GRIDDISP_FPS_WINDOW_US
         *    window instead of a life-time average that hides short stalls. */
        {
            APP_U64 u64FpsNowUs = 0;
            APP_U32 u32FpsIdx;

            if (APP_SUCCESS == sdk_hal_base_getCurPts(&u64FpsNowUs)) {
                if (0 == pstThread->u64FpsWinStartUs) {
                    pstThread->u64FpsWinStartUs = u64FpsNowUs;
                } else if (u64FpsNowUs >= pstThread->u64FpsWinStartUs &&
                           (u64FpsNowUs - pstThread->u64FpsWinStartUs) >=
                               MEDIA_GRIDDISP_FPS_WINDOW_US) {
                    const APP_U64 u64SpanUs = u64FpsNowUs - pstThread->u64FpsWinStartUs;

                    for (u32FpsIdx = 0; u32FpsIdx < MEDIA_GRIDDISP_MAX_TILE; u32FpsIdx++) {
                        pstThread->astFpsLast[u32FpsIdx] = pstThread->astFpsWin[u32FpsIdx];
                        pstThread->astFpsLast[u32FpsIdx].u64SpanUs = u64SpanUs;
                        memset(&pstThread->astFpsWin[u32FpsIdx], 0,
                               sizeof(pstThread->astFpsWin[u32FpsIdx]));
                    }
                    pstThread->stComposeFpsLast = pstThread->stComposeFpsWin;
                    pstThread->stComposeFpsLast.u64SpanUs = u64SpanUs;
                    memset(&pstThread->stComposeFpsWin, 0, sizeof(pstThread->stComposeFpsWin));
                    pstThread->u64FpsWinStartUs = u64FpsNowUs;
                }
            }
        }

        /* 1. Fetch all video tap frames (the tap array is collected in ascending cam order, stereo cameras are skipped). */
        for (i = 0; i < pstThread->u32TapNum && i < MEDIA_GRIDDISP_MAX_TILE; i++) {
            memset(&astSrc[i], 0, sizeof(astSrc[i]));
            /* 50ms, not 200ms: one late tap abandons the whole round, so a
             * long timeout turns it into a visible freeze.  50ms covers the
             * 33ms frame period with margin and fails over sooner. */
            s32Ret = sdk_hal_ivps_getFrame(*pstThread->ppIvps, pstThread->as32IvpsGrp[i],
                                           pstThread->as32IvpsChn[i], &astSrc[i], 50);
            if (APP_SUCCESS != s32Ret) {
                break;
            }
            u32Got++;
        }

        if (u32Got < pstThread->u32TapNum) {
            /* Not all taps were fetched: return every fetched frame, abandon the round and retry */
            for (i = 0; i < u32Got; i++) {
                (void)sdk_hal_ivps_releaseFrame(*pstThread->ppIvps, pstThread->as32IvpsGrp[i],
                                                pstThread->as32IvpsChn[i], &astSrc[i]);
            }
            pstThread->u64TimeOutCount++;
            continue;
        }

        /* 1a. Tap delay line with PTS nearest-match ([StereoDepth] pts_sync_enable).
         *
         * Each tap keeps a window of recent frames. Every round the composer stitches,
         * per tap, the frame whose VIN PTS is closest to the stereo tile's own VIN PTS,
         * so the mosaic shows one capture instant no matter where the stereo pipeline
         * sits after start-up. A fixed ring depth cannot do that: the measured residual
         * alternates between 2 and 3 frames across launches.
         *
         * Ownership: the ring owns every frame in it. The picked frame is only borrowed
         * (the same tile may be stitched twice when depth runs slower). One frame enters
         * and the oldest is released each round, so fetch/release stays balanced.
         */
        bLagBorrowed = APP_FALSE;
        if (pstThread->u32LagCap) {
            const APP_U64 u64VizPts = pstMediaCtx->stStereoThread.u64VizPtsUs;
            APP_BOOL bLagStarved = APP_FALSE;

            /* Push this round's frames; from here the ring owns them. */
            for (i = 0; i < u32Got && i < MEDIA_GRIDDISP_MAX_TILE; i++) {
                const APP_U32 u32Cap = pstThread->u32LagCap;
                APP_U32 u32Cnt = pstThread->au32LagCount[i];

                if (u32Cnt >= u32Cap) {
                    /* Frames arrive in VIN order, so slot 0 is the oldest. */
                    (void)sdk_hal_ivps_releaseFrame(*pstThread->ppIvps,
                                                    pstThread->as32IvpsGrp[i],
                                                    pstThread->as32IvpsChn[i],
                                                    &pstThread->astLag[i][0]);
                    memmove(&pstThread->astLag[i][0], &pstThread->astLag[i][1],
                            (u32Cap - 1u) * sizeof(SDK_HAL_VIDEO_FRAME_S));
                    u32Cnt--;
                }
                pstThread->astLag[i][u32Cnt] = astSrc[i];
                pstThread->au32LagCount[i] = u32Cnt + 1u;
            }

            /* Nothing to align to until the eye pair has been published once. */
            if (0 == u64VizPts) {
                pstThread->u64LagSkip++;
                usleep(1000);
                continue;
            }

            /* Fill the whole window before the first pick. */
            for (i = 0; i < u32Got && i < MEDIA_GRIDDISP_MAX_TILE; i++) {
                if (pstThread->au32LagCount[i] < pstThread->u32LagCap) {
                    bLagStarved = APP_TRUE;
                    break;
                }
            }
            if (bLagStarved) {
                pstThread->u64LagSkip++;
                usleep(1000);
                continue;
            }

            for (i = 0; i < u32Got && i < MEDIA_GRIDDISP_MAX_TILE; i++) {
                const APP_U32 u32Cnt = pstThread->au32LagCount[i];
                APP_U32 u32Sel = u32Cnt - 1u;   /* Newest frame when no PTS is known */
                APP_U64 u64Best = 0;
                APP_U32 k;

                for (k = 0; k < u32Cnt; k++) {
                    const APP_U64 u64Pts = pstThread->astLag[i][k].u64PTS;
                    APP_U64 u64Delta;

                    if (0 == u64Pts) {
                        continue;
                    }
                    u64Delta = (u64Pts > u64VizPts) ? (u64Pts - u64VizPts)
                                                    : (u64VizPts - u64Pts);
                    if (0 == u64Best || u64Delta < u64Best) {
                        u64Best = u64Delta;
                        u32Sel  = k;
                    }
                }

                /* Start-up guard: wait for one more round instead of publishing a
                 * first canvas whose nearest frame is a whole period off. */
                if (0 == i && 0 == pstThread->u64LoopCount &&
                    pstThread->u64LagSkip < 30u &&
                    u64Best > (APP_U64)MEDIA_GRIDDISP_TILE_PTS_TOL_US) {
                    bLagStarved = APP_TRUE;
                    break;
                }

                /* Borrowed, not taken: see the ownership note above. */
                astSrc[i] = pstThread->astLag[i][u32Sel];

                pstThread->u64LagResidualUs = u64Best;
                if (u64Best > pstThread->u64LagResidualMaxUs) {
                    pstThread->u64LagResidualMaxUs = u64Best;
                }
            }

            if (bLagStarved) {
                pstThread->u64LagSkip++;
                usleep(1000);
                continue;
            }
            bLagBorrowed = APP_TRUE;
        }

        /* 0b. Per-tap input frame-rate accounting: VIN PTS delta between consecutive frames.
         *     Runs before the PTS check below so frames of a dropped round still count: they did
         *     arrive at this rate, the round is dropped for a different reason (side-by-side skew). */
        for (i = 0; i < u32Got && i < MEDIA_GRIDDISP_MAX_TILE; i++) {
            const APP_U64 u64CurPts = astSrc[i].u64PTS;
            const APP_U64 u64PrevPts = pstThread->au64FpsPrevUs[i];
            MEDIA_FPS_WINDOW_S *pWin = &pstThread->astFpsWin[i];

            if (0 == u64CurPts) {
                continue;
            }
            if (0 != u64PrevPts && u64CurPts > u64PrevPts) {
                APP_U64 u64DtUs = u64CurPts - u64PrevPts;

                if (u64DtUs > 0xFFFFFFFFULL) {
                    u64DtUs = 0xFFFFFFFFULL;
                }
                pWin->u32Frames++;
                if (0 == pWin->u32DtMinUs || (APP_U32)u64DtUs < pWin->u32DtMinUs) {
                    pWin->u32DtMinUs = (APP_U32)u64DtUs;
                }
                if ((APP_U32)u64DtUs > pWin->u32DtMaxUs) {
                    pWin->u32DtMaxUs = (APP_U32)u64DtUs;
                }
            }
            pstThread->au64FpsPrevUs[i] = u64CurPts;
        }

        /* 1a. Multi-source PTS consistency check: only video tap frames are compared (depth visualization frames do not participate).
         * Enabled only when multi-camera sync is on (sync_mode != 0): in an unsynchronized profile the sensors have a
         * fixed ms-level phase difference, and applying the 100us threshold would keep the grid incomplete and produce no image.
         * Tap frame PTS values are inherited from VIN SOF; when synchronized, all sources should fall on the same frame-period grid.
         * An excessive spread means this frame group was not captured at the same moment; drop the round and refetch to avoid a torn image.
         * The canvas PTS is the maximum of this input group (capture time), not the composition time. */
        if (pstThread->u32TapNum >= 2 &&
            COM_CFG_SYNC_MODE_NONE != pstMediaCtx->pstComCfgIni->s32SyncMode) {
            APP_U64 u64PtsMin = 0;
            APP_U64 u64PtsMax = 0;
            APP_U64 u64Spread = 0;
            APP_U32 u32PtsNum = 0;

            for (i = 0; i < u32Got; i++) {
                if (0 == astSrc[i].u64PTS) {
                    continue;
                }
                if (0 == u32PtsNum || astSrc[i].u64PTS < u64PtsMin) {
                    u64PtsMin = astSrc[i].u64PTS;
                }
                if (0 == u32PtsNum || astSrc[i].u64PTS > u64PtsMax) {
                    u64PtsMax = astSrc[i].u64PTS;
                }
                u32PtsNum++;
            }

            /* Frame-to-frame jump guard, per tap: the intra-round spread check
             * below stays small when every sensor jumps by the same amount.
             * Warn only - dropping the round would freeze the grid. */
            if (MEDIA_GRIDDISP_PTS_JUMP_US > 0) {
                for (i = 0; i < u32Got && i < MEDIA_GRIDDISP_MAX_TILE; i++) {
                    APP_U64 u64Cur = astSrc[i].u64PTS;
                    APP_U64 u64Prev = pstThread->au64PtsPrevUs[i];

                    if (0 == u64Cur) {
                        continue;
                    }
                    if (0 != u64Prev) {
                        APP_U64 u64Step = (u64Cur > u64Prev) ? (u64Cur - u64Prev)
                                                             : (u64Prev - u64Cur);

                        if (u64Step > pstThread->u64PtsJumpMaxUs) {
                            pstThread->u64PtsJumpMaxUs = u64Step;
                        }
                        if (u64Step > (APP_U64)MEDIA_GRIDDISP_PTS_JUMP_US) {
                            /* Counters only: reported through "cmd status" (Jump). No per-event log,
                             * a persistent stall would otherwise print on every composed frame. */
                            pstThread->u64PtsJumpCount++;
                        }
                    }
                    pstThread->au64PtsPrevUs[i] = u64Cur;
                }
            }

            if (u32PtsNum >= 2) {
                u64Spread = u64PtsMax - u64PtsMin;
                pstThread->u64PtsCheckCount++;
                if (u64Spread > MEDIA_GRIDDISP_PTS_TOL_US) {
                    pstThread->u64PtsDropCount++;
                    /* Printed on every dropped round on purpose: it is the user-facing signal that
                     * multi-camera sync is broken. The back-off below caps this at about one line
                     * per frame period (30 lines/s at 30fps). */
                    APP_LOG_WAR("griddisp: PTS out of sync spread=%lluus > %lluus, drop round (%llu)",
                                (APP_U64)u64Spread, (APP_U64)MEDIA_GRIDDISP_PTS_TOL_US,
                                (APP_U64)pstThread->u64PtsDropCount);
                    if (!bLagBorrowed) {
                        for (i = 0; i < u32Got; i++) {
                            (void)sdk_hal_ivps_releaseFrame(*pstThread->ppIvps, pstThread->as32IvpsGrp[i],
                                                            pstThread->as32IvpsChn[i], &astSrc[i]);
                        }
                    }
                    /* Back off by one frame period: rapid refetching makes the 8 sequential getFrame calls cross frame boundaries
                     * and never collect the same frame. Start the next round only after all taps have produced the next frame. */
                    {
                        APP_U32 u32Fps = pstMediaCtx->pstComCfgIni->u32SyncFps ?
                                        pstMediaCtx->pstComCfgIni->u32SyncFps : 30U;

                        usleep(1000000U / u32Fps);
                    }
                    continue;
                }

                pstThread->u64PtsLastSpreadUs = u64Spread;
                if (u64Spread > pstThread->u64PtsMaxSpreadUs) {
                    pstThread->u64PtsMaxSpreadUs = u64Spread;
                }
                u64CanvasPts = u64PtsMax;
            }
        }

        /* 1b. Stereo color images for the 8-color mosaic (rectified in APP_STEREO mode). */
        if (pstMediaCtx->pstMediaCfg->pstStereo->bDisplay &&
            media_stereo_viz_lock(pstMediaCtx, &pVizLeft, &pVizDepth)) {
            /* How far the eye pair trails the freshest tap: the tiles come
             * from the inference worker's own cycle. */
            if (0 != u64CanvasPts && 0 != pVizLeft->u64PTS &&
                u64CanvasPts > pVizLeft->u64PTS) {
                APP_U64 u64LagUs = u64CanvasPts - pVizLeft->u64PTS;

                pstMediaCtx->stStereoThread.u64VizLagUs = u64LagUs;
                if (u64LagUs > pstMediaCtx->stStereoThread.u64VizLagMaxUs) {
                    pstMediaCtx->stStereoThread.u64VizLagMaxUs = u64LagUs;
                }
            }
            /* Alignment verdict: if the tile's capture time sits outside the
             * match window, leave it out of this canvas instead of showing a
             * stale tile as if it were current. */
            {
                APP_BOOL bTileAligned = APP_TRUE;

                if (0 != u64CanvasPts && 0 != pVizLeft->u64PTS) {
                    const APP_S64 s64Delta = (APP_S64)pVizLeft->u64PTS - (APP_S64)u64CanvasPts;
                    const APP_S64 s64Abs = (s64Delta < 0) ? -s64Delta : s64Delta;

                    pstMediaCtx->s64TileCanvasDeltaUs = s64Delta;
                    if (s64Abs > (APP_S64)MEDIA_GRIDDISP_TILE_PTS_TOL_US) {
                        pstMediaCtx->stStereoThread.u64TileSkip++;
                        bTileAligned = APP_FALSE;
                    }
                }

                if (bTileAligned) {
                    /* Publish the eye-pair capture time for this canvas.
                     *
                     * This is the tile's own VIN PTS, i.e. when the eye pair in THIS
                     * mosaic was captured. Do NOT substitute the newest depth PTS: the
                     * two run at different rates (composer 30fps, inference 28.4fps), so
                     * any attempt to copy one into the other just flips the reported gap
                     * between +33ms, 0 and -33ms. The host pairs the two streams by
                     * value instead, which is the only stable way. */
                    pstMediaCtx->u64StereoTilePtsUs = pVizLeft->u64PTS;
                    bVizLocked = APP_TRUE;
                } else {
                    (void)media_stereo_viz_unlock(pstMediaCtx);
                    pVizLeft = NULL;
                    pVizDepth = NULL;
                }
            }
        }

        /* 1c. Assemble the tile sources in cam order:
         *        video camera -> next tap frame;
         *        stereo left eye -> left thumbnail; stereo right eye -> depth pseudo-color map.
         *     Grid cell i always corresponds to sensor i, so the cell count equals the sensor count. */
        u32SrcNum = 0;
        {
            const APP_U32 u32CamCnt = pstMediaCtx->pstComCfgIni->u8CamCnt;
            const MEDIA_CFG_STEREO_S *pStereo = pstMediaCtx->pstMediaCfg->pstStereo;
            APP_U32 u32Cam;
            APP_U32 u32TapIdx = 0;

            for (u32Cam = 0; u32Cam < u32CamCnt && u32SrcNum < MEDIA_GRIDDISP_MAX_TILE; u32Cam++) {
                if ((APP_S32)u32Cam == pStereo->s32LeftSensor) {
                    if (bVizLocked) {
                        apstSrc[u32SrcNum++] = pVizLeft;
                    }
                } else if ((APP_S32)u32Cam == pStereo->s32RightSensor) {
                    if (bVizLocked) {
                        apstSrc[u32SrcNum++] = pVizDepth;
                    }
                } else if (u32TapIdx < u32Got) {
                    apstSrc[u32SrcNum++] = &astSrc[u32TapIdx++];
                }
            }
        }

        /* 2. Scale each source frame into the matching grid cell of the shared canvas */
        s32Ret = sdk_hal_multigridedisp_compose(pstThread->hGridDisp, apstSrc, u32SrcNum, &stCanvas);
        if (APP_SUCCESS != s32Ret) {
            pstThread->u64FailCount++;
        } else {
            /* 2b. Refresh the PTS labels, then draw both groups in one call. Only the PTS
             * content changes; tile numbers were rendered at init. Stereo tiles have no
             * tap and keep their label blank. */
            if (pstThread->bOsdReady && pstMediaCtx->pstMediaCfg->pstGridDispCfg &&
                u32SrcNum == pstMediaCtx->pstMediaCfg->pstGridDispCfg->u32TileCount) {
                const APP_U32 u32TileCount = pstMediaCtx->pstMediaCfg->pstGridDispCfg->u32TileCount;
                APP_U32 u32Tile;

                for (u32Tile = 0; u32Tile < u32TileCount; u32Tile++) {
                    /* Same mapping the tile was filled from: apstSrc[] skips the stereo eyes. */
                    APP_U64 u64TilePts = (u32Tile < u32SrcNum && apstSrc[u32Tile])
                                         ? apstSrc[u32Tile]->u64PTS : 0;

                    media_griddisp_pts_update(pstThread, u32Tile, u64TilePts);
                }
            }

            /* 2c. Dump one NV12 frame after the first composition to confirm the grid content offline (for depth visualization debugging). */
            {
                static APP_BOOL s_bCanvasDumped = APP_FALSE;

                if (!s_bCanvasDumped && stCanvas.u64VirAddr[0] && stCanvas.u32FrameSize) {
                    FILE *pFile;

                    sdk_hal_base_invalidateCache(stCanvas.u64PhyAddr[0],
                                                 (APP_VOID *)(uintptr_t)stCanvas.u64VirAddr[0],
                                                 stCanvas.u32FrameSize);
                    pFile = fopen("/tmp/ivps_canvas_first.nv12", "wb");
                    if (pFile) {
                        (void)fwrite((APP_VOID *)(uintptr_t)stCanvas.u64VirAddr[0], 1,
                                     stCanvas.u32FrameSize, pFile);
                        fclose(pFile);
                        s_bCanvasDumped = APP_TRUE;
                    }
                }
            }

            if (pstThread->bOsdReady && pstMediaCtx->pstMediaCfg->pstGridDispCfg &&
                u32SrcNum == pstMediaCtx->pstMediaCfg->pstGridDispCfg->u32TileCount) {
                (void)sdk_hal_multigridedisp_osd_draw(pstThread->hGridDisp, &stCanvas);
            }

            /* 3. Encode the composed canvas (VENC chn4 works in UNLINK mode).
             * The canvas is ordinary memory and downstream does not fill PTS. Prefer the capture time of the input tap frames
             * (the maximum PTS of the group, already validated by the sync check above); only when no valid input PTS exists
             * does it fall back to the current system PTS. */
            if (0 != u64CanvasPts) {
                stCanvas.u64PTS = u64CanvasPts;
            } else if (APP_SUCCESS != sdk_hal_base_getCurPts(&stCanvas.u64PTS)) {
                stCanvas.u64PTS = 0;
            }

            if (0 == stCanvas.u64PTS) {
                pstThread->u64FailCount++;
            } else {
                memset(&stFrameInfo, 0, sizeof(stFrameInfo));
                stFrameInfo.stVFrame = stCanvas;
                /* Publish the scene time before handing the frame to the encoder:
                 * the encoder replaces u64PTS with its own output stamp, and the
                 * GetStream thread needs the VIN-derived value for AXTS. */
                pstMediaCtx->u64GridScenePtsUs = stCanvas.u64PTS;
                s32Ret = sdk_hal_venc_sendFrame(pstMediaCtx->hVenc, pstThread->s32VencChn, &stFrameInfo, 100);
                if (APP_SUCCESS != s32Ret) {
                    pstThread->u64FailCount++;
                    if (pstThread->u64FailCount <= 5) {
                        APP_LOG_ERR("griddisp: VENC sendFrame failed, ret=0x%x", s32Ret);
                    }
                } else {
                    pstThread->u64LoopCount++;
                    /* Composed-output frame-rate accounting: canvas PTS delta, same window as the taps */
                    {
                        const APP_U64 u64PrevPts = pstThread->u64ComposeFpsPrevUs;
                        MEDIA_FPS_WINDOW_S *pWin = &pstThread->stComposeFpsWin;

                        if (0 != u64PrevPts && stCanvas.u64PTS > u64PrevPts) {
                            APP_U64 u64DtUs = stCanvas.u64PTS - u64PrevPts;

                            if (u64DtUs > 0xFFFFFFFFULL) {
                                u64DtUs = 0xFFFFFFFFULL;
                            }
                            pWin->u32Frames++;
                            if (0 == pWin->u32DtMinUs || (APP_U32)u64DtUs < pWin->u32DtMinUs) {
                                pWin->u32DtMinUs = (APP_U32)u64DtUs;
                            }
                            if ((APP_U32)u64DtUs > pWin->u32DtMaxUs) {
                                pWin->u32DtMaxUs = (APP_U32)u64DtUs;
                            }
                        }
                        pstThread->u64ComposeFpsPrevUs = stCanvas.u64PTS;
                    }
                    if (pstThread->u64LoopCount <= 5) {
                        APP_LOG("griddisp: composed frame[%llu] %ux%u -> VENC%u pts=%lluus",
                                (APP_U64)pstThread->u64LoopCount,
                                stCanvas.u32Width, stCanvas.u32Height,
                                (APP_U32)pstThread->s32VencChn, (APP_U64)stCanvas.u64PTS);
                    }
                }
            }
        }

        /* 3b. Release the visualization frame lock before returning the tap frames. */
        (void)u32VizNum;
        if (bVizLocked) {
            media_stereo_viz_unlock(pstMediaCtx);
        }

        /* 4. Return source frames: only IVPS tap frames; visualization frames belong to the stereo module and must not be released here.
         * With the lag ring enabled astSrc[] only borrows ring frames, so the ring owns the release. */
        if (!bLagBorrowed) {
            for (i = 0; i < pstThread->u32TapNum && i < u32Got; i++) {
                (void)sdk_hal_ivps_releaseFrame(*pstThread->ppIvps, pstThread->as32IvpsGrp[i],
                                                pstThread->as32IvpsChn[i], &astSrc[i]);
            }
        }

        /* 5. With taps, AX_IVPS_GetChnFrame() blocks and sets the pace; in pure stereo (no tap) the canvas is only filled
         *    by depth visualization frames, so throttle by the depth frame rate to avoid recomposing/encoding the same frame. */
        if (0 == pstThread->u32TapNum) {
            APP_U32 u32Fps = pstMediaCtx->pstMediaCfg->pstStereo->u32Fps;

            usleep((useconds_t)(1000000u / (u32Fps ? u32Fps : 10u)));
        }
    }


    /* Release frames still held by the lag ring; the IVPS handle is valid until stop() joins us. */
    if (pstThread->u32LagCap && pstThread->ppIvps && *pstThread->ppIvps) {
        APP_U32 u32Tap;

        for (u32Tap = 0; u32Tap < pstThread->u32TapNum && u32Tap < MEDIA_GRIDDISP_MAX_TILE; u32Tap++) {
            APP_U32 u32Slot;

            for (u32Slot = 0; u32Slot < pstThread->au32LagCount[u32Tap]; u32Slot++) {
                (void)sdk_hal_ivps_releaseFrame(*pstThread->ppIvps, pstThread->as32IvpsGrp[u32Tap],
                                                pstThread->as32IvpsChn[u32Tap],
                                                &pstThread->astLag[u32Tap][u32Slot]);
            }
            pstThread->au32LagCount[u32Tap] = 0;
        }
    }

    APP_LOG("griddisp: composer exiting, total=%llu fail=%llu",
            (APP_U64)pstThread->u64LoopCount,
            (APP_U64)pstThread->u64FailCount);
    return NULL;
}

/**
 * @brief Release the OSD groups registered for the grid composer.
 */
static APP_VOID media_griddisp_osd_deinit(MEDIA_GRIDDISP_THREAD_S *pstThread)
{
    if (!pstThread || !pstThread->hGridDisp) {
        return;
    }
    if (pstThread->bOsdReady) {
        (void)sdk_hal_multigridedisp_osd_del(pstThread->hGridDisp, pstThread->u32PtsOsdId);
        (void)sdk_hal_multigridedisp_osd_del(pstThread->hGridDisp, pstThread->u32TileOsdId);
    }
    pstThread->bOsdReady = APP_FALSE;
}


/**
 * @brief Register the static tile-number and dynamic seq/pts OSD groups.
 *
 * Canvas allocation, bitmap expansion and cache maintenance all live in the HAL
 * (sdk_hal_multigridedisp); this layer only supplies geometry and text.
 */
static APP_S32 media_griddisp_osd_init(MEDIA_GRIDDISP_THREAD_S *pstThread)
{
    MEDIA_CONTEXT_S *pstMediaCtx = NULL;
    const SDK_HAL_MULTIGRIDEDISP_CFG_S *pCfg = NULL;
    SDK_HAL_MULTIGRIDEDISP_OSD_CFG_S stTileCfg;
    SDK_HAL_MULTIGRIDEDISP_OSD_CFG_S stPtsCfg;
    APP_U32 u32TileNum;
    APP_U32 i;
    APP_S32 s32Ret;

    if (!pstThread || !pstThread->pstMediaCtx || !pstThread->hGridDisp) {
        return APP_ERR_POINTER_INVALID;
    }
    pstMediaCtx = (MEDIA_CONTEXT_S *)pstThread->pstMediaCtx;
    pCfg = pstMediaCtx->pstMediaCfg->pstGridDispCfg;
    if (!pCfg) {
        return APP_SUCCESS;
    }

    u32TileNum = pCfg->u32TileCount;
    if (u32TileNum > MEDIA_GRIDDISP_MAX_TILE) {
        u32TileNum = MEDIA_GRIDDISP_MAX_TILE;
    }
    if (0 == u32TileNum) {
        return APP_SUCCESS;
    }

    memset(&stTileCfg, 0, sizeof(stTileCfg));
    stTileCfg.u32Width    = MEDIA_RGN_CAM_ID_CANVAS_W;
    stTileCfg.u32Height   = MEDIA_RGN_CAM_ID_CANVAS_H;
    stTileCfg.u32FontSize = MEDIA_RGN_CAM_ID_FONT_SIZE;
    stTileCfg.s32GlyphX   = MEDIA_RGN_CAM_ID_GLYPH_X;
    stTileCfg.s32GlyphY   = MEDIA_RGN_CAM_ID_GLYPH_Y;
    stTileCfg.u32PosX     = MEDIA_RGN_CAM_ID_POS_X;
    stTileCfg.u32PosY     = MEDIA_RGN_CAM_ID_POS_Y;

    memset(&stPtsCfg, 0, sizeof(stPtsCfg));
    stPtsCfg.u32Width     = MEDIA_RGN_PTS_CANVAS_W;
    stPtsCfg.u32Height    = MEDIA_RGN_PTS_CANVAS_H;
    stPtsCfg.u32FontSize  = MEDIA_RGN_PTS_FONT_SIZE;
    stPtsCfg.s32GlyphX    = MEDIA_RGN_PTS_GLYPH_X;
    stPtsCfg.s32GlyphY    = MEDIA_RGN_PTS_GLYPH_Y;
    stPtsCfg.u32PosX      = MEDIA_RGN_PTS_POS_X;
    stPtsCfg.u32PosY      = pCfg->u32TileHeight - MEDIA_RGN_PTS_CANVAS_H - MEDIA_RGN_PTS_POS_Y;

    s32Ret = sdk_hal_multigridedisp_osd_add(pstThread->hGridDisp, &stTileCfg, &pstThread->u32TileOsdId);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("griddisp: tile OSD init failed, ret=0x%x", s32Ret);
        return s32Ret;
    }

    for (i = 0; i < u32TileNum; i++) {
        APP_CHAR szText[16];

        snprintf(szText, sizeof(szText), "%u", i);
        (void)sdk_hal_multigridedisp_osd_set_text(pstThread->hGridDisp, pstThread->u32TileOsdId,
                                              i, szText);
    }

    s32Ret = sdk_hal_multigridedisp_osd_add(pstThread->hGridDisp, &stPtsCfg, &pstThread->u32PtsOsdId);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("griddisp: PTS OSD init failed, ret=0x%x", s32Ret);
        (void)sdk_hal_multigridedisp_osd_del(pstThread->hGridDisp, pstThread->u32TileOsdId);
        return s32Ret;
    }

    pstThread->bOsdReady = APP_TRUE;
    APP_LOG("griddisp OSD: %u tile labels + %u PTS labels registered",
            u32TileNum, u32TileNum);
    return APP_SUCCESS;
}


/**
 * @brief Update one tile's PTS label text.
 *
 * The label carries the frame PTS only (microseconds), matching the upstream flex_vision
 * output the host tool parses; a missing stamp renders "pts=----". Do not add a sequence
 * number here: it changes the on-screen text the host depends on.
 *
 * @param[in] pstThread  Composer thread context.
 * @param[in] u32TileIdx Tile index (0..tileCount-1).
 * @param[in] u64PtsUs   PTS to print, in microseconds; 0 renders the placeholder.
 */
static APP_VOID media_griddisp_pts_update(MEDIA_GRIDDISP_THREAD_S *pstThread,
                                           APP_U32 u32TileIdx, APP_U64 u64PtsUs)
{
    APP_CHAR szText[64];

    if (!pstThread || !pstThread->bOsdReady || !pstThread->hGridDisp) {
        return;
    }

    if (0 == u64PtsUs) {
        snprintf(szText, sizeof(szText), "pts=----");
    } else {
        snprintf(szText, sizeof(szText), "pts=%llu us", (unsigned long long)u64PtsUs);
    }
    (void)sdk_hal_multigridedisp_osd_set_text(pstThread->hGridDisp, pstThread->u32PtsOsdId,
                                          u32TileIdx, szText);
}

/**
 * @brief   Start the grid composition thread.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (NULL IVPS handle, no usable tap and
 *          depth visualization disabled, or thread creation failed).
 *
 * @note    Taps are collected from enabled IVPS channels tagged MEIDA_IVPS_CHN_FUNC_AVS,
 *          up to MEDIA_GRIDDISP_MAX_TILE of them.
 */
APP_S32 media_griddisp_start(MEDIA_CONTEXT_S *pstMediaCtx)
{
    MEDIA_GRIDDISP_THREAD_S *pstThread;
    APP_U32 u32Idx;
    APP_S32 s32Ret;

    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstMediaCtx->hGridDisp), APP_ERR_INVALID_PARAM);

    pstThread = &pstMediaCtx->stGridDispThread;
    memset(pstThread, 0, sizeof(*pstThread));
    pstThread->pstMediaCtx = pstMediaCtx;
    pstThread->ppIvps      = &pstMediaCtx->hIvps;     /* taps are still IVPS channels */
    pstThread->hGridDisp   = pstMediaCtx->hGridDisp;
    /* The merge channel number follows the main/sub stream channels of the sensors, consistent with the channel layout
     * established by media_cfg_venc_init(). */
    /* The grid canvas follows the standalone main streams; with 8 cameras the main streams are 0..7 and the canvas is chn8. */
    {
        const APP_U32 u32CamCnt = pstMediaCtx->pstComCfgIni->u8CamCnt;

        pstThread->s32VencChn = (APP_S32)u32CamCnt;
    }

    /* Collect tile taps: IVPS channels tagged with the AVS (grid) function and not directly linked to VENC
     * (in front_ppl, grp2/chn1 and grp5/chn1 are tagged MEIDA_IVPS_CHN_FUNC_AVS). */
    for (u32Idx = 0; pstMediaCtx->pstMediaCfg->pIvpsChnCfg &&
                     u32Idx < pstMediaCtx->pstMediaCfg->stOutput.u32IvpsChnCnt; u32Idx++) {
        MEIDA_CFG_IVPS_CHN_CFG_S *pCfg = &pstMediaCtx->pstMediaCfg->pIvpsChnCfg[u32Idx];

        if (!pCfg->stIvpsFilter[0].bChnEnable ||
            pCfg->stIvpsFilter[0].eFunc != MEIDA_IVPS_CHN_FUNC_AVS) {
            continue;
        }
        if (pstThread->u32TapNum >= MEDIA_GRIDDISP_MAX_TILE) {
            break;
        }
        pstThread->as32IvpsGrp[pstThread->u32TapNum] = pCfg->stIvpsFilter[0].s32IvpsGrp;
        pstThread->as32IvpsChn[pstThread->u32TapNum] = pCfg->stIvpsFilter[0].s32IvpsChn;
        pstThread->u32TapNum++;
    }

    /* Pure stereo mode has no AVS tap, but with depth visualization enabled the canvas is still filled by the two visualization frames. */
    if (0 == pstThread->u32TapNum && !pstMediaCtx->pstMediaCfg->pstStereo->bDisplay) {
        APP_LOG_ERR("griddisp: no input taps found");
        return APP_ERR_INVALID_PARAM;
    }

    /* [StereoDepth] pts_sync_enable is the master switch:
     *   1 = each tap is matched by VIN PTS to the stereo tile (nearest match),
     *       so the mosaic always shows one capture instant;
     *   0 = stitch the newest frames (cheapest, always newest data). */
    if (!pstMediaCtx->pstMediaCfg->pstStereo->u32PtsSyncEnable) {
        pstThread->u32LagCap = 0;
    } else if (0 == pstThread->u32TapNum ||
               !pstMediaCtx->pstMediaCfg->pstStereo->bDisplay) {
        APP_LOG_WAR("griddisp: pts_sync_enable ignored (taps=%u display=%d)",
                    pstThread->u32TapNum,
                    (APP_S32)pstMediaCtx->pstMediaCfg->pstStereo->bDisplay);
        pstThread->u32LagCap = 0;
    } else {
        pstThread->u32LagCap = MEDIA_GRIDDISP_LAG_WINDOW;
    }
    memset(pstThread->au32LagCount, 0, sizeof(pstThread->au32LagCount));

    /* Registers both OSD groups (tile numbers and seq/pts labels). */
    s32Ret = media_griddisp_osd_init(pstThread);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("griddisp: OSD init failed, ret=0x%x", s32Ret);
        return s32Ret;
    }

    pstThread->bRunning = APP_TRUE;
    if (0 != pthread_create(&pstThread->tid, NULL, media_griddisp_thread, pstThread)) {
        APP_LOG_ERR("griddisp: thread create failed");
        pstThread->bRunning = APP_FALSE;
        media_griddisp_osd_deinit(pstThread);
        return APP_ERR_INIT_FAILED;
    }

    if (pstThread->u32LagCap) {
        APP_LOG("griddisp: composer started, %u taps, PTS match on (%u-frame window, tol %uus)",
                pstThread->u32TapNum, pstThread->u32LagCap,
                (APP_U32)MEDIA_GRIDDISP_TILE_PTS_TOL_US);
    } else {
        APP_LOG("griddisp: composer started, %u taps, PTS match off", pstThread->u32TapNum);
    }
    return APP_SUCCESS;
}

/**
 * @brief   Stop the grid composition thread.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success (returns directly when the thread is not running); APP_ERR_* on failure.
 *
 * @note    Clears bRunning and joins; the thread returns the tap frames fetched in the current round before exiting,
 *          so the IVPS channels can be torn down safely after it returns.
 */
APP_S32 media_griddisp_stop(MEDIA_CONTEXT_S *pstMediaCtx)
{
    MEDIA_GRIDDISP_THREAD_S *pstThread;

    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);

    pstThread = &pstMediaCtx->stGridDispThread;
    if (pstThread->bRunning) {
        pstThread->bRunning = APP_FALSE;
        pthread_join(pstThread->tid, NULL);
        pstThread->tid = 0;
    }
    media_griddisp_osd_deinit(pstThread);
    return APP_SUCCESS;
}

/*==============================================================================
 * On-demand (manual) JPEG snapshot thread
 *
 * Frame source: the non-linked MEIDA_IVPS_CHN_FUNC_JPEG_MANUAL tap of the camera
 * Encoder     : AX_VENC_JpegEncodeOneFrame(); no VENC channel is created for it
 * Trigger     : the capjpeg command (media_cmd) posts a request and wakes this thread
 * Output      : capjpeg_cam<N>_<seq>_<W>x<H>.jpg in the program working directory
 *
 * The ROI field of the snapshot request stays disabled here; it is a reserved hook for the future smart analysis flow
 * (encoding only the detected target region).
 *============================================================================*/
/**
 * @brief   Perform one on-demand JPEG snapshot: fetch a frame -> encode one frame to file -> return the frame.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 * @param[in] u32CamIdx    Target camera index, which selects the snapshot tap.
 * @param[in] u64Seq       Snapshot sequence number, only used to build the file name.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (no tap, module not ready, frame fetch failed
 *          or encoding failed).
 *
 * @note    Encoding uses AX_VENC_JpegEncodeOneFrame() and needs no VENC channel;
 *          the IVPS frame must be returned regardless of the encoding result.
 */
static APP_S32 media_jpeg_manual_capture(MEDIA_CONTEXT_S *pstMediaCtx, APP_U32 u32CamIdx, APP_U64 u64Seq)
{
    const MEDIA_CFG_JPEG_MANUAL_S *pCfg = NULL;
    SDK_HAL_VIDEO_FRAME_S        stFrame = {0};
    SDK_HAL_VENC_JPEG_ONCE_S stReq  = {0};
    APP_CHAR                 szName[128] = {0};
    APP_U32                  u32Written = 0;
    APP_S32                  s32Ret;

    if (!pstMediaCtx->pstMediaCfg->pstJpegManual ||
        u32CamIdx >= (APP_U32)pstMediaCtx->pstComCfgIni->u8CamCnt) {
        APP_LOG_ERR("capjpeg: cam%u has no snapshot tap", u32CamIdx);
        return APP_ERR_INVALID_PARAM;
    }
    pCfg = &pstMediaCtx->pstMediaCfg->pstJpegManual[u32CamIdx];

    if (!pCfg->bEnable) {
        APP_LOG_ERR("capjpeg: cam%u has no snapshot tap", u32CamIdx);
        return APP_ERR_INVALID_PARAM;
    }
    if (!pstMediaCtx->hIvps || !pstMediaCtx->hVenc) {
        APP_LOG_ERR("capjpeg: IVPS/VENC not ready");
        return APP_ERR_INIT_FAILED;
    }

    /* 1. Fetch one frame from the snapshot tap of the camera, waiting up to 1s */
    s32Ret = sdk_hal_ivps_getFrame(pstMediaCtx->hIvps, pCfg->s32IvpsGrp, pCfg->s32IvpsChn,
                                   &stFrame, 1000);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("capjpeg: cam%u GetChnFrame(grp=%d chn=%d) failed, ret=0x%x",
                    u32CamIdx, pCfg->s32IvpsGrp, pCfg->s32IvpsChn, s32Ret);
        return s32Ret;
    }

    /* 2. Encode directly: AX_VENC_JpegEncodeOneFrame needs no VENC channel */
    stReq.bCropEnable = APP_FALSE;               /* Encode the whole frame; ROI cropping is left to smart analysis scenarios */
    stReq.u32Qfactor  = pCfg->u32Qfactor;
    snprintf(szName, sizeof(szName), "capjpeg_cam%u_%llu_%ux%u.jpg",
             u32CamIdx, (APP_U64)u64Seq, pCfg->u32Width, pCfg->u32Height);

    s32Ret = sdk_hal_venc_jpegEncodeOneFrame(pstMediaCtx->hVenc, &stFrame, &stReq, szName, &u32Written);

    /* 3. Return the IVPS frame regardless of the encoding result, otherwise VB blocks leak */
    (void)sdk_hal_ivps_releaseFrame(pstMediaCtx->hIvps, pCfg->s32IvpsGrp, pCfg->s32IvpsChn, &stFrame);

    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("capjpeg: cam%u encode failed, ret=0x%x", u32CamIdx, s32Ret);
        return s32Ret;
    }

    APP_LOG("capjpeg: cam%u -> %s (%u bytes)", u32CamIdx, szName, u32Written);
    return APP_SUCCESS;
}

/**
 * @brief   On-demand JPEG snapshot thread: blocks on the request queue and executes snapshots one by one.
 *
 * @param[in] pArg  MEDIA_JPEG_MANUAL_THREAD_S pointer.
 *
 * @return  Always returns NULL; exits after the exit signal (bRunning cleared and signaled).
 *
 * @note    tLock protects bRunning and the request ring queue; the lock is released during the snapshot,
 *          so new capjpeg commands keep queueing without being blocked by the 1s frame fetch.
 */
APP_VOID *media_jpeg_manual_thread(APP_VOID *pArg)
{
    MEDIA_JPEG_MANUAL_THREAD_S *pThread = (MEDIA_JPEG_MANUAL_THREAD_S *)pArg;
    MEDIA_CONTEXT_S            *pstMediaCtx = NULL;

    if (!pThread) {
        return NULL;
    }
    pstMediaCtx = (MEDIA_CONTEXT_S *)pThread->pstMediaCtx;

    pthread_setname_np(pthread_self(), "JPEG_manual");

    pthread_mutex_lock(&pThread->tLock);
    while (pThread->bRunning) {
        APP_U32 u32CamIdx;

        while (pThread->bRunning && (pThread->u32ReqHead == pThread->u32ReqTail)) {
            pthread_cond_wait(&pThread->tCond, &pThread->tLock);
        }
        if (!pThread->bRunning) {
            break;
        }

        u32CamIdx = pThread->au8ReqCam[pThread->u32ReqHead % MEDIA_JPEG_MANUAL_REQ_MAX];
        pThread->u32ReqHead++;

        /* Release the lock during the snapshot: GetChnFrame blocks up to 1s and new
         * capjpeg requests must be able to queue, otherwise the command thread is held up */
        pthread_mutex_unlock(&pThread->tLock);

        if (APP_SUCCESS == media_jpeg_manual_capture(pstMediaCtx, u32CamIdx, pThread->u64Done)) {
            pThread->u64Done++;
        } else {
            pThread->u64Fail++;
        }

        pthread_mutex_lock(&pThread->tLock);
    }
    pthread_mutex_unlock(&pThread->tLock);

    APP_LOG("capjpeg: snapshot thread exiting, done=%llu fail=%llu",
            (APP_U64)pThread->u64Done, (APP_U64)pThread->u64Fail);
    return NULL;
}

/**
 * @brief   Start the on-demand JPEG snapshot thread.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success (no thread is created when no camera configures a snapshot tap);
 *          APP_ERR_* on failure (thread creation failed).
 *
 * @note    The mutex and condition variable are initialized at start; if thread creation fails they are destroyed to avoid
 *          a resource leak.
 */
APP_S32 media_jpeg_manual_start(MEDIA_CONTEXT_S *pstMediaCtx)
{
    MEDIA_JPEG_MANUAL_THREAD_S *pThread;
    APP_BOOL bAnyTap = APP_FALSE;
    APP_U32 i;

    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);

    /* No thread is needed when no camera configures a snapshot tap, return success directly */
    for (i = 0; pstMediaCtx->pstMediaCfg->pstJpegManual &&
                i < (APP_U32)pstMediaCtx->pstComCfgIni->u8CamCnt; i++) {
        if (pstMediaCtx->pstMediaCfg->pstJpegManual[i].bEnable) {
            bAnyTap = APP_TRUE;
            break;
        }
    }
    if (!bAnyTap) {
        APP_LOG("capjpeg: no snapshot tap configured, thread not started");
        return APP_SUCCESS;
    }

    pThread = &pstMediaCtx->stJpegManualThread;
    memset(pThread, 0, sizeof(*pThread));
    pThread->pstMediaCtx = pstMediaCtx;
    pthread_mutex_init(&pThread->tLock, NULL);
    pthread_cond_init(&pThread->tCond, NULL);
    pThread->bRunning = APP_TRUE;

    if (0 != pthread_create(&pThread->tid, NULL, media_jpeg_manual_thread, pThread)) {
        APP_LOG_ERR("capjpeg: thread create failed");
        pThread->bRunning = APP_FALSE;
        pthread_cond_destroy(&pThread->tCond);
        pthread_mutex_destroy(&pThread->tLock);
        return APP_ERR_INIT_FAILED;
    }

    APP_LOG("capjpeg: snapshot thread started");
    return APP_SUCCESS;
}

/**
 * @brief   Stop the on-demand JPEG snapshot thread.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success (returns directly when the thread is not running); APP_ERR_* on failure.
 *
 * @note    Take the lock, clear bRunning and signal so the thread blocked in cond_wait wakes up;
 *          the condition variable and mutex are destroyed only after join.
 */
APP_S32 media_jpeg_manual_stop(MEDIA_CONTEXT_S *pstMediaCtx)
{
    MEDIA_JPEG_MANUAL_THREAD_S *pThread;

    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);

    pThread = &pstMediaCtx->stJpegManualThread;
    if (!pThread->bRunning) {
        return APP_SUCCESS;
    }

    pthread_mutex_lock(&pThread->tLock);
    pThread->bRunning = APP_FALSE;
    pthread_cond_signal(&pThread->tCond);
    pthread_mutex_unlock(&pThread->tLock);

    pthread_join(pThread->tid, NULL);
    pThread->tid = 0;
    pthread_cond_destroy(&pThread->tCond);
    pthread_mutex_destroy(&pThread->tLock);
    return APP_SUCCESS;
}

/**
 * @brief   Post one on-demand snapshot request (used by the capjpeg command).
 *
 * @param[in] pstMediaCtx  Media runtime context.
 * @param[in] u32CamIdx    Target camera index.
 *
 * @return  APP_SUCCESS on success; APP_ERR_INVALID_PARAM when the camera is out of range or has no tap;
 *          APP_ERR_INIT_FAILED when the thread is not running or the request queue is full.
 *
 * @note    The ring queue uses head/tail for read and write positions; a full queue rejects immediately without blocking
 *          the command thread.
 */
APP_S32 media_jpeg_manual_trigger(MEDIA_CONTEXT_S *pstMediaCtx, APP_U32 u32CamIdx)
{
    MEDIA_JPEG_MANUAL_THREAD_S *pThread;

    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((u32CamIdx >= (APP_U32)pstMediaCtx->pstComCfgIni->u8CamCnt), APP_ERR_INVALID_PARAM);

    if (!pstMediaCtx->pstMediaCfg->pstJpegManual ||
        !pstMediaCtx->pstMediaCfg->pstJpegManual[u32CamIdx].bEnable) {
        APP_LOG_ERR("capjpeg: cam%u has no snapshot tap", u32CamIdx);
        return APP_ERR_INVALID_PARAM;
    }

    pThread = &pstMediaCtx->stJpegManualThread;
    if (!pThread->bRunning) {
        APP_LOG_ERR("capjpeg: snapshot thread is not running");
        return APP_ERR_INIT_FAILED;
    }

    pthread_mutex_lock(&pThread->tLock);
    if ((pThread->u32ReqTail - pThread->u32ReqHead) >= MEDIA_JPEG_MANUAL_REQ_MAX) {
        pthread_mutex_unlock(&pThread->tLock);
        APP_LOG_ERR("capjpeg: request queue full");
        return APP_ERR_INIT_FAILED;
    }
    pThread->au8ReqCam[pThread->u32ReqTail % MEDIA_JPEG_MANUAL_REQ_MAX] = (APP_U8)u32CamIdx;
    pThread->u32ReqTail++;
    pthread_cond_signal(&pThread->tCond);
    pthread_mutex_unlock(&pThread->tLock);

    return APP_SUCCESS;
}
