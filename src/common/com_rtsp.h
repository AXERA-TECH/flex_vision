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
 * @file    com_rtsp.h
 * @brief   L4 common support layer - RTSP streaming session setup and teardown interface declarations.
 *
 * The underlying layer is the pure C smolrtsp + RTSP session implementation (see src/common/com_rtsp_lib), with no C++/live555 dependency.
 * Exposes only four actions: set up session / send video / send audio / release session; business layers need not know protocol details.
 * Each VENC channel corresponds to one RTSP session (the channel number in the URL is the VENC channel number), and audio/video share the same session;
 * the port is fixed at 8554.
 */
#ifndef _COM_RTSP_H_
#define _COM_RTSP_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_define.h"

/** Default RTSP service port and stream path prefix (fixed by the underlying RTSP library). */
#define COM_RTSP_PORT             8554
#define COM_RTSP_STREAM_PREFIX    "axstream"

/** Default size of the per-channel RTSP video FIFO (2MB), used to smooth bitrate jitter. */
#define COM_RTSP_VIDEO_FIFO_SIZE  (2 * 1024 * 1024)
/** Default size of the per-channel RTSP audio FIFO (256KB); the audio bitrate is much lower than video, so it need not be large. */
#define COM_RTSP_AUDIO_FIFO_SIZE  (256 * 1024)
/** Audio parameter defaults: used when the caller passes 0. */
#define COM_RTSP_AUDIO_SAMPLE_RATE  16000
#define COM_RTSP_AUDIO_CHANNELS     1
#define COM_RTSP_AUDIO_AOT          1

/**
 * @brief Stream information pending RTSP transmission.
 *
 * @note pu8Addr is owned by the VENC stream-send thread; this module references it only during sending, neither copying nor taking over release.
 */
typedef struct {
    APP_U64  ulPhyAddr    ;                  /* Physical address of the stream. */
    APP_U8   *pu8Addr ;                      /* Virtual address of the stream. */
    APP_U32  u32Len       ;                  /* Stream length (bytes). */
    APP_U64  u64PTS       ;                  /* Stream PTS (timestamp). */
    APP_BOOL bIFrame      ;                  /* Whether this is a key frame (I frame). */
    APP_U32  u32Chn       ;                  /* VENC channel number, also the RTSP session channel number. */
    }       RTSP_STREAM_S;

/**
 * @brief RTSP payload type, neutral to both the SDK and the third-party library.
 *
 * com_rtsp.c maps it to the RTSP library's RTSP_PAYLOAD_TYPE_E when filling the session
 * attributes, so callers of this L4 interface never need an SDK or library enum.
 */
typedef enum {
    COM_RTSP_PT_H264 = 0,                    /* H.264 video. */
    COM_RTSP_PT_H265,                        /* H.265 video. */
    COM_RTSP_PT_MJPEG,                       /* Motion JPEG video. */
    COM_RTSP_PT_G711A,                       /* G.711 A-law audio. */
    COM_RTSP_PT_G711U,                       /* G.711 u-law audio. */
    COM_RTSP_PT_AAC,                         /* AAC audio. */
    COM_RTSP_PT_MAX,
} COM_RTSP_PT_E;

/**
 * @brief RTSP channel configuration information.
 */
typedef struct {
    APP_U32            u32VencChn        ;   /* Associated VENC channel number. */
    COM_RTSP_PT_E      ePayloadType      ;   /* Video payload type: H264 / H265 / MJPEG. */
    APP_BOOL           bEnableVideo      ;   /* Whether to enable video streaming on this channel. */
    APP_BOOL           bEnableAudio      ;   /* Whether to enable audio in this session. */
    COM_RTSP_PT_E      eAudioPayloadType ;   /* Audio payload type: G711A / G711U / AAC. */
    APP_U32            u32AudioSampleRate;   /* Audio sample rate; 0 means use the default. */
    APP_U8             u8AudioChnCnt     ;   /* Number of audio channels (1 means mono); 0 means use the default. */
    }                 COM_RTSP_CHN_CFG_S;

/**
 * @brief RTSP session table: channel configurations and their count.
 */
typedef struct {
    APP_U32            u32ChnCnt  ;  /* Number of valid entries in pstChnCfg */
    COM_RTSP_CHN_CFG_S *pstChnCfg ;  /* Channel configuration array; NULL when the count is 0 */
} COM_RTSP_TABLE_S;

/**
 * @brief RTSP session context.
 */
typedef struct {
    APP_BOOL        bInited          ;       /* Whether RTSP initialization has completed. */
    APP_VOID       *hRtsp            ;       /* RTSP library handle (opaque to this layer). */
    }              COM_RTSP_HANDLE_S;

/**
 * @brief RTSP service handle (opaque pointer, actually points to COM_RTSP_HANDLE_S).
 */
typedef APP_VOID *RTSP_HANDLE;

/**
 * @brief Initialize the RTSP service.
 *
 * @param[in]  pstTable    Session table: channel count and configuration array; at least one valid
 *                         video configuration is required.
 * @param[out] RtspHandle  Output RTSP management handle; set to NULL on failure.
 *
 * @return APP_SUCCESS Initialization succeeded.
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL.
 * @return APP_ERR_INVALID_PARAM The channel count is 0 or there is no valid session.
 * @return APP_ERR_MALLOC_FAILED Handle memory allocation failed.
 * @return APP_ERR_INIT_FAILED RTSP library initialization or startup failed.
 *
 * @note The port is fixed at 8554; initializing repeatedly in the same process fails, so deInit is required before re-init.
 * @note Channels with video disabled or a payload type other than H264/H265/MJPEG are skipped and do not join the session table.
 * @note Initialization fails when a channel number exceeds RTSP_MAX_CHN_NUM; the caller must keep VENC channel numbers in range.
 */
APP_S32 com_rtsp_init(const COM_RTSP_TABLE_S *pstTable, RTSP_HANDLE *RtspHandle);

/**
 * @brief De-initialize the RTSP service.
 *
 * @param[in] RtspHandle RTSP management handle.
 *
 * @return APP_SUCCESS Release succeeded.
 * @return APP_ERR_POINTER_INVALID The handle is NULL.
 *
 * @note Internally Stop stops listening first, then Deinit releases resources, and finally the handle is freed; the handle becomes invalid after returning and must not be reused.
 */
APP_S32 com_rtsp_deInit(RTSP_HANDLE RtspHandle);

/**
 * @brief Send one frame of video stream.
 *
 * @param[in] RtspHandle RTSP management handle.
 * @param[in] pStream    Stream information to send.
 *
 * @return APP_SUCCESS Send succeeded, or the stream was empty and skipped.
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL.
 * @return APP_ERR_INIT_FAILED RTSP has not been initialized.
 * @return APP_ERR_FATAL Library send failed.
 *
 * @note Returns success directly when the stream is empty (NULL address or zero length), so callers can call it unconditionally in frame-drop scenarios.
 * @note No internal synchronization; the caller must ensure streams of the same channel are sent serially in PTS order.
 */
APP_S32 com_rtsp_SendVideo(RTSP_HANDLE RtspHandle, RTSP_STREAM_S *pStream);

/**
 * @brief Send one frame of audio data to the specified RTSP channel.
 *
 * @param[in] RtspHandle RTSP management handle.
 * @param[in] u8Chn      RTSP session channel number (shared with video, i.e. the VENC channel number).
 * @param[in] pBuf       Audio data buffer.
 * @param[in] u32Len     Audio data length (bytes).
 * @param[in] u64PTS     Audio frame PTS.
 *
 * @return APP_SUCCESS Send succeeded.
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL.
 * @return APP_ERR_INIT_FAILED RTSP has not been initialized.
 * @return APP_ERR_FATAL Library send failed.
 */
APP_S32 com_rtsp_SendAudio(RTSP_HANDLE RtspHandle, APP_U8 u8Chn, const APP_U8 *pBuf, APP_U32 u32Len, APP_U64 u64PTS);

/**
 * @brief Query the local non-loopback IPv4 address used for RTSP URLs.
 *
 * @param[out] pIPAddr  Output buffer receiving the dotted IPv4 string.
 * @param[in]  u32Len   Buffer size in bytes (at least 16).
 *
 * @return APP_SUCCESS on success; APP_ERR_POINTER_INVALID or APP_ERR_INIT_FAILED on failure.
 */
APP_S32 com_rtsp_getIp(APP_CHAR *pIPAddr, APP_U32 u32Len);

#ifdef __cplusplus
}
#endif

#endif /* _COM_RTSP_H_ */
