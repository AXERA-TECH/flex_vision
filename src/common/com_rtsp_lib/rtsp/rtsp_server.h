/**************************************************************************************************
 *
 * Copyright (c) 2019-2025 Axera Semiconductor Co., Ltd. All Rights Reserved.
 *
 * This source file is the property of Axera Semiconductor Co., Ltd. and
 * may not be copied or distributed in any isomorphic form without the prior
 * written consent of Axera Semiconductor Co., Ltd.
 *
 **************************************************************************************************/

#ifndef __RTSP_SERVER_H__
#define __RTSP_SERVER_H__

#include <stddef.h>
#include <stdint.h>

/* Upper bound of RTSP session channels: indexed by VENC channel number; N cameras have at most N main streams + 1 grid channel.
 * AX650 supports at most 8 cameras (9 channels); 16 is used here to leave headroom. */
#define RTSP_MAX_CHN_NUM (16)

/* Payload type used by this library. It is deliberately library-owned (no ax_global_type.h):
 * the adapter com_rtsp.c converts the L4 payload enum into these values at the boundary. */
typedef enum rtsp_payload_type_e {
    RTSP_PT_H264 = 0,
    RTSP_PT_H265,
    RTSP_PT_MJPEG,
    RTSP_PT_G711A,
    RTSP_PT_G711U,
    RTSP_PT_AAC,
    RTSP_PT_G726,
} RTSP_PAYLOAD_TYPE_E;

typedef enum rtsp_media_type_e {
    RTSP_MEDIA_VIDEO,
    RTSP_MEDIA_AUDIO,
    RTSP_MEDIA_BUTT
} RTSP_MEDIA_TYPE_E;

typedef struct rtsp_sess_attr_t {
    uint32_t nChannel;
    struct rstp_video_attr {
        uint8_t bEnable;
        RTSP_PAYLOAD_TYPE_E ePt;
    } stVideoAttr;
    struct rstp_audio_attr {
        uint8_t bEnable;
        RTSP_PAYLOAD_TYPE_E ePt;
        uint32_t nSampleRate;
        int32_t nAOT; // audio object type
        uint8_t nChnCnt;
    } stAudioAttr;
} RTSP_SESS_ATTR_T;

typedef void *RTSP_SERVER_HANDLE;

#ifdef __cplusplus
extern "C" {
#endif

int32_t RTSP_SERVER_Init(RTSP_SERVER_HANDLE *pHandle, uint32_t nVideoFifoSize, uint32_t nAudioFifoSize);
int32_t RTSP_SERVER_Deinit(RTSP_SERVER_HANDLE pHandle);
int32_t RTSP_SERVER_AddSessionAttr(RTSP_SERVER_HANDLE pHandle, uint32_t nChn, const RTSP_SESS_ATTR_T *pstSessAttr);
int32_t RTSP_SERVER_GetSessionAttr(RTSP_SERVER_HANDLE pHandle, uint32_t nChn, RTSP_SESS_ATTR_T* pstSessAttr);
int32_t RTSP_SERVER_UpdateSessionAttr(RTSP_SERVER_HANDLE pHandle, uint32_t nChn, const RTSP_SESS_ATTR_T* pstSessAttr);
int32_t RTSP_SERVER_RestartSessions(RTSP_SERVER_HANDLE pHandle);
int32_t RTSP_SERVER_Start(RTSP_SERVER_HANDLE pHandle);
int32_t RTSP_SERVER_Stop(RTSP_SERVER_HANDLE pHandle);
int32_t RTSP_SERVER_SendVideo(RTSP_SERVER_HANDLE pHandle, uint8_t nChn, const uint8_t* pBuf, uint32_t nLen, uint64_t nPts, uint8_t bIFrame);
int32_t RTSP_SERVER_SendAudio(RTSP_SERVER_HANDLE pHandle, uint8_t nChn, const uint8_t* pBuf, uint32_t nLen, uint64_t nPts);
int32_t RTSP_SERVER_GetIP(char* pIPAddr, uint32_t nLen);

#ifdef __cplusplus
}
#endif

#endif  // __RTSP_SERVER_H__
