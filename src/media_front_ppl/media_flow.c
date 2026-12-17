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
 * @file    media_flow.c
 * @brief   L2 media control layer - media flow orchestration implementation.
 *
 * ============================================================================
 * Orchestration model (identical for AX615 / AX637 / AX650)
 * ============================================================================
 *
 * This file owns two ordered sequences: how the pipeline is brought up and how
 * it is taken down. Everything a platform can differ in is decided before these
 * sequences run (ini + caps), so the sequences themselves stay platform-neutral.
 *
 *   setup (media_flow_setup)                 teardown (media_flow_teardown)
 *   ------------------------                 ----------------------------
 *   1  validate config                       a  stop worker threads (reverse)
 *   2  alloc media context                   b  stop aux threads (IMU, cmd)
 *   3  sdk_hal_base_init  (ko, IMU hw)       c  unlink modules
 *   4  create public VB pool                 d  stop output (RTSP -> UVC)
 *   5  create sinks: VENC, SKEL, IVES,       e  stop NT
 *      audio (audio is best effort)          f  stop sensor (serdes first)
 *   6  create IVPS groups/channels, RGN      g  stop sync source, unload ko
 *   7  create grid display (own handle)      h  release RGN / grid canvas
 *   8  start output (UVC and/or RTSP)        i  destroy IVPS
 *   9  start worker threads (tap -> encode)  j  destroy IVES / SKEL / VENC
 *   10 start CMD service                     k  destroy audio (AO, AI)
 *   11 bind SKEL results to RGN OSD          l  destroy public VB pool
 *   12 open sensors (this creates VIN,       m  sdk_hal_base_deinit
 *      ISP and, when configured, the           n  free media context
 *      shared sync source)
 *   13 link modules (after both ends exist),
 *      start VENC channels
 *   14 init NT debug service
 *
 * Why this order:
 *   - sinks before sources: a VENC/IVPS channel must exist before a link or a
 *     tap thread can reference it;
 *   - sensors before links: the link API requires both end modules to exist;
 *   - threads after the channels they read, and stopped before those channels
 *     are destroyed;
 *   - the public VB pool is released last, after every consumer is gone.
 *
 * Data path, once the order above has done its job:
 *
 *   sensor -> VIN -> IVPS --(link)--> VENC --> output (RTSP / UVC)
 *                        \--(tap)---> SKEL / IVES / grid display --> VENC
 *
 * Platform differences, all resolved before the sequences start:
 *   - capability gating : SKEL / IVES / Stereo / GDC / SerDes (caps + ini);
 *     a gated-out module returns success from its stub, so the same sequence
 *     still runs on AX637.
 *   - capture mode      : normal vs sync (media_cfg_sensor_init());
 *   - sync source       : PWM / GPIO / FSIN, or none;
 *   - explicit topology : [pathN] ini sections replace the default numbering.
 *
 * Auxiliary paths never gate the video path: IMU, audio and UVC failures are
 * logged and degraded, because a missing USB host or codec must not stop the
 * cameras from streaming.
 * ============================================================================
 */
#include <stdlib.h>
#include <string.h>
#include "sdk_hal_nt.h"
#include "com_rtsp.h"
#include "sdk_hal_base.h"
#include "sdk_hal_sensor.h"
#include "sdk_hal_ivps.h"
#include "sdk_hal_venc.h"
#include "sdk_hal_ives.h"
#include "sdk_hal_skel.h"
#include "sdk_hal_audio.h"
#include "sdk_hal_rgn.h"
#include "media_cfg.h"
#include "media_thread_base.h"
#include "media_imu.h"
#include "media_stereo.h"
#include "media_flow.h"
#include "media_cmd.h"
#include "com_uvcg.h"
#include "com_hw_adapt.h"


/**
 * @brief Check that the key configuration required by media_flow_setup is complete.
 *
 * Before allocating hardware resources, check for NULL pointers, out-of-range values and count limits in one pass,
 * so setup does not fail halfway and require teardown to infer which step went wrong.
 *
 * @param[in] pstMediaCfg  Media configuration table; input.
 * @param[in] pstComCfgIni INI configuration context; input.
 *
 * @return APP_SUCCESS when the check passes; APP_ERR_* when the configuration is invalid.
 *
 * @note In pure stereo mode there are no IVPS/multimedia channels, so the IVPS configuration may be empty;
 *       pIvpsChnCfg is only required non-NULL when u8GrpNum > 0.
 * @note This is a read-only check that modifies no configuration.
 */
static APP_S32 media_flow_check_cfg(const MEDIA_CFG_S *pstMediaCfg, const COM_CFG_INI_S *pstComCfgIni)
{
    /* A. Check the input and sub-configuration pointers for NULL before dereferencing any member, otherwise missing configuration crashes during validation. */
    SAMPLE_CHECK((!pstMediaCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstComCfgIni), APP_ERR_POINTER_INVALID);
    /* B. The Setup parameters of each sub-module must already be built by media_cfg_init. */
    SAMPLE_CHECK((!pstMediaCfg->pstPrivatePoolArgs), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstMediaCfg->pstPublicPoolArgs), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstMediaCfg->pstVencArgs), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstMediaCfg->pstSkelArgs), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstMediaCfg->pstIvesMdArgs), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstMediaCfg->pstAudioAiArgs), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstMediaCfg->pstAudioAoArgs), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstMediaCfg->pstRgnArgs), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstMediaCfg->pstNtCfg), APP_ERR_POINTER_INVALID);

    /* Camera count must be in [1, APP_MAX_CAMERA_NUM]; private RAW pools may be 0 in online SDR direct mode. */
    SAMPLE_CHECK((pstComCfgIni->u8CamCnt == 0 ||
                  pstComCfgIni->u8CamCnt > APP_MAX_CAMERA_NUM), APP_ERR_INVALID_PARAM);
    /* IVPS/multimedia channels do not exist when all cameras are stereo, so they may be empty. */
    if (pstMediaCfg->pstIvpsArgs && pstMediaCfg->pstIvpsArgs->u8GrpNum > 0) {
        SAMPLE_CHECK((!pstMediaCfg->pIvpsChnCfg), APP_ERR_POINTER_INVALID);
    }
    /* C. The internal array members of each sub-configuration must be allocated. */
    SAMPLE_CHECK((!pstMediaCfg->pstVencArgs->pChnCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstMediaCfg->pstLinkTable), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstMediaCfg->pstPublicPoolArgs->pPoolCfg), APP_ERR_POINTER_INVALID);
    if (pstMediaCfg->pstPrivatePoolArgs->u8PoolCfgCnt > 0) {
        SAMPLE_CHECK((!pstMediaCfg->pstPrivatePoolArgs->pPoolCfg), APP_ERR_POINTER_INVALID);
    }
    if (pstMediaCfg->pstRgnArgs->u32HandleNum > 0) {
        SAMPLE_CHECK((!pstMediaCfg->pstRgnArgs->pHandleCfg), APP_ERR_POINTER_INVALID);
    }
    APP_LOG("cfg check: ivpsChnCnt=%u (max %u) vencChnCnt=%u h26x=%u",
            pstMediaCfg->stOutput.u32IvpsChnCnt, (APP_U32)MEDIA_IVPS_CHN_NUM,
            pstMediaCfg->stOutput.u32VencChnCnt, pstMediaCfg->stOutput.u32H26xChnCnt);
    /* D. The counts must not exceed the static array capacity of each module, otherwise indexed writes overflow later. */
    SAMPLE_CHECK((pstMediaCfg->stOutput.u32IvpsChnCnt > MEDIA_IVPS_CHN_NUM), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((pstMediaCfg->stOutput.u32VencChnCnt > APP_VENC_CHN_NUM), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((pstMediaCfg->pstSkelArgs->u32ChnCnt > MEDIA_SKEL_CHN_NUM), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((pstMediaCfg->pstIvesMdArgs->u32ChnCnt > MEDIA_IVES_CHN_NUM), APP_ERR_INVALID_PARAM);

    /* E. When a count is greater than 0, the matching array must be allocated. */
    if (pstMediaCfg->pstSkelArgs->u32ChnCnt > 0) {
        SAMPLE_CHECK((!pstMediaCfg->pstSkelArgs->pChnCfg), APP_ERR_POINTER_INVALID);
    }
    if (pstMediaCfg->pstIvesMdArgs->u32ChnCnt > 0) {
        SAMPLE_CHECK((!pstMediaCfg->pstIvesMdArgs->pChnCfg), APP_ERR_POINTER_INVALID);
    }
    /* Streamable channels that are not carried by UVC need an RTSP channel table; a missing
     * table with pstRtspTable->u32ChnCnt > 0 means media_cfg_rtsp_nt_init already failed. */
    if (pstMediaCfg->pstRtspTable->u32ChnCnt > 0) {
        SAMPLE_CHECK((!pstMediaCfg->pstRtspTable->pstChnCfg), APP_ERR_POINTER_INVALID);
    }

    return APP_SUCCESS;
}


/**
 * @brief Bring up every requested stream output backend.
 *
 * The ini decides the mode, not the platform: UVC channels present -> in-process
 * USB gadget, RTSP channels present -> RTSP server. Both may be active at the
 * same time and neither implies the other.
 *
 * Failure policy differs per backend on purpose:
 *   - UVC is best effort. The board may not be plugged into a host yet, so a
 *     failure only disables the USB endpoint and the encode pipeline keeps
 *     running (gadget rolled back).
 *   - RTSP is a hard requirement. A stream the ini asked for but that cannot be
 *     served fails setup instead of silently disappearing.
 *
 * @param[in,out] pstMediaCtx Media runtime context.
 *
 * @return APP_SUCCESS, or the com_rtsp_init error.
 */
static APP_S32 media_flow_output_start(MEDIA_CONTEXT_S *pstMediaCtx)
{
    const MEDIA_CFG_S      *pstMediaCfg  = pstMediaCtx->pstMediaCfg;
    const COM_RTSP_TABLE_S *pstRtspTable = pstMediaCfg->pstRtspTable;
    APP_BOOL                bUvcUp       = APP_FALSE;
    APP_S32                 s32Ret       = APP_SUCCESS;

    /* 1. UVC preview (optional): gadget first, then the V4L2 device owner. */
    if (pstMediaCfg->stUvcTable.pstCfgs && pstMediaCfg->stUvcTable.u32ChnCnt > 0) {
        if (APP_SUCCESS != com_uvcg_start(&pstMediaCfg->stUvcGadgetCfg)) {
            APP_LOG_ERR("UVC gadget start failed: running without UVC preview");
        } else {
            s32Ret = com_uvc_init(&pstMediaCfg->stUvcTable, &pstMediaCtx->hUvc);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_WAR("UVC init failed, s32Ret=0x%x: running without UVC output", s32Ret);
                pstMediaCtx->hUvc = NULL;
                (void)com_uvcg_stop();
                s32Ret = APP_SUCCESS;
            } else {
                bUvcUp = APP_TRUE;
            }
        }
    }

    pstMediaCtx->eStreamOutMode = bUvcUp ? COM_CFG_STREAM_OUT_UVC
                                         : COM_CFG_STREAM_OUT_RTSP;

    /* 2. RTSP streams (required when the ini declares any). */
    if (pstRtspTable && pstRtspTable->u32ChnCnt > 0 && pstRtspTable->pstChnCfg) {
        s32Ret = com_rtsp_init(pstRtspTable, &pstMediaCtx->hRtsp);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("com_rtsp_init failed, s32Ret=0x%x", s32Ret);
            return s32Ret;
        }
        APP_LOG("RTSP initialized with %u channel(s)", pstRtspTable->u32ChnCnt);
    } else if (!bUvcUp) {
        APP_LOG_WAR("No stream output channel enabled, skip output init");
    }

    return APP_SUCCESS;
}

/**
 * @brief Stop the stream output backends in reverse start order.
 *
 * RTSP goes first (it references VENC channels), then the UVC device node, and the
 * gadget is removed last so the USB host sees a clean disconnect.
 *
 * @param[in,out] pstMediaCtx Media runtime context.
 */
static APP_VOID media_flow_output_stop(MEDIA_CONTEXT_S *pstMediaCtx)
{
    if (pstMediaCtx->hRtsp) {
        APP_S32 s32Ret = com_rtsp_deInit(pstMediaCtx->hRtsp);

        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("com_rtsp_deInit failed, s32Ret=0x%x", s32Ret);
        }
        pstMediaCtx->hRtsp = NULL;
    }

    if (pstMediaCtx->hUvc) {
        APP_S32 s32Ret = com_uvc_deinit(pstMediaCtx->hUvc);

        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("com_uvc_deinit failed, s32Ret=0x%x", s32Ret);
        }
        pstMediaCtx->hUvc = NULL;
    }

    (void)com_uvcg_stop();
}

/**
 * @brief Media flow startup orchestration.
 *
 * Execution flow (same sequence on every platform; the file header explains
 * why the order matters):
 *  1. Validate the arguments and allocate the media context;
 *  2. sdk_hal_base_init (kernel modules, IMU hw) and the public VB pool;
 *  3. Create the sinks: VENC, SKEL, IVES, audio (best effort);
 *  4. Create the IVPS groups/channels, RGN and the grid display service;
 *  5. Start the output backends (UVC and/or RTSP, per ini);
 *  6. Start the worker threads (IMU, VENC/JPEG/IVES/SKEL/grid/audio/RGN) and the CMD service;
 *  7. Bind SKEL results to the RGN overlay;
 *  8. Open the sensors (this also starts the configured sync source), then link
 *     the modules and start the VENC channels;
 *  9. Initialize the NT debug service.
 *
 * Error handling principle: any failing step jumps to EXIT, where media_flow_teardown() releases resources selectively
 * in reverse order by handle validity, avoiding stacked multi-level rollback labels inside setup.
 *
 * @param[in,out] pstMediaFlow Media flow structure; takes INI/media configuration in, outputs pstMediaCtx.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure (already rolled back, pstMediaCtx is no longer valid).
 *
 * @note Audio AI/AO and UVC are auxiliary pipelines; an initialization failure only warns and nulls the handle without interrupting video.
 * @note The Sensor must be opened before the link table is built: AX650 AX_SYS_Link requires both modules to exist.
 * @note After a successful return, media_flow_teardown() must release it, and setup must not be called again.
 */
APP_S32 media_flow_setup(MEDIA_FLOW_S *pstMediaFlow)
{
    /*============================================================================
     * Local variable definitions
     *============================================================================*/
    APP_S32              s32Ret          = APP_SUCCESS;
    MEDIA_CONTEXT_S    *pstMediaCtx     = NULL;
    MEDIA_CFG_S        *pstMediaCfg     = NULL;
    COM_CFG_INI_S      *pstComCfgIni    = NULL;
    APP_BOOL             bJpegChnEnable  = APP_FALSE;
    APP_U32              u32Idx          = 0;

    /*============================================================================
     * Step 1 : Validate the input arguments
     *============================================================================*/
    SAMPLE_CHECK((!pstMediaFlow), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstMediaFlow->pstComCfgIni), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstMediaFlow->pstMediaCfg), APP_ERR_POINTER_INVALID);

    pstMediaCfg   = pstMediaFlow->pstMediaCfg;
    /* In SerDes mode the camera count, aliases and VC come from the board probe, so every consumer
     * below must read the effective table instead of the raw ini. */
    pstComCfgIni  = (pstMediaCfg->pstSerdes && pstMediaCfg->pstSerdes->pstEffectiveCfg)
                    ? pstMediaCfg->pstSerdes->pstEffectiveCfg : pstMediaFlow->pstComCfgIni;
    s32Ret = media_flow_check_cfg(pstMediaCfg, pstComCfgIni);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), s32Ret);

    /*============================================================================
     * Step 2 : Allocate memory for the media context control handle
     *============================================================================*/
    pstMediaCtx = (MEDIA_CONTEXT_S*)malloc(sizeof(MEDIA_CONTEXT_S));
    SAMPLE_CHECK((!pstMediaCtx), APP_ERR_MALLOC_FAILED);
    memset(pstMediaCtx, 0, sizeof(MEDIA_CONTEXT_S));
    /* Attach it to the flow structure first: any later failure can reach teardown through it from EXIT. */
    pstMediaFlow->pstMediaCtx = pstMediaCtx;

    /* Save the INI and media configuration pointers; later steps access them through pstMediaCtx */
    pstMediaCtx->pstMediaCfg  = pstMediaCfg;
    pstMediaCtx->pstComCfgIni = (COM_CFG_INI_S *)pstComCfgIni;

    /*============================================================================
     * Step 2.0 : Time-sync / external frame-trigger preparation
     *
     * Must run before the sensor is opened: on AX637 it tells the IMX273 slave path to leave
     * LPWM chn8 to /dev/ax_frame_pulse instead of programming its own frame trigger.
     *============================================================================*/
    media_tsync_prepare(pstMediaCtx);

    /*============================================================================
     * Step 2.1 : SDK base initialization
     *
     * The multi-camera sync hardware and the IMU chip driver are convenience pre-init steps of
     * sdk_hal_base_init(); their parameters are assembled by media_cfg_base_init().
     *============================================================================*/
    s32Ret = sdk_hal_base_init(&pstMediaCtx->hBase, pstMediaCtx->pstMediaCfg->pstBaseArgs);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("sdk_hal_base_init failed, s32Ret=0x%x", s32Ret);
        goto EXIT;
    }

    /*============================================================================
     * Step 4 : Initialize the public VB memory pool
     *============================================================================*/
    s32Ret = sdk_hal_base_create_comvb(pstMediaCtx->hBase, pstMediaCtx->pstMediaCfg->pstPublicPoolArgs);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("sdk_hal_base_create_comvb failed, s32Ret=0x%x", s32Ret);
        goto EXIT;
    }
    pstMediaCtx->bPublicPoolInited = APP_TRUE;

    /*============================================================================
     * Step 5 : Establish the Link relationships
     * The early hook registers the link table here, before the VENC channels exist and before the IVPS
     * groups start, on platforms whose Link API allows it: the IVPS channel chooses its low-memory slice
     * output path when the group starts, so an IVPS->VENC link registered afterwards never feeds the
     * encoder HSK ring. On platforms whose Link API requires both end modules to exist, this hook is a
     * no-op and the table is applied at Step 12.1 instead.
     *============================================================================*/
    if (pstMediaCtx->pstMediaCfg->pstLinkTable && pstMediaCtx->pstMediaCfg->pstLinkTable->u32LinkCnt > 0) {
        s32Ret = sdk_hal_base_linkInitEarly(pstMediaCtx->hBase, pstMediaCtx->pstMediaCfg->pstLinkTable);
    }
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("sdk_hal_base_linkInitEarly failed, s32Ret=0x%x", s32Ret);
        goto EXIT;
    }

    /*============================================================================
     * Step 6 : Create the downstream module channels
     *============================================================================*/
    if (pstMediaCtx->pstMediaCfg->pstVencArgs &&
        pstMediaCtx->pstMediaCfg->stOutput.u32VencChnCnt > 0) {
        s32Ret = sdk_hal_venc_setup(pstMediaCtx->pstMediaCfg->pstVencArgs, &pstMediaCtx->hVenc);
    }
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("sdk_hal_venc_setup failed, s32Ret=0x%x", s32Ret);
        goto EXIT;
    }

    if (pstMediaCtx->pstMediaCfg->pstSkelArgs && pstMediaCtx->pstMediaCfg->pstSkelArgs->u32ChnCnt > 0) {
        s32Ret = sdk_hal_skel_setup(pstMediaCtx->pstMediaCfg->pstSkelArgs, &pstMediaCtx->hSkel);
    }
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("sdk_hal_skel_setup failed, s32Ret=0x%x", s32Ret);
        goto EXIT;
    }

    if (pstMediaCtx->pstMediaCfg->pstIvesMdArgs && pstMediaCtx->pstMediaCfg->pstIvesMdArgs->u32ChnCnt > 0) {
        s32Ret = sdk_hal_ives_md_setup(pstMediaCtx->pstMediaCfg->pstIvesMdArgs, &pstMediaCtx->hIves);
    }
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("sdk_hal_ives_md_setup failed, s32Ret=0x%x", s32Ret);
        goto EXIT;
    }

    /* Audio is an auxiliary pipeline: a missing codec or device must not tear down the video pipeline, so on initialization failure
     * the handle is only nulled; the later media_audio_*Start() calls see the NULL handle and skip thread creation. */
    s32Ret = sdk_hal_audio_ai_setup(pstMediaCtx->pstMediaCfg->pstAudioAiArgs, &pstMediaCtx->hAudioAi);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_WAR("sdk_hal_audio_ai_setup failed, s32Ret=0x%x: running without audio capture", s32Ret);
        pstMediaCtx->hAudioAi = NULL;
        /* The error code must be cleared after degradation, otherwise it blocks later steps (for example a pure stereo configuration without IVPS). */
        s32Ret = APP_SUCCESS;
    }

    s32Ret = sdk_hal_audio_ao_setup(pstMediaCtx->pstMediaCfg->pstAudioAoArgs, &pstMediaCtx->hAudioAo);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_WAR("sdk_hal_audio_ao_setup failed, s32Ret=0x%x: running without audio playback", s32Ret);
        pstMediaCtx->hAudioAo = NULL;
        s32Ret = APP_SUCCESS;
    }


    /*============================================================================
     * Step 7 : Create IVPS groups/channels and initialize RGN
     *============================================================================*/
    if (pstMediaCtx->pstMediaCfg->pstIvpsArgs) {
        s32Ret = sdk_hal_ivps_setup(pstMediaCtx->pstMediaCfg->pstIvpsArgs, &pstMediaCtx->hIvps);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_ivps_setup failed, s32Ret=0x%x", s32Ret);
            goto EXIT;
        }
    }

    if (pstMediaCtx->pstMediaCfg->pstRgnArgs && pstMediaCtx->pstMediaCfg->pstRgnArgs->u32HandleNum > 0) {
        s32Ret = sdk_hal_rgn_setup(pstMediaCtx->pstMediaCfg->pstRgnArgs, &pstMediaCtx->hRgn);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_rgn_setup failed, s32Ret=0x%x", s32Ret);
            goto EXIT;
        }
    }

    /* Multi-grid display: own handle and lifecycle, fed by media_griddisp_thread.
     * It only consumes frames, so it can be created after the IVPS groups exist. */
    if (pstMediaCtx->pstMediaCfg->pstGridDispCfg) {
        s32Ret = sdk_hal_multigridedisp_setup(pstMediaCtx->pstMediaCfg->pstGridDispCfg,
                                              &pstMediaCtx->hGridDisp);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_multigridedisp_setup failed, s32Ret=0x%x", s32Ret);
            goto EXIT;
        }
    }
    /*============================================================================
     * Step 8 : Establish the stream output backends (UVC preview and/or RTSP).
     *
     * The ini decides, not the platform: UVC channels present -> in-process USB
     * gadget; RTSP channels present -> RTSP server. Both can be active at once.
     *============================================================================*/
    s32Ret = media_flow_output_start(pstMediaCtx);
    if (APP_SUCCESS != s32Ret) {
        goto EXIT;
    }

    /*============================================================================
     * Step 9 : Start IMU capture (optional)
     *
     * The IMU thread starts before the video threads so the queue already has data when the first snapshot is written.
     * When [IMU] enable=0 this call returns directly and creates no thread.
     *============================================================================*/
    s32Ret = media_imu_getFrameStart(pstMediaCtx);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("media_imu_getFrameStart failed, s32Ret=0x%x", s32Ret);
        goto EXIT;
    }

    /*============================================================================
     * Step 9.1 : Start the various capture threads
     *============================================================================*/
    /* JPEG is an optional pipeline: the capture thread starts only when an enabled JPEG channel exists.
     * Do not probe pChnCfg[1] directly here, that slot may be an H26x channel. */

    const SDK_HAL_VENC_SETUP_ARGS_S *pVencArgs = pstMediaCfg->pstVencArgs;

    if (pVencArgs && pVencArgs->pChnCfg) {
        for (u32Idx = 0; u32Idx < pVencArgs->u32ChnCnt; u32Idx++) {
            const SDK_HAL_VENC_CHN_CFG_S *pChnCfg = pVencArgs->pChnCfg + u32Idx;
            if (pChnCfg->bChnEnable && pChnCfg->eType == SDK_HAL_VENC_PAYLOAD_JPEG) {
                bJpegChnEnable = APP_TRUE;
                break;
            }
        }
    }


    if (bJpegChnEnable) {
        s32Ret = media_jpeg_getStreamStart(pstMediaCtx);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("media_jpeg_getStreamStart failed, s32Ret=0x%x", s32Ret);
            goto EXIT;
        }
    }

    if (pstMediaCtx->pstMediaCfg->stOutput.u32IvesMdChnCnt > 0) {
        s32Ret = media_ives_ivps_getFrameStart(pstMediaCtx);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("media_ives_ivps_getFrameStart failed, s32Ret=0x%x", s32Ret);
            goto EXIT;
        }
    }

    if (pstMediaCtx->pstMediaCfg->stOutput.u32SkelChnCnt > 0) {
        s32Ret = media_skel_ivps_getFrameStart(pstMediaCtx);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("media_skel_ivps_getFrameStart failed, s32Ret=0x%x", s32Ret);
            goto EXIT;
        }
    }

    /* Multi-camera grid composition: pull each tile tap and push the canvas to the grid VENC channel. */
    if (pstMediaCtx->pstMediaCfg->pstGridDispCfg) {
        s32Ret = media_griddisp_start(pstMediaCtx);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("media_griddisp_start failed, s32Ret=0x%x", s32Ret);
            goto EXIT;
        }
    }

    /* On-demand JPEG snapshot thread (idle until "capjpeg" posts a request). */
    s32Ret = media_jpeg_manual_start(pstMediaCtx);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("media_jpeg_manual_start failed, s32Ret=0x%x", s32Ret);
        goto EXIT;
    }

    /* Audio capture->RTSP and AO prompt tone playback are auxiliary pipelines; when the matching handle is NULL
     * both Start functions return success directly. */
    s32Ret = media_audio_getStreamStart(pstMediaCtx);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("media_audio_getStreamStart failed, s32Ret=0x%x", s32Ret);
        goto EXIT;
    }
    s32Ret = media_audio_pushStreamStart(pstMediaCtx);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("media_audio_pushStreamStart failed, s32Ret=0x%x", s32Ret);
        goto EXIT;
    }

    if (pstMediaCtx->hRgn) {
        s32Ret = media_rgn_timeUpdateStart(pstMediaCtx);
    }
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("media_rgn_timeUpdateStart failed, s32Ret=0x%x", s32Ret);
        goto EXIT;
    }

    /*============================================================================
     * Step 10 : Start the CMD command service thread
     *============================================================================*/
    s32Ret = media_cmd_start(pstMediaCtx);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("media_cmd_start failed, s32Ret=0x%x", s32Ret);
        goto EXIT;
    }


    /*============================================================================
     * Step 11 : Bind Skel to RGN (smart analysis box drawing)
     *============================================================================*/

    /* Hand the RGN handle to the Skel module: after smart analysis (person/vehicle/face/license plate, etc.) completes,
     * an OSD detection box is overlaid on the IVPS frame. The Skel callback calls the RGN drawing interface through hRgn,
     * overlays the detection result on the video stream, closing the detection -> box drawing -> display loop */
    if (pstMediaCtx->pstMediaCfg->stOutput.u32SkelChnCnt > 0) {
        MEDIA_CFG_SKEL_CB_PARAM_S *pSkelCbParam =
            (MEDIA_CFG_SKEL_CB_PARAM_S *)pstMediaCtx->pstMediaCfg->pstSkelArgs->pChnCfg[0].pUserData;
        SAMPLE_CHECK_GOTO((!pSkelCbParam), APP_ERR_POINTER_INVALID, EXIT);
        pSkelCbParam->hRgn = pstMediaCtx->hRgn;
    }

    /*============================================================================
     * Step 12 : Sensor initialization
     *
     * sdk_hal_sensor_init() also starts the multi-camera sync source after the cameras are open
     * (the PWM/GPIO module has been loaded by sdk_hal_base_init() in Step 2.1).
     *============================================================================*/
    s32Ret = sdk_hal_sensor_init(pstMediaCtx->pstMediaCfg->pstSensorArgs, pstMediaCtx->pstMediaCfg->pstPrivatePoolArgs, &pstMediaCtx->hSensor);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("sdk_hal_sensor_init failed, s32Ret=0x%x", s32Ret);
        goto EXIT;
    }

    {
        APP_U32 u32Cam;

        for (u32Cam = 0; u32Cam < pstComCfgIni->u8CamCnt; u32Cam++) {
            (void)sdk_hal_sensor_mirror_flip(pstMediaCtx->hSensor, (APP_U8)u32Cam,
                                             pstMediaCtx->pstMediaCfg->pstSensorArgs->pstSensorCfg[u32Cam].eMirrorFlip);
        }
    }

    /*============================================================================
     * Step 12.0 : Start the time-sync session (optional, FV_TSF=1)
     *
     * The AX637 IMX273 runs as a trigger slave, so the first pulse must come after the camera is
     * open; starting here also keeps the pulse out of the sensor teardown window. On failure the
     * session is reported but setup continues: a camera that needs external triggering will simply
     * not produce frames, which is visible in the logs and in the status counters.
     *============================================================================*/
    s32Ret = media_tsync_start(pstMediaCtx);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_WAR("media_tsync_start failed, s32Ret=0x%x: continuing without external trigger", s32Ret);
        s32Ret = APP_SUCCESS;
    }

    /* SerDes CSI output is enabled only after the sensors, VIN and ISP are configured: the deserializer
     * keeps streaming on the shared port once started, so it must be the last link of the chain to go up. */
    if (pstMediaCfg->pstSerdes && pstMediaCfg->pstSerdes->hSerdes) {
        s32Ret = sdk_hal_serdes_start(pstMediaCfg->pstSerdes->hSerdes);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_serdes_start failed, s32Ret=0x%x", s32Ret);
            goto EXIT;
        }
    }

    /* Multi-camera external sync source: every sensor is now configured as APP_SNS_SYNC_SLAVE per the ini
     * and waits for the shared pulse. sync_mode=2 uses real PWM, sync_mode=3 uses GPIO/TCM;
     * the device node is no longer probed, and an initialization failure fails setup directly (so slave sensors do not wait forever). */
    pstMediaCtx->bSyncStarted = (COM_CFG_SYNC_MODE_NONE != pstComCfgIni->s32SyncMode) ? APP_TRUE : APP_FALSE;

    /* Stereo depth is optional and controlled by [StereoDepth] enable:
     *   enable=1: must be started after the sensors (the worker reads VIN chn0 directly);
     *   enable=0: no depth thread/NPU handle is created and both eye cameras stream as normal cameras. */
    if (pstMediaCtx->pstMediaCfg->pstStereo->bEnable) {
        s32Ret = media_stereo_start(pstMediaCtx);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("media_stereo_start failed, s32Ret=0x%x", s32Ret);
            goto EXIT;
        }
    } else {
        APP_LOG("stereo depth disabled by ini, skip start");
    }

    /*============================================================================
     * Step 12.1 : Establish the Link relationships (both end modules exist now)
     * Platforms that registered their table at Step 5 return success without linking twice.
     *============================================================================*/
    if (pstMediaCtx->pstMediaCfg->pstLinkTable && pstMediaCtx->pstMediaCfg->pstLinkTable->u32LinkCnt > 0) {
        s32Ret = sdk_hal_base_linkInit(pstMediaCtx->hBase, pstMediaCtx->pstMediaCfg->pstLinkTable);
    }
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("sdk_hal_base_linkInit failed, s32Ret=0x%x", s32Ret);
        goto EXIT;
    }

    /*============================================================================
     * Step 12.2 : Start VENC streaming
     *
     * sdk_hal_venc_setup() only creates the channels: on AX615 a link-mode channel rejects
     * AX_VENC_StartRecvFrame (AX_ERR_ILLEGAL_PARAM) until its source link is registered, and the link
     * can only be created after both ends exist (AX650 requirement). Start the channels here.
     *============================================================================*/
    if (pstMediaCtx->hVenc && pstMediaCfg->pstVencArgs) {
        for (u32Idx = 0; u32Idx < pstMediaCfg->pstVencArgs->u32ChnCnt; u32Idx++) {
            const SDK_HAL_VENC_CHN_CFG_S *pChnCfg = &pstMediaCfg->pstVencArgs->pChnCfg[u32Idx];

            if (!pChnCfg->bChnEnable) {
                continue;
            }

            s32Ret = sdk_hal_venc_start(pstMediaCtx->hVenc, pChnCfg->s32VeChn);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("sdk_hal_venc_start failed, chn=%d, s32Ret=0x%x", pChnCfg->s32VeChn, s32Ret);
                goto EXIT;
            }
        }
    }
    /* Start the fetch threads only after every channel is started: polling GetStream before
     * sdk_hal_venc_start() reports AX_ERR_VENC_NOT_START for each retry and pollutes the log. */
    if (pstMediaCtx->pstMediaCfg->stOutput.u32H26xChnCnt > 0) {
        s32Ret = media_venc_getStreamStart(pstMediaCtx);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("media_venc_getStreamStart failed, s32Ret=0x%x", s32Ret);
            goto EXIT;
        }
    }

    /*============================================================================
     * Step 13 : Initialize the NT debug service
     *============================================================================*/
    s32Ret = sdk_hal_nt_init(pstMediaCtx->pstMediaCfg->pstNtCfg, &pstMediaCtx->hNt);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("sdk_hal_nt_init failed, s32Ret=0x%x", s32Ret);
        goto EXIT;
    }
    APP_LOG("media_flow_setup done");
    return APP_SUCCESS;

EXIT:
    /* As soon as the context exists, roll back through the whole teardown: it releases handle by handle by validity,
     * so there is no need to record which step failed. */
    if (pstMediaFlow->pstMediaCtx) {
        APP_S32 s32CleanRet = media_flow_teardown(pstMediaFlow);
        if (APP_SUCCESS != s32CleanRet) {
            APP_LOG_ERR("media_flow_teardown failed during setup rollback, s32Ret=0x%x", s32CleanRet);
        }
    }

    return s32Ret;
}

/**
 * @brief Media flow stop and resource release orchestration.
 *
 * Execution flow:
 * 1. Let all worker threads exit first;
 * 2. Unbind the modules (Link);
 * 3. Deinitialize the Sensor and stop streaming;
 * 4. Tear down the remaining service modules in reverse setup order.
 *
 * Constraints:
 * - all threads must exit before the modules are torn down;
 * - the public VB pool must be released after IVPS teardown.
 *
 * @param[in,out] pstMediaFlow Media flow structure; input only, pstMediaCtx is set to NULL on return.
 *
 * @return APP_SUCCESS on success; otherwise the first failure code.
 *
 * @note Only the first error is recorded while later steps continue, so the release is as complete as possible.
 * @note Handles are set to NULL right after release, so this function is safe to call repeatedly (for example again after a failed setup rollback).
 */
APP_S32 media_flow_teardown(MEDIA_FLOW_S *pstMediaFlow)
{
    APP_S32          s32Ret      = APP_SUCCESS;
    APP_S32          s32FirstRet = APP_SUCCESS;
    MEDIA_CONTEXT_S *pstMediaCtx  = NULL;

    SAMPLE_CHECK((!pstMediaFlow), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstMediaFlow->pstMediaCtx), APP_ERR_POINTER_INVALID);

    pstMediaCtx = pstMediaFlow->pstMediaCtx;
    if (!pstMediaCtx) {
        return APP_ERR_POINTER_INVALID;
    }
    if (!pstMediaCtx->pstMediaCfg || !pstMediaCtx->pstComCfgIni) {
        APP_LOG_ERR("media_flow_teardown: incomplete context");
        return APP_ERR_POINTER_INVALID;
    }

    APP_LOG("media_flow_teardown start");

    /* ========== 1. Let all worker threads exit first ========== */
    /* Reverse of the start order: the last started stops first, so no thread produces frames during the stop. */
    /* Stop the frame trigger first: no pulse may outlive the camera teardown below. */
    s32Ret = media_tsync_stop(pstMediaCtx);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("media_tsync_stop failed, s32Ret=0x%x", s32Ret);
        s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
    }

    s32Ret = media_rgn_timeUpdateStop(pstMediaCtx);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("media_rgn_timeUpdateStop failed, s32Ret=0x%x", s32Ret);
        s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
    }

    s32Ret = media_audio_pushStreamStop(pstMediaCtx);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("media_audio_pushStreamStop failed, s32Ret=0x%x", s32Ret);
        s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
    }

    s32Ret = media_audio_getStreamStop(pstMediaCtx);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("media_audio_getStreamStop failed, s32Ret=0x%x", s32Ret);
        s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
    }

    s32Ret = media_skel_ivps_getFrameStop(pstMediaCtx);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("media_skel_ivps_getFrameStop failed, s32Ret=0x%x", s32Ret);
        s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
    }

    s32Ret = media_ives_ivps_getFrameStop(pstMediaCtx);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("media_ives_ivps_getFrameStop failed, s32Ret=0x%x", s32Ret);
        s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
    }

    /* Stereo depth is the last started pipeline, so it stops before the grid composer:
     * the worker holds VIN frames and must return them first. No call is needed when it is disabled. */
    if (pstMediaCtx->pstMediaCfg->pstStereo->bEnable) {
        s32Ret = media_stereo_stop(pstMediaCtx);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("media_stereo_stop failed, s32Ret=0x%x", s32Ret);
            s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
        }
    }

    s32Ret = media_griddisp_stop(pstMediaCtx);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("media_griddisp_stop failed, s32Ret=0x%x", s32Ret);
        s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
    }

    s32Ret = media_jpeg_manual_stop(pstMediaCtx);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("media_jpeg_manual_stop failed, s32Ret=0x%x", s32Ret);
        s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
    }

    s32Ret = media_jpeg_getStreamStop(pstMediaCtx);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("media_jpeg_getStreamStop failed, s32Ret=0x%x", s32Ret);
        s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
    }

    s32Ret = media_venc_getStreamStop(pstMediaCtx);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("media_venc_getStreamStop failed, s32Ret=0x%x", s32Ret);
        s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
    }

    /* ========== 2. Stop IMU after all video threads ==========
     * The JPEG save thread queries the IMU ring queue, so the queue must only be released after that thread exits,
     * otherwise a use-after-free is possible. */
    s32Ret = media_imu_getFrameStop(pstMediaCtx);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("media_imu_getFrameStop failed, s32Ret=0x%x", s32Ret);
        s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
    }

    s32Ret = media_cmd_stop(pstMediaCtx);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("media_cmd_stop failed, s32Ret=0x%x", s32Ret);
        s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
    }

    /* ========== 2. Unbind the module Links first (both end modules must still exist) ========== */
    if (pstMediaCtx->hBase && pstMediaCtx->hSensor) {
        s32Ret = sdk_hal_base_linkDeInit(pstMediaCtx->hBase);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_base_linkDeInit failed, s32Ret=0x%x", s32Ret);
            s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
        }
    }

    /* ========== 3. Stop NT / RTSP / Sensor / IVPS / RGN ========== */
    if (pstMediaCtx->hNt) {
        s32Ret = sdk_hal_nt_deInit(pstMediaCtx->hNt);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_nt_deInit failed, s32Ret=0x%x", s32Ret);
            s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
        }
        pstMediaCtx->hNt = NULL;
    }

    /* Stream output backends (RTSP and/or UVC), reverse of media_flow_output_start(). */
    media_flow_output_stop(pstMediaCtx);

    if (pstMediaCtx->hSensor) {
        /* Stop the shared CSI output before any VIN/ISP/sensor teardown, mirroring the start order. */
        if (pstMediaCtx->pstMediaCfg->pstSerdes && pstMediaCtx->pstMediaCfg->pstSerdes->hSerdes) {
            s32Ret = sdk_hal_serdes_stop(pstMediaCtx->pstMediaCfg->pstSerdes->hSerdes);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("sdk_hal_serdes_stop failed, s32Ret=0x%x", s32Ret);
                s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
            }
        }
        s32Ret = sdk_hal_sensor_deinit(pstMediaCtx->hSensor);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_sensor_deinit failed, s32Ret=0x%x", s32Ret);
            s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
        }
        pstMediaCtx->hSensor = NULL;
    }

    /* Turn off the sync source only after all sensors stop streaming, so that reloading a profile
     * reprograms the trigger timing cleanly. */
    if (pstMediaCtx->bSyncStarted) {
        (void)sdk_hal_sensor_sync_deinit(pstMediaCtx->pstComCfgIni ?
                                         pstMediaCtx->pstComCfgIni->s32SyncMode :
                                         COM_CFG_SYNC_MODE_NONE);
        pstMediaCtx->bSyncStarted = APP_FALSE;
    }
    /* Unload the sync module we loaded (GPIO is always reloaded next start to reset the pulse). */
    if (pstMediaCtx->pstComCfgIni) {
        com_hw_adapt_release(pstMediaCtx->pstComCfgIni->s32SyncMode);
    }

    if (pstMediaCtx->hRgn) {
        MEDIA_CFG_SKEL_CB_PARAM_S *pSkelCbParam = NULL;

        if (pstMediaCtx->pstMediaCfg->pstSkelArgs &&
            pstMediaCtx->pstMediaCfg->pstSkelArgs->pChnCfg &&
            pstMediaCtx->pstMediaCfg->pstSkelArgs->u32ChnCnt > 0) {
            pSkelCbParam = (MEDIA_CFG_SKEL_CB_PARAM_S *)
                pstMediaCtx->pstMediaCfg->pstSkelArgs->pChnCfg[0].pUserData;
        }
        if (pSkelCbParam) {
            pSkelCbParam->hRgn = NULL;
        }
        s32Ret = sdk_hal_rgn_teardown(pstMediaCtx->hRgn);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_rgn_teardown failed, s32Ret=0x%x", s32Ret);
            s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
        }
        pstMediaCtx->hRgn = NULL;
    }

    /* Release the canvas pool while the tap frames are already returned: the grid thread
     * stopped above, so no new frame can reference a canvas block. */
    if (pstMediaCtx->hGridDisp) {
        s32Ret = sdk_hal_multigridedisp_teardown(pstMediaCtx->hGridDisp);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_multigridedisp_teardown failed, s32Ret=0x%x", s32Ret);
            s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
        }
        pstMediaCtx->hGridDisp = NULL;
    }

    if (pstMediaCtx->hIvps) {
        s32Ret = sdk_hal_ivps_teardown(pstMediaCtx->hIvps);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_ivps_teardown failed, s32Ret=0x%x", s32Ret);
            s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
        }
        pstMediaCtx->hIvps = NULL;
    }


    /* ========== 3. Tear down downstream service modules in reverse setup order ========== */
    if (pstMediaCtx->hIves) {
        s32Ret = sdk_hal_ives_md_teardown(pstMediaCtx->hIves);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_ives_md_teardown failed, s32Ret=0x%x", s32Ret);
            s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
        }
        pstMediaCtx->hIves = NULL;
    }

    if (pstMediaCtx->hSkel) {
        s32Ret = sdk_hal_skel_teardown(pstMediaCtx->hSkel);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_skel_teardown failed, s32Ret=0x%x", s32Ret);
            s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
        }
        pstMediaCtx->hSkel = NULL;
    }

    if (pstMediaCtx->hVenc) {
        s32Ret = sdk_hal_venc_teardown(pstMediaCtx->hVenc);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_venc_teardown failed, s32Ret=0x%x", s32Ret);
            s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
        }
        pstMediaCtx->hVenc = NULL;
    }

    if (pstMediaCtx->hAudioAo) {
        s32Ret = sdk_hal_audio_ao_teardown(pstMediaCtx->hAudioAo);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_audio_ao_teardown failed, s32Ret=0x%x", s32Ret);
            s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
        }
        pstMediaCtx->hAudioAo = NULL;
    }

    if (pstMediaCtx->hAudioAi) {
        s32Ret = sdk_hal_audio_ai_teardown(pstMediaCtx->hAudioAi);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_audio_ai_teardown failed, s32Ret=0x%x", s32Ret);
            s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
        }
        pstMediaCtx->hAudioAi = NULL;
    }

    /* ========== 5. Release the public VB pool and the SDK base module ========== */
    if (pstMediaCtx->bPublicPoolInited) {
        s32Ret = sdk_hal_base_destroy_comvb(pstMediaCtx->hBase);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_base_destroy_comvb failed, s32Ret=0x%x", s32Ret);
            s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
        }
        pstMediaCtx->bPublicPoolInited = APP_FALSE;
    }

    if (pstMediaCtx->hBase) {
        s32Ret = sdk_hal_base_deinit(pstMediaCtx->hBase);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_base_deinit failed, s32Ret=0x%x", s32Ret);
            s32FirstRet = (APP_SUCCESS == s32FirstRet) ? s32Ret : s32FirstRet;
        }
        pstMediaCtx->hBase = NULL;
    }

    /* ========== 5. Free the media context control handle memory ========== */
    free(pstMediaCtx);
    /* Also clear the pointer in the flow structure so a repeated teardown returns an error instead of using a dangling pointer. */
    pstMediaFlow->pstMediaCtx = NULL;

    APP_LOG("media_flow_teardown done");
    return s32FirstRet;
}
