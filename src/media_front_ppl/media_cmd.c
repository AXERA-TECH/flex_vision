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
 * @file    media_cmd.c
 * @brief   L2 media control layer -- TCP command control flow implementation.
 *
 * Responsibilities:
 *   - listen on a fixed local port and provide a one-command-per-line service (switch_res/switch_hdr/
 *     switch_rot/dumpjpeg/capjpeg/status/help/quit);
 *   - translate commands into media-layer online operations: resolution switch, HDR mode switch, VIN rotation,
 *     RGN linked scaling and runtime status export.
 *
 * Key design points:
 *   - single-connection serial: after accepting one client, commands are processed line by line synchronously before returning to accept,
 *     so commands are naturally mutually exclusive and no extra lock is needed;
 *   - switch commands follow the order stop threads -> stop/destroy SDK channels -> change attributes -> rebuild channels ->
 *     resume threads -> start channels; reversing the order makes the SDK return busy or access destroyed objects;
 *   - RGN refresh scales by the resolution ratio, tolerates errors per handle and finally returns the first error code;
 *   - status output is assembled in a stack buffer and sent in one shot, avoiding many small writes.
 */
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <pthread.h>

/* PLAT_* capability macros (not the SDK aliases): used as runtime conditions only, never as
 * preprocessor branches, to keep this layer platform-neutral. */
#include "platform.h"

#include "sdk_hal_sensor.h"
#include "sdk_hal_ivps.h"
#include "sdk_hal_venc.h"
#include "sdk_hal_ives.h"
#include "sdk_hal_skel.h"
#include "sdk_hal_base.h"


#include "media_cmd.h"
#include "media_flow.h"
#include "media_thread_base.h"
#include "media_imu.h"
#include "com_cmd.h"
#include "com_bitmap_gen.h"
#include "com_areasize_cal.h"

/* Multi-camera PTS phase consistency tolerance (microseconds): channel PTS remainders on the same sync grid should fall within this range */
#define MEDIA_CMD_PTS_SYNC_TOL_US   50

/**
 * @brief Output the "cam-dev-pipe-chn-ivpsgrp-ivpschn-downstream" bridge relation lines (implementation at the end of the file).
 *
 * @param[in]     pstMediaCtx  Media context.
 * @param[out]    szBuf        Output buffer.
 * @param[in]     nBufSize     Buffer size.
 * @param[in,out] pnOff        Current write offset.
 */
static APP_VOID media_cmd_printStreamChnMap(MEDIA_CONTEXT_S *pstMediaCtx,
                                           APP_CHAR *szBuf, size_t nBufSize, size_t *pnOff);



/**
 * @brief Start the TCP command service thread.
 *
 * @param[in] pMediaCtx  Media context.
 *
 * @return APP_SUCCESS on success (also when already running); APP_ERR_* on failure.
 *
 * @note  listenFd/clientFd are initialized to -1 before start, and stop uses them to decide whether
 *        closing is needed, avoiding closing a valid fd by mistake.
 */
APP_S32 media_cmd_start(MEDIA_CONTEXT_S *pMediaCtx)
{
    SAMPLE_CHECK((!pMediaCtx), APP_ERR_POINTER_INVALID);

    if (pMediaCtx->stCmd.bRunning) {
        return APP_SUCCESS;
    }

    pMediaCtx->stCmd.bRunning = APP_TRUE;
    pMediaCtx->stCmd.listenFd = -1;
    pMediaCtx->stCmd.clientFd = -1;

    if (pthread_create(&pMediaCtx->stCmd.tid, NULL, media_cmd_thread, pMediaCtx) != 0) {
        APP_LOG_ERR("Failed to create CMD thread");
        pMediaCtx->stCmd.bRunning = APP_FALSE;
        return APP_ERR_INIT_FAILED;
    }

    APP_LOG("CMD thread started");
    return APP_SUCCESS;
}

/**
 * @brief Stop the TCP command service thread.
 *
 * @param[in] pMediaCtx  Media context.
 *
 * @return APP_SUCCESS on success (also when not running); APP_ERR_* on failure.
 *
 * @note  Processing flow:
 *        1. Clear the running flag to notify the thread to exit;
 *        2. shutdown/close the listening and client sockets so that blocked accept/recv calls
 *           return immediately (clearing the flag alone cannot wake a blocked call);
 *        3. join the thread and wait for it to really exit.
 */
APP_S32 media_cmd_stop(MEDIA_CONTEXT_S *pMediaCtx)
{
    SAMPLE_CHECK((!pMediaCtx), APP_ERR_POINTER_INVALID);

    if (!pMediaCtx->stCmd.bRunning) {
        return APP_SUCCESS;
    }

    pMediaCtx->stCmd.bRunning = APP_FALSE;

    if (pMediaCtx->stCmd.clientFd >= 0) {
        shutdown(pMediaCtx->stCmd.clientFd, SHUT_RDWR);
        close(pMediaCtx->stCmd.clientFd);
        pMediaCtx->stCmd.clientFd = -1;
    }

    if (pMediaCtx->stCmd.listenFd >= 0) {
        shutdown(pMediaCtx->stCmd.listenFd, SHUT_RDWR);
        close(pMediaCtx->stCmd.listenFd);
        pMediaCtx->stCmd.listenFd = -1;
    }

    if (pMediaCtx->stCmd.tid != 0) {
        pthread_join(pMediaCtx->stCmd.tid, NULL);
        pMediaCtx->stCmd.tid = 0;
    }

    APP_LOG("CMD thread stopped");
    return APP_SUCCESS;
}

/**
 * @brief Get the command help text.
 *
 * @return Pointer to a static help string (read-only; the caller must not modify or free it).
 */
static const APP_CHAR *media_cmd_get_help(void)
{
    return
        "Commands:\n"
        "  switch_res <STREAM Channel> <width> <height>\n"
        "  switch_hdr <SensorID> <Mode>  . SensorID=0~N, Mode=1: sdr, Mode=2: hdr\n"
        "  switch_rot <0|90|180|270>\n"
        "  dumpjpeg                      . capture one JPEG frame to current dir\n"
        "  capjpeg [<sensor_id>]         . on-demand single-frame JPEG snapshot (default sensor 0)\n"
        "  status\n"
        "  help\n"
        "  quit\n";
}

/**
 * @brief Convert the HAL layer rotation enum into a readable string.
 *
 * @param[in] eRotation  HAL layer VIN rotation angle.
 *
 * @return Pointer to a static string ("0"/"90"/"180"/"270"/"UNKNOWN").
 */
static const APP_CHAR *media_cmd_rotation_name(SDK_HAL_VIN_ROTATION_E eRotation)
{
    switch (eRotation) {
        case SDK_HAL_VIN_ROTATION_0:   return "0";
        case SDK_HAL_VIN_ROTATION_90:  return "90";
        case SDK_HAL_VIN_ROTATION_180: return "180";
        case SDK_HAL_VIN_ROTATION_270: return "270";
        default:                       return "UNKNOWN";
    }
}

/**
 * @brief Parse the angle from the command line into the HAL layer rotation enum.
 *
 * @param[in]  nAngle    User input angle, only 0/90/180/270 are supported.
 * @param[out] pRotation Parsed HAL layer rotation enum.
 *
 * @return APP_SUCCESS on success; APP_ERR_POINTER_INVALID when the output pointer is NULL;
 *         APP_ERR_INVALID_PARAM when the angle is not supported.
 */
static APP_S32 media_cmd_parse_rotation_angle(APP_S32 nAngle, SDK_HAL_VIN_ROTATION_E *pRotation)
{
    SAMPLE_CHECK((!pRotation), APP_ERR_POINTER_INVALID);

    switch (nAngle) {
        case 0:
            *pRotation = SDK_HAL_VIN_ROTATION_0;
            break;
        case 90:
            *pRotation = SDK_HAL_VIN_ROTATION_90;
            break;
        case 180:
            *pRotation = SDK_HAL_VIN_ROTATION_180;
            break;
        case 270:
            *pRotation = SDK_HAL_VIN_ROTATION_270;
            break;
        default:
            return APP_ERR_INVALID_PARAM;
    }

    return APP_SUCCESS;
}

/**
 * @brief Convert the media-layer IVPS filter configuration into the input of sdk_hal_ivps_set_chnattr.
 *
 * @param[in]  pIvpsCfg    Media-layer IVPS channel configuration.
 * @param[out] stFilterCfg HAL layer filter configuration array (fixed length
 *             SDK_HAL_IVPS_MAX_FILTER_NUM, unused entries are zero).
 *
 * @note Only field copying is done here, no validation; width/height/frame rate validity relies on
 *       the ini parsing stage checks.
 */
static APP_VOID media_cmd_fill_ivps_filter_cfg(const MEIDA_CFG_IVPS_CHN_CFG_S *pIvpsCfg,
                                              SDK_HAL_IVPS_FILTER_CFG_S stFilterCfg[SDK_HAL_IVPS_MAX_FILTER_NUM])
{
    APP_U32 i = 0;

    memset(stFilterCfg, 0, sizeof(SDK_HAL_IVPS_FILTER_CFG_S) * SDK_HAL_IVPS_MAX_FILTER_NUM);
    for (i = 0; i < SDK_HAL_IVPS_MAX_FILTER_NUM; i++) {
        stFilterCfg[i].s32IvpsChn      = pIvpsCfg->stIvpsFilter[i].s32IvpsChn;
        stFilterCfg[i].u32Width        = pIvpsCfg->stIvpsFilter[i].u32Width;
        stFilterCfg[i].u32Height       = pIvpsCfg->stIvpsFilter[i].u32Height;
        stFilterCfg[i].u32DstFps       = pIvpsCfg->stIvpsFilter[i].u32DstFps;
        stFilterCfg[i].bCascadePrevChn = pIvpsCfg->stIvpsFilter[i].bCascadePrevChn;
        stFilterCfg[i].bInplace        = pIvpsCfg->stIvpsFilter[i].bInplace;
        stFilterCfg[i].bVgpEngine      = pIvpsCfg->stIvpsFilter[i].bVgpEngine;
        stFilterCfg[i].eFbcPolicy      = pIvpsCfg->stIvpsFilter[i].eFbcPolicy;
    }
}

/**
 * @brief Swap the width and height of the IVPS main/sub filters.
 *
 * @param[in,out] pIvpsCfg  Media-layer IVPS channel configuration.
 *
 * @note Called only when the rotation crosses between the 0/180 and 90/270 groups, to reuse the same configuration;
 *       skipped when the sub filter is unconfigured (width or height 0), so an invalid channel does not become valid.
 */
static APP_VOID media_cmd_swap_ivps_filter_size(MEIDA_CFG_IVPS_CHN_CFG_S *pIvpsCfg)
{
    APP_U32 u32Tmp = 0;

    u32Tmp = pIvpsCfg->stIvpsFilter[0].u32Width;
    pIvpsCfg->stIvpsFilter[0].u32Width = pIvpsCfg->stIvpsFilter[0].u32Height;
    pIvpsCfg->stIvpsFilter[0].u32Height = u32Tmp;

    if (pIvpsCfg->stIvpsFilter[1].u32Width != 0 && pIvpsCfg->stIvpsFilter[1].u32Height != 0) {
        u32Tmp = pIvpsCfg->stIvpsFilter[1].u32Width;
        pIvpsCfg->stIvpsFilter[1].u32Width = pIvpsCfg->stIvpsFilter[1].u32Height;
        pIvpsCfg->stIvpsFilter[1].u32Height = u32Tmp;
    }
}

/**
 * @brief Find the channel configuration for a VENC channel number.
 *
 * @param[in] pMediaCtx  Media context.
 * @param[in] s32VeChn   Target VENC channel number.
 *
 * @return The configuration pointer when found (points into the parsed ini result and may be modified); otherwise NULL.
 *
 * @note A writable pointer is returned, so the caller changing the size directly affects the configuration used to rebuild the channel.
 */
static SDK_HAL_VENC_CHN_CFG_S *media_cmd_find_venc_cfg(MEDIA_CONTEXT_S *pMediaCtx, APP_S32 s32VeChn)
{
    SDK_HAL_VENC_SETUP_ARGS_S *pVencArgs = NULL;

    if (!pMediaCtx || !pMediaCtx->pstMediaCfg || !pMediaCtx->pstMediaCfg->pstVencArgs ||
        !pMediaCtx->pstMediaCfg->pstVencArgs->pChnCfg) {
        return NULL;
    }

    pVencArgs = pMediaCtx->pstMediaCfg->pstVencArgs;
    for (APP_U32 i = 0; i < pVencArgs->u32ChnCnt; i++) {
        if (pVencArgs->pChnCfg[i].s32VeChn == s32VeChn) {
            return (SDK_HAL_VENC_CHN_CFG_S *)&pVencArgs->pChnCfg[i];
        }
    }

    return NULL;
}

/**
 * @brief Refresh the RGN regions on the specified IVPS target by the resolution ratio.
 *
 * @param[in] pMediaCtx   Media context.
 * @param[in] s32IvpsGrp  IVPS group number.
 * @param[in] s32IvpsChn  IVPS channel number; only RGNs bound to this channel are refreshed.
 * @param[in] pSize       Resolution information before and after the switch.
 *
 * @return APP_SUCCESS when all succeed; APP_ERR_* returns the first failure code.
 *
 * @note Processing flow:
 *        1. Walk all RGN handles and select the regions bound to the target IVPS grp/chn;
 *        2. Scale the timestamp OSD canvas, font size and start coordinates proportionally and restart the refresh thread;
 *        3. Scale the POLYGON/MOSAIC coordinates and sizes to the target resolution;
 *        4. On a single handle failure, keep the first error code and continue with the remaining handles.
 *
 * @note Switching is allowed as long as the canvas capacity allocated in sdk_hal_rgn_setup is not exceeded;
 *       the capacity check is done by the refresh thread at start through sdk_hal_rgn_get_canvasinfo().
 */
APP_S32 media_cmd_rgn_refresh(MEDIA_CONTEXT_S *pMediaCtx, APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn,
                             const MEDIA_CMD_RGN_REFRESH_SIZE_S *pSize)
{
    APP_S32 s32Ret = APP_SUCCESS;
    APP_S32 s32FirstRet = APP_SUCCESS;
    APP_U32 i = 0;

    SAMPLE_CHECK((!pMediaCtx), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pSize), APP_ERR_POINTER_INVALID);

    /* RGN is optional: platforms whose PLAT_RGN_* policy creates no handle (AX650 today) have no
     * hRgn at all. There is nothing to rescale then, so report success instead of failing the
     * whole resolution switch after the pipeline has already been torn down. */
    if ((NULL == pMediaCtx->hRgn) || (NULL == pMediaCtx->pstMediaCfg->pstRgnArgs) ||
        (NULL == pMediaCtx->pstMediaCfg->pstRgnArgs->pHandleCfg) ||
        (0 == pMediaCtx->pstMediaCfg->stOutput.u32RgnHandleCnt)) {
        return APP_SUCCESS;
    }

    SAMPLE_CHECK((0 == pSize->u32SrcWidth || 0 == pSize->u32SrcHeight ||
                  0 == pSize->u32DstWidth || 0 == pSize->u32DstHeight), APP_ERR_INVALID_PARAM);

    for (i = 0; i < pMediaCtx->pstMediaCfg->stOutput.u32RgnHandleCnt; i++) {
        SDK_HAL_RGN_HANDLE_CFG_S *pCfg = (SDK_HAL_RGN_HANDLE_CFG_S *)&pMediaCtx->pstMediaCfg->pstRgnArgs->pHandleCfg[i];
        SDK_HAL_RGN_DISP_ATTR_S *pAttr = NULL;
        APP_BOOL bTarget = APP_FALSE;

        if (APP_TRUE != pCfg->bEnable) {
            continue;
        }

        pAttr = &pCfg->stRgnAttr;
        if (pAttr->s32IvpsGrp != s32IvpsGrp) {
            continue;
        }

        if (pAttr->s32IvpsChn == s32IvpsChn) {
            bTarget = APP_TRUE;
        }

        if (!bTarget) {
            continue;
        }

        switch (pAttr->eType) {
            case SDK_HAL_IVPS_RGN_TYPE_OSD:
                if (SDK_HAL_RGN_CANVAS_SOURCE_FILE == pCfg->enCanvasSource) {
                    continue;
                }
                if (SDK_HAL_RGN_CANVAS_SOURCE_TYPE != pCfg->enCanvasSource ||
                    COM_BITMAP_GEN_TYPE_TIME_STAMP != pCfg->stBitmapAttr.eType) {
                    continue;
                }

                /* The timestamp OSD canvas size scales along; width aligns to 8 and height to 2, which is the SDK
                 * hard constraint on the OSD canvas */
                pCfg->u32Width = com_areacal_align_up(com_areacal_scale_size_keep_nonzero(pCfg->u32Width, pSize->u32SrcWidth, pSize->u32DstWidth), 8);
                pCfg->u32Height = com_areacal_align_up(com_areacal_scale_size_keep_nonzero(pCfg->u32Height, pSize->u32SrcHeight, pSize->u32DstHeight), 2);

                /* The canvas is allocated once in sdk_hal_rgn_setup and the SDK cannot grow it, so a scaled size may
                 * only shrink. Scaling the stored value is also not reversible: 2688 -> 1280 -> 2688 turned 512 into
                 * 528 and every further round trip drifted again. Clamping to the allocated canvas keeps the switch
                 * idempotent and stops the timestamp thread from rejecting the region. */
                {
                    SDK_HAL_OSD_BITMAP_S stCanvas = {0};

                    if (APP_SUCCESS == sdk_hal_rgn_get_canvasinfo(pMediaCtx->hRgn, i, &stCanvas)) {
                        if (pCfg->u32Width > stCanvas.u16Width) {
                            pCfg->u32Width = stCanvas.u16Width;
                        }
                        if (pCfg->u32Height > stCanvas.u16Height) {
                            pCfg->u32Height = stCanvas.u16Height;
                        }
                    }
                }

                pCfg->stBitmapAttr.u32OsdWidth = pCfg->u32Width;
                pCfg->stBitmapAttr.u32OsdHeight = pCfg->u32Height;
                pCfg->stBitmapAttr.u32FontSize = com_areacal_fit_timestamp_font(
                    com_areacal_scale_size_keep_nonzero(pCfg->stBitmapAttr.u32FontSize, pSize->u32SrcHeight, pSize->u32DstHeight),
                    pCfg->u32Width, pCfg->u32Height, pCfg->stBitmapAttr.eDateFmt);
                pCfg->stBitmapAttr.s32StartX = com_areacal_align_s32_up(com_areacal_scale_s32(pCfg->stBitmapAttr.s32StartX, pSize->u32SrcWidth, pSize->u32DstWidth), 16);
                pCfg->stBitmapAttr.s32StartY = com_areacal_align_s32_up(com_areacal_scale_s32(pCfg->stBitmapAttr.s32StartY, pSize->u32SrcHeight, pSize->u32DstHeight), 2);
                pAttr->stOsdAttr.s32StartX = com_areacal_align_s32_up(com_areacal_scale_s32(pAttr->stOsdAttr.s32StartX, pSize->u32SrcWidth, pSize->u32DstWidth), 16);
                pAttr->stOsdAttr.s32StartY = com_areacal_align_s32_up(com_areacal_scale_s32(pAttr->stOsdAttr.s32StartY, pSize->u32SrcHeight, pSize->u32DstHeight), 2);

                /* The refresh thread must be restarted after the display attributes are updated: it validates the canvas capacity at start
                 * and then redraws the timestamp with the new font size and start point */
                s32Ret = sdk_hal_rgn_set_dispattr(pMediaCtx->hRgn, i, pAttr);
                if (APP_SUCCESS == s32Ret) {
                    s32Ret = media_rgn_updateTimeThreadAttr(pMediaCtx, i, pCfg);
                }
                break;

            case SDK_HAL_IVPS_RGN_TYPE_POLYGON:
                /* Polygon vertex X/Y scale by the ratio of their own direction, and line width scales by the height ratio */
                for (APP_U32 j = 0; j < pAttr->stPolygon.u8PointNum && j < SDK_HAL_IVPS_MAX_POLYGON_POINT_NUM; j++) {
                    pAttr->stPolygon.tPTs[j].nX = com_areacal_scale_s32(pAttr->stPolygon.tPTs[j].nX, pSize->u32SrcWidth, pSize->u32DstWidth);
                    pAttr->stPolygon.tPTs[j].nY = com_areacal_scale_s32(pAttr->stPolygon.tPTs[j].nY, pSize->u32SrcHeight, pSize->u32DstHeight);
                }
                pAttr->stPolygon.nLineWidth = com_areacal_scale_size_keep_nonzero(pAttr->stPolygon.nLineWidth, pSize->u32SrcHeight, pSize->u32DstHeight);
                s32Ret = sdk_hal_rgn_set_dispattr(pMediaCtx->hRgn, i, pAttr);
                break;

            case SDK_HAL_IVPS_RGN_TYPE_MOSAIC:
                /* The mosaic rectangle position and size scale to the target resolution */
                pAttr->stMosaic.stRect.nX = com_areacal_scale_s32(pAttr->stMosaic.stRect.nX, pSize->u32SrcWidth, pSize->u32DstWidth);
                pAttr->stMosaic.stRect.nY = com_areacal_scale_s32(pAttr->stMosaic.stRect.nY, pSize->u32SrcHeight, pSize->u32DstHeight);
                pAttr->stMosaic.stRect.nW = com_areacal_scale_size_keep_nonzero(pAttr->stMosaic.stRect.nW, pSize->u32SrcWidth, pSize->u32DstWidth);
                pAttr->stMosaic.stRect.nH = com_areacal_scale_size_keep_nonzero(pAttr->stMosaic.stRect.nH, pSize->u32SrcHeight, pSize->u32DstHeight);
                s32Ret = sdk_hal_rgn_set_dispattr(pMediaCtx->hRgn, i, pAttr);
                break;

            default:
                continue;
        }

        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("handle=%u type=%d grp=%d chn=%d ret=0x%x",
                        i, pAttr->eType, pAttr->s32IvpsGrp, pAttr->s32IvpsChn, s32Ret);
            if (APP_SUCCESS == s32FirstRet) {
                s32FirstRet = s32Ret;
            }
        } else {
            APP_LOG("RGN refresh handle=%u type=%d grp=%d chn=%d %ux%u -> %ux%u",
                    i, pAttr->eType, pAttr->s32IvpsGrp, pAttr->s32IvpsChn,
                    pSize->u32SrcWidth, pSize->u32SrcHeight, pSize->u32DstWidth, pSize->u32DstHeight);
        }
    }

    return s32FirstRet;
}

/**
 * @brief Command service thread entry.
 *
 * @param[in] pArg  Thread argument (MEDIA_CONTEXT_S pointer).
 *
 * @return Always returns NULL; exits when socket create/bind/listen fails or bRunning is cleared.
 *
 * @note Processing flow:
 *        1. Set up the connection: socket/bind/listen (listening on APP_CMD_PORT);
 *        2. Connection loop: accept one client;
 *        3. Session loop: recv -> split by line -> dispatch through media_cmd_process;
 *        4. After the client disconnects, return to accept and wait for the next connection.
 *
 * @note Only one client is allowed; an incomplete line left in the buffer is kept and completed by the next recv.
 */
APP_VOID *media_cmd_thread(APP_VOID *pArg)
{
    MEDIA_CONTEXT_S *pMediaCtx = (MEDIA_CONTEXT_S *)pArg;
    APP_S32            nListenFd = -1;
    struct sockaddr_in stAddr    = {0};

    if (!pMediaCtx) {
        return NULL;
    }

    nListenFd = socket(AF_INET, SOCK_STREAM, 0);
    if (nListenFd < 0) {
        APP_LOG_ERR("CMD socket() failed: %s", strerror(errno));
        pMediaCtx->stCmd.bRunning = APP_FALSE;
        return NULL;
    }

    {
        APP_S32 nOpt = 1;
        (void)setsockopt(nListenFd, SOL_SOCKET, SO_REUSEADDR, &nOpt, sizeof(nOpt));
    }

    memset(&stAddr, 0, sizeof(stAddr));
    stAddr.sin_family = AF_INET;
    stAddr.sin_addr.s_addr = htonl(INADDR_ANY);
    stAddr.sin_port = htons(APP_CMD_PORT);

    if (bind(nListenFd, (struct sockaddr *)&stAddr, sizeof(stAddr)) != 0) {
        APP_LOG_ERR("CMD bind() port %d failed: %s", APP_CMD_PORT, strerror(errno));
        close(nListenFd);
        pMediaCtx->stCmd.bRunning = APP_FALSE;
        return NULL;
    }

    if (listen(nListenFd, 1) != 0) {
        APP_LOG_ERR("CMD listen() failed: %s", strerror(errno));
        close(nListenFd);
        pMediaCtx->stCmd.bRunning = APP_FALSE;
        return NULL;
    }

    pMediaCtx->stCmd.listenFd = nListenFd;
    APP_LOG("CMD server listening on port %d (flex_vision -c status)", APP_CMD_PORT);

    while (pMediaCtx->stCmd.bRunning) {
        APP_S32 nClientFd = accept(nListenFd, NULL, NULL);
        if (nClientFd < 0) {
            if (!pMediaCtx->stCmd.bRunning) {
                break;
            }
            if (errno == EINTR) {
                continue;
            }
            APP_LOG_ERR("CMD accept() failed: %s", strerror(errno));
            continue;
        }

        /* The command service is a single-connection serial model: record the current client fd so stop can close it,
         * and two clients never issue commands concurrently */
        pMediaCtx->stCmd.clientFd = nClientFd;

        APP_CHAR szLineBuf[512] = {0};
        APP_S32  nLineLen       = 0;

        while (pMediaCtx->stCmd.bRunning) {
            /* One recv may contain only half a line: append it to the buffer tail using the remaining space */
            ssize_t nRecv = recv(nClientFd, szLineBuf + nLineLen, sizeof(szLineBuf) - nLineLen - 1, 0);
            if (nRecv <= 0) {
                /* 0 means the peer closed and <0 means an error: both end this session */
                break;
            }

            nLineLen += (APP_S32)nRecv;
            szLineBuf[nLineLen] = '\0';

            APP_CHAR *pLine = szLineBuf;
            APP_CHAR *pNext = NULL;
            while ((pNext = strchr(pLine, '\n')) != NULL) {
                *pNext = '\0';
                com_cmd_rtrim(pLine);
                if (*pLine) {
                    APP_S32 nProcRet = APP_SUCCESS;

                    nProcRet = media_cmd_process(pMediaCtx, nClientFd, pLine);
                    if (nProcRet == APP_ERR_FATAL) {
                        pMediaCtx->stCmd.bRunning = APP_FALSE;
                        break;
                    }
                }
                pLine = pNext + 1;
            }

            if (!pMediaCtx->stCmd.bRunning) {
                break;
            }

            /* Move the last incomplete line to the start of the buffer and complete it with the next recv;
             * memmove is used because source and destination are in the same buffer and may overlap */
            nLineLen = (APP_S32)strlen(pLine);
            if (nLineLen > 0) {
                memmove(szLineBuf, pLine, (size_t)nLineLen);
                szLineBuf[nLineLen] = '\0';
            }
        }

        close(nClientFd);
        pMediaCtx->stCmd.clientFd = -1;
    }

    pMediaCtx->stCmd.listenFd = -1;
    close(nListenFd);
    return NULL;
}

/**
 * @brief Command dispatch main entry (overview).
 *
 * @note After parsing one command line, dispatch by token to switch_res / switch_hdr /
 *       switch_rot / dumpjpeg / capjpeg / status / help / quit,
 *       and write the result back to the client. See the next comment for detailed arguments and return values.
 */
/**
 * @brief Parse and execute one command.
 *
 * @param[in] pMediaCtx  Media context.
 * @param[in] nClientFd  Client socket descriptor used to write the result back.
 * @param[in] pCmdLine   Command line string (without the newline).
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure; APP_ERR_FATAL means quit was received and
 *         the caller should end the command loop immediately.
 *
 * @note Processing flow:
 *        1. Copy the command line before splitting so the caller read-only buffer is not modified;
 *        2. Dispatch by the first token: quit/help/status/dumpjpeg/capjpeg/
 *           switch_rot/switch_res/switch_hdr;
 *        3. Parse the arguments one by one and call the matching service handler;
 *        4. Format the result and write it back to the client.
 */
APP_S32 media_cmd_process(MEDIA_CONTEXT_S *pMediaCtx, APP_S32 nClientFd, const APP_CHAR *pCmdLine)
{
    APP_CHAR  szCmd[512] = {0};
    APP_CHAR *pToken     = NULL;
    APP_CHAR *pSave      = NULL;
    APP_S32   s32Ret       = APP_SUCCESS;

    SAMPLE_CHECK((!pMediaCtx), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pCmdLine), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((nClientFd < 0), APP_ERR_INVALID_PARAM);

    /* 1. Copy before processing: strtok_r writes separators in place, so the caller read-only buffer must not be modified */
    SAMPLE_CHECK((snprintf(szCmd, sizeof(szCmd), "%s", pCmdLine) < 0), APP_ERR_INIT_FAILED);
    com_cmd_rtrim(szCmd);

    /* 2. Dispatch the command by the first token */
    pToken = strtok_r(szCmd, " \t", &pSave);
    if (!pToken || *pToken == '\0') {
        return APP_SUCCESS;
    }

    if (strcmp(pToken, "quit") == 0) {
        (void)com_cmd_send_text(nClientFd, "Exiting...\n");
        /* quit triggers the existing graceful exit flow by sending SIGTERM to this process,
         * rather than only closing the socket, so SDK resources are released in order */
        (void)raise(SIGTERM);
        return APP_ERR_FATAL;
    }

    if (strcmp(pToken, "help") == 0) {
        return com_cmd_send_text(nClientFd, media_cmd_get_help());
    }

    if (strcmp(pToken, "status") == 0) {
        return media_cmd_printStatus(pMediaCtx, nClientFd);
    }

    if (strcmp(pToken, "dumpjpeg") == 0) {
        if (!pMediaCtx->stJpegThread.bRunning) {
            return com_cmd_send_text(nClientFd, "dumpjpeg FAIL: JPEG thread not running\n");
        }
        pMediaCtx->stCmd.bDumpJpeg = APP_TRUE;
        return com_cmd_send_text(nClientFd, "dumpjpeg OK, capturing next JPEG frame...\n");
    }

    /* On-demand JPEG snapshot: fetch one frame from the snapshot IVPS tap of the camera and
     * encode it directly with AX_VENC_JpegEncodeOneFrame(), without any VENC channel */
    if (strcmp(pToken, "capjpeg") == 0) {
        APP_U32 u32CamIdx = 0;

        pToken = strtok_r(NULL, " \t", &pSave);
        if (pToken) {
            APP_S32 nTmp = 0;
            APP_CHAR *pEnd = NULL;

            errno = 0;
            nTmp = (APP_S32)strtol(pToken, &pEnd, 10);
            if (errno != 0 || pEnd == pToken || *pEnd != '\0' ||
                nTmp < 0 || nTmp >= (APP_S32)pMediaCtx->pstComCfgIni->u8CamCnt) {
                return com_cmd_send_text(nClientFd, "Usage: capjpeg [<sensor_id>]\n");
            }
            u32CamIdx = (APP_U32)nTmp;
        }

        s32Ret = media_jpeg_manual_trigger(pMediaCtx, u32CamIdx);
        if (APP_SUCCESS != s32Ret) {
            return com_cmd_send_format(nClientFd, "capjpeg cam%u FAILED ret=0x%x\n", u32CamIdx, s32Ret);
        }
        return com_cmd_send_format(nClientFd,
                "capjpeg cam%u OK, encoding one frame to the program directory...\n", u32CamIdx);
    }

    if (strcmp(pToken, "switch_rot") == 0) {
        APP_S32 nAngle = 0;
        APP_S32 nTmp = 0;
        APP_CHAR *pEnd = NULL;
        SDK_HAL_VIN_ROTATION_E eRotation = SDK_HAL_VIN_ROTATION_0;

        pToken = strtok_r(NULL, " \t", &pSave);
        if (!pToken) {
            return com_cmd_send_text(nClientFd, "Usage: switch_rot <0|90|180|270>\n");
        }

        errno = 0;
        nTmp = (APP_S32)strtol(pToken, &pEnd, 10);
        if (errno != 0 || pEnd == pToken || *pEnd != '\0' || nTmp < 0 || nTmp > 270) {
            return com_cmd_send_text(nClientFd, "Usage: switch_rot <0|90|180|270>\n");
        }
        nAngle = (APP_S32)nTmp;

        s32Ret = media_cmd_parse_rotation_angle(nAngle, &eRotation);
        if (APP_SUCCESS != s32Ret) {
            return com_cmd_send_text(nClientFd, "Usage: switch_rot <0|90|180|270>\n");
        }

        s32Ret = media_cmd_switchRot(pMediaCtx, eRotation);
        if (s32Ret == APP_SUCCESS) {
            return com_cmd_send_format(nClientFd, "switch_rot %d OK\n", nAngle);
        }
        return com_cmd_send_format(nClientFd, "switch_rot %d FAILED ret=0x%x\n", nAngle, s32Ret);
    }

    if (strcmp(pToken, "switch_res") == 0) {
        /* 2.1 Parse the resolution switch arguments one by one and validate the range (width/height > 0 and within u16) */
        APP_S32  s32IvpsChn = 0;
        APP_S32  u32Width   = 0;
        APP_S32  u32Height  = 0;
        APP_S32    nTmp     = 0;
        APP_CHAR *pEnd    = NULL;

        pToken = strtok_r(NULL, " \t", &pSave);
        if (!pToken) {
            return com_cmd_send_text(nClientFd, "Usage: switch_res <ivps_chn> <width> <height>\n");
        }
        errno = 0;
        nTmp = (APP_S32)strtol(pToken, &pEnd, 10);
        if (errno != 0 || pEnd == pToken || *pEnd != '\0' || nTmp < 0) {
            return com_cmd_send_text(nClientFd, "Usage: switch_res <ivps_chn> <width> <height>\n");
        }
        s32IvpsChn = (APP_S32)nTmp;

        pToken = strtok_r(NULL, " \t", &pSave);
        if (!pToken) {
            return com_cmd_send_text(nClientFd, "Usage: switch_res <ivps_chn> <width> <height>\n");
        }
        errno = 0;
        pEnd = NULL;
        nTmp = (APP_S32)strtol(pToken, &pEnd, 10);
        if (errno != 0 || pEnd == pToken || *pEnd != '\0' || nTmp <= 0 || nTmp > USHRT_MAX) {
            return com_cmd_send_text(nClientFd, "Usage: switch_res <ivps_chn> <width> <height>\n");
        }
        u32Width = (APP_S32)nTmp;

        pToken = strtok_r(NULL, " \t", &pSave);
        if (!pToken) {
            return com_cmd_send_text(nClientFd, "Usage: switch_res <ivps_chn> <width> <height>\n");
        }
        errno = 0;
        pEnd = NULL;
        nTmp = (APP_S32)strtol(pToken, &pEnd, 10);
        if (errno != 0 || pEnd == pToken || *pEnd != '\0' || nTmp <= 0 || nTmp > USHRT_MAX) {
            return com_cmd_send_text(nClientFd, "Usage: switch_res <ivps_chn> <width> <height>\n");
        }
        u32Height = (APP_S32)nTmp;

        s32Ret = media_cmd_switchResolution(pMediaCtx, s32IvpsChn, (APP_U16)u32Width, (APP_U16)u32Height);
        if (s32Ret == APP_SUCCESS) {
            return com_cmd_send_format(nClientFd, "switch_res chn=%d %dx%d OK\n", s32IvpsChn, u32Width, u32Height);
        }
        return com_cmd_send_format(nClientFd, "switch_res chn=%d %dx%d FAILED ret=0x%x\n", s32IvpsChn, u32Width, u32Height, s32Ret);
    }

    if (strcmp(pToken, "switch_hdr") == 0) {
        /* 2.2 Parse the HDR switch arguments: SensorID (starting at 0) and Mode (1=SDR, 2=HDR) */
        APP_U8   u8CamIdx = 0;
        APP_S32  nMode   = 0;
        APP_S32    nTmp    = 0;
        APP_CHAR *pEnd   = NULL;

        /* Parse SensorID, 0-based, with APP_MAX_CAMERA_NUM as the upper bound */
        pToken = strtok_r(NULL, " \t", &pSave);
        if (!pToken) {
            return com_cmd_send_text(nClientFd, "Usage: switch_hdr <SensorID> <Mode>\n");
        }
        errno = 0;
        nTmp = (APP_S32)strtol(pToken, &pEnd, 10);
        if (errno != 0 || pEnd == pToken || *pEnd != '\0' || nTmp < 0 || nTmp >= APP_MAX_CAMERA_NUM) {
            return com_cmd_send_text(nClientFd, "Usage: switch_hdr <SensorID=0~N> <Mode>\n");
        }
        u8CamIdx = (APP_S32)nTmp;

        /* Parse Mode, only 1 (SDR) or 2 (HDR) is accepted */
        pToken = strtok_r(NULL, " \t", &pSave);
        if (!pToken) {
            return com_cmd_send_text(nClientFd, "Usage: switch_hdr <SensorID> <Mode>\n");
        }
        errno = 0;
        pEnd = NULL;
        nTmp = (APP_S32)strtol(pToken, &pEnd, 10);
        if (errno != 0 || pEnd == pToken || *pEnd != '\0' || nTmp < 1 || nTmp > 2) {
            return com_cmd_send_text(nClientFd, "Usage: switch_hdr <SensorID> <Mode=1|2>\n");
        }
        nMode = (APP_S32)nTmp;

        s32Ret = media_cmd_switchSHdr(pMediaCtx, (APP_U8)u8CamIdx, (APP_U8)nMode);
        if (s32Ret == APP_SUCCESS) {
            return com_cmd_send_format(nClientFd, "switch_hdr cam=%u mode=%d OK\n", u8CamIdx, nMode);
        }
        return com_cmd_send_format(nClientFd, "switch_hdr cam=%u mode=%d FAILED ret=0x%x\n", u8CamIdx, nMode, s32Ret);
    }

    return com_cmd_send_format(nClientFd, "Unknown command: %s (type 'help')\n", pToken);
}

/**
 * @brief Switch the resolution of one bitstream channel at runtime.
 *
 * @param[in] pMediaCtx    Media context.
 * @param[in] u8StreamChn  Media-layer bitstream channel number (user view, not the IVPS/VENC SDK channel number).
 * @param[in] u32Width     Target width.
 * @param[in] u32Height    Target height.
 *
 * @return APP_SUCCESS on success (also when the resolution is unchanged); APP_ERR_* on failure.
 *
 * @note About "Stream": it is not a specific service but one bitstream in a typical user scenario.
 *       For example a typical N8 scenario has 5 bitstreams and therefore 5 bitstream channels. The input is the
 *       bitstream channel number seen by the user, not the real internal IVPS / VENC channel number; the two are mapped
 *       through stStreamChnMap[].
 *
 * @note Processing flow (the order must not be changed):
 *       1. Look up the real service channel numbers of this bitstream channel (ivps/venc/skel/ives);
 *       2. Check whether the target resolution really changed;
 *       3. Stop the stream/frame fetch thread of the channel, e.g. media_venc_chn_getStreamStop;
 *       4. Stop the corresponding IVPS channel, e.g. sdk_hal_ivps_chn_stop;
 *       5. Stop and destroy the downstream service channels (venc/skel/ives), e.g.
 *          sdk_hal_venc_stop_destroy / sdk_hal_skel_destroy /
 *          sdk_hal_ives_md_destroy;
 *       6. Change the IVPS pipeline attributes, e.g. sdk_hal_ivps_set_chnattr;
 *       7. Rebuild the downstream service channels at the new resolution, e.g. sdk_hal_venc_creat_start;
 *       8. Resume the frame/stream fetch thread of the channel, e.g. media_venc_chn_getStreamStart;
 *       9. Start the IVPS channel, e.g. sdk_hal_ivps_chn_start.
 *
 * @note A mid-way failure returns directly, and the channel may then be in a stopped-but-not-rebuilt state, which the caller must
 *       recover by issuing the command again or restarting the whole system.
 */
APP_S32 media_cmd_switchResolution(MEDIA_CONTEXT_S *pMediaCtx, APP_U8 u8StreamChn, APP_U32 u32Width, APP_U32 u32Height)
{
    /*============================================================================
     * Local variable definitions
     *============================================================================*/
    APP_S32                    s32Ret        = APP_SUCCESS;
    MEDIA_STREAM_CHN_MAP_S   *pMap          = NULL;
    MEIDA_CFG_IVPS_CHN_CFG_S   *pIvpsCfg    = NULL;
    APP_S32                    s32VeChn      = -1;
    APP_S32                    s32SkelChn    = -1;
    APP_S32                    s32IvesChn    = -1;
    APP_U32                    u32OldWidth   = 0;
    APP_U32                    u32OldHeight  = 0;
    MEDIA_CMD_RGN_REFRESH_SIZE_S stRgnRefreshSize = {0};
    SDK_HAL_VENC_CHN_CFG_S *pVencCfg = NULL;

    /*============================================================================
     * Step 1: Validate the input arguments
     *============================================================================*/
    SAMPLE_CHECK((!pMediaCtx), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pMediaCtx->hIvps), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((!pMediaCtx->pstMediaCfg->pIvpsChnCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pMediaCtx->pstMediaCfg->pstVencArgs->pChnCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK(pMediaCtx->pstMediaCfg->stOutput.u32IvpsChnCnt == 0, APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK(pMediaCtx->pstMediaCfg->stOutput.u32IvpsChnCnt > MEDIA_IVPS_CHN_NUM, APP_ERR_INVALID_PARAM);                 
    SAMPLE_CHECK((u8StreamChn >= pMediaCtx->pstMediaCfg->stOutput.u32IvpsChnCnt), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((u32Width == 0 || u32Height == 0), APP_ERR_INVALID_PARAM);

    /*============================================================================
     * Step 2: Look up the bitstream channel mapping
     *============================================================================*/

    /* 2.1 Take the function type and the corresponding SDK channel number from the mapping table */
    pMap     = &pMediaCtx->pstMediaCfg->stOutput.stStreamChnMap[u8StreamChn];
    pIvpsCfg = &pMediaCtx->pstMediaCfg->pIvpsChnCfg[u8StreamChn];

    if (!pIvpsCfg->stIvpsFilter[0].bChnEnable) {
        APP_LOG_WAR("Stream chn %u disabled, skip switch resolution", u8StreamChn);
        return APP_ERR_INVALID_PARAM;
    }

    /* 2.2 Check whether the target resolution changed; return directly if not, avoiding a pointless stop and rebuild */
    u32OldWidth = pIvpsCfg->stIvpsFilter[0].u32Width;
    u32OldHeight = pIvpsCfg->stIvpsFilter[0].u32Height;
    if (u32OldWidth == u32Width && u32OldHeight == u32Height) {
        APP_LOG("Stream chn %u: resolution unchanged (%ux%u), skip", u8StreamChn, u32Width, u32Height);
        return APP_SUCCESS;
    }

    APP_LOG("SwitchResolution: stream=%u grp=%d chn=%d %dx%d -> %dx%d func=%d",
             u8StreamChn, pIvpsCfg->stIvpsFilter[0].s32IvpsGrp, pIvpsCfg->stIvpsFilter[0].s32IvpsChn,
             pIvpsCfg->stIvpsFilter[0].u32Width, pIvpsCfg->stIvpsFilter[0].u32Height, 
             u32Width, u32Height, pIvpsCfg->stIvpsFilter[0].eFunc);

    /* 2.3 Fill the SDK channel number into the matching service variable by function type: one bitstream channel hits only
     *     one downstream kind (VENC/JPEG, SKEL or IVES) */
    if (pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_VENC_MAIN ||
        pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_VENC_SUB ||
        pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_JPEG) {
        s32VeChn = (APP_S32)pMap->u32SdkChnIdx;
    } else if (pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_SKEL) {
        s32SkelChn = (APP_S32)pMap->u32SdkChnIdx;
    } else if (pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_IVES) {
        s32IvesChn = (APP_S32)pMap->u32SdkChnIdx;
    }

    /*============================================================================
     * Step 3: Stop the stream/frame fetch thread of the channel
     *============================================================================*/

    /* 3.1 Stop the VENC/JPEG fetch thread (JPEG is a single global thread, stopping once is enough) */
    if (s32VeChn >= 0) {
        if (pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_JPEG) {
            s32Ret = media_jpeg_getStreamStop(pMediaCtx);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("media_jpeg_getStreamStop failed, ret=0x%x", s32Ret);
                return s32Ret;
            }
        } else {
            s32Ret = media_venc_chn_getStreamStop(pMediaCtx, s32VeChn);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("media_venc_chn_getStreamStop failed, chn=%d ret=0x%x", s32VeChn, s32Ret);
                return s32Ret;
            }
        }
    }

    /* 3.2 Stop the SKEL fetch thread: a failure does not abort, because the channel is destroyed afterwards anyway */
    if (s32SkelChn >= 0) {
        s32Ret = media_skel_ivps_chn_getFrameStop(pMediaCtx, (APP_U32)s32SkelChn);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("media_skel_ivps_chn_getFrameStop failed, chn=%d ret=0x%x", s32SkelChn, s32Ret);
        }
    }

    /* 3.3 Stop the IVES fetch thread: likewise only log the error and continue with the rebuild flow */
    if (s32IvesChn >= 0) {
        s32Ret = media_ives_ivps_chn_getFrameStop(pMediaCtx, (APP_U32)s32IvesChn);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("media_ives_ivps_chn_getFrameStop failed, chn=%d ret=0x%x", s32IvesChn, s32Ret);
        }
    }

    /*============================================================================
     * Step 4: Stop the corresponding IVPS channel
     *============================================================================*/
    s32Ret = sdk_hal_ivps_chn_stop(pMediaCtx->hIvps, pIvpsCfg->stIvpsFilter[0].s32IvpsGrp, pIvpsCfg->stIvpsFilter[0].s32IvpsChn);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("sdk_hal_ivps_chn_stop failed, grp=%d chn=%d ret=0x%x",
                    pIvpsCfg->stIvpsFilter[0].s32IvpsGrp, pIvpsCfg->stIvpsFilter[0].s32IvpsChn, s32Ret);
        return s32Ret;
    }

    /*============================================================================
     * Step 5: Stop and destroy the downstream service channels
     *============================================================================*/

    /* 5.1 Stop and destroy the VENC channel (VENC is a hard dependency, a failure aborts) */
    if (s32VeChn >= 0) {
        s32Ret = sdk_hal_venc_stop_destroy(pMediaCtx->hVenc, s32VeChn);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_venc_stop_destroy failed, chn=%d ret=0x%x", s32VeChn, s32Ret);
            return s32Ret;
        }
    }

    /* 5.2 Destroy the SKEL channel (hSkel is NULL when disabled, skipped) */
    if (s32SkelChn >= 0 && pMediaCtx->hSkel) {
        s32Ret = sdk_hal_skel_destroy(pMediaCtx->hSkel, s32SkelChn);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_skel_destroy failed, chn=%d ret=0x%x", s32SkelChn, s32Ret);
        }
    }

    /* 5.3 Destroy the IVES channel (hIves is NULL when disabled, skipped) */
    if (s32IvesChn >= 0 && pMediaCtx->hIves) {
        s32Ret = sdk_hal_ives_md_destroy(pMediaCtx->hIves, s32IvesChn);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_ives_md_destroy failed, chn=%d ret=0x%x", s32IvesChn, s32Ret);
        }
    }

    /*============================================================================
     * Step 6: Change the IVPS pipeline attributes
     *============================================================================*/
    pIvpsCfg->stIvpsFilter[0].u32Width  = u32Width;
    pIvpsCfg->stIvpsFilter[0].u32Height = u32Height;
    if (pIvpsCfg->stIvpsFilter[1].u32Width != 0 && pIvpsCfg->stIvpsFilter[1].u32Height != 0) {
        pIvpsCfg->stIvpsFilter[1].u32Width  = u32Width;
        pIvpsCfg->stIvpsFilter[1].u32Height = u32Height;
    }

    {
        SDK_HAL_IVPS_FILTER_CFG_S stFilterCfg[SDK_HAL_IVPS_MAX_FILTER_NUM];

        memset(stFilterCfg, 0, sizeof(stFilterCfg));
        for (APP_U32 i = 0; i < SDK_HAL_IVPS_MAX_FILTER_NUM; i++) {
            stFilterCfg[i].s32IvpsChn      = pIvpsCfg->stIvpsFilter[i].s32IvpsChn;
            stFilterCfg[i].u32Width        = pIvpsCfg->stIvpsFilter[i].u32Width;
            stFilterCfg[i].u32Height       = pIvpsCfg->stIvpsFilter[i].u32Height;
            stFilterCfg[i].u32DstFps       = pIvpsCfg->stIvpsFilter[i].u32DstFps;
            stFilterCfg[i].bCascadePrevChn = pIvpsCfg->stIvpsFilter[i].bCascadePrevChn;
            stFilterCfg[i].bInplace        = pIvpsCfg->stIvpsFilter[i].bInplace;
            stFilterCfg[i].bVgpEngine      = pIvpsCfg->stIvpsFilter[i].bVgpEngine;
            stFilterCfg[i].eFbcPolicy      = pIvpsCfg->stIvpsFilter[i].eFbcPolicy;
        }

        s32Ret = sdk_hal_ivps_set_chnattr(pIvpsCfg->stIvpsFilter[0].s32IvpsGrp,
                                          pIvpsCfg->stIvpsFilter[0].s32IvpsChn,
                                          stFilterCfg);
    }
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("sdk_hal_ivps_set_chnattr failed, grp=%d chn=%d ret=0x%x",
                    pIvpsCfg->stIvpsFilter[0].s32IvpsGrp, pIvpsCfg->stIvpsFilter[0].s32IvpsChn, s32Ret);
        return s32Ret;
    }

    /*============================================================================
     * Step 7: Rebuild the downstream service channels at the new resolution
     *============================================================================*/

    /* 7.1 Rebuild the VENC channel: first sync the size in the configuration, then create+start */
    if (s32VeChn >= 0) {
        pVencCfg = media_cmd_find_venc_cfg(pMediaCtx, s32VeChn);
        if (!pVencCfg) {
            APP_LOG_ERR("VENC config not found for chn=%d", s32VeChn);
            return APP_ERR_INVALID_PARAM;
        }

        pVencCfg->u32Width  = u32Width;
        pVencCfg->u32Height = u32Height;

        s32Ret = sdk_hal_venc_creat_start(pMediaCtx->hVenc, s32VeChn, pVencCfg);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_venc_creat_start failed, chn=%d ret=0x%x", s32VeChn, s32Ret);
            return s32Ret;
        }
    }

    /* 7.2 Rebuild the SKEL channel */
    if (s32SkelChn >= 0 && pMediaCtx->hSkel) {
        SDK_HAL_SKEL_CHN_CFG_S *pSkelCfg = (SDK_HAL_SKEL_CHN_CFG_S *)&pMediaCtx->pstMediaCfg->pstSkelArgs->pChnCfg[s32SkelChn];

        pSkelCfg->u32Width  = u32Width;
        pSkelCfg->u32Height = u32Height;

        s32Ret = sdk_hal_skel_creat(pMediaCtx->hSkel, s32SkelChn, pSkelCfg);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_skel_creat failed, chn=%d ret=0x%x", s32SkelChn, s32Ret);
        }
    }

    /* 7.3 Rebuild the IVES channel */
    if (s32IvesChn >= 0 && pMediaCtx->hIves) {
        SDK_HAL_IVES_MD_CHN_CFG_S *pIvesCfg = (SDK_HAL_IVES_MD_CHN_CFG_S *)&pMediaCtx->pstMediaCfg->pstIvesMdArgs->pChnCfg[s32IvesChn];

        pIvesCfg->u32Width  = u32Width;
        pIvesCfg->u32Height = u32Height;

        s32Ret = sdk_hal_ives_md_creat(pMediaCtx->hIves, s32IvesChn, pIvesCfg);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_ives_md_creat failed, chn=%d ret=0x%x", s32IvesChn, s32Ret);
        }
    }

    /*============================================================================
     * Step 8: Resume the frame/stream fetch thread of the channel
     *============================================================================*/

    /* 8.1 Resume the VENC/JPEG fetch thread: find the first free slot in the slot array */
    if (s32VeChn >= 0) {
        if (pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_JPEG) {
            s32Ret = media_jpeg_getStreamStart(pMediaCtx);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("media_jpeg_getStreamStart failed, ret=0x%x", s32Ret);
                return s32Ret;
            }
        } else {
            if (!pVencCfg) {
                APP_LOG_ERR("VENC config not found for chn=%d", s32VeChn);
                return APP_ERR_INVALID_PARAM;
            }
            APP_U32 u32Slot = 0;

            for (u32Slot = 0; u32Slot < MEDIA_VENC_CHN_NUM; u32Slot++) {
                if (!pMediaCtx->stVencChnThreads[u32Slot].bUsed) break;
            }
            if (u32Slot >= MEDIA_VENC_CHN_NUM) {
                APP_LOG_ERR("No free VENC thread slot");
                return APP_ERR_INVALID_PARAM;
            }
            s32Ret = media_venc_chn_getStreamStart(pMediaCtx, &pMediaCtx->stVencChnThreads[u32Slot], pVencCfg);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("media_venc_chn_getStreamStart failed, chn=%d ret=0x%x", s32VeChn, s32Ret);
                return s32Ret;
            }
            }
        }

    /* 8.2 Resume the SKEL fetch thread */
    if (s32SkelChn >= 0) {
        APP_U32 u32Slot = 0;
        for (u32Slot = 0; u32Slot < MEDIA_SKEL_CHN_NUM; u32Slot++) {
            if (!pMediaCtx->stSkelChnThreads[u32Slot].bUsed) break;
        }
        if (u32Slot >= MEDIA_SKEL_CHN_NUM) {
            APP_LOG_ERR("No free SKEL thread slot");
            return APP_ERR_INVALID_PARAM;
        }
        s32Ret = media_skel_ivps_chn_getFrameStart(pMediaCtx, &pMediaCtx->stSkelChnThreads[u32Slot],
                                                    (APP_U32)s32SkelChn,
                                                    pIvpsCfg->stIvpsFilter[0].s32IvpsGrp,
                                                    pIvpsCfg->stIvpsFilter[0].s32IvpsChn);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("media_skel_ivps_chn_getFrameStart failed, chn=%d ret=0x%x", s32SkelChn, s32Ret);
        }
    }

    /* 8.3 Resume the IVES fetch thread: first find the matching configuration by MD channel number, then a free slot */
    if (s32IvesChn >= 0) {
        const SDK_HAL_IVES_MD_CHN_CFG_S *pMdCfg = NULL;
        for (APP_U32 k = 0; k < pMediaCtx->pstMediaCfg->stOutput.u32IvesMdChnCnt; k++) {
            if (pMediaCtx->pstMediaCfg->pstIvesMdArgs->pChnCfg[k].mdChn == s32IvesChn) {
                pMdCfg = &pMediaCtx->pstMediaCfg->pstIvesMdArgs->pChnCfg[k];
                break;
            }
        }
        if (!pMdCfg) {
            APP_LOG_ERR("IVES MD config not found for chn=%d", s32IvesChn);
            return APP_ERR_INVALID_PARAM;
        }
        APP_U32 u32Slot = 0;
        for (u32Slot = 0; u32Slot < MEDIA_IVES_CHN_NUM; u32Slot++) {
            if (!pMediaCtx->stIvesChnThreads[u32Slot].bUsed) break;
        }
        if (u32Slot >= MEDIA_IVES_CHN_NUM) {
            APP_LOG_ERR("No free IVES thread slot");
            return APP_ERR_INVALID_PARAM;
        }
        s32Ret = media_ives_ivps_chn_getFrameStart(pMediaCtx, &pMediaCtx->stIvesChnThreads[u32Slot],
                                                    (APP_U32)s32IvesChn,
                                                    pIvpsCfg->stIvpsFilter[0].s32IvpsGrp,
                                                    pIvpsCfg->stIvpsFilter[0].s32IvpsChn, pMdCfg);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("media_ives_ivps_chn_getFrameStart failed, chn=%d ret=0x%x", s32IvesChn, s32Ret);
        }
    }

    
    stRgnRefreshSize.u32SrcWidth = u32OldWidth;
    stRgnRefreshSize.u32SrcHeight = u32OldHeight;
    stRgnRefreshSize.u32DstWidth = u32Width;
    stRgnRefreshSize.u32DstHeight = u32Height;
    s32Ret = media_cmd_rgn_refresh(pMediaCtx,
                                   pIvpsCfg->stIvpsFilter[0].s32IvpsGrp,
                                   pIvpsCfg->stIvpsFilter[0].s32IvpsChn,
                                   &stRgnRefreshSize);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("media_cmd_rgn_refresh failed, grp=%d chn=%d ret=0x%x",
                    pIvpsCfg->stIvpsFilter[0].s32IvpsGrp,
                    pIvpsCfg->stIvpsFilter[0].s32IvpsChn, s32Ret);
        return s32Ret;
    }

    /*============================================================================
     * Step 9: Start the IVPS channel
     *============================================================================*/
    s32Ret = sdk_hal_ivps_chn_start(pMediaCtx->hIvps, pIvpsCfg->stIvpsFilter[0].s32IvpsGrp, pIvpsCfg->stIvpsFilter[0].s32IvpsChn);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("sdk_hal_ivps_chn_start failed, grp=%d chn=%d ret=0x%x",
                    pIvpsCfg->stIvpsFilter[0].s32IvpsGrp, pIvpsCfg->stIvpsFilter[0].s32IvpsChn, s32Ret);
        return s32Ret;
    }


    APP_LOG("[OK] SwitchResolution: stream=%u %dx%d done", u8StreamChn, u32Width, u32Height);

    return APP_SUCCESS;
}

/**
 * @brief Switch the VIN rotation angle at runtime.
 *
 * @param[in] pMediaCtx  Media context.
 * @param[in] eRotation  HAL layer VIN rotation angle (AX_VIN_ROTATION_E is not used directly).
 *
 * @return APP_SUCCESS on success (also when the angle is unchanged); APP_ERR_* on failure.
 *
 * @note Design background:
 *       - rotation actually happens at the VIN/ISP output stage, wrapped by sdk_hal_sensor_vin_rotation(),
 *         which calls AX_VIN_SetChnRotation internally;
 *       - only a switch between the 0/180 and 90/270 groups transposes the picture; when that happens the VIN
 *         output width and height swap, and all IVPS output channels and downstream VENC/JPEG/SKEL/IVES are
 *         rebuilt at the transposed size. A 0 <-> 180 switch only mirrors, so the sizes stay as they are;
 *       - the IVPS group input resolution follows the VIN chn attr automatically, but StopGrp must be called
 *         before changing the IVPS pipeline attributes, and StartGrp after the configuration is done;
 *       - only the first camera rotation is supported, because there is no global map of vin chn -> ivps grp
 *         being maintained.
 */
APP_S32 media_cmd_switchRot(MEDIA_CONTEXT_S *pMediaCtx, SDK_HAL_VIN_ROTATION_E eRotation)
{
    APP_S32                 s32Ret       = APP_SUCCESS;
    SDK_HAL_VIN_ROTATION_E eOldRotation = SDK_HAL_VIN_ROTATION_0;
    APP_U32                 i            = 0;
    APP_U8                  u8GrpIdx     = 0;
    APP_U8                  u8CamIdx     = 0;
    APP_BOOL                bSwapSize    = APP_FALSE;
    SAMPLE_CHECK((!pMediaCtx), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pMediaCtx->hSensor), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((!pMediaCtx->hIvps), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((!pMediaCtx->pstMediaCfg->pIvpsChnCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pMediaCtx->pstMediaCfg->pstIvpsArgs || !pMediaCtx->pstMediaCfg->pstIvpsArgs->pstSdkHalIvpsGrp),
                 APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pMediaCtx->pstMediaCfg->pstSensorArgs), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pMediaCtx->pstMediaCfg->pstVencArgs->pChnCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((eRotation >= SDK_HAL_VIN_ROTATION_BUTT), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((pMediaCtx->pstMediaCfg->stOutput.u32IvpsChnCnt == 0 || pMediaCtx->pstMediaCfg->stOutput.u32IvpsChnCnt > MEDIA_IVPS_CHN_NUM),
                 APP_ERR_INVALID_PARAM);

    /* Runtime rotation needs a VIN output buffer allocated in the ROTATION layout. Platforms whose
     * pool config cannot express that (AX650) record the angle but keep writing untransposed
     * frames, and the rotation attempt leaves the channel dead. Reject before touching anything:
     * the whole teardown below would otherwise run and never be rebuilt. */
    if (!PLAT_VIN_ROTATION) {
        APP_LOG_ERR("switch_rot not supported on this platform: the VIN output pool cannot be "
                    "allocated in the rotation layout, so the angle would only be recorded");
        return APP_ERR_INVALID_PARAM;
    }

    eOldRotation = pMediaCtx->eCurRotation;
    SAMPLE_CHECK((eOldRotation >= SDK_HAL_VIN_ROTATION_BUTT), APP_ERR_INVALID_PARAM);

    if (eOldRotation == eRotation) {
        APP_LOG("SwitchRot skip, already rot=%s", media_cmd_rotation_name(eRotation));
        return APP_SUCCESS;
    }

    /* Only a switch between the 0/180 and 90/270 groups transposes the picture; swapping the sizes
     * on a 0 <-> 180 switch would silently turn a landscape stream into a portrait one. */
    bSwapSize = (((SDK_HAL_VIN_ROTATION_90 == eOldRotation) || (SDK_HAL_VIN_ROTATION_270 == eOldRotation)) !=
                 ((SDK_HAL_VIN_ROTATION_90 == eRotation)    || (SDK_HAL_VIN_ROTATION_270 == eRotation)))
                ? APP_TRUE : APP_FALSE;

    /* 1. Stop the stream/frame fetch threads of all enabled channels: the SDK channels are about to be destroyed, so no thread
     *    may keep holding a handle */
    for (i = 0; i < pMediaCtx->pstMediaCfg->stOutput.u32IvpsChnCnt; i++) {
        MEDIA_STREAM_CHN_MAP_S *pMap = &pMediaCtx->pstMediaCfg->stOutput.stStreamChnMap[i];
        MEIDA_CFG_IVPS_CHN_CFG_S *pIvpsCfg = &pMediaCtx->pstMediaCfg->pIvpsChnCfg[i];
        APP_S32 s32SdkChn = (APP_S32)pMap->u32SdkChnIdx;

        if (!pIvpsCfg->stIvpsFilter[0].bChnEnable) {
            continue;
        }

        if (pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_VENC_MAIN ||
            pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_VENC_SUB) {
            s32Ret = media_venc_chn_getStreamStop(pMediaCtx, s32SdkChn);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("media_venc_chn_getStreamStop failed, chn=%d ret=0x%x", s32SdkChn, s32Ret);
                return s32Ret;
            }
        } else if (pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_JPEG) {
            s32Ret = media_jpeg_getStreamStop(pMediaCtx);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("media_jpeg_getStreamStop failed, ret=0x%x", s32Ret);
                return s32Ret;
            }
        } else if (pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_SKEL) {
            s32Ret = media_skel_ivps_chn_getFrameStop(pMediaCtx, (APP_U32)s32SdkChn);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("media_skel_ivps_chn_getFrameStop failed, chn=%d ret=0x%x", s32SdkChn, s32Ret);
                return s32Ret;
            }
        } else if (pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_IVES) {
            s32Ret = media_ives_ivps_chn_getFrameStop(pMediaCtx, (APP_U32)s32SdkChn);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("media_ives_ivps_chn_getFrameStop failed, chn=%d ret=0x%x", s32SdkChn, s32Ret);
                return s32Ret;
            }
        }
    }

    /* 2. Stop all enabled IVPS output channels */
    for (i = 0; i < pMediaCtx->pstMediaCfg->stOutput.u32IvpsChnCnt; i++) {
        MEIDA_CFG_IVPS_CHN_CFG_S *pIvpsCfg = &pMediaCtx->pstMediaCfg->pIvpsChnCfg[i];

        if (!pIvpsCfg->stIvpsFilter[0].bChnEnable) {
            continue;
        }

        s32Ret = sdk_hal_ivps_chn_stop(pMediaCtx->hIvps,
                                       pIvpsCfg->stIvpsFilter[0].s32IvpsGrp,
                                       pIvpsCfg->stIvpsFilter[0].s32IvpsChn);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_ivps_chn_stop failed, grp=%d chn=%d ret=0x%x",
                        pIvpsCfg->stIvpsFilter[0].s32IvpsGrp,
                        pIvpsCfg->stIvpsFilter[0].s32IvpsChn, s32Ret);
            return s32Ret;
        }
    }

    /* 3. Stop all enabled IVPS groups: each group must be stopped before changing pipeline attributes */
    for (u8GrpIdx = 0; u8GrpIdx < pMediaCtx->pstMediaCfg->pstIvpsArgs->u8GrpNum; u8GrpIdx++) {
        const SDK_HAL_IVPS_GRP_CFG_S *pGrp = &pMediaCtx->pstMediaCfg->pstIvpsArgs->pstSdkHalIvpsGrp[u8GrpIdx];
        if (!pGrp->bGrpEnable) {
            continue;
        }
        s32Ret = sdk_hal_ivps_stop(pMediaCtx->hIvps, pGrp->s32IvpsGrp);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_ivps_stop failed, grp=%d ret=0x%x", pGrp->s32IvpsGrp, s32Ret);
            return s32Ret;
        }
    }

    /* 4. Stop and destroy the downstream VENC/JPEG/SKEL/IVES channels; after a resolution change they must be
     *    rebuilt at the new size */
    for (i = 0; i < pMediaCtx->pstMediaCfg->stOutput.u32IvpsChnCnt; i++) {
        MEDIA_STREAM_CHN_MAP_S *pMap = &pMediaCtx->pstMediaCfg->stOutput.stStreamChnMap[i];
        MEIDA_CFG_IVPS_CHN_CFG_S *pIvpsCfg = &pMediaCtx->pstMediaCfg->pIvpsChnCfg[i];
        APP_S32 s32SdkChn = (APP_S32)pMap->u32SdkChnIdx;

        if (!pIvpsCfg->stIvpsFilter[0].bChnEnable) {
            continue;
        }

        if (pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_VENC_MAIN ||
            pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_VENC_SUB ||
            pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_JPEG) {
            s32Ret = sdk_hal_venc_stop_destroy(pMediaCtx->hVenc, s32SdkChn);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("sdk_hal_venc_stop_destroy failed, chn=%d ret=0x%x", s32SdkChn, s32Ret);
                return s32Ret;
            }
        } else if (pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_SKEL && pMediaCtx->hSkel) {
            s32Ret = sdk_hal_skel_destroy(pMediaCtx->hSkel, s32SdkChn);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("sdk_hal_skel_destroy failed, chn=%d ret=0x%x", s32SdkChn, s32Ret);
                return s32Ret;
            }
        } else if (pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_IVES && pMediaCtx->hIves) {
            s32Ret = sdk_hal_ives_md_destroy(pMediaCtx->hIves, s32SdkChn);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("sdk_hal_ives_md_destroy failed, chn=%d ret=0x%x", s32SdkChn, s32Ret);
                return s32Ret;
            }
        }
    }

    /* 5. Set the VIN rotation on all cameras; the VIN chn attr width/height are synchronized inside the HAL. */
    for (u8CamIdx = 0; u8CamIdx < pMediaCtx->pstMediaCfg->pstSensorArgs->u8CamNum; u8CamIdx++) {
        s32Ret = sdk_hal_sensor_vin_rotation(pMediaCtx->hSensor, u8CamIdx, eRotation);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_sensor_vin_rotation failed, cam=%u rot=%s ret=0x%x",
                        u8CamIdx, media_cmd_rotation_name(eRotation), s32Ret);
            return s32Ret;
        }
    }

    /* 6. Swap every enabled IVPS group filter size so the input matches the new rotation direction */
    if (APP_TRUE == bSwapSize) {
        for (u8GrpIdx = 0; u8GrpIdx < pMediaCtx->pstMediaCfg->pstIvpsArgs->u8GrpNum; u8GrpIdx++) {
            const SDK_HAL_IVPS_GRP_CFG_S *pGrp = &pMediaCtx->pstMediaCfg->pstIvpsArgs->pstSdkHalIvpsGrp[u8GrpIdx];
            if (!pGrp->bGrpEnable) {
                continue;
            }
            s32Ret = sdk_hal_ivps_swap_grp_filter_size(pMediaCtx->hIvps, pGrp->s32IvpsGrp);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("sdk_hal_ivps_swap_grp_filter_size failed, grp=%d ret=0x%x", pGrp->s32IvpsGrp, s32Ret);
                return s32Ret;
            }
        }
    }

    /* 7. Swap the IVPS output channel/filter size for each channel and apply the pipeline attributes */
    for (i = 0; i < pMediaCtx->pstMediaCfg->stOutput.u32IvpsChnCnt; i++) {
        MEIDA_CFG_IVPS_CHN_CFG_S *pIvpsCfg = &pMediaCtx->pstMediaCfg->pIvpsChnCfg[i];
        SDK_HAL_IVPS_FILTER_CFG_S stFilterCfg[SDK_HAL_IVPS_MAX_FILTER_NUM];

        if ((!pIvpsCfg->stIvpsFilter[0].bChnEnable) || (APP_TRUE != bSwapSize)) {
            continue;
        }

        media_cmd_swap_ivps_filter_size(pIvpsCfg);

        media_cmd_fill_ivps_filter_cfg(pIvpsCfg, stFilterCfg);

        /* The analysis taps must match the MD macro-block size: AX_IVES_MD_CreateChn rejects a
         * size that is not a multiple of 32 (the pre-refactor app used a 640x352 window, which
         * survives the swap as 352x640, but a sensor-aspect tap can land on 360). Round the value
         * handed to the SDK only - the cached geometry keeps the exact swapped size, otherwise the
         * rounding accumulates (SKEL 720 -> 736 would never come back on the next swap). Step 8
         * rounds the consumer config with the same rule so IVPS and its consumer still agree. */
        if ((MEIDA_IVPS_CHN_FUNC_SKEL == pIvpsCfg->stIvpsFilter[0].eFunc) ||
            (MEIDA_IVPS_CHN_FUNC_IVES == pIvpsCfg->stIvpsFilter[0].eFunc)) {
            stFilterCfg[0].u32Width  = (stFilterCfg[0].u32Width + 31u) & ~31u;
            stFilterCfg[0].u32Height = (stFilterCfg[0].u32Height + 31u) & ~31u;
        }
        s32Ret = sdk_hal_ivps_set_chnattr(pIvpsCfg->stIvpsFilter[0].s32IvpsGrp,
                                          pIvpsCfg->stIvpsFilter[0].s32IvpsChn,
                                          stFilterCfg);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_ivps_set_chnattr failed, stream=%u grp=%d chn=%d ret=0x%x",
                        i, pIvpsCfg->stIvpsFilter[0].s32IvpsGrp,
                        pIvpsCfg->stIvpsFilter[0].s32IvpsChn, s32Ret);
            return s32Ret;
        }
    }

    /* 8. Rebuild the downstream VENC/JPEG/SKEL/IVES channels at the new resolution */
    for (i = 0; i < pMediaCtx->pstMediaCfg->stOutput.u32IvpsChnCnt; i++) {
        MEDIA_STREAM_CHN_MAP_S *pMap = &pMediaCtx->pstMediaCfg->stOutput.stStreamChnMap[i];
        MEIDA_CFG_IVPS_CHN_CFG_S *pIvpsCfg = &pMediaCtx->pstMediaCfg->pIvpsChnCfg[i];
        APP_S32 s32SdkChn = (APP_S32)pMap->u32SdkChnIdx;
        APP_U32 u32Width = pIvpsCfg->stIvpsFilter[0].u32Width;
        APP_U32 u32Height = pIvpsCfg->stIvpsFilter[0].u32Height;

        if (!pIvpsCfg->stIvpsFilter[0].bChnEnable) {
            continue;
        }

        /* Same macro-block rounding as step 7: the analysis tap's consumer must be created with the
         * size the IVPS channel actually outputs, which step 7 rounded up to a multiple of 32. */
        if ((MEIDA_IVPS_CHN_FUNC_SKEL == pIvpsCfg->stIvpsFilter[0].eFunc) ||
            (MEIDA_IVPS_CHN_FUNC_IVES == pIvpsCfg->stIvpsFilter[0].eFunc)) {
            u32Width  = (u32Width + 31u) & ~31u;
            u32Height = (u32Height + 31u) & ~31u;
        }

        if (pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_VENC_MAIN ||
            pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_VENC_SUB ||
            pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_JPEG) {
            SDK_HAL_VENC_CHN_CFG_S *pVencCfg = (SDK_HAL_VENC_CHN_CFG_S *)&pMediaCtx->pstMediaCfg->pstVencArgs->pChnCfg[s32SdkChn];

            pVencCfg->u32Width  = u32Width;
            pVencCfg->u32Height = u32Height;
            s32Ret = sdk_hal_venc_creat_start(pMediaCtx->hVenc, s32SdkChn, pVencCfg);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("sdk_hal_venc_creat_start failed, chn=%d ret=0x%x", s32SdkChn, s32Ret);
                return s32Ret;
            }
        } else if (pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_SKEL && pMediaCtx->hSkel) {
            SDK_HAL_SKEL_CHN_CFG_S *pSkelCfg = (SDK_HAL_SKEL_CHN_CFG_S *)&pMediaCtx->pstMediaCfg->pstSkelArgs->pChnCfg[s32SdkChn];

            pSkelCfg->u32Width  = u32Width;
            pSkelCfg->u32Height = u32Height;
            s32Ret = sdk_hal_skel_creat(pMediaCtx->hSkel, s32SdkChn, pSkelCfg);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("sdk_hal_skel_creat failed, chn=%d ret=0x%x", s32SdkChn, s32Ret);
                return s32Ret;
            }
        } else if (pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_IVES && pMediaCtx->hIves) {
            SDK_HAL_IVES_MD_CHN_CFG_S *pIvesCfg = (SDK_HAL_IVES_MD_CHN_CFG_S *)&pMediaCtx->pstMediaCfg->pstIvesMdArgs->pChnCfg[s32SdkChn];

            pIvesCfg->u32Width  = u32Width;
            pIvesCfg->u32Height = u32Height;
            s32Ret = sdk_hal_ives_md_creat(pMediaCtx->hIves, s32SdkChn, pIvesCfg);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("sdk_hal_ives_md_creat failed, chn=%d ret=0x%x", s32SdkChn, s32Ret);
                return s32Ret;
            }
        }
    }

    /* 9. Start all enabled IVPS groups */
    for (u8GrpIdx = 0; u8GrpIdx < pMediaCtx->pstMediaCfg->pstIvpsArgs->u8GrpNum; u8GrpIdx++) {
        const SDK_HAL_IVPS_GRP_CFG_S *pGrp = &pMediaCtx->pstMediaCfg->pstIvpsArgs->pstSdkHalIvpsGrp[u8GrpIdx];
        if (!pGrp->bGrpEnable) {
            continue;
        }
        s32Ret = sdk_hal_ivps_start(pMediaCtx->hIvps, pGrp->s32IvpsGrp);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_ivps_start failed, grp=%d ret=0x%x", pGrp->s32IvpsGrp, s32Ret);
            return s32Ret;
        }
    }


    /* 10. Restart all enabled IVPS output channels */
    for (i = 0; i < pMediaCtx->pstMediaCfg->stOutput.u32IvpsChnCnt; i++) {
        MEIDA_CFG_IVPS_CHN_CFG_S *pIvpsCfg = &pMediaCtx->pstMediaCfg->pIvpsChnCfg[i];

        if (!pIvpsCfg->stIvpsFilter[0].bChnEnable) {
            continue;
        }

        s32Ret = sdk_hal_ivps_chn_start(pMediaCtx->hIvps,
                                        pIvpsCfg->stIvpsFilter[0].s32IvpsGrp,
                                        pIvpsCfg->stIvpsFilter[0].s32IvpsChn);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_ivps_chn_start failed, grp=%d chn=%d ret=0x%x",
                        pIvpsCfg->stIvpsFilter[0].s32IvpsGrp,
                        pIvpsCfg->stIvpsFilter[0].s32IvpsChn, s32Ret);
            return s32Ret;
        }
    }

    /* 11. Resume the stream/frame fetch threads of all enabled channels */
    for (i = 0; i < pMediaCtx->pstMediaCfg->stOutput.u32IvpsChnCnt; i++) {
        MEDIA_STREAM_CHN_MAP_S *pMap = &pMediaCtx->pstMediaCfg->stOutput.stStreamChnMap[i];
        MEIDA_CFG_IVPS_CHN_CFG_S *pIvpsCfg = &pMediaCtx->pstMediaCfg->pIvpsChnCfg[i];
        APP_S32 s32SdkChn = (APP_S32)pMap->u32SdkChnIdx;

        if (!pIvpsCfg->stIvpsFilter[0].bChnEnable) {
            continue;
        }

        if (pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_VENC_MAIN ||
            pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_VENC_SUB) {
            SDK_HAL_VENC_CHN_CFG_S *pVencCfg = (SDK_HAL_VENC_CHN_CFG_S *)&pMediaCtx->pstMediaCfg->pstVencArgs->pChnCfg[s32SdkChn];
            APP_U32 u32Slot = 0;
            for (u32Slot = 0; u32Slot < MEDIA_VENC_CHN_NUM; u32Slot++) {
                if (!pMediaCtx->stVencChnThreads[u32Slot].bUsed) break;
            }
            if (u32Slot >= MEDIA_VENC_CHN_NUM) {
                APP_LOG_ERR("No free VENC thread slot");
                return APP_ERR_INVALID_PARAM;
            }
            s32Ret = media_venc_chn_getStreamStart(pMediaCtx, &pMediaCtx->stVencChnThreads[u32Slot], pVencCfg);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("media_venc_chn_getStreamStart failed, chn=%d ret=0x%x", s32SdkChn, s32Ret);
                return s32Ret;
            }
        } else if (pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_JPEG) {
            s32Ret = media_jpeg_getStreamStart(pMediaCtx);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("media_jpeg_getStreamStart failed, ret=0x%x", s32Ret);
                return s32Ret;
            }
        } else if (pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_SKEL) {
            APP_U32 u32Slot = 0;
            for (u32Slot = 0; u32Slot < MEDIA_SKEL_CHN_NUM; u32Slot++) {
                if (!pMediaCtx->stSkelChnThreads[u32Slot].bUsed) break;
            }
            if (u32Slot >= MEDIA_SKEL_CHN_NUM) {
                APP_LOG_ERR("No free SKEL thread slot");
                return APP_ERR_INVALID_PARAM;
            }
            s32Ret = media_skel_ivps_chn_getFrameStart(pMediaCtx, &pMediaCtx->stSkelChnThreads[u32Slot],
                                                        (APP_U32)s32SdkChn,
                                                        pIvpsCfg->stIvpsFilter[0].s32IvpsGrp,
                                                        pIvpsCfg->stIvpsFilter[0].s32IvpsChn);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("media_skel_ivps_chn_getFrameStart failed, chn=%d ret=0x%x", s32SdkChn, s32Ret);
                return s32Ret;
            }
        } else if (pIvpsCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_IVES) {
            const SDK_HAL_IVES_MD_CHN_CFG_S *pMdCfg = NULL;
            for (APP_U32 k = 0; k < pMediaCtx->pstMediaCfg->stOutput.u32IvesMdChnCnt; k++) {
                if (pMediaCtx->pstMediaCfg->pstIvesMdArgs->pChnCfg[k].mdChn == s32SdkChn) {
                    pMdCfg = &pMediaCtx->pstMediaCfg->pstIvesMdArgs->pChnCfg[k];
                    break;
                }
            }
            if (!pMdCfg) {
                APP_LOG_ERR("IVES MD config not found for chn=%d", s32SdkChn);
                return APP_ERR_INVALID_PARAM;
            }
            APP_U32 u32Slot = 0;
            for (u32Slot = 0; u32Slot < MEDIA_IVES_CHN_NUM; u32Slot++) {
                if (!pMediaCtx->stIvesChnThreads[u32Slot].bUsed) break;
            }
            if (u32Slot >= MEDIA_IVES_CHN_NUM) {
                APP_LOG_ERR("No free IVES thread slot");
                return APP_ERR_INVALID_PARAM;
            }
            s32Ret = media_ives_ivps_chn_getFrameStart(pMediaCtx, &pMediaCtx->stIvesChnThreads[u32Slot],
                                                        (APP_U32)s32SdkChn,
                                                        pIvpsCfg->stIvpsFilter[0].s32IvpsGrp,
                                                        pIvpsCfg->stIvpsFilter[0].s32IvpsChn, pMdCfg);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("media_ives_ivps_chn_getFrameStart failed, chn=%d ret=0x%x", s32SdkChn, s32Ret);
                return s32Ret;
            }
        }
    }

    pMediaCtx->eCurRotation = eRotation;
    APP_LOG("[OK] SwitchRot: rot=%s done", media_cmd_rotation_name(eRotation));

    return APP_SUCCESS;
}



/**
 * @brief Switch the Sensor HDR/SDR mode at runtime.
 *
 * @param[in] pMediaCtx  Media context.
 * @param[in] u8CamIdx   Camera index.
 * @param[in] u8Mode     Target mode: 1=SDR, 2=HDR.
 *
 * @return APP_SUCCESS on success (also when the mode is unchanged); APP_ERR_* on failure.
 *
 * @note Processing flow:
 *       1. Check whether the target mode changed;
 *       2. Call sdk_hal_sensor_setattr to perform the internal
 *          teardown -> change configuration -> attr_sync -> setup;
 *       3. Update the media-layer local Camera context accordingly.
 *
 * @note The sensor bitstream is interrupted during the switch; HAL takes the lock internally, so the caller needs none.
 */
APP_S32 media_cmd_switchSHdr(MEDIA_CONTEXT_S *pMediaCtx, APP_U8 u8CamIdx, APP_U8 u8Mode)
{
    /*============================================================================
     * Local variable definitions
     *============================================================================*/
    APP_S32                  s32Ret         = APP_SUCCESS;
    const SDK_HAL_SENSOR_CFG_S *pCamera       = NULL;
    SDK_HAL_SENSOR_ATTR_S   stSensorAttr   = {0};
    /*============================================================================
     * Step 1: Validate the arguments and check whether the target mode changed
     *============================================================================*/

    /* 1.1 Validate: camera count and index range, only mode 1/2 allowed */
    SAMPLE_CHECK((!pMediaCtx), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pMediaCtx->hSensor), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((pMediaCtx->pstComCfgIni->u8CamCnt == 0 ||
                  pMediaCtx->pstComCfgIni->u8CamCnt > APP_MAX_CAMERA_NUM), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((u8CamIdx >= pMediaCtx->pstComCfgIni->u8CamCnt), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((u8Mode != 1 && u8Mode != 2), APP_ERR_INVALID_PARAM);

    /* 1.2 Take the configuration context of the camera (current mode and tuning bin) */
    pCamera = &pMediaCtx->pstMediaCfg->pstSensorArgs->pstSensorCfg[u8CamIdx];
    SAMPLE_CHECK((!pCamera), APP_ERR_POINTER_INVALID);

    /* 1.3 Return directly when the mode is unchanged, avoiding a pointless rebuild */
    if ((APP_S32)pCamera->stSensorAttr.eSnsMode == (APP_S32)u8Mode) {
        APP_LOG("switch_hdr skip, camera %u already mode=%u", u8CamIdx, u8Mode);
        return APP_SUCCESS;
    }

    /* 1.4 A single sensor cannot change mode inside a hardware-synchronised group: with sync_mode
     * PWM/GPIO every sensor times its frames from the shared sync source, so reopening just this
     * one breaks the group cadence and any consumer that matches frames across cameras stalls.
     * Measured on AX650 with 8x og02c10 and sync_mode=2: switch_hdr returned OK but the grid
     * canvas VENC froze (loop stopped, timeout climbing) until the camera was switched back.
     * Reject before touching the sensor so the running pipeline is untouched. */
    if (COM_CFG_SYNC_MODE_NONE != pMediaCtx->pstComCfgIni->s32SyncMode) {
        APP_LOG_ERR("switch_hdr not supported while multi-camera sync is active "
                    "(sync_mode=%d): a per-sensor mode change breaks the shared sync group",
                    pMediaCtx->pstComCfgIni->s32SyncMode);
        return APP_ERR_INVALID_PARAM;
    }

    APP_LOG("SwitchHdr: camera=%u mode=%d -> %d", u8CamIdx,
            (APP_S32)pCamera->stSensorAttr.eSnsMode, u8Mode);

    /*============================================================================
     * Step 2: Let SDK HAL perform teardown -> change configuration -> attr_sync -> setup
     *============================================================================*/
    stSensorAttr.u8SensorMode    = u8Mode;
    /* settingIndex need not be specified here: sdk_hal_sensor_cfg_to_ax_camera selects
     * between sdrSettingIndex / hdrSettingIndex automatically from eSnsMode */
    s32Ret = sdk_hal_sensor_setattr(pMediaCtx->hSensor, u8CamIdx, &stSensorAttr);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("sdk_hal_sensor_setattr failed, cam=%u ret=0x%x", u8CamIdx, s32Ret);
        return s32Ret;
    }

    /*============================================================================
     * Step 3: Read back from the sensor handle and sync the media-layer Camera context
     *============================================================================*/
    s32Ret = sdk_hal_sensor_get_camera_cfg(pMediaCtx->hSensor, u8CamIdx, (SDK_HAL_SENSOR_CFG_S *)pCamera);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("sdk_hal_sensor_get_camera_cfg failed, cam=%u ret=0x%x", u8CamIdx, s32Ret);
    }

    APP_LOG("[OK] SwitchHdr: camera=%u mode=%d", u8CamIdx, u8Mode);

    return APP_SUCCESS;
}



/**
 * @brief Get the readable name of an image format.
 *
 * @param[in] eFmt  Image format enum.
 *
 * @return Format name string; an unknown format returns "UNKNOWN(<value>)".
 *
 * @note The unknown-format branch uses a function static buffer, so the return value is not reentrant and not
 *       valid across calls; it is suitable only for immediate printing.
 */
/**
 * @brief Resolve a neutral configuration value to the platform-effective one via SDK HAL.
 *
 * L2 stores neutral values (AUTO/-1 etc.); status output uses this single entry so it never
 * needs to read platform caps directly.
 */
static APP_U32 media_cmd_query_effective(SDK_HAL_QUERY_E eItem, APP_U32 u32NeutralValue)
{
    APP_U32 u32RealValue = u32NeutralValue;

    if (APP_SUCCESS != sdk_hal_base_query(eItem, u32NeutralValue, &u32RealValue)) {
        return u32NeutralValue;
    }
    return u32RealValue;
}

static const APP_CHAR *media_cmd_get_img_format(SDK_HAL_PIXEL_FORMAT_E eFmt)
{
    switch (eFmt) {
        case SDK_HAL_PIXEL_FORMAT_YUV420_PLANAR:                return "YUV420_PLANAR";
        case SDK_HAL_PIXEL_FORMAT_YUV420_PLANAR_VU:             return "YUV420_PLANAR_VU";
        case SDK_HAL_PIXEL_FORMAT_YUV420_SEMIPLANAR:            return "YUV420_SEMIPLANAR(NV12)";
        case SDK_HAL_PIXEL_FORMAT_YUV420_SEMIPLANAR_VU:         return "YUV420_SEMIPLANAR_VU(NV21)";
        case SDK_HAL_PIXEL_FORMAT_YUV422_PLANAR:                return "YUV422_PLANAR";
        case SDK_HAL_PIXEL_FORMAT_YUV422_SEMIPLANAR:            return "YUV422_SEMIPLANAR";
        case SDK_HAL_PIXEL_FORMAT_BAYER_RAW_8BPP:               return "BAYER_RAW_8BPP";
        case SDK_HAL_PIXEL_FORMAT_BAYER_RAW_10BPP:              return "BAYER_RAW_10BPP";
        case SDK_HAL_PIXEL_FORMAT_BAYER_RAW_12BPP:              return "BAYER_RAW_12BPP";
        case SDK_HAL_PIXEL_FORMAT_BAYER_RAW_14BPP:              return "BAYER_RAW_14BPP";
        case SDK_HAL_PIXEL_FORMAT_BAYER_RAW_16BPP:              return "BAYER_RAW_16BPP";
        default: {
            static APP_CHAR szTmp[32];
            snprintf(szTmp, sizeof(szTmp), "UNKNOWN(%d)", (APP_S32)eFmt);
            return szTmp;
        }
    }
}

/**
 * @brief Print the running status.
 *
 * @param[in] pMediaCtx  Media context.
 * @param[in] nClientFd  Client socket descriptor.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note The output contains, in order:
 *       1. IVPS channel information (resolution, group number, downstream service module);
 *       2. service thread states (VENC/JPEG/IVES/SKEL/AUDIO);
 *       3. VIN output channel resolutions;
 *       4. public/private VB pool information;
 *       5. the bitstream channel bridge map (cam-dev-pipe-chn-ivpsgrp-ivpschn-downstream);
 *       6. Sensor information (HDR/SDR mode, frame rate);
 *       7. a multi-camera PTS sync snapshot (main stream PTS modulo the frame period, comparing the phase deviation);
 *       8. multi-display: grid stitch input PTS consistency, dropped round count and sync result;
 *       9. IMU configuration, run state, capture statistics and timestamp alignment information;
 *      10. Wireless Sync (TSF) configuration, lifecycle state, pulse/reference/fault counters and diagnosis.
 *
 * @note Everything is assembled into an 8KB stack buffer and sent in one shot, with a forced truncation at the end when too long.
 */
APP_S32 media_cmd_printStatus(MEDIA_CONTEXT_S *pMediaCtx, APP_S32 nClientFd)
{
    APP_CHAR szBuf[8192] = {0};
    size_t nOff = 0;

    SAMPLE_CHECK((!pMediaCtx), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pMediaCtx->pstMediaCfg->pIvpsChnCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((pMediaCtx->pstMediaCfg->stOutput.u32IvpsChnCnt > MEDIA_IVPS_CHN_NUM), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((nClientFd < 0), APP_ERR_INVALID_PARAM);

    (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, "=============== Status ===============\n");

    /*============================================================================
     * 1. IVPS channel information: resolution, group number, downstream service module
     *============================================================================*/
    (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, "--- STREAM Channels (media level chn) ---\n");
    media_cmd_printStreamChnMap(pMediaCtx, szBuf, sizeof(szBuf), &nOff);

    /*============================================================================
     * 2. Service thread states
     *============================================================================*/
    (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, "--- Threads ---\n");

    /* VENC output per channel: only occupied slots are printed */
    for (APP_U32 i = 0; i < MEDIA_VENC_CHN_NUM; i++) {
        const MEDIA_VENC_CHN_THREAD_S *pT = &pMediaCtx->stVencChnThreads[i];
        if (!pT->bUsed) continue;
        (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                "  %-20s %-8s loop=%-10llu fail=%-10llu timeout=%-10llu\n",
                "VENC_CHN", pT->bRunning ? "RUNNING" : "STOPPED",
                (APP_U64)pT->u64LoopCount,
                (APP_U64)pT->u64FailCount,
                (APP_U64)pT->u64TimeOutCount);
    }

    /* JPEG batch fetch thread: shows CAPTURING when dumpjpeg is triggered */
    {
        const APP_CHAR *pJpegStatus = pMediaCtx->stJpegThread.bRunning
            ? (pMediaCtx->stCmd.bDumpJpeg ? "CAPTURING" : "RUNNING") : "STOPPED";
        (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                "  %-20s %-8s loop=%-10llu fail=%-10llu timeout=%-10llu\n",
                "JPEG", pJpegStatus,
                (APP_U64)pMediaCtx->stJpegThread.u64LoopCount,
                (APP_U64)pMediaCtx->stJpegThread.u64FailCount,
                (APP_U64)pMediaCtx->stJpegThread.u64TimeOutCount);
    }

    /* On-demand JPEG snapshot thread: READY means the thread is ready for triggering */
    {
        const MEDIA_JPEG_MANUAL_THREAD_S *pT = &pMediaCtx->stJpegManualThread;
        (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                "  %-20s %-8s done=%-10llu fail=%-10llu\n",
                "JPEG_MANUAL", pT->bRunning ? "READY" : "STOPPED",
                (APP_U64)pT->u64Done, (APP_U64)pT->u64Fail);
    }

    /* IVES motion detection output per channel */
    for (APP_U32 i = 0; i < MEDIA_IVES_CHN_NUM; i++) {
        const MEDIA_IVES_CHN_THREAD_S *pT = &pMediaCtx->stIvesChnThreads[i];
        if (!pT->bUsed) continue;
        (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                "  %-20s %-8s loop=%-10llu fail=%-10llu timeout=%-10llu\n",
                "IVES_CHN", pT->bRunning ? "RUNNING" : "STOPPED",
                (APP_U64)pT->u64LoopCount,
                (APP_U64)pT->u64FailCount,
                (APP_U64)pT->u64TimeOutCount);
    }

    /* SKEL inference output per channel */
    for (APP_U32 i = 0; i < MEDIA_SKEL_CHN_NUM; i++) {
        const MEDIA_SKEL_CHN_THREAD_S *pT = &pMediaCtx->stSkelChnThreads[i];
        if (!pT->bUsed) continue;
        (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                "  %-20s %-8s loop=%-10llu fail=%-10llu timeout=%-10llu\n",
                "SKEL_CHN", pT->bRunning ? "RUNNING" : "STOPPED",
                (APP_U64)pT->u64LoopCount,
                (APP_U64)pT->u64FailCount,
                (APP_U64)pT->u64TimeOutCount);
    }

    /* Audio AI capture thread */
    (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
            "  %-20s %-8s loop=%-10llu fail=%-10llu timeout=%-10llu\n",
            "AUDIO", pMediaCtx->stAudioThread.bRunning ? "RUNNING" : "STOPPED",
            (APP_U64)pMediaCtx->stAudioThread.u64LoopCount,
            (APP_U64)pMediaCtx->stAudioThread.u64FailCount,
            (APP_U64)pMediaCtx->stAudioThread.u64TimeOutCount);

    /*============================================================================
     * 3. VIN output channel resolutions
     *============================================================================*/
    (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, "--- VIN ---\n");
    (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, "  Rotation: %s\n", media_cmd_rotation_name(pMediaCtx->eCurRotation));
    for (APP_U32 i = 0; i < pMediaCtx->pstComCfgIni->u8CamCnt && i < APP_MAX_CAMERA_NUM; i++) {
        const SDK_HAL_SENSOR_CFG_S *pCam = &pMediaCtx->pstMediaCfg->pstSensorArgs->pstSensorCfg[i];
        (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                "  CAMERA%u: pipe=%u dev=%u rx=%u res=%dx%d fps=%.2f\n",
                i, pCam->stSensorAttr.u32PipeId, pCam->stSensorAttr.u32DevId, pCam->stSensorAttr.u32RxDev,
                pCam->stSensorAttr.u32Width, pCam->stSensorAttr.u32Height,
                pCam->stSensorAttr.fFrameRate);
    }

    /*============================================================================
     * 4. Public VB pool information: block size, count, cache, resolution, format, compression mode
     *============================================================================*/
    (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, "--- Public VB Pools ---\n");
    if (pMediaCtx->pstMediaCfg->pstPublicPoolArgs->pPoolCfg) {
        for (APP_U32 i = 0; i < pMediaCtx->pstMediaCfg->stOutput.u32PublicPoolCnt; i++) {
            const SDK_HAL_VB_POOL_CFG_S *pCfg = &pMediaCtx->pstMediaCfg->pstPublicPoolArgs->pPoolCfg[i];
            const APP_CHAR *pCompress = "NONE";
            switch (media_cmd_query_effective(SDK_HAL_QUERY_COMPRESS_MODE, (APP_U32)pCfg->enCompressMode)) {
                case SDK_HAL_COMPRESS_MODE_NONE:      pCompress = "NONE";     break;
                case SDK_HAL_COMPRESS_MODE_LOSSLESS:  pCompress = "LOSSLESS"; break;
                case SDK_HAL_COMPRESS_MODE_LOSSY:     pCompress = "LOSSY";    break;
                default: break;
            }
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  %-20s %-5dx%-5d stride=%-5d fmt=%-30s blkCnt=%-5u compress=%-10s VinLowMemMode=%u\n",
                    pCfg->szPoolName, pCfg->u32Width, pCfg->u32Height,
                    pCfg->u32WidthStride, media_cmd_get_img_format(pCfg->nFmt), pCfg->u32BlkCnt,
                    pCompress, pCfg->u32VinLowMemMode);
        }
    }
    /* Hardware floorplan: the actual common pool layout reported by the SDK */
    {
        SDK_HAL_POOL_HW_INFO_S astHwPool[SDK_HAL_MAX_HW_POOL_NUM];
        APP_U32 u32HwPoolCnt = 0;
        if (APP_SUCCESS == sdk_hal_base_queryHwPools(astHwPool, SDK_HAL_MAX_HW_POOL_NUM, &u32HwPoolCnt)) {
            for (APP_U32 i = 0; i < u32HwPoolCnt; i++) {
                const SDK_HAL_POOL_HW_INFO_S *pCfg = &astHwPool[i];
                if (APP_TRUE != pCfg->bUsed) continue;
                const APP_CHAR *pCache = (APP_TRUE == pCfg->bCached) ? "CACHED" : "NONCACHE";
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        "  %-20s BlkSize=%-10llu BlkCnt=%-5u Meta=%-10llu Cache=%-10s Merge=%d\n",
                        "HW_POOL", (APP_U64)pCfg->u64BlkSize, pCfg->u32BlkCnt,
                        (APP_U64)pCfg->u64MetaSize, pCache, (APP_S32)pCfg->s32MergeMode);
            }
        }
    }

    /*============================================================================
     * 5. VIN RAW private pool information
     *============================================================================*/
    (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, "--- VIN RAW Private Pools ---\n");
    if (pMediaCtx->pstMediaCfg->pstPrivatePoolArgs->pPoolCfg &&
        pMediaCtx->pstMediaCfg->pstPrivatePoolArgs->u8PoolCfgCnt > 0) {
        APP_U8 u8Cnt = pMediaCtx->pstMediaCfg->pstPrivatePoolArgs->u8PoolCfgCnt;
        for (APP_U32 i = 0; i < u8Cnt; i++) {
            const SDK_HAL_VB_POOL_CFG_S *pCfg = &pMediaCtx->pstMediaCfg->pstPrivatePoolArgs->pPoolCfg[i];
            if (pCfg->u32Width == 0 || pCfg->u32Height == 0) continue;
            const APP_CHAR *pCompress = "NONE";
            switch (media_cmd_query_effective(SDK_HAL_QUERY_COMPRESS_MODE, (APP_U32)pCfg->enCompressMode)) {
                case SDK_HAL_COMPRESS_MODE_NONE:      pCompress = "NONE";     break;
                case SDK_HAL_COMPRESS_MODE_LOSSLESS:  pCompress = "LOSSLESS"; break;
                case SDK_HAL_COMPRESS_MODE_LOSSY:     pCompress = "LOSSY";    break;
                default: break;
            }
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  %-20s %-5dx%-5d stride=%-5d fmt=%-30s blkCnt=%-5u compress=%-10s VinLowMemMode=%u\n",
                    pCfg->szPoolName, pCfg->u32Width, pCfg->u32Height,
                    pCfg->u32WidthStride, media_cmd_get_img_format(pCfg->nFmt), pCfg->u32BlkCnt,
                    pCompress, pCfg->u32VinLowMemMode);
        }
    } else {
        (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, "  (none - online SDR direct)\n");
    }

    /*============================================================================
     * 6. Sensor information: HDR/SDR mode, count, index
     *============================================================================*/
    (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, "--- Sensor ---\n");
    {
        APP_U32 nCamCnt = pMediaCtx->pstComCfgIni->u8CamCnt;
        if (nCamCnt > APP_MAX_CAMERA_NUM) nCamCnt = APP_MAX_CAMERA_NUM;
        (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                "  CameraCount: %u  MultiCam: %s\n",
                nCamCnt, (pMediaCtx->pstComCfgIni->u8CamCnt > 1) ? "YES" : "NO");
        for (APP_U32 i = 0; i < nCamCnt; i++) {
            const SDK_HAL_SENSOR_CFG_S *pCam = &pMediaCtx->pstMediaCfg->pstSensorArgs->pstSensorCfg[i];
            {
                const APP_CHAR *pBin = (SDK_HAL_SNS_LINEAR_MODE == pCam->stSensorAttr.eSnsMode)
                    ? pCam->stSensorAttr.strSdrTuningBin
                    : pCam->stSensorAttr.strHdrTuningBin;
                if (!pBin[0])
                    continue;
            }
            const APP_CHAR *pMode = (pCam->stSensorAttr.eSnsMode == SDK_HAL_SNS_HDR_2X_MODE) ? "HDR" : "SDR";
            const APP_CHAR *pOutput = (pCam->stSensorAttr.eSnsMode == SDK_HAL_SNS_HDR_2X_MODE) ? "HDR(1)" : "NORMAL(0)";
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  CAMERA%u: pipe=%u dev=%u mode=%s rx=%u fps=%.2f\n",
                    i, pCam->stSensorAttr.u32PipeId, pCam->stSensorAttr.u32DevId, pMode,
                    pCam->stSensorAttr.u32RxDev, pCam->stSensorAttr.fFrameRate);
            APP_U32 u32ActiveSetting = (pCam->stSensorAttr.eSnsMode == SDK_HAL_SNS_LINEAR_MODE)
                                   ? pCam->stSensorAttr.u32SdrSettingIndex
                                   : pCam->stSensorAttr.u32HdrSettingIndex;
            /* Derived here rather than cached: the rate that applies is the ini value the current
             * mode indexes, the same rule cfg_to_ax_camera() programs. */
            APP_U32 u32ActiveRate = (pCam->stSensorAttr.eSnsMode == SDK_HAL_SNS_LINEAR_MODE)
                                   ? pCam->stMipiAttr.u32SdrDataRate
                                   : pCam->stMipiAttr.u32HdrDataRate;
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "           output=%s dr=%uMbps lane=%u setting=%u (sdr=%u, hdr=%u)\n",
                    pOutput, u32ActiveRate,
                    (APP_U32)pCam->stMipiAttr.eLaneNum,
                    u32ActiveSetting,
                    pCam->stSensorAttr.u32SdrSettingIndex,
                    pCam->stSensorAttr.u32HdrSettingIndex);
            {
                const APP_CHAR *pBin = (SDK_HAL_SNS_LINEAR_MODE == pCam->stSensorAttr.eSnsMode)
                    ? pCam->stSensorAttr.strSdrTuningBin
                    : pCam->stSensorAttr.strHdrTuningBin;
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        "           tuning=%s\n",
                        pBin[0] ? pBin : "(null)");
            }
        }
    }

    /*============================================================================
     * 7. Multi-camera PTS sync snapshot
     *
     * Main stream PTS comes from VIN SOF. With hardware sync all channel PTS values fall on the same frame-period grid,
     * with a fixed us-level sampling offset allowed per channel. Frame indices are not compared; instead the PTS modulo
     * the frame period (phase) is compared: dropped frames, startup offsets and different frame indices do not affect the verdict.
     *============================================================================*/
    /* 7.x Platform policy: L2 stores neutral values; resolve them through SDK HAL for display. */
    (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, "--- Platform policy (effective) ---\n");
    {
        const APP_U32 u32Cmp = media_cmd_query_effective(SDK_HAL_QUERY_COMPRESS_MODE,
                                                         (APP_U32)SDK_HAL_COMPRESS_MODE_AUTO);
        const APP_U32 u32Fbc = media_cmd_query_effective(SDK_HAL_QUERY_FBC_POLICY,
                                                         (APP_U32)SDK_HAL_FBC_POLICY_AUTO);
        const APP_U32 u32Link = media_cmd_query_effective(SDK_HAL_QUERY_LINK_MEMORY_MODE, 0);
        const APP_U32 u32Ring = media_cmd_query_effective(SDK_HAL_QUERY_LINK_RING_LINES, 0);

        (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                "  VIN compress   : %s (auto)\n",
                (SDK_HAL_COMPRESS_MODE_LOSSY == u32Cmp) ? "LOSSY" : "NONE");
        (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                "  IVPS FBC       : %s (auto)\n", u32Fbc ? "ON" : "OFF");
        (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                "  Link memory    : %s, ring=%u lines\n",
                (SDK_HAL_LINK_MEMORY_LOW == u32Link) ? "LOW" : "FULL", u32Ring);
    }

    (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, "--- VENC PTS Sync ---\n");
    {
        APP_U32 u32Fps      = pMediaCtx->pstComCfgIni->u32SyncFps ?
                             pMediaCtx->pstComCfgIni->u32SyncFps : 30U;
        APP_U32 u32PeriodUs = 1000000U / u32Fps;
        APP_U32 u32MainChn  = pMediaCtx->pstComCfgIni->u8CamCnt;
        APP_U64 u64MinMod   = 0;
        APP_U64 u64MaxMod   = 0;
        APP_U32 u32Valid    = 0;
        APP_U32 i;

        if (u32MainChn > APP_MAX_CAMERA_NUM) {
            u32MainChn = APP_MAX_CAMERA_NUM;
        }
        (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                "  period=%uus tolerance=%uus (compare PTS modulo period, not frame index)\n",
                u32PeriodUs, MEDIA_CMD_PTS_SYNC_TOL_US);

        for (i = 0; i < u32MainChn && i < APP_VENC_CHN_NUM; i++) {
            APP_U64 u64Pts = pMediaCtx->au64LastVencPtsUs[i];
            APP_U64 u64Mod;

            if (0 == u64Pts) {
                continue;
            }
            u64Mod = u64Pts % u32PeriodUs;
            if (0 == u32Valid || u64Mod < u64MinMod) {
                u64MinMod = u64Mod;
            }
            if (0 == u32Valid || u64Mod > u64MaxMod) {
                u64MaxMod = u64Mod;
            }
            u32Valid++;
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  chn%u  pts=%lluus  mod=%lluus\n",
                    i, (APP_U64)u64Pts, (APP_U64)u64Mod);
        }

        if (u32Valid >= 2) {
            APP_U64 u64Spread = u64MaxMod - u64MinMod;

            /* PTS phase wraps near the 0/period boundary, so take the smaller wrapped difference */
            if (u64Spread > (APP_U64)u32PeriodUs / 2) {
                u64Spread = (APP_U64)u32PeriodUs - u64Spread;
            }
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  RESULT : spread=%lluus, %s (%u channel(s))\n",
                    (APP_U64)u64Spread,
                    (u64Spread <= MEDIA_CMD_PTS_SYNC_TOL_US) ? "SYNCED" : "NOT SYNCED",
                    u32Valid);
        } else {
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  RESULT : insufficient channels yet (%u)\n", u32Valid);
        }
    }

    /*============================================================================
     * 8. multi-display: grid stitch input PTS consistency and dropped frame statistics
     *
     * Before composing, the grid thread checks the PTS of all video tap frames: when the maximum deviation exceeds
     * MEDIA_GRIDDISP_PTS_TOL_US (default 100us) the round is dropped and frames are fetched again.
     * This outputs the check count, dropped count and the latest/historical maximum deviation.
     *============================================================================*/
    (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, "--- multi-display ---\n");
    {
        const MEDIA_GRIDDISP_THREAD_S *pT = &pMediaCtx->stGridDispThread;

        if (!pMediaCtx->pstComCfgIni->bMultiGrideDisplay) {
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  State   : DISABLED (ini multiGrideDisplay enable=0)\n");
        } else if (!pT->bRunning) {
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  State   : STOPPED taps=%u venc_chn=%d\n",
                    pT->u32TapNum, pT->s32VencChn);
        } else {
            const APP_CHAR *pszResult = "N/A";
            APP_U64 u64Spread = pT->u64PtsLastSpreadUs;
            APP_BOOL bPtsCheck = (COM_CFG_SYNC_MODE_NONE != pMediaCtx->pstComCfgIni->s32SyncMode);

            if (bPtsCheck && pT->u64PtsCheckCount > 0) {
                pszResult = (u64Spread <= MEDIA_GRIDDISP_PTS_TOL_US) ? "SYNCED" : "OUT_OF_SYNC";
            }

            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  State   : RUNNING taps=%u venc_chn=%d pts_tol=%uus\n",
                    pT->u32TapNum, pT->s32VencChn, (APP_U32)MEDIA_GRIDDISP_PTS_TOL_US);
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  Compose : loop=%llu fail=%llu timeout=%llu\n",
                    (APP_U64)pT->u64LoopCount, (APP_U64)pT->u64FailCount,
                    (APP_U64)pT->u64TimeOutCount);
            if (bPtsCheck) {
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        "  PTS     : checked=%llu drop_rounds=%llu last_spread=%lluus max_spread=%lluus\n",
                        (APP_U64)pT->u64PtsCheckCount, (APP_U64)pT->u64PtsDropCount,
                        (APP_U64)pT->u64PtsLastSpreadUs, (APP_U64)pT->u64PtsMaxSpreadUs);
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        "  PickSpread: last=%lluus max=%lluus (frames actually composed)\n",
                        (APP_U64)pT->u64PickSpreadUs, (APP_U64)pT->u64PickSpreadMaxUs);
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        "  DropSpread: min=%lluus max=%lluus\n",
                        (APP_U64)pT->u64DropSpreadMinUs,
                        (APP_U64)pT->u64DropSpreadMaxUs);
                /* Spread histogram of the dropped rounds, in frame periods. */
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        "  DropHist  : <0.5f=%u 1f=%u 2f=%u 3f=%u 4-5f=%u 6-9f=%u 10-99f=%u >=100f=%u\n",
                        (APP_U32)pT->au32DropSpreadBucket[0], (APP_U32)pT->au32DropSpreadBucket[1],
                        (APP_U32)pT->au32DropSpreadBucket[2], (APP_U32)pT->au32DropSpreadBucket[3],
                        (APP_U32)pT->au32DropSpreadBucket[4], (APP_U32)pT->au32DropSpreadBucket[5],
                        (APP_U32)pT->au32DropSpreadBucket[6], (APP_U32)pT->au32DropSpreadBucket[7]);
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        "  Jump    : count=%llu max=%lluus tol=%lluus\n",
                        (APP_U64)pT->u64PtsJumpCount, (APP_U64)pT->u64PtsJumpMaxUs,
                        (APP_U64)MEDIA_GRIDDISP_PTS_JUMP_US);
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        "  VizLag  : last=%lluus max=%lluus (stereo tile vs tap group)\n",
                        (APP_U64)pMediaCtx->stStereoThread.u64VizLagUs,
                        (APP_U64)pMediaCtx->stStereoThread.u64VizLagMaxUs);
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        "  LagLine : ring=%u fill_skip=%llu tile_skip=%llu "
                        "res=%lluus res_max=%lluus tol=%uus\n",
                        (APP_U32)pT->u32LagCap,
                        (APP_U64)pT->u64LagSkip,
                        (APP_U64)pMediaCtx->stStereoThread.u64TileSkip,
                        (APP_U64)pT->u64LagResidualUs,
                        (APP_U64)pT->u64LagResidualMaxUs,
                        (APP_U32)MEDIA_GRIDDISP_TILE_PTS_TOL_US);
                /* d_tile_canvas is the alignment verdict.  The depth deltas are
                 * sampled at different instants (composer ~30fps, depth consumer
                 * ~28fps), so one frame period of gap there is expected. */
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        "  Pts     : canvas=%lluus stereo=%lluus depth=%lluus "
                        "d_tile_canvas=%lldus d_stereo_depth=%lldus d_depth_canvas=%lldus\n",
                        (APP_U64)pMediaCtx->u64GridScenePtsUs,
                        (APP_U64)pMediaCtx->u64StereoTilePtsUs,
                        (APP_U64)pMediaCtx->stStereoThread.u64LastDepthPtsUs,
                        (long long)pMediaCtx->s64TileCanvasDeltaUs,
                        (long long)((long long)pMediaCtx->u64StereoTilePtsUs
                                    - (long long)pMediaCtx->stStereoThread.u64LastDepthPtsUs),
                        (long long)((long long)pMediaCtx->stStereoThread.u64LastDepthPtsUs
                                    - (long long)pMediaCtx->u64GridScenePtsUs));
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        "  RESULT  : %s (%u-way, last spread=%lluus)\n",
                        pszResult, pT->u32TapNum, (APP_U64)u64Spread);
            } else {
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        "  PTS     : disabled (sync_mode=0, multi-cam sync not enabled)\n");
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        "  RESULT  : N/A (PTS check requires sync_mode=2/3)\n");
            }
            /* Frame-rate evaluation over the last completed window, per tap and for the composed output.
             * avg = frames / span; min/max come from the longest/shortest inter-frame period, so a single
             * delayed or duplicated frame shows up instead of being averaged away. */
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  FPS     : last %llus window (avg from frames/span, min/max from period extremes)\n",
                    (APP_U64)(MEDIA_GRIDDISP_FPS_WINDOW_US / 1000000ULL));
            {
                APP_U32 u32Idx;

                for (u32Idx = 0; u32Idx < pT->u32TapNum && u32Idx < MEDIA_GRIDDISP_MAX_TILE; u32Idx++) {
                    const MEDIA_FPS_WINDOW_S *pW = &pT->astFpsLast[u32Idx];
                    double dAvg = (pW->u64SpanUs > 0) ?
                                  (double)pW->u32Frames * 1000000.0 / (double)pW->u64SpanUs : 0.0;
                    double dMin = (pW->u32DtMaxUs > 0) ? 1000000.0 / (double)pW->u32DtMaxUs : 0.0;
                    double dMax = (pW->u32DtMinUs > 0) ? 1000000.0 / (double)pW->u32DtMinUs : 0.0;

                    (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                            "    tap%u grp%d/chn%d : frames=%u avg=%.2ffps min=%.2f max=%.2f\n",
                            u32Idx, pT->as32IvpsGrp[u32Idx], pT->as32IvpsChn[u32Idx],
                            pW->u32Frames, dAvg, dMin, dMax);
                }
                {
                    const MEDIA_FPS_WINDOW_S *pW = &pT->stComposeFpsLast;
                    double dAvg = (pW->u64SpanUs > 0) ?
                                  (double)pW->u32Frames * 1000000.0 / (double)pW->u64SpanUs : 0.0;
                    double dMin = (pW->u32DtMaxUs > 0) ? 1000000.0 / (double)pW->u32DtMaxUs : 0.0;
                    double dMax = (pW->u32DtMinUs > 0) ? 1000000.0 / (double)pW->u32DtMinUs : 0.0;

                    (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                            "    compose      : frames=%u avg=%.2ffps min=%.2f max=%.2f\n",
                            pW->u32Frames, dAvg, dMin, dMax);
                }
                /* Current (not yet completed) window: lets the caller see where the next snapshot is,
                 * so a value that looks wrong is not confused with a stale last window. */
                {
                    APP_U64 u64NowUs = 0;
                    APP_U64 u64ElapsedUs = 0;
                    APP_U32 u32Idx;

                    (void)sdk_hal_base_getCurPts(&u64NowUs);
                    if (0 != pT->u64FpsWinStartUs && u64NowUs > pT->u64FpsWinStartUs) {
                        u64ElapsedUs = u64NowUs - pT->u64FpsWinStartUs;
                    }
                    (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                            "  Window  : %.1f/%.1fs (%u%%), current frames",
                            (double)u64ElapsedUs / 1000000.0,
                            (double)MEDIA_GRIDDISP_FPS_WINDOW_US / 1000000.0,
                            (APP_U32)((u64ElapsedUs * 100ULL) / MEDIA_GRIDDISP_FPS_WINDOW_US));
                    for (u32Idx = 0; u32Idx < pT->u32TapNum && u32Idx < MEDIA_GRIDDISP_MAX_TILE; u32Idx++) {
                        (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, " %u",
                                pT->astFpsWin[u32Idx].u32Frames);
                    }
                    (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, " / compose=%u\n",
                            pT->stComposeFpsWin.u32Frames);
                }
            }
        }
    }

    /*============================================================================
     * 9. IMU: configuration / state / capture statistics / timestamp alignment information
     *============================================================================*/
    (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, "--- IMU ---\n");
    {
        const COM_CFG_IMU_S     *pImuCfg = &pMediaCtx->pstComCfgIni->stImu;
        const MEDIA_IMU_THREAD_S *pT     = &pMediaCtx->stImuThread;

        /* Configuration: printed whether enabled or not, to confirm the ini takes effect */
        (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                "  Config    : enable=%d chip=%s mode=%d dev=%s acc_odr=%d gyr_odr=%d ts_tick_hz=%u\n",
                pImuCfg->bEnable,
                com_imu_inf_type_str((COM_IMU_TYPE_E)pImuCfg->s32Type),
                pImuCfg->s32Mode,
                pImuCfg->szDevPath[0] ? pImuCfg->szDevPath : "(default)",
                pImuCfg->s32AccOdr, pImuCfg->s32GyrOdr, pImuCfg->u32TsTickHz);

        if (!pImuCfg->bEnable) {
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  State     : DISABLED (ini enable=0)\n");
        } else if (!pMediaCtx->hImu) {
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  State     : FAILED (device open/start failed, video unaffected)\n");
        } else {
            COM_IMU_STATS_T stStats;
            APP_U64          u64NowPts = 0;

            memset(&stStats, 0, sizeof(stStats));
            (void)com_imu_inf_get_stats(pMediaCtx->hImu, &stStats);
            (void)sdk_hal_base_getCurPts(&u64NowPts);

            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  State     : %s total=%llu errors=%llu odr=%.2fHz (current window)\n",
                    pT->bRunning ? "RUNNING" : "STOPPED",
                    (APP_U64)pT->u64Total, (APP_U64)pT->u64Errors,
                    (double)pT->fMeasuredOdrHz);
            /* app_get_timer: delivery rate measured on the system clock (1 s sub-windows,
             * max/min/real over 60 sub-windows). ACC and GYR are independent: a paired frame
             * contributes to both, a diagnostic single-axis frame to its own axis only. */
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, "  app_get_timer:\n");
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "    acc: real=%.2fHz max=%.2f min=%.2f (1s window, %u/%u)\n",
                    (double)pT->stAppRateAcc.fRealHz,
                    (double)pT->stAppRateAcc.fMaxHz, (double)pT->stAppRateAcc.fMinHz,
                    pT->stAppRateAcc.u32WinCount, (APP_U32)MEDIA_IMU_APP_RATE_WINDOW_COUNT);
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "    gyr: real=%.2fHz max=%.2f min=%.2f (1s window, %u/%u)\n",
                    (double)pT->stAppRateGyr.fRealHz,
                    (double)pT->stAppRateGyr.fMaxHz, (double)pT->stAppRateGyr.fMinHz,
                    pT->stAppRateGyr.u32WinCount, (APP_U32)MEDIA_IMU_APP_RATE_WINDOW_COUNT);

            /* imu_write_pts: period between consecutive per-axis DRDY timestamps, 4000 samples per
             * window. Before the first window completes, the values are those of the running window. */
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, "  imu_write_pts:\n");
            {
                /* Raw driver sample periods (before pairing): surplus ACC samples dropped by
                 * pairing still count, so this reports sensor timing, not pairing gaps. */
                const COM_IMU_PTS_PERIOD_T *pAcc = &stStats.stAccPeriod;
                const COM_IMU_PTS_PERIOD_T *pGyr = &stStats.stGyrPeriod;
                const APP_U32 u32AccMin = (pAcc->u32LastCount > 0) ? pAcc->u32LastMinUs : pAcc->u32MinUs;
                const APP_U32 u32AccMax = (pAcc->u32LastCount > 0) ? pAcc->u32LastMaxUs : pAcc->u32MaxUs;
                const APP_U32 u32GyrMin = (pGyr->u32LastCount > 0) ? pGyr->u32LastMinUs : pGyr->u32MinUs;
                const APP_U32 u32GyrMax = (pGyr->u32LastCount > 0) ? pGyr->u32LastMaxUs : pGyr->u32MaxUs;

                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        "    acc: real=%uus max=%uus min=%uus (window %u/%u)\n",
                        pAcc->u32LastUs, u32AccMax, u32AccMin,
                        pAcc->u32Samples, (APP_U32)COM_IMU_PTS_PERIOD_WINDOW);
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        "    gyr: real=%uus max=%uus min=%uus (window %u/%u)\n",
                        pGyr->u32LastUs, u32GyrMax, u32GyrMin,
                        pGyr->u32Samples, (APP_U32)COM_IMU_PTS_PERIOD_WINDOW);
            }
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  DriverODR : acc=%uHz gyr=%uHz (BMI088 ODR, GET_RATES/GET_STATS; IRQ+FIFO; 0=unknown)\n",
                    stStats.u32AccOdrHz, stStats.u32GyrOdrHz);
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  Filter    : odr_queried=%u odr_valid=%u tol=%uus pair_drops=%llu "
                    "max_delta=%uus last_delta=%uus "
                    "zero_acc=%llu zero_gyr=%llu zero_filtered=%llu odr_invalid=%llu\n",
                    stStats.u32OdrQueried, stStats.u32OdrValid, stStats.u32IrqMatchTolUs,
                    (APP_U64)stStats.u64IrqPairDrops,
                    (APP_U32)stStats.u32IrqPairDeltaMaxUs,
                    (APP_U32)stStats.u32IrqPairDeltaLastUs,
                    (APP_U64)stStats.u64ZeroAccFrames,
                    (APP_U64)stStats.u64ZeroGyrFrames, (APP_U64)stStats.u64ZeroFilteredFrames,
                    (APP_U64)stStats.u64OdrInvalidFrames);
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  FifoDrv   : drops=%llu len=%u cap=%u (BMI088 driver kfifo; oldest dropped when full = reader falling behind)\n",
                    (APP_U64)stStats.u64FifoDrops, stStats.u32FifoLen, stStats.u32FifoCapacity);
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  Axes      : acc=%.2fHz gyr=%.2fHz (IRQ: per axis; FIFO: paired rate)\n",
                    (double)pT->fMeasuredAccOdrHz, (double)pT->fMeasuredGyrOdrHz);
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  Acquire   : read_calls=%llu frames=%llu timeouts=%llu read_errors=%llu\n",
                    (APP_U64)stStats.u64ReadCalls, (APP_U64)stStats.u64Frames,
                    (APP_U64)stStats.u64Timeouts, (APP_U64)stStats.u64Errors);
            /* Distribution of frames returned by one com_imu_inf_read: tells whether the chip driver returns per frame or in batches */
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  Batch     : last=%u max=%u hist(1=%llu 2-4=%llu 5-8=%llu >8=%llu)\n",
                    stStats.u32LastBatch, stStats.u32MaxBatch,
                    (APP_U64)stStats.u64Batch1, (APP_U64)stStats.u64Batch2To4,
                    (APP_U64)stStats.u64Batch5To8, (APP_U64)stStats.u64BatchGt8);
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  Timestamp : imu_pts=%lluus now_pts=%lluus age=%.3fms\n",
                    (APP_U64)pT->u64LastPtsUs, (APP_U64)u64NowPts,
                    (u64NowPts > pT->u64LastPtsUs) ?
                    (double)(u64NowPts - pT->u64LastPtsUs) / 1000.0 : 0.0);
            /* Per-axis periods are reported by imu_write_pts above; the old paired-average period
             * line was removed to avoid two conflicting definitions of "period". */
            /* Time-base check: the difference between the system time (global PTS) captured right after the data and the IMU PTS.
             * In BMI088 FIFO mode the sample timeline is anchored to the video SOF PTS, so the newest
             * samples of a batch may lead the read instant by up to one frame period (negative value);
             * what matters is that |age| stays at us..one-frame level and does not drift over time. */
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  SyncAge   : %lldus (sys_pts - imu_pts; negative = IMU PTS leads, "
                    "|age| up to one frame is normal in FIFO mode)\n",
                    (APP_S64)pT->s64LastAgeUs);
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  LastFrame : seq=%u status=0x%x acc=(%.3f,%.3f,%.3f)g "
                    "gyr=(%.3f,%.3f,%.3f)dps T=%.2fC\n",
                    pT->stLastFrame.u32Seq, pT->stLastFrame.u32Status,
                    (double)pT->stLastFrame.fAccX, (double)pT->stLastFrame.fAccY,
                    (double)pT->stLastFrame.fAccZ,
                    (double)pT->stLastFrame.fGyrX, (double)pT->stLastFrame.fGyrY,
                    (double)pT->stLastFrame.fGyrZ, (double)pT->stLastFrame.fTempC);
        }
    }

    /*============================================================================
     * 10. Wireless Sync (TSF): configuration / lifecycle / pulse / reference / fault / diagnosis
     *============================================================================*/
    (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, "--- Wireless Sync (TSF) ---\n");
    {
        const COM_CFG_WIRELESS_SYNC_S *pWsCfg = &pMediaCtx->pstComCfgIni->stWirelessSync;
        MEDIA_TSYNC_SNAPSHOT_S         stSnap;

        media_tsync_get_snapshot(pMediaCtx, &stSnap);

        (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                "  Config    : enable=%d ref=%s role=%s fps=%u width_us=%u auto_start=%d pulse=%s",
                (APP_S32)pWsCfg->bEnable,
                pWsCfg->szRef[0] ? pWsCfg->szRef : "ptp",
                pWsCfg->szRole[0] ? pWsCfg->szRole : "standalone",
                pWsCfg->u32Fps, pWsCfg->u32WidthUs, (APP_S32)pWsCfg->bAutoStart,
                pWsCfg->szPulseDev[0] ? pWsCfg->szPulseDev : "/dev/ax_frame_pulse");
        if (pWsCfg->bEnable) {
            if (0 == strcmp(pWsCfg->szRef, "mcu")) {
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        " uart=%s baud=%u lock_chn=%u",
                        pWsCfg->szUart, pWsCfg->u32Baud, pWsCfg->u32LockChn);
            } else if (0 == strcmp(pWsCfg->szRef, "aic")) {
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        " lock_chn=%u pps_period_us=%u",
                        pWsCfg->u32LockChn, pWsCfg->u32PpsPeriodUs);
            } else {
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        " phc=%s", pWsCfg->szPhc[0] ? pWsCfg->szPhc : "/dev/ptp0");
            }
            if (0 == strcmp(pWsCfg->szRole, "controller") && pWsCfg->szPeer[0]) {
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, " peer=%s", pWsCfg->szPeer);
            } else if (0 == strcmp(pWsCfg->szRole, "follower")) {
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, " listen_port=%u", pWsCfg->u32ListenPort);
            }
        }
        (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, "\n");

        if (!pWsCfg->bEnable) {
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  State     : DISABLED (ini [wireless_sync] enable=0)\n");
        } else if (MEDIA_TSYNC_STATE_SKIPPED == stSnap.eState) {
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  State     : SKIPPED (filtered by platform HAL, returned OK)\n");
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  Diag      : WARN (external pulse inactive on this platform; sync-slave camera will have NO frames)\n");
        } else if (MEDIA_TSYNC_STATE_OPEN_FAILED == stSnap.eState) {
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  State     : OPEN_FAILED (open_ret=%d)\n", stSnap.s32OpenRet);
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  Diag      : ERROR (sdk_hal_tsync_open failed, ret=%d; check pulse_dev/ref/role config)\n",
                    stSnap.s32OpenRet);
        } else if (MEDIA_TSYNC_STATE_START_FAILED == stSnap.eState) {
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  State     : START_FAILED (worker thread create failed)\n");
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  Diag      : ERROR (TSF worker thread failed to start; pulses inactive)\n");
        } else {
            const SDK_HAL_TSYNC_STATUS_S *pH = &stSnap.stHal;

            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  State     : %s (uptime=%.1fs open_ret=%d run_ret=%d)\n",
                    media_tsync_state_str(stSnap.eState),
                    (double)stSnap.u64UptimeMs / 1000.0,
                    stSnap.s32OpenRet, stSnap.s32RunRet);
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  Pulse     : frames=%llu rate=%.2fHz trigger=%d bad=%llu skipped=%llu late_avg=%lldus late_max=%lldus\n",
                    (unsigned long long)pH->u64Frames, (double)stSnap.fPulseHz,
                    (APP_S32)pH->bTrigger,
                    (unsigned long long)pH->u64Bad, (unsigned long long)pH->u64Skipped,
                    (long long)(pH->s64LateAvgNs / 1000LL), (long long)(pH->s64LateMaxNs / 1000LL));
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  Reference : ref_lost=%d (events=%llu lost_ms=%lld) epoch_lost=%d gaps=%llu drift=%dppb free_run=%llu\n",
                    (APP_S32)pH->bRefLost, (unsigned long long)pH->u64RefLostEvents,
                    (long long)pH->s64RefLostMs, (APP_S32)pH->bEpochLost,
                    (unsigned long long)pH->u64Gaps, pH->s32DriftPpb,
                    (unsigned long long)pH->u64FreeRun);
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  Fault     : fault=%d errno=%d\n",
                    pH->s32Fault, pH->s32FaultErrno);

            if (MEDIA_TSYNC_STATE_EXITED == stSnap.eState) {
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        "  Diag      : ERROR (worker exited, run_ret=%d; pulses stopped)\n",
                        stSnap.s32RunRet);
            } else if (0 != pH->s32Fault) {
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        "  Diag      : ERROR (TSF fault=%d errno=%d; check /dev/ax_frame_pulse and dmesg)\n",
                        pH->s32Fault, pH->s32FaultErrno);
            } else if (pH->bRefLost) {
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        "  Diag      : WARN (reference clock lost %lldms, holdover free_run=%llu)\n",
                        (long long)pH->s64RefLostMs, (unsigned long long)pH->u64FreeRun);
            } else if (!pH->bTrigger) {
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        "  Diag      : WARN (trigger=0, frames=%llu; check role=follower/controller or auto_start)\n",
                        (unsigned long long)pH->u64Frames);
            } else if (0 == pH->u64Frames && stSnap.u64UptimeMs >= 3000ULL) {
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        "  Diag      : WARN (0 pulses emitted after %.1fs; check ref source and /dev/ax_frame_pulse)\n",
                        (double)stSnap.u64UptimeMs / 1000.0);
            } else if (pH->u64Bad > 0) {
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        "  Diag      : WARN (pulse output errors bad=%llu)\n",
                        (unsigned long long)pH->u64Bad);
            } else {
                (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                        "  Diag      : OK (pulses active)\n");
            }
        }
    }

    /*============================================================================
     * 11. RTSP: active session URLs and direct pull commands (no SSH tunnel)
     *============================================================================*/
    (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, "--- RTSP ---\n");
    if (!pMediaCtx->hRtsp || !pMediaCtx->pstMediaCfg->pstRtspTable) {
        (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, "  State     : DISABLED\n");
    } else {
        const COM_RTSP_TABLE_S *pRtspTbl = pMediaCtx->pstMediaCfg->pstRtspTable;
        APP_CHAR szIp[64] = {0};
        APP_U32  u32Printed = 0;

        if (APP_SUCCESS != com_rtsp_getIp(szIp, sizeof(szIp))) {
            snprintf(szIp, sizeof(szIp), "<board_ip>");
        }
        for (APP_U32 i = 0; i < pRtspTbl->u32ChnCnt && pRtspTbl->pstChnCfg; i++) {
            const COM_RTSP_CHN_CFG_S *pChn = &pRtspTbl->pstChnCfg[i];
            const APP_CHAR *pCodec = NULL;
            APP_CHAR szUrl[128] = {0};

            if (APP_TRUE != pChn->bEnableVideo) {
                continue;
            }
            if (COM_RTSP_PT_H264 == pChn->ePayloadType) {
                pCodec = "H264";
            } else if (COM_RTSP_PT_H265 == pChn->ePayloadType) {
                pCodec = "H265";
            } else if (COM_RTSP_PT_MJPEG == pChn->ePayloadType) {
                pCodec = "MJPEG";
            } else {
                continue;
            }

            snprintf(szUrl, sizeof(szUrl), "rtsp://%s:%u/%s%u",
                     szIp, (APP_U32)COM_RTSP_PORT, COM_RTSP_STREAM_PREFIX, pChn->u32VencChn);
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff,
                    "  chn%u (%s, audio=%s): %s\n"
                    "    vlc     : vlc --rtsp-tcp %s\n"
                    "    ffplay  : ffplay -rtsp_transport tcp %s\n"
                    "    ffprobe : ffprobe -v error -rtsp_transport tcp -show_streams %s\n",
                    pChn->u32VencChn, pCodec,
                    (APP_TRUE == pChn->bEnableAudio) ? "on" : "off",
                    szUrl, szUrl, szUrl, szUrl);
            u32Printed++;
        }
        if (0 == u32Printed) {
            (void)com_cmd_appendf(szBuf, sizeof(szBuf), &nOff, "  State     : NO ACTIVE SESSIONS\n");
        }
    }

    if (nOff >= sizeof(szBuf) - 1) {
        szBuf[sizeof(szBuf) - 2] = '\n';
        szBuf[sizeof(szBuf) - 1] = '\0';
    }

    return com_cmd_send_text(nClientFd, szBuf);
}

/**
 * @brief Print the full bridge chain of each media-layer bitstream channel, one line per channel.
 *
 * @param[in]  pstMediaCtx  Media context.
 * @param[out] szBuf        Output buffer.
 * @param[in]  nBufSize     Buffer size.
 * @param[in,out] pnOff     Current write offset; accumulated on return.
 *
 * @note Output format:
 *       cam<C>-dev<D>-pipe<P>-chn<N>-ivpsgrp<G>-ivpschn<S>-<downstream> |
 *       vin <W>x<H> -> ivps <W>x<H>@<fps> (link|user)
 *
 * @note The VIN pipe/chn comes from the link table entry feeding this IVPS group; the downstream name comes from
 *       the IVPS->VENC link table entry, or (for user-space consumers such as SKEL / IVES / grid composition / manual snapshot)
 *       from the function tag of the channel.
 */
static APP_VOID media_cmd_printStreamChnMap(MEDIA_CONTEXT_S *pstMediaCtx,
                                           APP_CHAR *szBuf, size_t nBufSize, size_t *pnOff)
{
    const MEDIA_CFG_S          *pCfg  = pstMediaCtx->pstMediaCfg;
    const SDK_HAL_LINK_TABLE_S *pLink = pCfg->pstLinkTable;
    APP_U32 i;

    for (i = 0; i < pCfg->stOutput.u32IvpsChnCnt && i < MEDIA_IVPS_CHN_NUM; i++) {
        const MEIDA_CFG_IVPS_FILTER_CFG_S *pF = &pCfg->pIvpsChnCfg[i].stIvpsFilter[0];
        APP_CHAR        szDown[24] = {0};
        const APP_CHAR *pszDown    = "UNKNOWN";
        APP_U32 u32Cam = 0, u32Dev = 0, u32Pipe = 0, u32VinChn = 0;
        APP_U32 u32VinW = 0, u32VinH = 0;
        APP_S32 s32DstChn = -1;
        APP_U32 k;

        if (!pF->bChnEnable) {
            continue;
        }

        /* The new PPL uses one IVPS group per sensor, and the group number is the camera index
         * (see media_cfg_ivps_init for the layout: grp == cam index) */
        u32Cam = (APP_U32)pF->s32IvpsGrp;

        if (u32Cam < (APP_U32)pCfg->pstSensorArgs->u8CamNum) {
            const SDK_HAL_SENSOR_CFG_S *pSns = &pCfg->pstSensorArgs->pstSensorCfg[u32Cam];

            u32Dev = pSns->stSensorAttr.u32DevId;

            /* VIN side: find the link table entry whose destination is this IVPS group (destination channel is always 0) */
            for (k = 0; pLink && k < pLink->u32LinkCnt; k++) {
                const SDK_HAL_LINK_ITEM_S *pL = &pLink->astLinks[k];

                if (pL->bChnEnable && SDK_HAL_MOD_ID_VIN == pL->stSrcMod.enModId &&
                    SDK_HAL_MOD_ID_IVPS == pL->stDstMod.enModId && pL->stDstMod.s32GrpId == pF->s32IvpsGrp) {
                    u32Pipe   = (APP_U32)pL->stSrcMod.s32GrpId;
                    u32VinChn = (APP_U32)pL->stSrcMod.s32ChnId;
                    break;
                }
            }

            /* VIN channel geometry: the camera-internal pipe index = pipe - pipe base. For a single-pipe
             * camera the base comes from the ini (same rule as sdk_hal_sensor_pipe_base());
             * multi-pipe cameras compute the base with a fixed stride. */
            {
                const APP_U32 u32PipeBase = (pSns->u32PipeNum > 1)
                    ? u32Cam * SDK_HAL_SENSOR_PIPE_STRIDE
                    : pSns->stSensorAttr.u32PipeId;

                if (u32Pipe >= u32PipeBase) {
                    const APP_U32 u32PipeIdx = u32Pipe - u32PipeBase;

                    if (u32PipeIdx < SDK_HAL_SENSOR_MAX_PIPE && u32VinChn < SDK_HAL_VIN_CHN_ARRAY_MAX) {
                        u32VinW = pSns->astChnAttr[u32PipeIdx][u32VinChn].u32Width;
                        u32VinH = pSns->astChnAttr[u32PipeIdx][u32VinChn].u32Height;
                    }
                }
            }
        }

        /* Downstream consumer of this IVPS channel: user-space consumers are named by their function tag,
         * the rest look up the destination channel number from the IVPS->VENC link entry */
        switch (pF->eFunc) {
            case MEIDA_IVPS_CHN_FUNC_SKEL:        pszDown = "SKEL";        break;
            case MEIDA_IVPS_CHN_FUNC_IVES:        pszDown = "IVES";        break;
            case MEIDA_IVPS_CHN_FUNC_AVS:         pszDown = "MERGE";       break;
            case MEIDA_IVPS_CHN_FUNC_JPEG_MANUAL: pszDown = "JENC_MANUAL"; break;
            default:
                for (k = 0; pLink && k < pLink->u32LinkCnt; k++) {
                    const SDK_HAL_LINK_ITEM_S *pL = &pLink->astLinks[k];

                    if (pL->bChnEnable && SDK_HAL_MOD_ID_IVPS == pL->stSrcMod.enModId &&
                        SDK_HAL_MOD_ID_VENC == pL->stDstMod.enModId &&
                        pL->stSrcMod.s32GrpId == pF->s32IvpsGrp &&
                        pL->stSrcMod.s32ChnId == pF->s32IvpsChn) {
                        s32DstChn = pL->stDstMod.s32ChnId;
                        break;
                    }
                }
                if (s32DstChn >= 0) {
                    APP_BOOL bJpeg = APP_FALSE;

                    for (k = 0; k < pCfg->pstVencArgs->u32ChnCnt; k++) {
                        if (pCfg->pstVencArgs->pChnCfg[k].s32VeChn == s32DstChn) {
                            bJpeg = (SDK_HAL_VENC_PAYLOAD_JPEG == pCfg->pstVencArgs->pChnCfg[k].eType);
                            break;
                        }
                    }
                    (void)snprintf(szDown, sizeof(szDown), "%s%d", bJpeg ? "JENC" : "VENC", s32DstChn);
                    pszDown = szDown;
                }
                break;
        }

        (void)com_cmd_appendf(szBuf, nBufSize, pnOff,
                "  cam%u-dev%u-pipe%u-chn%u-ivpsgrp%d-ivpschn%d-%-12s | vin %ux%u -> ivps %ux%u@%ufps %s\n",
                u32Cam, u32Dev, u32Pipe, u32VinChn, pF->s32IvpsGrp, pF->s32IvpsChn, pszDown,
                u32VinW, u32VinH, pF->u32Width, pF->u32Height, pF->u32DstFps,
                pF->bLinked ? "(link)" : "(user)");
    }
}
