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
 * @file    media_flow.h
 * @brief   L2 media control layer - top-level media flow orchestration.
 *
 * This header owns only the flow-level state and entry points:
 * - MEDIA_FLOW_S (INI/media configuration in, running context out);
 * - MEDIA_CONTEXT_S, the running global context (configuration pointers, command service,
 *   module handles and the per-module thread contexts);
 * - media_flow_setup() / media_flow_teardown().
 *
 * Channel/thread definitions live with their owners so this header stays a control-layer view:
 *   - media_thread_base.h : VENC/IVES/SKEL/RGN/merge/JPEG capture and composition threads
 *   - media_imu.h         : IMU capture thread
 *   - media_stereo.h      : stereo depth worker/output threads
 *
 * Key design points:
 * - one independent thread per service channel, so switching the resolution of one channel
 *   does not affect the others;
 * - all sub-module handles converge into MEDIA_CONTEXT_S, and teardown selectively rolls back
 *   by handle validity, so setup needs no multi-level rollback labels;
 * - stereo depth and IMU are optional pipelines; when disabled no thread is created and no
 *   resource is used.
 */
#ifndef _MEDIA_FLOW_H_
#define _MEDIA_FLOW_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_rtsp.h"
#include "sdk_hal_nt.h"
#include "com_uvc.h"
#include "com_imu_inf.h"
#include "sdk_hal_ivps.h"
#include "sdk_hal_multigridedisp.h"
#include "sdk_hal_venc.h"
#include "sdk_hal_ives.h"
#include "sdk_hal_skel.h"
#include "sdk_hal_audio.h"
#include "sdk_hal_base.h"
#include "sdk_hal_sensor.h"
#include "sdk_hal_rgn.h"
#include "media_cfg.h"
#include "media_cmd.h"
#include "media_thread_base.h"
#include "media_imu.h"
#include "media_stereo.h"
#include "media_tsync.h"


/**
 * @brief Media layer global handles.
 *
 * Global context of the running media layer, organized by functional area:
 *   1. INI configuration and media configuration pointers
 *   2. CMD command service
 *   3. Service thread contexts (one independent thread per channel)
 *   4. Handles of the sub-service modules
 *
 * @note Handle fields are created one by one in setup, and teardown decides by non-NULL means valid whether to release them,
 *       so a failed creation must explicitly set NULL, otherwise the rollback releases an uninitialized handle.
 */
/* Forward declaration; the full definition follows below. */
typedef struct MEDIA_CONTEXT_S MEDIA_CONTEXT_S;

struct MEDIA_CONTEXT_S {
    /*==========================================================================
     * 1. INI configuration and media configuration pointers
     *==========================================================================*/
    COM_CFG_INI_S                  *pstComCfgIni                        ;  /* INI configuration pointer */
    MEDIA_CFG_S                    *pstMediaCfg                         ;  /* Media configuration pointer */
    SDK_HAL_VIN_ROTATION_E          eCurRotation                        ;  /* Current VIN rotation angle */

    /*==========================================================================
     * 3. CMD command service
     *==========================================================================*/
    MEDIA_CMD_CTX_S                 stCmd                               ;  /* CMD service context */

    /*==========================================================================
     * 4. Service thread contexts
     *
     * VENC H26x/JPEG, IVES motion detection and SKEL all use one independent thread per channel,
     * with channels decoupled so switching the resolution of one channel does not affect the others.
     *==========================================================================*/

    /* 4.1 VENC H26x single-channel bitstream fetch thread */
    MEDIA_VENC_CHN_THREAD_S         stVencChnThreads[MEDIA_VENC_CHN_NUM];

    /* 4.2 JPEG bitstream fetch thread */
    MEDIA_THREAD_CTX_S              stJpegThread                        ;

    /* 4.3 IVES motion detection frame fetch threads (one independent thread per channel) */
    MEDIA_IVES_CHN_THREAD_S         stIvesChnThreads[MEDIA_IVES_CHN_NUM];

    /* 4.4 SKEL frame fetch threads (one independent thread per channel) */
    MEDIA_SKEL_CHN_THREAD_S         stSkelChnThreads[MEDIA_SKEL_CHN_NUM];

    /* 4.5 Audio stream fetch thread */
    MEDIA_THREAD_CTX_S              stAudioThread                       ;

    /* 4.6 Audio streaming thread (AO prompt tone playback) */
    MEDIA_THREAD_CTX_S              stAudioPushThread                   ;

    /* 4.7 RGN timestamp refresh threads */
    MEDIA_RGN_TIME_THREAD_S         stRgnTimeThreads[MEDIA_RGN_TIME_CHN_NUM];

    /* 4.8 IMU capture thread (optional, created only when [IMU] enable=1) */
    COM_IMU_HANDLE                  hImu                            ;  /* IMU instance handle (com_imu) */
    MEDIA_IMU_THREAD_S              stImuThread                     ;  /* IMU producer thread and related statistics */
    volatile APP_U64                 au64LastVencPtsUs[APP_VENC_CHN_NUM];  /* Latest frame PTS of each VENC channel (for multi-camera/IMU timestamp checks) */

    /* 4.9 Stereo depth worker/output threads (optional, [StereoDepth] enable=1) */
    MEDIA_STEREO_THREAD_S           stStereoThread                  ;

    /* 4.10 Cross-board time-sync / frame-trigger session (optional, FV_TSF=1).
     * The session drives the camera trigger from a shared reference; on AX637 it takes over
     * LPWM chn8, so the sensor HAL skips that channel when enabled. */
    MEDIA_TSYNC_THREAD_S           stTsync                          ;

    /*==========================================================================
     * 5. Handles of the sub-service modules
     *==========================================================================*/
    SENSOR_HANDLE                   hSensor                             ;  /* Sensor management handle */
    BASE_HANDLE                     hBase                               ;  /* Base initialization module handle */
    IVPS_HANDLE                     hIvps                               ;  /* IVPS management handle */
    MULTIGRIDEDISP_HANDLE           hGridDisp                           ;  /* Multi-grid display handle (canvas + OSD) */
    VENC_HANDLE                     hVenc                               ;  /* VENC management handle */
    RTSP_HANDLE                     hRtsp                               ;  /* RTSP streaming handle */
    COM_UVC_HANDLE                  hUvc                                ;  /* UVC handle (single instance covering all channels) */
    APP_S32                          eStreamOutMode                      ;  /* ini stream_out_mode: COM_CFG_STREAM_OUT_MODE_E */
    SKEL_HANDLE                     hSkel                               ;  /* SKEL management handle */
    IVES_HANDLE                     hIves                               ;  /* IVES management handle */
    AUDIO_AI_HANDLE                 hAudioAi                            ;  /* Audio AI module handle */
    AUDIO_AO_HANDLE                 hAudioAo                            ;  /* Audio AO module handle */
    RGN_HANDLE                      hRgn                                ;  /* RGN management handle */
    SDK_HAL_NT_HANDLE               hNt                                 ;  /* NT debug service handle */
    MEDIA_GRIDDISP_THREAD_S           stGridDispThread                      ;  /* Grid composition thread */

    /* Scene-time PTS of the composed grid canvas, published by the composer and
     * read by the grid channel's GetStream thread.
     *
     * The encoder replaces u64PTS with its own output stamp, so the bitstream
     * PTS means "time it came out" while depth and IMU report "time it
     * happened".  Publishing the canvas PTS lets AXTS carry the scene time.
     * Single writer, single reader, aligned APP_U64: no lock needed. */
    volatile APP_U64                     u64GridScenePtsUs                   ;  /* VIN-derived PTS of the latest canvas, 0 = none */
    /* Tile-vs-canvas residual, computed inside the composer round: reading the
     * two volatile PTS values separately from the CMD thread pairs a new tile
     * with the previous canvas and fabricates a frame of skew. */
    volatile APP_S64                     s64TileCanvasDeltaUs                ;  /* tile - canvas of the last completed round */
    volatile APP_U64                     u64StereoTilePtsUs                  ;  /* VIN PTS of the stereo eye pair in that canvas, 0 = not displayed */
    MEDIA_JPEG_MANUAL_THREAD_S      stJpegManualThread                  ;  /* On-demand JPEG snapshot thread */

    /*==========================================================================
     * 6. VB pool runtime state
     *==========================================================================*/
    APP_BOOL                         bPublicPoolInited                   ;  /* Whether the public VB pool is initialized */
    APP_BOOL                         bSyncStarted                        ;  /* Whether 1-PWM-to-N sync is started (teardown must stop it) */
};

/*==============================================================================
 * Media service layer flow control structure, similar to the global handles, used to wire the whole media pipeline together.
 *============================================================================*/
typedef struct {

    //  Input
    COM_CFG_INI_S       *pstComCfgIni;              /* Parsed INI configuration pointer */
    MEDIA_CFG_S         *pstMediaCfg;               /* Media configuration pointer */

    //  Output
    MEDIA_CONTEXT_S     *pstMediaCtx;                 /* Media flow control context pointer */
} MEDIA_FLOW_S;

/*==============================================================================
 * Interface declarations
 *============================================================================*/

/**
 * @brief Initialize and orchestrate the L2 media flow as described in the design document.
 *
 * Order: base module -> public VB pool -> downstream channels -> IVPS/RGN -> stream output backends -> the various threads
 * -> Sensor -> Link -> NT. The link table must be built after the Sensor is opened (AX650 requires both ends to exist).
 *
 * @param[in,out] pstMediaFlow Media flow structure; takes INI/media configuration in, outputs pstMediaCtx.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure (already rolled back internally).
 *
 * @note Any failing step goes to EXIT, where media_flow_teardown() releases resources in reverse order by handle validity.
 * @note Audio and UVC are best effort: an initialization failure only warns and does not block the video pipeline.
 */
APP_S32 media_flow_setup(MEDIA_FLOW_S *pstMediaFlow);

/**
 * @brief Release the L2 media flow resources in reverse initialization order.
 *
 * @param[in,out] pstMediaFlow Media flow structure; input only, pstMediaCtx is set to NULL on return.
 *
 * @return APP_SUCCESS on success; otherwise the first failure code (remaining errors are only logged).
 *
 * @note All worker threads must exit before modules and the public VB pool are torn down, otherwise a use-after-free occurs.
 * @note Safe to call repeatedly: handles are set to NULL right after release, so a second call skips them.
 */
APP_S32 media_flow_teardown(MEDIA_FLOW_S *pstMediaFlow);

#ifdef __cplusplus
}
#endif

#endif /* _MEDIA_FLOW_H_ */
