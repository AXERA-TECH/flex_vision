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
 * @file    sdk_hal_skel.c
 * @brief   L3 SDK adaptation layer - SKEL/NPU intelligent analysis module implementation.
 *
 * Responsibility: wrap AX_SKEL_* initialization, handle creation, result callback registration and frame sending, exposing per-channel detection capability upward.
 *
 * Key design points:
 * - Each SKEL channel maps to one camera, and handles correspond strictly one-to-one with channel indices, which simplifies per-channel reclamation;
 * - Before creating a handle, validate whether the PPL is supported by the current platform with AX_SKEL_GetCapability; fail early if not;
 * - Before sending a frame, convert blkId to virtual/physical address, otherwise SKEL cannot access the data and the VB cannot be freed;
 * - Queue full is normal backpressure: it is reported as APP_ERR_BUF_FULL (not a hard failure) so the caller can drop the frame.
 *
 * Main flow:
 * - sdk_hal_skel_setup: SKEL module init + batch handle creation and callback registration
 * - sdk_hal_skel_teardown: destroy handles in reverse order
 * - sdk_hal_skel_isPplSupported: query PPL support
 * - sdk_hal_skel_sendFrame: wrap AX_SKEL_SendFrame to send a frame
 */

#include <stdlib.h>
#include <string.h>
#include <pthread.h>

#include "sdk_hal_skel.h"
#include "platform.h"
#include "sdk_hal_internal.h"

#if PLAT_HAS_SKEL

#include "ax_engine_api.h"
#include "ax_skel_api.h"
#include "ax_sys_api.h"

/* Upper bound on boxes converted per callback. The L2 overlay path already clamps to
 * SDK_HAL_IVPS_REGION_MAX_DISP_NUM (32), so nothing that would be drawn is dropped. */
#define SDK_HAL_SKEL_MAX_OBJECT_NUM 32

/* Runtime context: private to the HAL so AX_SKEL_HANDLE does not leak into the public header. */
typedef struct {
    APP_BOOL                bSkelInited                     ;  /* Whether SKEL is initialized. */
    APP_BOOL                bHandleCreated[APP_SKEL_CHN_NUM];  /* Handle creation state of each channel. */
    AX_SKEL_HANDLE          hSkel[APP_SKEL_CHN_NUM]         ;  /* SKEL handle of each channel. */
    SDK_HAL_SKEL_CHN_CFG_S  stChnCfg[APP_SKEL_CHN_NUM]      ;  /* Config cache of each channel. */
    APP_U32                 u32ChnCnt                       ;  /* Number of configured channels. */
    APP_U64                 u64FrameId                      ;  /* Frame send sequence counter. */
    APP_U64                 u64SendCount[APP_SKEL_CHN_NUM]  ;  /* Cumulative frames sent per channel. */
    APP_U64                 u64ResultCount[APP_SKEL_CHN_NUM];  /* Cumulative callback results per channel. */
    APP_U64                 u64ObjectCount[APP_SKEL_CHN_NUM];  /* Cumulative object count statistics per channel. */
} SDK_HAL_SKEL_CTX_S;

/* SDK_HAL_SKEL_PPL is a neutral caps id; each SDK ships the single pipeline that the
 * platform camera use case needs, so the mapping is a compile-time alias. Keeping it here
 * (not in the caps header) is what allows caps to stay free of AX constants. */
#if defined(PLATFORM_AX650)
#define SDK_HAL_SKEL_AX_PPL         AX_SKEL_PPL_HVCFP
#elif defined(PLATFORM_AX615)
#define SDK_HAL_SKEL_AX_PPL         AX_SKEL_PPL_PCD
#endif

/**
 * @brief SDK result callback trampoline.
 *
 * @note  AX_SKEL hands the SDK struct to this single C function, which converts it to the
 *        neutral form and dispatches to the L2 handler cached per channel. Registering the
 *        trampoline instead of the L2 function pointer is what keeps AX_SKEL_* types out of
 *        sdk_hal_skel.h.
 *
 * @param[in] hSkel     SKEL handle that produced the result.
 * @param[in] pstResult Detection result in SDK form.
 * @param[in] pUserData SKEL runtime context (SDK_HAL_SKEL_CTX_S *).
 */
static APP_VOID sdk_hal_skel_result_cb(AX_SKEL_HANDLE hSkel, AX_SKEL_RESULT_T *pstResult, APP_VOID *pUserData)
{
    SDK_HAL_SKEL_CTX_S         *pCtx       = (SDK_HAL_SKEL_CTX_S *)pUserData;
    SDK_HAL_SKEL_RESULT_S       stResult   = {0};
    SDK_HAL_SKEL_OBJECT_ITEM_S  astItems[SDK_HAL_SKEL_MAX_OBJECT_NUM];
    APP_U32                     u32ChnIdx  = 0;
    APP_U32                     u32ObjIdx  = 0;

    if ((!pCtx) || (!pstResult)) {
        return;
    }

    /* The same trampoline serves every channel, so route the result by its handle. */
    for (u32ChnIdx = 0; u32ChnIdx < pCtx->u32ChnCnt; u32ChnIdx++) {
        if (pCtx->hSkel[u32ChnIdx] == hSkel) {
            break;
        }
    }
    if ((u32ChnIdx >= pCtx->u32ChnCnt) || (!pCtx->stChnCfg[u32ChnIdx].func_cb)) {
        return;
    }

    /* Copy at most SDK_HAL_SKEL_MAX_OBJECT_NUM boxes into the neutral array. A frame with
     * objects but no array keeps pstObjectItems NULL, which the L2 callback rejects. */
    stResult.nObjectSize = pstResult->nObjectSize;
    if (stResult.nObjectSize > SDK_HAL_SKEL_MAX_OBJECT_NUM) {
        stResult.nObjectSize = SDK_HAL_SKEL_MAX_OBJECT_NUM;
    }
    if (pstResult->pstObjectItems) {
        for (u32ObjIdx = 0; u32ObjIdx < stResult.nObjectSize; u32ObjIdx++) {
            astItems[u32ObjIdx].stRect.fX = pstResult->pstObjectItems[u32ObjIdx].stRect.fX;
            astItems[u32ObjIdx].stRect.fY = pstResult->pstObjectItems[u32ObjIdx].stRect.fY;
            astItems[u32ObjIdx].stRect.fW = pstResult->pstObjectItems[u32ObjIdx].stRect.fW;
            astItems[u32ObjIdx].stRect.fH = pstResult->pstObjectItems[u32ObjIdx].stRect.fH;
        }
        stResult.pstObjectItems = astItems;
    }
    stResult.nOriginalWidth  = pstResult->nOriginalWidth;
    stResult.nOriginalHeight = pstResult->nOriginalHeight;
    stResult.nStreamId       = pstResult->nStreamId;

    pCtx->stChnCfg[u32ChnIdx].func_cb(hSkel, &stResult, pCtx->stChnCfg[u32ChnIdx].pUserData);
}

/**
 * @brief Check whether the current platform supports the specified SKEL PPL.
 *
 * @note  Get the SKEL capability set with AX_SKEL_GetCapability, then compare item by item to see whether the target PPL exists.
 *
 * @param[in] ePpl  PPL type
 *
 * @return APP_TRUE  Supported
 * @return APP_FALSE Not supported, or capability retrieval failed
 *
 * @note  This function is a read-only query and allocates no resources, so it can be called any number of times before building the pipeline.
 */
APP_BOOL sdk_hal_skel_isPplSupported(SDK_HAL_SKEL_PPL_E ePpl)
{
    const AX_SKEL_CAPABILITY_T *pstCapability  = NULL;
    const AX_SKEL_PPL_CONFIG_T  *pstPplConfig  = NULL;
    APP_BOOL                      bSupported    = APP_FALSE;
    APP_S32                       s32Ret        = APP_SUCCESS;
    APP_U32                       u32Idx        = 0;

    /* 0. Each SDK ships a single detection pipeline, selected by the caps layer, so any other
     *    neutral id has no AX counterpart on this platform. */
    if (SDK_HAL_SKEL_PPL != ePpl) {
        return APP_FALSE;
    }

    /* 1. Read the capability set; if unavailable, decide at once that the platform is unsupported, avoiding a failure halfway through pipeline setup. */
    s32Ret = AX_SKEL_GetCapability(&pstCapability);
    if ((APP_SUCCESS != s32Ret) || (!pstCapability) || (!pstCapability->pstPPLConfig)) {
        APP_LOG_ERR("AX_SKEL_GetCapability failed: 0x%x", s32Ret);
        return APP_FALSE;
    }

    /* 2. Iterate over capability items to confirm the target PPL is in the supported list. */
    for (u32Idx = 0; u32Idx < pstCapability->nPPLConfigSize; u32Idx++) {
        pstPplConfig = &pstCapability->pstPPLConfig[u32Idx];
        if (pstPplConfig->ePPL == SDK_HAL_SKEL_AX_PPL) {
            bSupported = APP_TRUE;
            break;
        }
    }

    return bSupported;
}



/**
 * @brief SKEL creation, initialization and configuration.
 *
 * @note  Initialize the SKEL module and batch-create handles from pArgs passed by the L2 layer.
 *        Note: NPU engine initialization is done centrally by sdk_hal_base_init, so it is not repeated here.
 *
 * @param[in]  pArgs        SKEL initialization parameters (including model path and channel config table)
 * @param[out] skel_handle  Output SKEL management handle
 *
 * @return APP_SUCCESS(0)                       Success
 * @return APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL, or the callback is NULL
 * @return APP_ERR_INVALID_PARAM(0x80000001)    Empty model path, channel count out of range, unsupported PPL, or zero width/height
 * @return APP_ERR_MALLOC_FAILED(0x80000003)    Context memory allocation failed
 * @return APP_ERR_INIT_FAILED(0x80000004)      AX_SKEL_Init/AX_SKEL_Create/callback registration failed
 *
 * @note  On failure, destroy handles already created in reverse order and free the context; *skel_handle is guaranteed to be NULL;
 *        after a successful return the handle holds a copy of each channel config, which teardown uses for reclamation.
 *
 * Processing flow:
 * 1. Validate parameters;
 * 2. Save the config into the context;
 * 3. Loop to create each SKEL handle:
 *    - query PPL support (sdk_hal_skel_isPplSupported);
 *    - build handle parameters (AX_SKEL_HANDLE_PARAM_T);
 *    - create the handle (AX_SKEL_Create);
 *    - register the result callback (AX_SKEL_RegisterResultCallback).
 */
APP_S32 sdk_hal_skel_setup(const SDK_HAL_SKEL_SETUP_ARGS_S *pArgs, SKEL_HANDLE *skel_handle)
{
    APP_S32                  s32Ret           = APP_SUCCESS;
    APP_U32                  u32ChnIdx        = 0;
    SDK_HAL_SKEL_CTX_S     *ptSdkHalSkelHandle = NULL;

    /* 1. Parameter check: no resource has been allocated at function entry, so failure returns directly. */
    SAMPLE_CHECK((!pArgs), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!skel_handle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pArgs->pChnCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pArgs->pStrModelPath || !pArgs->pStrModelPath[0]), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((0 == pArgs->u32ChnCnt || pArgs->u32ChnCnt > APP_SKEL_CHN_NUM), APP_ERR_INVALID_PARAM);

    *skel_handle = NULL;

    /* 1. SKEL module global initialization */
    {
        AX_SKEL_INIT_PARAM_T stSkelInitParam = {0};

        /* Use the model directory specified by the caller (ultimately resolves to the <W>x<H>/{full|part} level);
         * fall back to the compile-time root directory only when not specified. */
        stSkelInitParam.pStrModelDeploymentPath = pArgs->pStrModelPath;
        APP_LOG("SKEL init, model path: %s", stSkelInitParam.pStrModelDeploymentPath);
        s32Ret = AX_SKEL_Init(&stSkelInitParam);
        APP_LOG("AX_SKEL_Init ret=0x%x", s32Ret);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("AX_SKEL_Init failed: 0x%x (model path: %s)",
                        s32Ret, stSkelInitParam.pStrModelDeploymentPath);
            s32Ret = APP_ERR_INIT_FAILED;
            goto FAIL_SKEL_INIT;
        }
    }

    /* 2. Allocate and clear the context memory so abnormal exit paths do not read dirty data. */
    ptSdkHalSkelHandle = (SDK_HAL_SKEL_CTX_S *)malloc(sizeof(SDK_HAL_SKEL_CTX_S));
    SAMPLE_CHECK_GOTO((!ptSdkHalSkelHandle), APP_ERR_MALLOC_FAILED, FAIL_SKEL_INIT);
    memset(ptSdkHalSkelHandle, 0, sizeof(*ptSdkHalSkelHandle));

    /* 4. Save the base configuration */
    ptSdkHalSkelHandle->u32ChnCnt = pArgs->u32ChnCnt;

    /* 5. Create the SKEL handle per channel and register callbacks */
    for (u32ChnIdx = 0; u32ChnIdx < ptSdkHalSkelHandle->u32ChnCnt; u32ChnIdx++) {
        const SDK_HAL_SKEL_CHN_CFG_S *pChnCfg        = &pArgs->pChnCfg[u32ChnIdx];
        AX_SKEL_HANDLE_PARAM_T        stHandleParam  = {0};

        if (!pChnCfg->bChnEnable) {
            continue;
        }

        /* 5.1 Channel parameter check */
        SAMPLE_CHECK_GOTO((pChnCfg->u32Width == 0 || pChnCfg->u32Height == 0), APP_ERR_INVALID_PARAM, FAIL);

        /* 5.2 Save the channel config for teardown and callback stages */
        ptSdkHalSkelHandle->stChnCfg[u32ChnIdx] = *pChnCfg;

        /* 5.3 Validate the neutral PPL id and query whether the SDK supports it;
         * roll back directly if unsupported instead of building a useless pipeline */
        if (!sdk_hal_skel_isPplSupported(pChnCfg->ePpl)) {
            APP_LOG_ERR("SKEL ppl=%d is not supported on %s", pChnCfg->ePpl, SDK_HAL_PLAT_NAME);
            s32Ret = APP_ERR_INVALID_PARAM;
            goto FAIL;
        }

        /* 5.4 Build SKEL handle parameters, filling each field to avoid omissions */
        stHandleParam.ePPL             = SDK_HAL_SKEL_AX_PPL;
        stHandleParam.nWidth           = pChnCfg->u32Width;
        stHandleParam.nHeight          = pChnCfg->u32Height;
        stHandleParam.nFrameDepth      = pChnCfg->u32FrameDepth;
        //  This parameter determines how many reference frames are cached for inference internally; 0 here means no reference frames are cached.
        //  A larger value consumes more VB; if the business needs multi-frame inference, set it to 1.
        stHandleParam.nFrameCacheDepth = pChnCfg->u32FrameCacheDepth;
        stHandleParam.nIoDepth         = 0;
        stHandleParam.nNpuType         = pChnCfg->u32NpuType;
        // Optional config items (add as needed)
        AX_SKEL_CONFIG_T stConfig = {0};
        AX_SKEL_CONFIG_ITEM_T stItems[16] = {0};
        APP_U8 itemIndex = 0;
        stConfig.nSize = 0;
        stConfig.pstItems = &stItems[0];

        // AX650 expresses the switches with "track_disable" / "push_disable" plus a float threshold
        // (AX615 uses "track_enable" / "push_enable" plus a bEnable flag).
        AX_SKEL_COMMON_THRESHOLD_CONFIG_T stTrackDisable = {0};
        AX_SKEL_COMMON_THRESHOLD_CONFIG_T stPushDisable  = {0};

        // Detection only: disable tracking + disable push; configure push_strategy as actually needed
        {
            // Disable tracking
            stConfig.pstItems[itemIndex].pstrType   = (APP_CHAR *)"track_disable";
            stTrackDisable.fValue                   = 1.0f;
            stConfig.pstItems[itemIndex].pstrValue  = (APP_VOID *)&stTrackDisable;
            stConfig.pstItems[itemIndex].nValueSize = sizeof(AX_SKEL_COMMON_THRESHOLD_CONFIG_T);
            itemIndex++;

            // Disable push
            stConfig.pstItems[itemIndex].pstrType = (APP_CHAR *)"push_disable";
            stPushDisable.fValue                  = 1.0f;
            stConfig.pstItems[itemIndex].pstrValue = (APP_VOID *)&stPushDisable;
            stConfig.pstItems[itemIndex].nValueSize = sizeof(AX_SKEL_COMMON_THRESHOLD_CONFIG_T);
            itemIndex++;
            // Push strategy
            stConfig.pstItems[itemIndex].pstrType   = (APP_CHAR *)"push_strategy";
            AX_SKEL_PUSH_STRATEGY_T stPushStrategy  = {0};
            stPushStrategy.ePushMode                = AX_SKEL_PUSH_MODE_FAST;  // Fast push mode
            stPushStrategy.nIntervalTimes           = 2000;
            stPushStrategy.nPushCounts              = 1;
            stPushStrategy.bPushSameFrame           = APP_TRUE;
            stConfig.pstItems[itemIndex].pstrValue  = (APP_VOID *)&stPushStrategy;
            stConfig.pstItems[itemIndex].nValueSize = sizeof(AX_SKEL_PUSH_STRATEGY_T);
            itemIndex++;

        }

        /* 5.4b "Detection only" is itself the library default, so no config item is sent here.
         * (AX615 sends "track_enable"/"push_enable"; the AX650 equivalent is
         * "track_disable"/"push_disable" plus a float threshold, but in this version AX_SKEL_Create
         * returns AX_ERR_ILLEGAL_PARAM after sending them, so this whole block is disabled by if (0).) */
        if (0) {
            stConfig.nSize = itemIndex;
            stHandleParam.stConfig = stConfig;
        }

        /* 5.5 Create the handle */
        s32Ret = AX_SKEL_Create(&stHandleParam, &ptSdkHalSkelHandle->hSkel[u32ChnIdx]);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("AX_SKEL_Create failed: 0x%x (ppl=%d %ux%u depth=%u/%u io=%u npu=%u cfgItems=%u)",
                        s32Ret, stHandleParam.ePPL, stHandleParam.nWidth, stHandleParam.nHeight,
                        stHandleParam.nFrameDepth, stHandleParam.nFrameCacheDepth,
                        stHandleParam.nIoDepth, stHandleParam.nNpuType,
                        (APP_U32)stHandleParam.stConfig.nSize);
            s32Ret = APP_ERR_INIT_FAILED;
            goto FAIL;
        }

        /* 5.6 Register the upper-layer callback; destroy the current handle immediately on failure to avoid leaving a "dumb" handle that cannot call back */
        SAMPLE_CHECK_GOTO((!pChnCfg->func_cb), APP_ERR_POINTER_INVALID, FAIL);
        s32Ret = AX_SKEL_RegisterResultCallback(ptSdkHalSkelHandle->hSkel[u32ChnIdx],
                                                sdk_hal_skel_result_cb,
                                                ptSdkHalSkelHandle);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("AX_SKEL_RegisterResultCallback failed: 0x%x", s32Ret);
            (void)AX_SKEL_Destroy(ptSdkHalSkelHandle->hSkel[u32ChnIdx]);
            ptSdkHalSkelHandle->hSkel[u32ChnIdx] = NULL;
            goto FAIL;
        }

        ptSdkHalSkelHandle->bHandleCreated[u32ChnIdx] = APP_TRUE;
    }

    /* 6. Mark SKEL as initialized only after all channels are initialized successfully */
    ptSdkHalSkelHandle->bSkelInited = APP_TRUE;
    *skel_handle = (SKEL_HANDLE)ptSdkHalSkelHandle;
    return APP_SUCCESS;

FAIL_SKEL_INIT:
    /* Scenarios where AX_SKEL_Init already succeeded need to roll back module initialization */
    AX_SKEL_DeInit();

FAIL:
    /* 7. On failure, destroy already created handles in reverse order */
    if (ptSdkHalSkelHandle) {
        while (u32ChnIdx > 0) {
            u32ChnIdx--;
            if (ptSdkHalSkelHandle->bHandleCreated[u32ChnIdx]) {
                (void)AX_SKEL_Destroy(ptSdkHalSkelHandle->hSkel[u32ChnIdx]);
                ptSdkHalSkelHandle->hSkel[u32ChnIdx] = NULL;
                ptSdkHalSkelHandle->bHandleCreated[u32ChnIdx] = APP_FALSE;
            }
        }

        ptSdkHalSkelHandle->bSkelInited = APP_FALSE;
        free(ptSdkHalSkelHandle);
        ptSdkHalSkelHandle = NULL;
    }

    *skel_handle = NULL;
    return s32Ret;
}

/**
 * @brief SKEL handle destruction.
 *
 * @note  Destroy SKEL handles in reverse order. May be called repeatedly; returns success directly when not initialized.
 *
 * @param[in] skel_handle  SKEL management handle
 *
 * @return APP_SUCCESS(0)                       Success (also returns success when the handle is NULL or not initialized)
 * @return APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL
 * @return APP_ERR_INIT_FAILED(0x80000004)      Some channels failed to be destroyed
 *
 * @note  The handle memory is freed after return, so the caller must set it to NULL; a single channel failure does not interrupt destruction of the rest.
 *
 * Processing flow:
 * 1. Check whether it is initialized;
 * 2. Destroy SKEL handles one by one (reverse order);
 * 3. Clean up the context.
 */
APP_S32 sdk_hal_skel_teardown(SKEL_HANDLE skel_handle)
{
    SDK_HAL_SKEL_CTX_S *ptSdkHalSkelHandle = NULL;
    APP_S32              s32Ret             = APP_SUCCESS;
    APP_S32              s32FirstErr        = APP_SUCCESS;
    APP_S32              s32ChnIdx          = 0;

    SAMPLE_CHECK((!skel_handle), APP_ERR_POINTER_INVALID);

    ptSdkHalSkelHandle = (SDK_HAL_SKEL_CTX_S *)skel_handle;
    SAMPLE_CHECK((!ptSdkHalSkelHandle), APP_ERR_POINTER_INVALID);

    if (!ptSdkHalSkelHandle->bSkelInited || 0 == ptSdkHalSkelHandle->u32ChnCnt) {
        return APP_SUCCESS;
    }

    /* 1. Destroy each channel handle in reverse order, opposite to creation order */
    for (s32ChnIdx = (APP_S32)ptSdkHalSkelHandle->u32ChnCnt - 1; s32ChnIdx >= 0; s32ChnIdx--) {
        if (!ptSdkHalSkelHandle->bHandleCreated[s32ChnIdx]) {
            continue;
        }

        s32Ret = AX_SKEL_Destroy(ptSdkHalSkelHandle->hSkel[s32ChnIdx]);
        if ((APP_SUCCESS != s32Ret) && (APP_SUCCESS == s32FirstErr)) {
            APP_LOG_ERR("AX_SKEL_Destroy chn=%d failed: 0x%x", s32ChnIdx, s32Ret);
            s32FirstErr = APP_ERR_INIT_FAILED;
        }

        ptSdkHalSkelHandle->hSkel[s32ChnIdx] = NULL;
        ptSdkHalSkelHandle->bHandleCreated[s32ChnIdx] = APP_FALSE;
    }

    /* TODO: calling AX_SKEL_DeInit triggers a segmentation fault (coredump), so it is commented out for now.
     *       The root cause is under investigation and may relate to the SKEL internal resource release order or the current NPU state.
     *       Each SKEL handle is already destroyed individually, so there is no functional impact on the normal exit flow.
     */
    // AX_SKEL_DeInit();

    /* 2. Clear context state so outsiders do not keep judging by stale flags */
    ptSdkHalSkelHandle->bSkelInited = APP_FALSE;
    ptSdkHalSkelHandle->u32ChnCnt     = 0;
    ptSdkHalSkelHandle->u64FrameId    = 0;
    memset(ptSdkHalSkelHandle->u64SendCount, 0, sizeof(ptSdkHalSkelHandle->u64SendCount));
    memset(ptSdkHalSkelHandle->u64ResultCount, 0, sizeof(ptSdkHalSkelHandle->u64ResultCount));
    memset(ptSdkHalSkelHandle->u64ObjectCount, 0, sizeof(ptSdkHalSkelHandle->u64ObjectCount));
    memset(ptSdkHalSkelHandle->stChnCfg, 0, sizeof(ptSdkHalSkelHandle->stChnCfg));

    free(ptSdkHalSkelHandle);
    ptSdkHalSkelHandle = NULL;

    return s32FirstErr;
}

/**
 * @brief Send one image frame to a SKEL channel.
 *
 * @note  Wraps AX_SKEL_SendFrame to send images fetched from IVPS to SKEL for intelligent detection.
 *        Use case: an L2 layer thread fetches a frame from an IVPS channel and calls this interface for detection.
 *
 * @param[in] skel_handle  SKEL management handle
 * @param[in] s32SkelChn   SKEL channel number
 * @param[in] pFrame       Frame information (from an IVPS channel)
 *
 * @return APP_SUCCESS(0)                       Frame sent successfully
 * @return APP_ERR_BUF_FULL(0x80000008)         SKEL queue full (normal backpressure, the caller can drop the frame)
 * @return APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM(0x80000001)    Channel number out of range
 * @return APP_ERR_INIT_FAILED(0x80000004)      SKEL not initialized, channel not created, or frame send failed
 *
 * @note  u64VirAddr/u64PhyAddr in frames returned by IVPS may not be filled,
 *        so they must be converted with AX_POOL_GetBlockVirAddr/AX_POOL_Handle2PhysAddr,
 *        otherwise SKEL cannot access the frame data correctly, causing a VB that cannot be freed and VIN stopping output.
 *
 * Processing flow:
 * 1. Validate parameters;
 * 2. Convert blkId -> VirAddr/PhyAddr and fill in the frame size;
 * 3. Build the SKEL frame structure (AX_SKEL_FRAME_T);
 * 4. Call AX_SKEL_SendFrame to send the frame.
 */
APP_S32 sdk_hal_skel_sendFrame(SKEL_HANDLE skel_handle, APP_S32 s32SkelChn, const SDK_HAL_VIDEO_FRAME_S *pFrame)
{
    SDK_HAL_SKEL_CTX_S *ptSdkHalSkelHandle = NULL;
    AX_VIDEO_FRAME_T    stFrameConv        = {0};
    AX_SKEL_FRAME_T     stSkelFrame        = {0};
    APP_S32              s32Ret             = APP_SUCCESS;

    /* 1. Entry parameter check: no resource allocated yet, so failure returns directly. */
    SAMPLE_CHECK((!pFrame), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!skel_handle), APP_ERR_POINTER_INVALID);

    ptSdkHalSkelHandle = (SDK_HAL_SKEL_CTX_S *)skel_handle;
    SAMPLE_CHECK((!ptSdkHalSkelHandle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!ptSdkHalSkelHandle->bSkelInited), APP_ERR_INIT_FAILED);
    SAMPLE_CHECK((0 == ptSdkHalSkelHandle->u32ChnCnt || ptSdkHalSkelHandle->u32ChnCnt > APP_SKEL_CHN_NUM), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((s32SkelChn < 0 || (APP_U32)s32SkelChn >= ptSdkHalSkelHandle->u32ChnCnt), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((!ptSdkHalSkelHandle->bHandleCreated[s32SkelChn]), APP_ERR_INIT_FAILED);

    /* 2. Rebuild the SDK frame from the neutral description (the caller's struct is not modified)
     *    and convert blkId to VirAddr/PhyAddr */
    sdk_hal_frame_toAx(pFrame, &stFrameConv);

    if (stFrameConv.u32BlkId[0] != AX_INVALID_BLOCKID) {
        stFrameConv.u64VirAddr[0] = (APP_ULONG)AX_POOL_GetBlockVirAddr(stFrameConv.u32BlkId[0]);
        stFrameConv.u64PhyAddr[0] = AX_POOL_Handle2PhysAddr(stFrameConv.u32BlkId[0]);
    }
    stFrameConv.u32FrameSize = stFrameConv.u32PicStride[0] * stFrameConv.u32Height * 3 / 2;

    /* 3. Build the send structure, initialize each field, and bind user context (if needed) */
    stSkelFrame.nFrameId  = ++ptSdkHalSkelHandle->u64FrameId;
    stSkelFrame.nStreamId = (APP_U32)s32SkelChn;
    stSkelFrame.stFrame   = stFrameConv;
    // stSkelFrame.pUserData = ptSdkHalSkelHandle;

    /* 4. Call the SKEL frame send interface */
    s32Ret = AX_SKEL_SendFrame(ptSdkHalSkelHandle->hSkel[s32SkelChn], &stSkelFrame, 0);
    if (APP_SUCCESS != s32Ret) {
        /* Queue full means the NPU worker thread of that channel is still processing the previous frame; this is normal backpressure on the branch path, not a fault,
         * so report APP_ERR_BUF_FULL for the caller to classify (the caller can simply drop the frame).
         * Other errors are still converted to the HAL generic failure code; if APP_ERR_INIT_FAILED were returned here too,
         * the caller could not distinguish backpressure from a real fault and would emit misleading "hard failure" logs. */
        if (AX_ERR_SKEL_QUEUE_FULL == (APP_U32)s32Ret) {
            return APP_ERR_BUF_FULL;
        }
        APP_LOG_ERR("AX_SKEL_SendFrame chn=%d failed: 0x%x", s32SkelChn, s32Ret);
        return APP_ERR_INIT_FAILED;
    }

    /* 5. Count sent frames */
    ptSdkHalSkelHandle->u64SendCount[s32SkelChn]++;
    return APP_SUCCESS;
}

/**
 * @brief   Destroy the SKEL handle of a single channel.
 *
 * @note    Destroy the specified SKEL handle by the given channel number and clear its state; suits releasing a single channel separately.
 *
 * @param   skel_handle     [in] SKEL management handle
 * @param   s32SkelChn      [in] SKEL channel number
 *
 * @return  APP_SUCCESS(0)                       Success (also returns success when the channel is not created)
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL
 * @return  APP_ERR_INVALID_PARAM(0x80000001)    Invalid channel number
 * @return  APP_ERR_INIT_FAILED(0x80000004)      SDK interface call failed
 *
 * @note    The channel number range is validated against APP_SKEL_CHN_NUM rather than the actual channel count in the handle,
 *          so an out-of-range number below the limit takes the "not created, skip" branch.
 *
 * Processing flow:
 *   Step 1 : Validate input parameters
 *   Step 2 : Destroy the SKEL handle
 *   Step 3 : Clear the channel state
 */
APP_S32 sdk_hal_skel_destroy(SKEL_HANDLE skel_handle, APP_S32 s32SkelChn)
{
    /*============================================================================
     * Step 1 : Validate input parameters (no resource allocated at this stage, so direct return is safe)
     *============================================================================*/

    /* 1.1 Handle pointer check */
    SAMPLE_CHECK((!skel_handle), APP_ERR_POINTER_INVALID);

    /* 1.2 Channel number range check */
    SAMPLE_CHECK(((s32SkelChn < 0) || (s32SkelChn >= APP_SKEL_CHN_NUM)),
                 APP_ERR_INVALID_PARAM);

    /*============================================================================
     * Local variable definitions (uniformly initialized, aligned on =)
     *============================================================================*/
    SDK_HAL_SKEL_CTX_S *ptSdkHalSkelHandle = (SDK_HAL_SKEL_CTX_S *)skel_handle;
    APP_S32               s32Ret             = APP_SUCCESS;

    /* 1.3 Check whether the channel is created (if not, no destroy is needed; return success for idempotency) */
    if (!ptSdkHalSkelHandle->bHandleCreated[s32SkelChn]) {
        APP_LOG_WAR("SKEL chn %d not created, skip destroy", s32SkelChn);
        return APP_SUCCESS;
    }

    /*============================================================================
     * Step 2 : Destroy the SKEL handle
     *============================================================================*/
    s32Ret = AX_SKEL_Destroy(ptSdkHalSkelHandle->hSkel[s32SkelChn]);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_SKEL_Destroy failed, chn=%d ret=0x%x", s32SkelChn, s32Ret);
        return APP_ERR_INIT_FAILED;
    }

    /*============================================================================
     * Step 3 : Clear the channel state
     *============================================================================*/
    ptSdkHalSkelHandle->hSkel[s32SkelChn] = NULL;
    ptSdkHalSkelHandle->bHandleCreated[s32SkelChn] = APP_FALSE;
    memset(&ptSdkHalSkelHandle->stChnCfg[s32SkelChn], 0, sizeof(SDK_HAL_SKEL_CHN_CFG_S));


    return APP_SUCCESS;
}

/**
 * @brief   Create the SKEL handle of a single channel.
 *
 * @note    Create a SKEL handle from the given channel config and register the result callback.
 *          The caller can index into the config memory, modify some fields and then pass it in,
 *          which suits creating a single channel separately.
 *
 * @param   skel_handle     [in] SKEL management handle
 * @param   s32SkelChn      [in] SKEL channel number
 * @param   pChnCfg         [in] SKEL channel config pointer
 *
 * @return  APP_SUCCESS(0)                       Success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL, or the callback is NULL
 * @return  APP_ERR_INVALID_PARAM(0x80000001)    Zero width/height, unsupported PPL, channel already created, or invalid channel number
 * @return  APP_ERR_INIT_FAILED(0x80000004)      SKEL not initialized or SDK interface call failed
 *
 * @note    Before creation it checks whether the channel already exists; duplicate creation reports an error and requires destroy first;
 *          if callback registration fails, the newly created handle is destroyed immediately, leaving no "dumb" handle without a callback.
 *
 * Processing flow:
 *   Step 1 : Validate input parameters
 *   Step 2 : Query PPL support
 *   Step 3 : Save the channel config
 *   Step 4 : Build handle parameters
 *   Step 5 : Create the SKEL handle
 *   Step 6 : Register the result callback
 *   Step 7 : Mark the channel as created
 */
APP_S32 sdk_hal_skel_creat(SKEL_HANDLE skel_handle, APP_S32 s32SkelChn,
                          const SDK_HAL_SKEL_CHN_CFG_S *pChnCfg)
{
    /*============================================================================
     * Step 1 : Validate input parameters (no resource allocated at this stage, so direct return is safe)
     *============================================================================*/

    /* 1.1 Handle pointer check */
    SAMPLE_CHECK((!skel_handle), APP_ERR_POINTER_INVALID);

    /* 1.2 Channel config pointer check */
    SAMPLE_CHECK((!pChnCfg), APP_ERR_POINTER_INVALID);

    /* 1.3 Channel number range check */
    SAMPLE_CHECK(((s32SkelChn < 0) || (s32SkelChn >= APP_SKEL_CHN_NUM)),
                 APP_ERR_INVALID_PARAM);

    /* 1.4 Resolution validity check */
    SAMPLE_CHECK(((0 == pChnCfg->u32Width) || (0 == pChnCfg->u32Height)),
                 APP_ERR_INVALID_PARAM);

    /* 1.5 Context validity check (SKEL must be initialized first) */
    {
        SDK_HAL_SKEL_CTX_S *pCtx = (SDK_HAL_SKEL_CTX_S *)skel_handle;

        SAMPLE_CHECK((!pCtx->bSkelInited), APP_ERR_INIT_FAILED);
    }

    /* 1.6 Duplicate creation check */
    {
        SDK_HAL_SKEL_CTX_S *pCtx = (SDK_HAL_SKEL_CTX_S *)skel_handle;

        if (pCtx->bHandleCreated[s32SkelChn]) {
            APP_LOG_ERR("SKEL chn %d already created, destroy first", s32SkelChn);
            return APP_ERR_INVALID_PARAM;
        }
    }

    /*============================================================================
     * Local variable definitions (uniformly initialized, aligned on =)
     *============================================================================*/
    SDK_HAL_SKEL_CTX_S  *ptSdkHalSkelHandle = (SDK_HAL_SKEL_CTX_S *)skel_handle;
    APP_S32                s32Ret              = APP_SUCCESS;
    AX_SKEL_HANDLE_PARAM_T stHandleParam      = {0};
    APP_U8                  itemIndex          = 0;

    /*============================================================================
     * Step 2 : Validate the neutral PPL id and query SDK support
     *============================================================================*/
    /* The config carries the neutral caps id, so query with that id. Passing the AX enum here
     * never matched on AX615 (neutral SDK_HAL_SKEL_PPL_PCD is 1 while AX_SKEL_PPL_PCD is 10),
     * which made every single-channel recreate fail, e.g. the SKEL rebuild in switch_rot. */
    if (!sdk_hal_skel_isPplSupported(pChnCfg->ePpl)) {
        APP_LOG_ERR("SKEL ppl=%d is not supported on %s", pChnCfg->ePpl, SDK_HAL_PLAT_NAME);
        return APP_ERR_INVALID_PARAM;
    }

    /*============================================================================
     * Step 3 : Save the channel config
     *============================================================================*/
    ptSdkHalSkelHandle->stChnCfg[s32SkelChn] = *pChnCfg;

    /*============================================================================
     * Step 4 : Build handle parameters
     *============================================================================*/

    /* 4.1 Base parameters */
    stHandleParam.ePPL             = SDK_HAL_SKEL_AX_PPL;
    stHandleParam.nWidth           = pChnCfg->u32Width;
    stHandleParam.nHeight          = pChnCfg->u32Height;
    stHandleParam.nFrameDepth      = pChnCfg->u32FrameDepth;
    stHandleParam.nFrameCacheDepth = pChnCfg->u32FrameCacheDepth;
    stHandleParam.nIoDepth         = 0;
    stHandleParam.nNpuType         = pChnCfg->u32NpuType;

    /* 4.2 Config items */
    AX_SKEL_CONFIG_T stConfig = {0};
    AX_SKEL_CONFIG_ITEM_T stItems[16] = {0};
    stConfig.nSize = 0;
    stConfig.pstItems = &stItems[0];

    /* 4.3 Detection-only mode (disable tracking and push): sent inline in this version; a failure fails the whole pipeline setup.
     * The items use the enable-boolean form (track_enable/push_enable = false), which is what the
     * pre-refactor app used and is also what AX_SKEL_Create accepts when a handle is re-created
     * after AX_SKEL_Destroy (the float "track_disable"/"push_disable" form is rejected there with
     * AX_ERR_SKEL_ILLEGAL_PARAM, which blocked switch_rot). */
    {
#if defined(PLATFORM_AX615)
        /* AX615 ships the enable-boolean form. This is what the pre-refactor app used, and it is the
         * only form AX_SKEL_Create accepts when a handle is re-created after AX_SKEL_Destroy (the
         * float track_disable/push_disable form is rejected there with AX_ERR_SKEL_ILLEGAL_PARAM,
         * which blocked switch_rot). */
        stConfig.pstItems[itemIndex].pstrType = (APP_CHAR *)"track_enable";
        AX_SKEL_COMMON_ENABLE_CONFIG_T stTrackEnable = {0};
        stTrackEnable.bEnable = APP_FALSE;
        stConfig.pstItems[itemIndex].pstrValue = (APP_VOID *)&stTrackEnable;
        stConfig.pstItems[itemIndex].nValueSize = sizeof(AX_SKEL_COMMON_ENABLE_CONFIG_T);
        itemIndex++;

        stConfig.pstItems[itemIndex].pstrType = (APP_CHAR *)"push_enable";
        AX_SKEL_COMMON_ENABLE_CONFIG_T stPushEnable = {0};
        stPushEnable.bEnable = APP_FALSE;
        stConfig.pstItems[itemIndex].pstrValue = (APP_VOID *)&stPushEnable;
        stConfig.pstItems[itemIndex].nValueSize = sizeof(AX_SKEL_COMMON_ENABLE_CONFIG_T);
        itemIndex++;
#else
        /* Other platforms only expose the threshold form */
        stConfig.pstItems[itemIndex].pstrType = (APP_CHAR *)"track_disable";
        AX_SKEL_COMMON_THRESHOLD_CONFIG_T stTrackDisable = {0};
        stTrackDisable.fValue = 1.0f;
        stConfig.pstItems[itemIndex].pstrValue = (APP_VOID *)&stTrackDisable;
        stConfig.pstItems[itemIndex].nValueSize = sizeof(AX_SKEL_COMMON_THRESHOLD_CONFIG_T);
        itemIndex++;

        stConfig.pstItems[itemIndex].pstrType = (APP_CHAR *)"push_disable";
        AX_SKEL_COMMON_THRESHOLD_CONFIG_T stPushDisable = {0};
        stPushDisable.fValue = 1.0f;
        stConfig.pstItems[itemIndex].pstrValue = (APP_VOID *)&stPushDisable;
        stConfig.pstItems[itemIndex].nValueSize = sizeof(AX_SKEL_COMMON_THRESHOLD_CONFIG_T);
        itemIndex++;
#endif

        /* push_strategy: push strategy config item */
        stConfig.pstItems[itemIndex].pstrType = (APP_CHAR *)"push_strategy";
        AX_SKEL_PUSH_STRATEGY_T stPushStrategy = {0};
        stPushStrategy.ePushMode = AX_SKEL_PUSH_MODE_FAST;
        stPushStrategy.nIntervalTimes = 2000;
        stPushStrategy.nPushCounts = 1;
        stPushStrategy.bPushSameFrame = APP_TRUE;
        stConfig.pstItems[itemIndex].pstrValue = (APP_VOID *)&stPushStrategy;
        stConfig.pstItems[itemIndex].nValueSize = sizeof(AX_SKEL_PUSH_STRATEGY_T);
        itemIndex++;
    }

    if (itemIndex > 0) {
        stConfig.nSize = itemIndex;
        stHandleParam.stConfig = stConfig;
    }

    /*============================================================================
     * Step 5 : Create the SKEL handle
     *============================================================================*/
    s32Ret = AX_SKEL_Create(&stHandleParam, &ptSdkHalSkelHandle->hSkel[s32SkelChn]);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_SKEL_Create failed, chn=%d ret=0x%x", s32SkelChn, s32Ret);
        return APP_ERR_INIT_FAILED;
    }

    /*============================================================================
     * Step 6 : Register the result callback
     *============================================================================*/
    SAMPLE_CHECK((!pChnCfg->func_cb), APP_ERR_POINTER_INVALID);
    s32Ret = AX_SKEL_RegisterResultCallback(ptSdkHalSkelHandle->hSkel[s32SkelChn],
                                             sdk_hal_skel_result_cb,
                                             ptSdkHalSkelHandle);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_SKEL_RegisterResultCallback failed, chn=%d ret=0x%x", s32SkelChn, s32Ret);
        (void)AX_SKEL_Destroy(ptSdkHalSkelHandle->hSkel[s32SkelChn]);
        ptSdkHalSkelHandle->hSkel[s32SkelChn] = NULL;
        return APP_ERR_INIT_FAILED;
    }

    /*============================================================================
     * Step 7 : Mark the channel as created
     *============================================================================*/
    ptSdkHalSkelHandle->bHandleCreated[s32SkelChn] = APP_TRUE;

    return APP_SUCCESS;
}

#else /* !PLAT_HAS_SKEL */

/* AX637 ships no AX_SKEL library. The L2 layer only reaches these entry points
 * when a SKEL channel is enabled in the ini; return success with a NULL handle so
 * the shared pipeline keeps streaming and the detection tap stays compiled out. */
APP_S32 sdk_hal_skel_setup(const SDK_HAL_SKEL_SETUP_ARGS_S *pArgs, SKEL_HANDLE *skel_handle)
{
    (void)pArgs;
    if (skel_handle) { *skel_handle = NULL; }
    APP_LOG_WAR("SKEL is not supported on %s, detection disabled", SDK_HAL_PLAT_NAME);
    return APP_SUCCESS;
}

APP_S32 sdk_hal_skel_teardown(SKEL_HANDLE skel_handle)
{
    (void)skel_handle;
    return APP_SUCCESS;
}

APP_BOOL sdk_hal_skel_isPplSupported(SDK_HAL_SKEL_PPL_E ePpl)
{
    (void)ePpl;
    return APP_FALSE;
}

APP_S32 sdk_hal_skel_sendFrame(SKEL_HANDLE skel_handle, APP_S32 s32SkelChn,
                              const SDK_HAL_VIDEO_FRAME_S *pFrame)
{
    (void)skel_handle;
    (void)s32SkelChn;
    (void)pFrame;
    return APP_SUCCESS;
}

APP_S32 sdk_hal_skel_destroy(SKEL_HANDLE skel_handle, APP_S32 s32SkelChn)
{
    (void)skel_handle;
    (void)s32SkelChn;
    return APP_SUCCESS;
}

APP_S32 sdk_hal_skel_creat(SKEL_HANDLE skel_handle, APP_S32 s32SkelChn,
                          const SDK_HAL_SKEL_CHN_CFG_S *pChnCfg)
{
    (void)skel_handle;
    (void)s32SkelChn;
    (void)pChnCfg;
    return APP_SUCCESS;
}

#endif /* PLAT_HAS_SKEL */

