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
 * @file    com_rtsp.c
 * @brief   L4 common support layer - RTSP streaming session setup and teardown implementation.
 *
 * Uses the pure C smolrtsp (RTSP/RTP protocol stack) + RTSP session wrapper underneath.
 * The source is in src/common/com_rtsp_lib and is built with this project, with no C++/live555 dependency.
 *
 * Session model:
 *   - One VENC channel corresponds to one RTSP session; the session channel number is the VENC channel number,
 *     so the streaming URL is rtsp://<ip>:8554/axstream<VENC chn>;
 *   - Audio and video share the same session; the caller supplies the audio switch and parameters per channel;
 *   - During initialization all channel session attributes are submitted to the library first, then Start is called once to begin listening.
 */

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "rtsp_server.h"
#include "com_rtsp.h"

/*==============================================================================
 * Internal helper functions
 *============================================================================*/

/**
 * @brief Determine whether the payload type is a video type that RTSP can stream.
 *
 * @param[in] eType Payload type.
 *
 * @return APP_TRUE for video types, APP_FALSE otherwise.
 *
 * @note Currently only H264/H265/MJPEG are allowed; JPEG is single-frame image encoding and does not join a video RTSP session.
 */
static APP_BOOL com_rtsp_isVideoPayload(COM_RTSP_PT_E eType)
{
    switch (eType) {
    case COM_RTSP_PT_H264:
    case COM_RTSP_PT_H265:
    case COM_RTSP_PT_MJPEG:
        return APP_TRUE;
    default:
        return APP_FALSE;
    }
}

/**
 * @brief Convert the L4 payload enum into the third-party library's payload enum.
 *
 * @param[in] eType Payload type used by business layers.
 *
 * @return Library payload type; unknown values fall back to H.264, matching the
 *         library's own default for video.
 *
 * @note This is the only place that bridges com_rtsp.h and rtsp_server.h, so neither the
 *       business layer nor the library has to know the other's enum.
 */
static RTSP_PAYLOAD_TYPE_E com_rtsp_toLibPayload(COM_RTSP_PT_E eType)
{
    switch (eType) {
    case COM_RTSP_PT_H265:  return RTSP_PT_H265;
    case COM_RTSP_PT_MJPEG: return RTSP_PT_MJPEG;
    case COM_RTSP_PT_G711A: return RTSP_PT_G711A;
    case COM_RTSP_PT_G711U: return RTSP_PT_G711U;
    case COM_RTSP_PT_AAC:   return RTSP_PT_AAC;
    case COM_RTSP_PT_H264:
    default:                return RTSP_PT_H264;
    }
}

/*==============================================================================
 * Public interface implementation
 *============================================================================*/

/**
 * @brief Initialize the RTSP service.
 *
 * @param[in]  pstTable    Session table: channel count and configuration array.
 * @param[out] RtspHandle  Output RTSP management handle; set to NULL on failure.
 *
 * @return APP_SUCCESS Initialization succeeded; see the header for the other codes.
 *
 * @note Failure paths all go through EXIT_FUNC and reclaim in the order handle -> library handle, leaving no half-initialized instance.
 */
APP_S32 com_rtsp_init(const COM_RTSP_TABLE_S *pstTable, RTSP_HANDLE *RtspHandle)
{
    APP_S32 s32Ret = APP_SUCCESS;
    APP_U32 i = 0;
    APP_U32 u32SessionNum = 0;
    COM_RTSP_HANDLE_S *pRtspHandle = NULL;

    SAMPLE_CHECK((!RtspHandle || !pstTable || !pstTable->pstChnCfg), APP_ERR_POINTER_INVALID);
    *RtspHandle = NULL;

    if (0 == pstTable->u32ChnCnt) {
        APP_LOG_ERR("com_rtsp_init: invalid channel count");
        return APP_ERR_INVALID_PARAM;
    }

    pRtspHandle = (COM_RTSP_HANDLE_S *)malloc(sizeof(COM_RTSP_HANDLE_S));
    SAMPLE_CHECK_GOTO((!pRtspHandle), APP_ERR_MALLOC_FAILED, EXIT_FUNC);
    memset(pRtspHandle, 0, sizeof(COM_RTSP_HANDLE_S));

    /* Video/audio FIFOs are allocated once here; all sessions then share the same set of stream-send queues. */
    s32Ret = RTSP_SERVER_Init(&pRtspHandle->hRtsp, COM_RTSP_VIDEO_FIFO_SIZE, COM_RTSP_AUDIO_FIFO_SIZE);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("RTSP_SERVER_Init failed, ret=0x%x", s32Ret);
        s32Ret = APP_ERR_INIT_FAILED;
        goto EXIT_FUNC;
    }

    for (i = 0; i < pstTable->u32ChnCnt; i++) {
        const COM_RTSP_CHN_CFG_S *pCurChn = &pstTable->pstChnCfg[i];
        RTSP_SESS_ATTR_T stAttr;

        /* Channels without video enabled do not join the session, but later channels are still checked. */
        if (APP_TRUE != pCurChn->bEnableVideo) {
            APP_LOG("Chn %u: video disabled, skip", pCurChn->u32VencChn);
            continue;
        }

        if (!com_rtsp_isVideoPayload(pCurChn->ePayloadType)) {
            APP_LOG_WAR("Chn %u: payload type %d not supported for video RTSP",
                        pCurChn->u32VencChn, pCurChn->ePayloadType);
            continue;
        }

        /* The session channel number directly uses the VENC channel number: no mapping is needed when sending, and the URL matches the channel number. */
        if (pCurChn->u32VencChn >= RTSP_MAX_CHN_NUM) {
            APP_LOG_ERR("Chn %u: exceeds RTSP max channel %u, check VENC layout",
                        pCurChn->u32VencChn, (APP_U32)RTSP_MAX_CHN_NUM);
            s32Ret = APP_ERR_INVALID_PARAM;
            goto EXIT_FUNC;
        }

        memset(&stAttr, 0, sizeof(stAttr));
        stAttr.nChannel            = pCurChn->u32VencChn;
        stAttr.stVideoAttr.bEnable = APP_TRUE;
        stAttr.stVideoAttr.ePt     = com_rtsp_toLibPayload(pCurChn->ePayloadType);

        /* Audio and video share the same session, so the audio switch is attached to the video channel. */
        if (APP_TRUE == pCurChn->bEnableAudio) {
            stAttr.stAudioAttr.bEnable     = APP_TRUE;
            stAttr.stAudioAttr.ePt         = com_rtsp_toLibPayload(pCurChn->eAudioPayloadType);
            /* Fall back to module defaults when the sample rate/channel count are 0, avoiding invalid parameters to the library. */
            stAttr.stAudioAttr.nSampleRate =
                (pCurChn->u32AudioSampleRate > 0) ? pCurChn->u32AudioSampleRate : COM_RTSP_AUDIO_SAMPLE_RATE;
            stAttr.stAudioAttr.nChnCnt     =
                (pCurChn->u8AudioChnCnt > 0) ? pCurChn->u8AudioChnCnt : COM_RTSP_AUDIO_CHANNELS;
            stAttr.stAudioAttr.nAOT        = COM_RTSP_AUDIO_AOT;
        } else {
            stAttr.stAudioAttr.bEnable     = APP_FALSE;
        }

        s32Ret = RTSP_SERVER_AddSessionAttr(pRtspHandle->hRtsp, stAttr.nChannel, &stAttr);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("RTSP_SERVER_AddSessionAttr failed for VENC Chn %u, ret=0x%x",
                        pCurChn->u32VencChn, s32Ret);
            s32Ret = APP_ERR_INIT_FAILED;
            goto EXIT_FUNC;
        }

        APP_LOG("RTSP Session Added: VENC Chn %u -> RTSP Chn %u, Type %d, audio %s",
                pCurChn->u32VencChn, stAttr.nChannel, pCurChn->ePayloadType,
                (APP_TRUE == (APP_BOOL)stAttr.stAudioAttr.bEnable) ? "on" : "off");
        u32SessionNum++;
    }

    /* There is no point starting the service when no session is valid; return a parameter error directly. */
    if (0 == u32SessionNum) {
        APP_LOG_ERR("No valid RTSP sessions configured");
        s32Ret = APP_ERR_INVALID_PARAM;
        goto EXIT_FUNC;
    }

    /* Init/AddSessionAttr only create resources; Start is required to actually listen on the port. */
    s32Ret = RTSP_SERVER_Start(pRtspHandle->hRtsp);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("RTSP_SERVER_Start failed, ret=0x%x", s32Ret);
        s32Ret = APP_ERR_INIT_FAILED;
        goto EXIT_FUNC;
    }

    pRtspHandle->bInited = APP_TRUE;
    *RtspHandle = (RTSP_HANDLE)pRtspHandle;
    APP_LOG("RTSP server started on port 8554 with %u session(s)", u32SessionNum);

    return APP_SUCCESS;

EXIT_FUNC:
    /* Unified cleanup: if the handle was created, de-initialize the library first, then free the memory; the output handle stays NULL. */
    if (pRtspHandle) {
        if (pRtspHandle->hRtsp != NULL) {
            RTSP_SERVER_Deinit(pRtspHandle->hRtsp);
            pRtspHandle->hRtsp = NULL;
        }
        free(pRtspHandle);
        pRtspHandle = NULL;
    }

    *RtspHandle = NULL;
    return s32Ret;
}

/**
 * @brief De-initialize the RTSP service.
 *
 * @param[in] RtspHandle RTSP management handle.
 *
 * @return APP_SUCCESS Release succeeded; APP_ERR_POINTER_INVALID when the handle is NULL.
 *
 * @note Stop halts listening and the send/receive threads first, then Deinit releases library resources, and finally the handle is freed.
 */
APP_S32 com_rtsp_deInit(RTSP_HANDLE RtspHandle)
{
    COM_RTSP_HANDLE_S *pRtspHandle = NULL;

    SAMPLE_CHECK((!RtspHandle), APP_ERR_POINTER_INVALID);
    pRtspHandle = (COM_RTSP_HANDLE_S *)RtspHandle;

    if (pRtspHandle->hRtsp != NULL) {
        /* Stop is idempotent: the library returns success directly when Start has not been called. */
        (void)RTSP_SERVER_Stop(pRtspHandle->hRtsp);
        (void)RTSP_SERVER_Deinit(pRtspHandle->hRtsp);
        pRtspHandle->hRtsp = NULL;
    }

    pRtspHandle->bInited = APP_FALSE;
    free(pRtspHandle);
    APP_LOG("RTSP Deinitialized");

    return APP_SUCCESS;
}

/**
 * @brief Locate the next Annex-B start code at or after @p u32From.
 *
 * @param[out] pu32ScLen Length of the start code (3 or 4 bytes).
 *
 * @return Offset of the start code, or @p u32Len when none is found.
 */
static APP_U32 com_rtsp_find_start_code(const APP_U8 *pBuf, APP_U32 u32Len, APP_U32 u32From,
                                       APP_U32 *pu32ScLen)
{
    APP_U32 i;

    for (i = u32From; i + 3 <= u32Len; i++) {
        if (pBuf[i] == 0 && pBuf[i + 1] == 0) {
            if (pBuf[i + 2] == 1) {
                *pu32ScLen = 3;
                return i;
            }
            if (i + 4 <= u32Len && pBuf[i + 2] == 0 && pBuf[i + 3] == 1) {
                *pu32ScLen = 4;
                return i;
            }
        }
    }
    return u32Len;
}

/**
 * @brief Send one Annex-B access unit, one NAL at a time.
 *
 * AX_VENC delivers a whole access unit in a single pack, and an IDR access unit contains
 * SPS + PPS + IDR slices. The RTSP sender works on "one NAL per call", so passing the whole
 * AU would describe SPS+PPS+IDR as a single (huge) NAL: clients then never receive the PPS
 * or the IDR and cannot decode anything (black preview). Splitting by start code before
 * handing each NAL to the library fixes that for both TCP and UDP paths.
 *
 * Non-Annex-B payloads (MJPEG) are passed through unchanged.
 */
static APP_S32 com_rtsp_send_annexb_nals(RTSP_HANDLE hRtsp, APP_U8 u8Chn,
                                        const APP_U8 *pBuf, APP_U32 u32Len,
                                        APP_U64 u64Pts, APP_BOOL bIFrame)
{
    APP_U32 u32ScLen = 0;
    APP_U32 u32Cur;
    APP_S32 s32Ret;

    if (NULL == pBuf || u32Len < 4 ||
        !(pBuf[0] == 0 && pBuf[1] == 0 &&
          (pBuf[2] == 1 || (pBuf[2] == 0 && pBuf[3] == 1)))) {
        /* Not an Annex-B stream (for example MJPEG): send it as one frame. */
        return (APP_SUCCESS == RTSP_SERVER_SendVideo(hRtsp, u8Chn, pBuf, u32Len, u64Pts, bIFrame))
               ? APP_SUCCESS : APP_ERR_FATAL;
    }

    u32Cur = com_rtsp_find_start_code(pBuf, u32Len, 0, &u32ScLen);
    while (u32Cur < u32Len) {
        APP_U32 u32NextScLen = 0;
        APP_U32 u32Next = com_rtsp_find_start_code(pBuf, u32Len, u32Cur + u32ScLen, &u32NextScLen);
        APP_U32 u32NalLen = u32Next - u32Cur;

        /* Trailing zero bytes before the next start code are not part of the NAL. */
        while (u32NalLen > u32ScLen && 0 == pBuf[u32Cur + u32NalLen - 1]) {
            u32NalLen--;
        }
        if (u32NalLen > u32ScLen) {
            s32Ret = RTSP_SERVER_SendVideo(hRtsp, u8Chn, pBuf + u32Cur, u32NalLen, u64Pts, bIFrame);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("RTSP_SERVER_SendVideo failed for Chn %u, ret=0x%x", u8Chn, s32Ret);
                return APP_ERR_FATAL;
            }
        }
        u32Cur = u32Next;
        u32ScLen = u32NextScLen;
    }
    return APP_SUCCESS;
}

/**
 * @brief Send one frame of video stream.
 *
 * @param[in] RtspHandle RTSP management handle.
 * @param[in] pStream    Stream information to send.
 *
 * @return APP_SUCCESS Send succeeded or the empty stream was skipped; see the header for the other codes.
 *
 * @note An empty stream (NULL address or zero length) is treated as success, convenient for direct calls when dropping frames.
 * @note H.26x access units are split into individual NAL units (see com_rtsp_send_annexb_nals).
 */
APP_S32 com_rtsp_SendVideo(RTSP_HANDLE RtspHandle, RTSP_STREAM_S *pStream)
{
    COM_RTSP_HANDLE_S *pRtspHandle = NULL;

    SAMPLE_CHECK((!RtspHandle || !pStream), APP_ERR_POINTER_INVALID);
    pRtspHandle = (COM_RTSP_HANDLE_S *)RtspHandle;

    if (APP_FALSE == pRtspHandle->bInited) {
        APP_LOG_WAR("RTSP not initialized");
        return APP_ERR_INIT_FAILED;
    }

    if (NULL == pStream->pu8Addr || 0 == pStream->u32Len) {
        APP_LOG_WAR("Empty stream, skip sending");
        return APP_SUCCESS;
    }

    return com_rtsp_send_annexb_nals(pRtspHandle->hRtsp, (APP_U8)pStream->u32Chn,
                                     pStream->pu8Addr, pStream->u32Len,
                                     pStream->u64PTS, pStream->bIFrame);
}

/**
 * @brief Send one frame of audio data to the specified RTSP channel.
 *
 * @param[in] RtspHandle RTSP management handle.
 * @param[in] u8Chn      RTSP session channel number (shared with video, i.e. the VENC channel number).
 * @param[in] pBuf       Audio data buffer.
 * @param[in] u32Len     Audio data length (bytes).
 * @param[in] u64PTS     Audio frame PTS.
 *
 * @return APP_SUCCESS Send succeeded; see the header for the other codes.
 */
APP_S32 com_rtsp_SendAudio(RTSP_HANDLE RtspHandle, APP_U8 u8Chn, const APP_U8 *pBuf, APP_U32 u32Len, APP_U64 u64PTS)
{
    APP_S32 s32Ret = APP_SUCCESS;
    COM_RTSP_HANDLE_S *pRtspHandle = NULL;

    SAMPLE_CHECK((!RtspHandle || !pBuf), APP_ERR_POINTER_INVALID);
    pRtspHandle = (COM_RTSP_HANDLE_S *)RtspHandle;

    if (APP_FALSE == pRtspHandle->bInited) {
        return APP_ERR_INIT_FAILED;
    }

    /* Empty audio frames are dropped directly and are not an error (occasionally happens when the encoder stalls). */
    if (0 == u32Len) {
        return APP_SUCCESS;
    }

    s32Ret = RTSP_SERVER_SendAudio(pRtspHandle->hRtsp, u8Chn, pBuf, u32Len, u64PTS);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("RTSP_SERVER_SendAudio failed for Chn %u, ret=0x%x", u8Chn, s32Ret);
        return APP_ERR_FATAL;
    }

    return APP_SUCCESS;
}

APP_S32 com_rtsp_getIp(APP_CHAR *pIPAddr, APP_U32 u32Len)
{
    SAMPLE_CHECK((!pIPAddr), APP_ERR_POINTER_INVALID);
    return (0 == RTSP_SERVER_GetIP(pIPAddr, u32Len)) ? APP_SUCCESS : APP_ERR_INIT_FAILED;
}
