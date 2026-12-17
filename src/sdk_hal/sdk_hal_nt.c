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
 * @file    sdk_hal_nt.c
 * @brief   L3 SDK HAL - NT debug network utility implementation.
 *
 * Supports NT service registration for multiple sensors, IVPS channels, and VENC channels; each sensor corresponds to one VIN pipe.
 * The NT side associates IVPS/VENC channels by pipe, so the debug host can pull preview streams and tuning data accordingly.
 * AX650's libax_nt_stream.so only exports AX_NT_PRIV_SetStreamRelatedSource,
 * so IVPS/VPP association registration is skipped on this platform (IVPS has no corresponding interface, and no hint is printed).
 * The Stream/Ctrl services are initialized globally only once, after which sources are registered pipe by pipe.
 */
#include <stdlib.h>
#include <string.h>
#include "ax_nt_ctrl_api.h"
#include "ax_nt_stream_api.h"
#include "ax_sys_api.h"
#include "sdk_hal_nt.h"

/* libax_nt_stream.so only exports AX_NT_PRIV_SetStreamRelatedSource; the other AX_NT_PRIV_* helper
 * interfaces used by older SDKs are not exported on AX650. Their declarations live in header/internal/ax_nt_api_int.h,
 * which is not on this target's include path, so the only symbol used here is declared manually with the SDK's original signature. */
#if defined(PLATFORM_AX615)
/* AX615 splits the related-source registration by consumer; the VENC preview stream uses the VENC variant. */
extern APP_S32 AX_NT_PRIV_SetVencRelatedSource(APP_U8 nPipeId, const AX_MOD_INFO_T *pMod[],
                                              APP_U8 nSourceNum);
#elif defined(PLATFORM_AX637)
/* AX637's libax_nt_stream.so exports only AX_NT_SetStreamSource; there is no related-source helper. */
#else
extern APP_S32 AX_NT_PRIV_SetStreamRelatedSource(APP_U8 nPipeId, const AX_MOD_INFO_T *pMod[],
                                                APP_U8 nSourceNum);
#endif

/**
 * @brief NT session context (private to this file; the public handle is an opaque pointer).
 *
 * @note astMod and pMod are used as a pair: pMod is an array of pointers to astMod elements passed directly to the SDK for registration;
 *       mod info is allocated on the heap together with the handle so stack variable addresses do not become invalid after being passed to the SDK.
 */
typedef struct {
    APP_BOOL               bInited                           ;  /* Whether NT initialization has completed. */
    AX_MOD_INFO_T         astModVenc[SDK_HAL_NT_MOD_MAX_NUM] ;  /* VENC channel mod info (heap allocated to prevent dangling). */
    const AX_MOD_INFO_T  *pModVenc[SDK_HAL_NT_MOD_MAX_NUM]   ;  /* Array of VENC channel mod pointers. */
    AX_MOD_INFO_T         astModIvps[SDK_HAL_NT_MOD_MAX_NUM] ;  /* IVPS channel mod info. */
    const AX_MOD_INFO_T  *pModIvps[SDK_HAL_NT_MOD_MAX_NUM]   ;  /* Array of IVPS channel mod pointers. */
    }       SDK_HAL_NT_HANDLE_S;

/**
 * @brief  Initialize the NT debug network utility.
 *
 * @note   Iterates over all enabled sensor configurations; the Stream/Ctrl services are started only once, then the
 *         Stream Source and its associated VENC Source are registered pipe by pipe for debugging tools such as AxTuner.
 *
 * @param[in]  pstNtCfg   NT service configuration parameters (including sensor/IVPS/VENC/VPP channel configuration).
 * @param[out] nt_handle  Output NT management handle; returns success with a NULL handle when there is no valid sensor.
 *
 * @return  APP_SUCCESS(0)                       Success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL
 * @return  APP_ERR_INVALID_PARAM(0x80000001)    Invalid input value
 * @return  APP_ERR_MALLOC_FAILED(0x80000003)    Memory allocation failed
 * @return  APP_ERR_INIT_FAILED(0x80000004)      NT initialization failed
 *
 * ======================================
 * Design flow:
 * ======================================
 *   Step 1: validate parameters
 *   Step 2: allocate memory for the NT management handle
 *   Step 3: start the NT Stream/Ctrl services (globally only once)
 *   Step 3b: register sources pipe by pipe
 *               3b.1 collect the VENC channels under this pipe
 *               3b.2 associate the Stream with the VENC source and bind the pipe
 *   Step 4: return the handle
 *
 * ======================================
 * Exception handling:
 * ======================================
 *   - CtrlInit failure: free the handle and return an error (the SDK service did not start, so the whole init fails)
 *   - StreamInit failure: roll back with CtrlDeInit first, then free the handle and return an error
 *   - SetStreamRelatedSource failure: only log; do not interrupt subsequent registration for this channel
 *   - SetStreamSource failure: skip this sensor and continue with the others
 *   - All sensors failed to register: DeInit Stream/Ctrl, free the handle, and return APP_ERR_INIT_FAILED
 */
APP_S32 sdk_hal_nt_init(const SDK_HAL_NT_CFG_S* pstNtCfg, SDK_HAL_NT_HANDLE* nt_handle)
{
    /*============================================================================
     * Step 1: validate parameters
     *============================================================================*/
    SAMPLE_CHECK((!pstNtCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!nt_handle), APP_ERR_POINTER_INVALID);

    /*============================================================================
     * Local variable definitions
     *============================================================================*/
    APP_S32  s32Ret        = -1;
    APP_U32  i             = 0;
    APP_U32  u32SensorNum  = 0;
    APP_U32  u32IvpsChnNum = 0;
    APP_U32  u32VencChnNum = 0;
    APP_U32  u32VppChnNum  = 0;
    APP_U32  nSvcCnt       = 0;
    SDK_HAL_NT_HANDLE_S *pstHandle = NULL;

    /*============================================================================
     * 1.1 Count valid Sensor / IVPS / VENC / VPP entries
     *============================================================================*/
    /* A sensor is considered configured when both port numbers are non-zero, consistent with the ini convention. */
    for (i = 0; i < SDK_HAL_NT_SENSOR_MAX_NUM; i++) {
        if ((pstNtCfg->stSensorCfg[i].u32StreamPort != 0) &&
            (pstNtCfg->stSensorCfg[i].u32CtrlPort != 0)) {
            u32SensorNum++;
        }
    }

    u32IvpsChnNum = pstNtCfg->u32IvpsCnt;
    u32VencChnNum = pstNtCfg->u32VencCnt;
    u32VppChnNum  = pstNtCfg->u32VppCnt;

    if (u32SensorNum == 0) {
        /* No configured NT sensor is a valid case (for example, production firmware disables the debug port); return success. */
        APP_LOG("No valid NT sensor config found, skip NT init");
        return APP_SUCCESS;
    }

    /*============================================================================
     * Step 2: allocate memory for the NT management handle
     *============================================================================*/
    pstHandle = (SDK_HAL_NT_HANDLE_S*)malloc(sizeof(SDK_HAL_NT_HANDLE_S));
    SAMPLE_CHECK_GOTO((!pstHandle), APP_ERR_MALLOC_FAILED, EXIT_FUNC);
    memset(pstHandle, 0, sizeof(SDK_HAL_NT_HANDLE_S));

    /*============================================================================
     * Step 3: initialize Stream/Ctrl only once (following the multi-camera mode of tuning-server),
     *         then register sources and associated channels pipe by pipe.
     *============================================================================*/
    APP_LOG("NT init start, sensor=%u, ivps_chn=%u, venc_chn=%u, vpp_chn=%u",
            u32SensorNum, u32IvpsChnNum, u32VencChnNum, u32VppChnNum);

    {
        /* Initialize Stream/Ctrl with the port numbers of the first valid sensor; later sensors share these two services. */
        const SDK_HAL_NT_SENSOR_CFG_S *pstFirst = NULL;
        for (i = 0; i < SDK_HAL_NT_SENSOR_MAX_NUM; i++) {
            if ((pstNtCfg->stSensorCfg[i].u32StreamPort != 0) &&
                (pstNtCfg->stSensorCfg[i].u32CtrlPort != 0)) {
                pstFirst = &pstNtCfg->stSensorCfg[i];
                break;
            }
        }

        /* Defensive check: u32SensorNum > 0 was confirmed earlier, so pstFirst should always be valid;
         * check again here to silence the compiler's null pointer dereference warning. */
        if (NULL == pstFirst) {
            APP_LOG_ERR("No valid NT sensor config found for Ctrl/Stream init");
            s32Ret = APP_ERR_INVALID_PARAM;
            goto EXIT_INIT_FAIL;
        }

        /* Start Ctrl before Stream: consistent with the SDK example order; if Stream fails, Ctrl must be rolled back. */
        s32Ret = AX_NT_CtrlInit(pstFirst->u32CtrlPort);
        if (0 != s32Ret) {
            APP_LOG_ERR("AX_NT_CtrlInit(port=%u) failed, ret=0x%x", pstFirst->u32CtrlPort, s32Ret);
            goto EXIT_INIT_FAIL;
        }

        s32Ret = AX_NT_StreamInit(pstFirst->u32StreamPort);
        if (0 != s32Ret) {
            APP_LOG_ERR("AX_NT_StreamInit(port=%u) failed, ret=0x%x", pstFirst->u32StreamPort, s32Ret);
            /* Roll back in reverse order of acquisition: when Stream fails, the successful Ctrl must be released, otherwise the port stays occupied
             * and the next initialization keeps failing due to a port conflict. */
            (void)AX_NT_CtrlDeInit();
            goto EXIT_INIT_FAIL;
        }

        pstHandle->bInited = APP_TRUE;
    }

    /*============================================================================
     * Step 3b: register preview sources pipe by pipe
     *
     * The VIN pipe id must come from the ini nPipeId, not the sensor array index:
     * in front_ppl, cam0 -> pipe0 and cam1 -> pipe2; using the index would bind camera 1 to
     * a pipe with no sensor behind it.
     *============================================================================*/
    for (i = 0; i < SDK_HAL_NT_SENSOR_MAX_NUM; i++) {
        const SDK_HAL_NT_SENSOR_CFG_S *pstSensor = &pstNtCfg->stSensorCfg[i];
        APP_U32 u32VencCnt = 0;
        APP_U32 u32PipeId = pstSensor->u32PipeId;

        if ((pstSensor->u32StreamPort == 0) || (pstSensor->u32CtrlPort == 0)) {
            continue;
        }

        APP_LOG("NT sensor[%u]: stream=%u ctrl=%u pipe=%u",
                i, pstSensor->u32StreamPort, pstSensor->u32CtrlPort, u32PipeId);

        /* 3b.1 Collect the VENC channels carrying preview frames of this pipe.
         * JPEG channels have no rate control parameters and debugging tools do not pull their streams, so skip them;
         * clear the mod array each round to avoid registering leftover entries from the previous sensor again. */
        memset(pstHandle->astModVenc, 0, sizeof(pstHandle->astModVenc));
        memset(pstHandle->pModVenc, 0, sizeof(pstHandle->pModVenc));
        for (APP_U32 j = 0; j < u32VencChnNum; j++) {
            const SDK_HAL_NT_VENC_CHN_CFG_S *pstVenc = &pstNtCfg->stVencChnCfg[j];

            if (APP_TRUE == pstVenc->bJpeg) {
                continue;
            }
            if (pstVenc->u32PipeId != u32PipeId) {
                continue;
            }
            pstHandle->astModVenc[u32VencCnt].enModId = AX_ID_VENC;
            pstHandle->astModVenc[u32VencCnt].s32GrpId = 0;
            pstHandle->astModVenc[u32VencCnt].s32ChnId = (APP_S32)pstVenc->u32VencChn;
            pstHandle->pModVenc[u32VencCnt] = &pstHandle->astModVenc[u32VencCnt];
            u32VencCnt++;
        }

        /* 3b.2 Associate these VENC channels with the Stream first, then bind the pipe.
         * The call order must match app/camera/tuning-server. */
        if (u32VencCnt > 0) {
            /* Association failure only logs: a later SetStreamSource may still succeed, and the main flow must not be interrupted. */
#if defined(PLATFORM_AX637)
            /* AX637's libax_nt_stream.so has no related-source API: bind the pipe only. Debug preview
             * still follows the pipe's VENC source through AX_NT_SetStreamSource below. */
            s32Ret = 0;
#elif defined(PLATFORM_AX615)
            s32Ret = AX_NT_PRIV_SetVencRelatedSource((APP_U8)u32PipeId,
                                                     pstHandle->pModVenc, (APP_U8)u32VencCnt);
#else
            s32Ret = AX_NT_PRIV_SetStreamRelatedSource((APP_U8)u32PipeId,
                                                       pstHandle->pModVenc, (APP_U8)u32VencCnt);
#endif
            if (0 != s32Ret) {
                APP_LOG_ERR("NT sensor[%u] SetStreamRelatedSource(pipe=%u, cnt=%u) failed, ret=0x%x",
                            i, u32PipeId, u32VencCnt, s32Ret);
            } else {
                APP_LOG("NT sensor[%u] stream sources registered: pipe=%u venc_cnt=%u",
                        i, u32PipeId, u32VencCnt);
            }
        } else {
            APP_LOG_WAR("NT sensor[%u] no VENC channel maps to pipe=%u", i, u32PipeId);
        }

        s32Ret = AX_NT_SetStreamSource((APP_U8)u32PipeId);
        if (0 != s32Ret) {
            APP_LOG_ERR("NT sensor[%u] AX_NT_SetStreamSource(pipe=%u) failed, ret=0x%x",
                        i, u32PipeId, s32Ret);
            /* A single failure does not affect the other sensors; skip it. */
            continue;
        }
        nSvcCnt++;
    }

    /* AX650 likewise does not export a VPP association interface (AX_NT_PRIV_SetVppEnable() does not exist),
     * so only the configuration count is printed here and no actual registration is done. */
    if (u32VppChnNum > 0) {
        APP_LOG("NT VPP related-source API not exported on AX650, skipped (%u chn)", u32VppChnNum);
    }

    /*============================================================================
     * Step 4: return the handle
     *============================================================================*/
    if (0 == nSvcCnt) {
        /* No sensor registered successfully: roll back the SDK services and free the handle to avoid leaving a half-initialized state. */
        APP_LOG_ERR("NT init failed: all %u sensors failed", u32SensorNum);
        (void)AX_NT_StreamDeInit();
        (void)AX_NT_CtrlDeInit();
        free(pstHandle);
        return APP_ERR_INIT_FAILED;
    }

    *nt_handle = (SDK_HAL_NT_HANDLE)pstHandle;

    APP_LOG("NT init done, sensor_svc=%u/%u", nSvcCnt, u32SensorNum);
    return APP_SUCCESS;

EXIT_INIT_FAIL:
    /* Stream/Ctrl initialization failed and DeInit is not needed yet; only free the allocated handle. */
    if (pstHandle) {
        free(pstHandle);
        pstHandle = NULL;
    }
    return s32Ret;

EXIT_FUNC:
    /* Unified exit when handle allocation fails; the SDK services have not started yet. */
    return s32Ret;
}

/**
 * @brief  De-initialize the NT debug network utility.
 *
 * @note   Releases the SDK-side Ctrl/Stream services and reclaims the management handle; there is only one Ctrl/Stream each,
 *         so no iteration is needed here; just exit in reverse order.
 *
 * @param[in] nt_handle  NT management handle.
 *
 * @return  APP_SUCCESS(0)                       Success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL
 *
 * ======================================
 * Design flow:
 * ======================================
 *   Step 1: validate parameters
 *   Step 2: release NT resources
 *
 * ======================================
 * Exception handling:
 * ======================================
 *   - Repeated calls are not supported: the handle is freed before returning, so passing the same handle again is a dangling pointer
 */
APP_S32 sdk_hal_nt_deInit(SDK_HAL_NT_HANDLE nt_handle)
{
    /*============================================================================
     * Step 1: validate parameters
     *============================================================================*/
    SAMPLE_CHECK((!nt_handle), APP_ERR_POINTER_INVALID);

    /*============================================================================
     * Step 2: release NT resources
     *============================================================================*/

    /* 2.1 Shut down SDK services in reverse order of initialization: Ctrl first, then Stream. */
    (void)AX_NT_CtrlDeInit();
    (void)AX_NT_StreamDeInit();

    /* 2.2 Free the handle memory; clear it before free so later misuse cannot read stale data. */
    SDK_HAL_NT_HANDLE_S *pstHandle = (SDK_HAL_NT_HANDLE_S*)nt_handle;
    memset(pstHandle, 0, sizeof(SDK_HAL_NT_HANDLE_S));
    free(pstHandle);
    pstHandle = NULL;

    APP_LOG("NT deinit done");

    return APP_SUCCESS;
}
