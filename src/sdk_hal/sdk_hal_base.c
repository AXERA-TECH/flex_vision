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
 * @file    sdk_hal_base.c
 * @brief   L3 SDK adaptation layer - SDK base component implementation.
 *
 * Responsibilities:
 * - global initialization and deinitialization of the SDK system / compression library / inference engine
 * - establishing and tearing down Link relationships between modules
 * - creation and release of the common VB memory pool
 *
 * Key design points:
 * - initialization proceeds in dependency order (SYS -> NPU -> CAM), and deinitialization reclaims in strict reverse order;
 * - each stage sets its Inited flag immediately after success, and rollback relies only on those flags,
 *   so the exceptional path of "partial stage success" also releases correctly;
 * - this file creates no threads; L2 setup/teardown is expected to call it serially, and concurrent reentry is unsupported.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ax_sys_api.h"
#include "common_sys.h"
#include "com_hw_adapt.h"
#include "common_cam.h"
#include "sdk_hal_base.h"
#include "platform.h"
#include "sdk_hal_internal.h"

/* ax_frame_pulse.ko location and parameters for [wireless_sync] enable=1 (AX637 only). */
#if defined(PLATFORM_AX637)
#define SDK_HAL_PULSE_KO    "/opt/ko/ax_frame_pulse.ko"
#define SDK_HAL_PULSE_ARGS  "backend=lpwm lpwm_channel=8 lpwm_phys=0x11002000"
#endif


/*==============================================================================
 * Unified SDK module initialization / deinitialization
 *============================================================================*/

/**
 * @brief   Unified initialization of the SDK core modules.
 *
 *         Initializes the SDK system, NPU engine, and VIN/MIPI common layer in dependency order.
 *         Service modules (IVPS/VENC/Audio/IVES/SKEL) are initialized in their own setup interfaces;
 *         this function covers only the infrastructure part.
 *
 * @param[out] base_handle  Output base handle pointer.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_MALLOC_FAILED   Handle memory allocation failed
 * @return APP_ERR_INIT_FAILED     Submodule initialization failed
 *
 * @note   The failure path always returns APP_ERR_INIT_FAILED and sets the handle to NULL, so the caller need not check the stage.
 */
APP_S32 sdk_hal_base_init(BASE_HANDLE *base_handle, const SDK_HAL_BASE_INIT_ARGS_S *pstArgs)

{
    APP_S32                   s32Ret            = APP_SUCCESS;
    SDK_HAL_BASE_HANDLE_S    *ptSdkBaseHandle = NULL;

    /* 1. Validate inputs: no resources are allocated yet, so a failure can return directly */
    SAMPLE_CHECK((!base_handle), APP_ERR_POINTER_INVALID);
    *base_handle = NULL;

    /* 1.1 Convenience pre-init: pinmux + sync kernel module and the IMU chip driver must exist before
     *     VIN/sensor setup, so they are applied here instead of in the media layer. Register writes are
     *     advisory, but a module load failure aborts because the profile cannot stream without it. */
    if (pstArgs) {
#if defined(PLATFORM_AX637)
        /* [wireless_sync] enable=1: the pulse device must exist before media_tsync opens it. */
        if (pstArgs->bWirelessSyncEnable) {
            s32Ret = com_hw_adapt_pulse_prepare(SDK_HAL_PULSE_KO, SDK_HAL_PULSE_ARGS);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("wireless sync: ax_frame_pulse.ko prepare failed (%s)", SDK_HAL_PULSE_KO);
                return APP_ERR_INIT_FAILED;
            }
        }
#endif

        if (COM_CFG_SYNC_MODE_NONE != pstArgs->s32SyncMode) {
            s32Ret = com_hw_adapt_prepare(pstArgs->s32SyncMode, pstArgs->bImuEnable,
                                         pstArgs->s32ImuType, pstArgs->s32ImuMode);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("sync hardware prepare failed (sync_mode=%d)", pstArgs->s32SyncMode);
                return APP_ERR_INIT_FAILED;
            }
        }

        if (pstArgs->bImuEnable) {
            COM_CFG_IMU_S stImu;

            memset(&stImu, 0, sizeof(stImu));
            stImu.bEnable  = pstArgs->bImuEnable;
            stImu.s32Type  = pstArgs->s32ImuType;
            stImu.s32Mode  = pstArgs->s32ImuMode;
            s32Ret = com_hw_adapt_imu_prepare(&stImu, pstArgs->u32SyncFps);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("IMU driver prepare failed (chip_type=%d mode=%d)",
                            pstArgs->s32ImuType, pstArgs->s32ImuMode);
                return APP_ERR_INIT_FAILED;
            }
        } else {
            /* IMU disabled: drop a driver left loaded by a previous run (kill -9 skips teardown). */
            com_hw_adapt_imu_release_all();
        }
    }

    /* 2. Allocate and clear the base handle; zeroing makes every Inited flag start as "not initialized" */
    ptSdkBaseHandle = (SDK_HAL_BASE_HANDLE_S *)malloc(sizeof(SDK_HAL_BASE_HANDLE_S));
    SAMPLE_CHECK_GOTO((!ptSdkBaseHandle), APP_ERR_MALLOC_FAILED, EXIT_FAIL);
    memset(ptSdkBaseHandle, 0, sizeof(*ptSdkBaseHandle));

    /* 3. SDK system initialization */
    s32Ret = AX_SYS_Init();
    SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), (s32Ret = APP_ERR_INIT_FAILED), EXIT_FAIL);
    ptSdkBaseHandle->bSysInited = APP_TRUE;

    /* 4. NPU engine initialization
     * NPU_DISABLE must be paired with AX_SKEL_NPU_DEFAULT, which is how the official SKEL sample configures it
     * (app/sample/skel: nNpuType 0 -> AX_ENGINE_VIRTUAL_NPU_DISABLE).
     * AX_SKEL_Create returns AX_ERR_ILLEGAL_PARAM directly when the VNPU mode does not match. */
#if defined(PLATFORM_AX637)
    /* AX637's COMMON_NPU_Init() has no VNPU argument. */
    s32Ret = COMMON_NPU_Init();
#else
    s32Ret = COMMON_NPU_Init(AX_ENGINE_VIRTUAL_NPU_DISABLE);
#endif
    SAMPLE_CHECK_GOTO((APP_SUCCESS != (APP_S32)s32Ret), (s32Ret = APP_ERR_INIT_FAILED), EXIT_FAIL);
    ptSdkBaseHandle->bNpuInited = APP_TRUE;

    /* 5. VIN/MIPI global common layer initialization */
    s32Ret = COMMON_CAM_Init();
    SAMPLE_CHECK_GOTO((0 != s32Ret), (s32Ret = APP_ERR_INIT_FAILED), EXIT_FAIL);
    ptSdkBaseHandle->bCamInited = APP_TRUE;

    /* 7. Output the handle (original step numbers kept to match field logs) */
    *base_handle = (BASE_HANDLE)ptSdkBaseHandle;
    return APP_SUCCESS;

EXIT_FAIL:
    free(ptSdkBaseHandle);
    ptSdkBaseHandle = NULL;
    return APP_ERR_INIT_FAILED;
}

/**
 * @brief   Unified deinitialization of the SDK core modules.
 *
 *         Releases the common VB pool, SDK system, and VIN/MIPI common layer in reverse setup order, then frees the base handle.
 *
 * @param[in] base_handle  Base handle returned by sdk_hal_base_init.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 *
 * @note   A single-stage failure only logs and continues cleaning the remaining stages, and the first error code is returned
 *         to ensure a best-effort reclaim rather than an early exit.
 */
APP_S32 sdk_hal_base_deinit(BASE_HANDLE base_handle)
{
    APP_S32                  s32Ret            = APP_SUCCESS;
    APP_S32                  s32FirstErr       = APP_SUCCESS;
    APP_S32                  s32CallRet        = APP_SUCCESS;
    SDK_HAL_BASE_HANDLE_S *ptSdkBaseHandle = (SDK_HAL_BASE_HANDLE_S *)base_handle;

    SAMPLE_CHECK((!ptSdkBaseHandle), APP_ERR_POINTER_INVALID);

    /* 1. Common VB memory pool deinitialization */
    if (ptSdkBaseHandle->bPoolInited) {
        s32CallRet = AX_POOL_Exit();
        if (APP_SUCCESS != s32CallRet) {
            APP_LOG_ERR("AX_POOL_Exit failed, ret=0x%x", s32CallRet);
            s32FirstErr = APP_ERR_INIT_FAILED;
        }
        ptSdkBaseHandle->bPoolInited = APP_FALSE;
    }

    /* 2. SDK system deinitialization */
    if (ptSdkBaseHandle->bSysInited) {
        s32CallRet = AX_SYS_Deinit();
        if (APP_SUCCESS != s32CallRet) {
            APP_LOG_ERR("AX_SYS_Deinit failed, ret=0x%x", s32CallRet);
            s32FirstErr = APP_ERR_INIT_FAILED;
        }
        ptSdkBaseHandle->bSysInited = APP_FALSE;
    }

    /* 3. VIN/MIPI common layer deinitialization (also deinitializes the NPU engine internally) */
    if (ptSdkBaseHandle->bCamInited) {
        s32CallRet = COMMON_CAM_Deinit();
        if (0 != s32CallRet) {
            APP_LOG_ERR("COMMON_CAM_Deinit failed, ret=0x%x", s32CallRet);
            s32FirstErr = APP_ERR_INIT_FAILED;
        }
        ptSdkBaseHandle->bCamInited = APP_FALSE;
    }

    /* 4. Unload the IMU driver this process loaded; a kill -9 run is covered by
     *    com_hw_adapt_imu_release_all() on the next IMU-disabled start. */
    com_hw_adapt_imu_release();

#if defined(PLATFORM_AX637)
    /* 4.1 Unload ax_frame_pulse.ko only if this process loaded it ([wireless_sync] enable=1). */
    com_hw_adapt_pulse_release();
#endif

    /* 5. Free the handle memory; the handle must not be referenced afterwards */
    free(ptSdkBaseHandle);
    s32Ret = s32FirstErr;
    return s32Ret;
}


/*==============================================================================
 * Common VB memory pool management
 *============================================================================*/

/**
 * @brief  Create the common VB memory pool (COM_VB) from a configuration table.
 *
 *         Pool planning is computed uniformly by COMMON_SYS_CalcPool, then AX_POOL_SetConfig and
 *         AX_POOL_Init create the pool in turn; on failure AX_POOL_Exit rolls back automatically.
 *
 * @param[in] base_handle  Base handle (currently only validated, not used in the logic).
 * @param[in] pstPoolArgs  Pool parameters, including the configuration table pointer and entry count.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Entry count is 0 or exceeds the limit
 * @return APP_ERR_INIT_FAILED     An AX_POOL interface failed
 *
 * @note   Pool planning is done by the common layer; this layer does no size math to avoid diverging from common_sys rules.
 */
APP_S32 sdk_hal_base_create_comvb(BASE_HANDLE base_handle, SDK_HAL_VB_POOL_ARGS_S *pstPoolArgs)
{
    APP_S32                  s32Ret         = APP_SUCCESS;
    APP_U32                  i               = 0;
    APP_U32                  u8PoolCnt       = 0;
    AX_POOL_FLOORPLAN_T     stPoolFloorPlan = {0};
    COMMON_SYS_POOL_CFG_T  *pstCommonCfg   = NULL;
    SDK_HAL_VB_POOL_CFG_S *pstPoolCfg = NULL;
    SDK_HAL_BASE_HANDLE_S  *ptSdkBaseHandle = (SDK_HAL_BASE_HANDLE_S *)base_handle;

    SAMPLE_CHECK((!ptSdkBaseHandle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstPoolArgs), APP_ERR_POINTER_INVALID);
    pstPoolCfg = pstPoolArgs->pPoolCfg;
    u8PoolCnt  = pstPoolArgs->u8PoolCfgCnt;

    /* 1. Validate inputs: reject a bad table pointer or entry count before allocating memory */
    SAMPLE_CHECK((!pstPoolCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((0 == u8PoolCnt), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((u8PoolCnt > AX_MAX_COMM_POOLS), APP_ERR_INVALID_PARAM);

    /* 2. Allocate a temporary array for format conversion; HAL and common layer structs use different field names, so copy field by field */
    pstCommonCfg = (COMMON_SYS_POOL_CFG_T *)malloc((u8PoolCnt + APP_MAX_CAMERA_NUM) * sizeof(COMMON_SYS_POOL_CFG_T));
    SAMPLE_CHECK_GOTO((!pstCommonCfg), APP_ERR_MALLOC_FAILED, EXIT_POOL_EXIT);
    memset(pstCommonCfg, 0, (u8PoolCnt + APP_MAX_CAMERA_NUM) * sizeof(COMMON_SYS_POOL_CFG_T));

    /* 3. Convert SDK_HAL_VB_POOL_CFG_S -> COMMON_SYS_POOL_CFG_T and apply the platform pool policy. */
    {
        APP_U32 u32OutCnt = 0;

        for (i = 0; i < u8PoolCnt; i++) {
            const SDK_HAL_COMPRESS_MODE_E eOrig = pstPoolCfg[i].enCompressMode;
            const SDK_HAL_COMPRESS_MODE_E eMode = sdk_hal_compress_resolve(eOrig);
            const APP_U32 u32Level = sdk_hal_compress_level_resolve(eMode, pstPoolCfg[i].u32CompressLevel);
            APP_U32 u32Stride = pstPoolCfg[i].u32WidthStride;
            COMMON_SYS_POOL_CFG_T *pDst = &pstCommonCfg[u32OutCnt];

            /* Every LOSSY FBC pool (VIN SRC via AUTO, or explicit IVPS output/ring pool) must
             * align its stride to the platform FBC alignment so the pool block matches the
             * stride written by VIN / IVPS (e.g. 720 -> 768 on AX615). */
            if (SDK_HAL_COMPRESS_MODE_LOSSY == eMode) {
                const APP_U32 u32FbcAlign = SDK_HAL_FBC_STRIDE_ALIGN(sdk_hal_format_bit_depth(pstPoolCfg[i].nFmt));

                u32Stride = (APP_U32)ALIGN_UP(u32Stride, u32FbcAlign);
            }
            pDst->nWidth          = pstPoolCfg[i].u32Width;
            pDst->nHeight         = pstPoolCfg[i].u32Height;
            pDst->nWidthStride    = u32Stride;
            pDst->nFmt            = sdk_hal_format_toAx(pstPoolCfg[i].nFmt);
            pDst->nBlkCnt         = pstPoolCfg[i].u32BlkCnt;
            pDst->enCompressMode  = sdk_hal_compress_toAx(eMode);
            pDst->u32CompressLevel = u32Level;
#if defined(PLATFORM_AX615)
            /* AX615's COMMON_SYS_POOL_CFG_T also carries the low-memory layout field. */
            {
                /* Every public YUV pool uses the rotation-friendly buffer layout on this VIN.
                 * The field is the SDK's AX_VIN_BUF_MODE_E: in ROTATION mode AX_VIN_CalImgSize()
                 * also rounds the height up to 128, i.e. it describes a transposed frame, and the
                 * VIN channel only performs AX_VIN_SetChnRotation when its output buffer was
                 * allocated that way. Measured on-board 2026-12-11: with the source pool left at
                 * NORMAL the rotation flag is accepted (VIN CHN ATTR shows Rotation=90) but the
                 * frame reaching IVPS stays 2688x1520, so nothing downstream can follow; the
                 * vendor app (and this build once the pool is ROT) delivers 1520x2688. IVPS
                 * output and grid taps need it for the same reason: they are rotated too. */
                pDst->nVinLowMemMode = SDK_HAL_VIN_YUV_LAYOUT_ROT;
                pstPoolCfg[i].u32VinLowMemMode = SDK_HAL_VIN_YUV_LAYOUT_ROT;
            }
#endif
            /* Normalize AUTO in place so status/debug output shows the effective plan. */
            pstPoolCfg[i].enCompressMode   = eMode;
            pstPoolCfg[i].u32CompressLevel = u32Level;
            pstPoolCfg[i].u32WidthStride   = u32Stride;
            u32OutCnt++;
        }

#if defined(PLATFORM_AX615)
        /* Legacy role-driven mode (bExplicitRing == APP_FALSE): synthesize a Wx128 encoder input
         * ring per source width. Data-driven [pathN] mode plans exact per-lowmem-path RING pools
         * in media_cfg_mem_init() and sets bExplicitRing = APP_TRUE. */
        if (!pstPoolArgs->bExplicitRing) {
            for (i = 0; i < u8PoolCnt; i++) {
                const APP_U32 u32RingBlk = SDK_HAL_LINK_RING_BLK_PER_CAM *
                                           (pstPoolCfg[i].u32MergedCamCnt ? pstPoolCfg[i].u32MergedCamCnt : 1u);
                APP_U32 k;
                APP_BOOL bFound = APP_FALSE;

                if (SDK_HAL_POOL_ROLE_SRC != pstPoolCfg[i].eRole) {
                    continue;
                }
                for (k = 0; k < u32OutCnt; k++) {
                    if (pstCommonCfg[k].nWidth == pstPoolCfg[i].u32Width &&
                        pstCommonCfg[k].nHeight == SDK_HAL_LINK_RING_LINES) {
                        pstCommonCfg[k].nBlkCnt += u32RingBlk;
                        bFound = APP_TRUE;
                        break;
                    }
                }
                if (!bFound && u32OutCnt < (u8PoolCnt + APP_MAX_CAMERA_NUM)) {
                    COMMON_SYS_POOL_CFG_T *pDst = &pstCommonCfg[u32OutCnt++];

                    pDst->nWidth          = pstPoolCfg[i].u32Width;
                    pDst->nHeight         = SDK_HAL_LINK_RING_LINES;
                    pDst->nWidthStride    = pstPoolCfg[i].u32Width;
                    pDst->nFmt            = sdk_hal_format_toAx(SDK_HAL_PIXEL_FORMAT_YUV420_SEMIPLANAR);
                    pDst->nBlkCnt         = u32RingBlk;
                    pDst->enCompressMode  = sdk_hal_compress_toAx(SDK_HAL_COMPRESS_MODE_LOSSY);
                    pDst->u32CompressLevel = SDK_HAL_IVPS_FBC_LEVEL;
                    pDst->nVinLowMemMode  = SDK_HAL_VIN_YUV_LAYOUT_ROT;
                }
            }
        }
#endif
        u8PoolCnt = (APP_U8)u32OutCnt;
    }

    /* 4. Compute the common pool floorplan; free the conversion buffer right away to avoid leaks on error paths */
    s32Ret = COMMON_SYS_CalcPool(pstCommonCfg, u8PoolCnt, &stPoolFloorPlan);
    free(pstCommonCfg);
    pstCommonCfg = NULL;
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("COMMON_SYS_CalcPool failed, ret=0x%x (pool_cnt=%u)", s32Ret, u8PoolCnt);
        goto EXIT_POOL_EXIT;
    }

    /* Log the planned floorplan: on a small-CMM board a NOMEM from AX_POOL_Init is only
     * diagnosable if the block sizes are visible. */
    for (i = 0; i < u8PoolCnt; i++) {
        if (0 == stPoolFloorPlan.CommPool[i].BlkSize) { break; }
        APP_LOG("pool[%u]: blkSize=%uKB blkCnt=%u", i,
                (APP_U32)(stPoolFloorPlan.CommPool[i].BlkSize >> 10),
                stPoolFloorPlan.CommPool[i].BlkCnt);
    }

    /* 5. Submit the system pool configuration */
    s32Ret = AX_POOL_SetConfig(&stPoolFloorPlan);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_POOL_SetConfig failed, ret=0x%x (pool_cnt=%u)", s32Ret, u8PoolCnt);
        s32Ret = APP_ERR_INIT_FAILED;
        goto EXIT_POOL_EXIT;
    }

    /* 6. Start the common pool */
    s32Ret = AX_POOL_Init();
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_POOL_Init failed, ret=0x%x (pool_cnt=%u, CMM may be too small for the VB plan)",
                    s32Ret, u8PoolCnt);
        s32Ret = APP_ERR_INIT_FAILED;
        goto EXIT_POOL_EXIT;
    }

    ptSdkBaseHandle->bPoolInited = APP_TRUE;
    return APP_SUCCESS;

EXIT_POOL_EXIT:
    free(pstCommonCfg);
    (void)AX_POOL_Exit();
    return s32Ret;
}

/**
 * @brief  Destroy the common VB memory pool (COM_VB).
 *
 *         Must be called after all modules using the common pool (IVPS/VENC, etc.) are torn down,
 *         then it clears the bPoolInited flag and calls AX_POOL_Exit to release pool memory.
 *
 * @param[in] base_handle  Base handle.
 *
 * @return APP_SUCCESS             Success, or the pool was never initialized
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_INIT_FAILED     AX_POOL_Exit failed
 *
 * @note   The flag is cleared before the SDK call, so a failed Exit does not re-enter the destroy flow.
 */
APP_S32 sdk_hal_base_destroy_comvb(BASE_HANDLE base_handle)
{
    SDK_HAL_BASE_HANDLE_S *ptSdkBaseHandle = (SDK_HAL_BASE_HANDLE_S *)base_handle;

    SAMPLE_CHECK((!ptSdkBaseHandle), APP_ERR_POINTER_INVALID);
    if (!ptSdkBaseHandle->bPoolInited) { return APP_SUCCESS; }

    ptSdkBaseHandle->bPoolInited = APP_FALSE;

    {
        APP_S32 s32Ret = AX_POOL_Exit();
        SAMPLE_CHECK((APP_SUCCESS != s32Ret), APP_ERR_INIT_FAILED);
    }

    return APP_SUCCESS;
}

/**
 * @brief  Query the hardware common pools currently configured in the SDK.
 *
 * @note   Thin floorplan wrapper used by the L2 status command, so media never calls AX_POOL_GetConfig directly.
 *
 * @param[out] pstInfo   Output array, at least u32MaxNum entries.
 * @param[in]  u32MaxNum Capacity of pstInfo, at most SDK_HAL_MAX_HW_POOL_NUM.
 * @param[out] pu32Num   Number of valid entries written.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Capacity is 0 or exceeds SDK_HAL_MAX_HW_POOL_NUM
 * @return APP_ERR_INIT_FAILED     AX_POOL_GetConfig failed
 */
APP_S32 sdk_hal_base_queryHwPools(SDK_HAL_POOL_HW_INFO_S *pstInfo, APP_U32 u32MaxNum, APP_U32 *pu32Num)
{
    AX_POOL_FLOORPLAN_T stFloorplan = {0};
    APP_S32 s32Ret = APP_SUCCESS;
    APP_U32 u32Cnt = 0;

    SAMPLE_CHECK((!pstInfo || !pu32Num), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((0 == u32MaxNum || u32MaxNum > SDK_HAL_MAX_HW_POOL_NUM), APP_ERR_INVALID_PARAM);

    s32Ret = AX_POOL_GetConfig(&stFloorplan);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_POOL_GetConfig failed, ret=0x%x", s32Ret);
        return APP_ERR_INIT_FAILED;
    }

    for (APP_U32 i = 0; (i < AX_MAX_COMM_POOLS) && (u32Cnt < u32MaxNum); i++) {
        const AX_POOL_CONFIG_T *pCfg = &stFloorplan.CommPool[i];

        if (0 == pCfg->BlkSize) {
            continue;
        }

        memset(&pstInfo[u32Cnt], 0, sizeof(pstInfo[u32Cnt]));
        pstInfo[u32Cnt].bUsed        = APP_TRUE;
        pstInfo[u32Cnt].u64BlkSize   = (APP_U64)pCfg->BlkSize;
        pstInfo[u32Cnt].u32BlkCnt    = pCfg->BlkCnt;
        pstInfo[u32Cnt].u64MetaSize  = (APP_U64)pCfg->MetaSize;
        pstInfo[u32Cnt].bCached      = (SDK_HAL_POOL_CACHE_CACHED == pCfg->CacheMode)
                                       ? APP_TRUE : APP_FALSE;
        pstInfo[u32Cnt].s32MergeMode = (APP_S32)pCfg->IsMergeMode;
        u32Cnt++;
    }

    *pu32Num = u32Cnt;
    return APP_SUCCESS;
}


/*==============================================================================
 * Link table configuration and Link operations
 *============================================================================*/

/**
 * @brief  Map the neutral module ID onto the SDK module ID enum.
 *
 * @param[in] eModId  Neutral module ID.
 *
 * @return AX_MOD_ID_E  Matching SDK module ID; AX_ID_BUTT when unknown.
 */
static AX_MOD_ID_E sdk_hal_base_modId_toAx(SDK_HAL_MOD_ID_E eModId)
{
    switch (eModId) {
        case SDK_HAL_MOD_ID_VIN:  return AX_ID_VIN;
        case SDK_HAL_MOD_ID_IVPS: return AX_ID_IVPS;
        case SDK_HAL_MOD_ID_VENC: return AX_ID_VENC;
        case SDK_HAL_MOD_ID_AI:   return AX_ID_AI;
        case SDK_HAL_MOD_ID_AENC: return AX_ID_AENC;
        case SDK_HAL_MOD_ID_ADEC: return AX_ID_ADEC;
        case SDK_HAL_MOD_ID_AO:   return AX_ID_AO;
        case SDK_HAL_MOD_ID_VPP:  return AX_ID_VPP;
#if !defined(PLATFORM_AX637)
        /* AX637 ships neither these modules nor their ID enum entries. */
        case SDK_HAL_MOD_ID_VDEC: return AX_ID_VDEC;
        case SDK_HAL_MOD_ID_VO:   return AX_ID_VO;
        case SDK_HAL_MOD_ID_IVES: return AX_ID_IVES;
        case SDK_HAL_MOD_ID_SKEL: return AX_ID_SKEL;
        case SDK_HAL_MOD_ID_TDP:  return AX_ID_TDP;
#endif
        default:                  return AX_ID_BUTT;
    }
}

/**
 * @brief  Convert a neutral Link endpoint into the SDK module info type.
 *
 * @param[in]  pstHal  Neutral endpoint.
 * @param[out] pstAx   SDK endpoint.
 */
static APP_VOID sdk_hal_base_modInfo_toAx(const SDK_HAL_MOD_INFO_S *pstHal, AX_MOD_INFO_T *pstAx)
{
    memset(pstAx, 0, sizeof(*pstAx));
    pstAx->enModId  = sdk_hal_base_modId_toAx(pstHal->enModId);
    pstAx->s32GrpId = pstHal->s32GrpId;
    pstAx->s32ChnId = pstHal->s32ChnId;
}

#if (SDK_HAL_LINK_MEMORY_LOW == SDK_HAL_LINK_MEMORY_MODE)
/**
 * @brief  Convert the neutral Link attributes into AX_MOD_LINK_ATTR_T (AX615 only).
 *
 * @param[in]  pstHal  Neutral attributes.
 * @param[out] pstAx   SDK attributes.
 */
static APP_VOID sdk_hal_base_linkAttr_toAx(const SDK_HAL_MOD_LINK_ATTR_S *pstHal, AX_MOD_LINK_ATTR_T *pstAx)
{
    memset(pstAx, 0, sizeof(*pstAx));
    pstAx->nRingLineCnt   = pstHal->nRingLineCnt;
    pstAx->eSrcEngine     = (AX_ENGINE_LOWLATENCY_E)(SDK_HAL_ENGINE_NONE == pstHal->eSrcEngine ? AX_ENG_NONE
                                             : (SDK_HAL_ENGINE_VPP_VGP == pstHal->eSrcEngine ? AX_ENG_VPP_VGP
                                             : (SDK_HAL_ENGINE_VPP == pstHal->eSrcEngine ? AX_ENG_VPP : AX_ENG_VENC)));
    pstAx->eDstEngine     = (AX_ENGINE_LOWLATENCY_E)(SDK_HAL_ENGINE_NONE == pstHal->eDstEngine ? AX_ENG_NONE
                                             : (SDK_HAL_ENGINE_JENC == pstHal->eDstEngine ? AX_ENG_JENC
                                             : (SDK_HAL_ENGINE_VPP == pstHal->eDstEngine ? AX_ENG_VPP : AX_ENG_VENC)));
    pstAx->eDataFlowMode  = (SDK_HAL_MOD_DATA_FLOW_SW_OFFLINE == pstHal->eDataFlowMode)
                          ? AX_MOD_DATA_FLOW_SW_OFFLINE : AX_MOD_DATA_FLOW_SW_LOW_MEM;
}
#endif

/**
 * @brief  Establish module bindings in bulk from a Link table.
 *
 *         Links are established one by one in the order of the table passed from L2; the table is also cached in the handle
 *         for reverse-order unbinding during teardown.
 *
 * @param[in] base_handle   Base handle.
 * @param[in] pstLinkTable  Link table configuration; this layer only caches the pointer and the caller guarantees its lifetime.
 *
 * @return APP_SUCCESS             Success, or the Link table is empty
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Link entry count exceeds the limit
 * @return APP_ERR_INIT_FAILED     AX_SYS_Link failed
 *
 * @note   Any single failure rolls back the established Links in reverse order so the upper layer never gets a partial graph.
 */
static APP_S32 sdk_hal_base_linkApply(BASE_HANDLE base_handle, const SDK_HAL_LINK_TABLE_S *pstLinkTable)
{
    SDK_HAL_BASE_HANDLE_S    *ptSdkBaseHandle = (SDK_HAL_BASE_HANDLE_S *)base_handle;
    APP_S32                     s32Ret          = APP_SUCCESS;
    APP_U32                     i               = 0;

    /* 1. Validate inputs */
    SAMPLE_CHECK((!ptSdkBaseHandle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstLinkTable), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((pstLinkTable->u32LinkCnt > SDK_HAL_MAX_LINK_NUM), APP_ERR_INVALID_PARAM);

    /* 2. Cache the Link table pointer for reverse-order unbinding during teardown; no deep copy */
    ptSdkBaseHandle->pstLinkTable = pstLinkTable;

    /* 3. An empty table returns success directly, allowing scenarios with only some sensors */
    if (0 == pstLinkTable->u32LinkCnt) {
        return APP_SUCCESS;
    }


    /* 4. Establish Links one by one */
    for (i = 0; i < pstLinkTable->u32LinkCnt; i++) {
        const SDK_HAL_LINK_ITEM_S *pstLink = &pstLinkTable->astLinks[i];
        AX_MOD_INFO_T             stSrc;
        AX_MOD_INFO_T             stDst;

        if (!pstLink->bChnEnable) {
            continue;
        }

        sdk_hal_base_modInfo_toAx(&pstLink->stSrcMod, &stSrc);
        sdk_hal_base_modInfo_toAx(&pstLink->stDstMod, &stDst);

#if (SDK_HAL_LINK_MEMORY_LOW == SDK_HAL_LINK_MEMORY_MODE)
        /* AX615: the low-memory main-stream link carries flow mode / ring-line attributes;
         * every other link keeps the plain AX_SYS_Link form (bUseLinkV2 stays APP_FALSE). */
        if (pstLink->bUseLinkV2) {
            AX_MOD_LINK_ATTR_T stLinkAttr;
            SDK_HAL_MOD_LINK_ATTR_S stAttr = pstLink->stLinkAttr;

            /* L2 requests the low-memory flow; the platform ring size lives in caps. */
            if (SDK_HAL_MOD_DATA_FLOW_SW_LOW_MEM == stAttr.eDataFlowMode) {
                stAttr.nRingLineCnt = SDK_HAL_LINK_RING_LINES;
            }
            sdk_hal_base_linkAttr_toAx(&stAttr, &stLinkAttr);
            s32Ret = AX_SYS_Link_V2(&stSrc, &stDst, &stLinkAttr);
        } else {
            s32Ret = AX_SYS_Link(&stSrc, &stDst);
        }
#else
        s32Ret = AX_SYS_Link(&stSrc, &stDst);
#endif
        SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), (s32Ret = APP_ERR_INIT_FAILED), EXIT_ROLLBACK);
        ptSdkBaseHandle->abLinkState[i] = APP_TRUE;
    }

    ptSdkBaseHandle->bLinkInited = APP_TRUE;
    return APP_SUCCESS;

EXIT_ROLLBACK:
    /* 5. On failure, roll back in reverse order: only entries already set in abLinkState[] are removed,
     *    so "skip disabled entries" and "rollback" share one state and never unlink a never-created Link */
    for (; (APP_S32)i >= 0; i--) {
        AX_MOD_INFO_T stSrc;
        AX_MOD_INFO_T stDst;

        if (!ptSdkBaseHandle->abLinkState[i]) {
            continue;
        }
        sdk_hal_base_modInfo_toAx(&pstLinkTable->astLinks[i].stSrcMod, &stSrc);
        sdk_hal_base_modInfo_toAx(&pstLinkTable->astLinks[i].stDstMod, &stDst);
        (void)AX_SYS_UnLink(&stSrc, &stDst);
        ptSdkBaseHandle->abLinkState[i] = APP_FALSE;
    }
    return APP_ERR_INIT_FAILED;
}

/**
 * @brief  Register the Link table before the downstream modules are created.
 *
 * @param[in] base_handle   Base handle.
 * @param[in] pstLinkTable  Link table configuration.
 *
 * @return APP_SUCCESS Always on platforms that register their Links late
 *
 * @note   Only platforms whose Link API does not require both end modules to exist link here; the others return
 *         success and do the work in sdk_hal_base_linkInit() once every module is running.
 */
APP_S32 sdk_hal_base_linkInitEarly(BASE_HANDLE base_handle, const SDK_HAL_LINK_TABLE_S *pstLinkTable)
{
#if PLAT_LINK_BEFORE_MODULES
    return sdk_hal_base_linkApply(base_handle, pstLinkTable);
#else
    (void)base_handle;
    (void)pstLinkTable;
    return APP_SUCCESS;
#endif
}

/**
 * @brief  Establish module bindings in bulk from a Link table.
 *
 * @param[in] base_handle   Base handle.
 * @param[in] pstLinkTable  Link table configuration.
 *
 * @return APP_SUCCESS             Success, or nothing to do
 * @return APP_ERR_*               As documented for the Link apply step
 *
 * @note   Platforms that linked early in sdk_hal_base_linkInitEarly() return success here without linking twice.
 */
APP_S32 sdk_hal_base_linkInit(BASE_HANDLE base_handle, const SDK_HAL_LINK_TABLE_S *pstLinkTable)
{
#if PLAT_LINK_BEFORE_MODULES
    (void)base_handle;
    (void)pstLinkTable;
    return APP_SUCCESS;
#else
    return sdk_hal_base_linkApply(base_handle, pstLinkTable);
#endif
}

/**
 * @brief  Tear down module Link bindings.
 *
 *         Unbinds all established Links in reverse table order; returns success when not initialized and can be called repeatedly.
 *
 * @param[in] base_handle  Base handle.
 *
 * @return APP_SUCCESS             Success, or nothing to tear down
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 *
 * @note   A single unbind failure is not rolled back (teardown is already in progress); the remaining Links are still processed
 *         so one error does not leave more connections behind.
 */
APP_S32 sdk_hal_base_linkDeInit(BASE_HANDLE base_handle)
{
    SDK_HAL_BASE_HANDLE_S     *ptSdkBaseHandle = (SDK_HAL_BASE_HANDLE_S *)base_handle;
    const SDK_HAL_LINK_TABLE_S *pstLinkTable    = NULL;
    APP_U32                      i               = 0;

    /* 1. Validate inputs */
    SAMPLE_CHECK((!ptSdkBaseHandle), APP_ERR_POINTER_INVALID);

    /* 2. Return directly when not initialized, keeping teardown idempotent */
    if (!ptSdkBaseHandle->bLinkInited) {
        return APP_SUCCESS;
    }

    /* 3. With no Link table, just clear the flag and exit */
    pstLinkTable = ptSdkBaseHandle->pstLinkTable;
    if (!pstLinkTable || 0 == pstLinkTable->u32LinkCnt) {
        ptSdkBaseHandle->bLinkInited = APP_FALSE;
        return APP_SUCCESS;
    }


    /* 4. Unbind in reverse order, strictly symmetric with the setup order */
    for (i = pstLinkTable->u32LinkCnt; i > 0; i--) {
        const SDK_HAL_LINK_ITEM_S *pstLink = &pstLinkTable->astLinks[i - 1];
        AX_MOD_INFO_T             stSrc;
        AX_MOD_INFO_T             stDst;

        if (!ptSdkBaseHandle->abLinkState[i - 1]) {
            continue;
        }

        sdk_hal_base_modInfo_toAx(&pstLink->stSrcMod, &stSrc);
        sdk_hal_base_modInfo_toAx(&pstLink->stDstMod, &stDst);
        (void)AX_SYS_UnLink(&stSrc, &stDst);

        ptSdkBaseHandle->abLinkState[i - 1] = APP_FALSE;
    }

    ptSdkBaseHandle->bLinkInited = APP_FALSE;
    return APP_SUCCESS;
}

/*==============================================================================
 * Time base
 *============================================================================*/

/**
 * @brief  Read the current SDK PTS in microseconds.
 *
 * @param[out] pu64Pts  Output current PTS.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_INIT_FAILED     AX_SYS_GetCurPTS call failed
 *
 * @note   The time base must have a single source: L2 uniformly obtains PTS through this interface and never calls the SDK directly.
 */
APP_S32 sdk_hal_base_getCurPts(APP_U64 *pu64Pts)
{
    APP_S32 s32Ret = APP_SUCCESS;

    SAMPLE_CHECK((!pu64Pts), APP_ERR_POINTER_INVALID);

    s32Ret = AX_SYS_GetCurPTS(pu64Pts);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_SYS_GetCurPTS failed, ret=0x%x", s32Ret);

        return APP_ERR_INIT_FAILED;
    }

    return APP_SUCCESS;
}

/**
 * @brief  Allocate physically contiguous memory for frames that hardware reads or writes.
 */
APP_S32 sdk_hal_base_memAlloc(APP_U64 *pu64PhyAddr, APP_VOID **ppVirAddr, APP_U32 u32Size,
                              APP_U32 u32Align, const APP_CHAR *pszName)
{
    APP_S32 s32Ret;

    SAMPLE_CHECK((!pu64PhyAddr || !ppVirAddr), APP_ERR_POINTER_INVALID);

    *pu64PhyAddr = 0;
    *ppVirAddr   = NULL;
    s32Ret = AX_SYS_MemAlloc(pu64PhyAddr, ppVirAddr, u32Size, u32Align, (const APP_S8 *)pszName);
    if (APP_SUCCESS != s32Ret || 0 == *pu64PhyAddr || !*ppVirAddr) {
        APP_LOG_ERR("AX_SYS_MemAlloc(%s, %u) failed", pszName ? pszName : "mem", u32Size);
        return APP_ERR_MALLOC_FAILED;
    }

    return APP_SUCCESS;
}

/**
 * @brief  Release memory allocated by sdk_hal_base_memAlloc().
 */
APP_S32 sdk_hal_base_memFree(APP_U64 u64PhyAddr, APP_VOID *pVirAddr)
{
    APP_S32 s32Ret;

    SAMPLE_CHECK((0 == u64PhyAddr || !pVirAddr), APP_ERR_POINTER_INVALID);

    s32Ret = AX_SYS_MemFree(u64PhyAddr, pVirAddr);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), APP_ERR_INIT_FAILED);

    return APP_SUCCESS;
}

/**
 * @brief  Flush the CPU cache of a shared buffer so hardware reads the data just written by software.
 */
APP_VOID sdk_hal_base_flushCache(APP_U64 u64PhyAddr, APP_VOID *pVirAddr, APP_U32 u32Size)
{
    (void)AX_SYS_MflushCache(u64PhyAddr, pVirAddr, u32Size);
}

/**
 * @brief  Invalidate the CPU cache of a shared buffer so L2 reads coherent data written by hardware.
 *
 * @param[in] u64PhyAddr  Buffer physical address.
 * @param[in] pVirAddr    Buffer virtual address.
 * @param[in] u32Size     Byte count to invalidate.
 */
APP_VOID sdk_hal_base_invalidateCache(APP_U64 u64PhyAddr, APP_VOID *pVirAddr, APP_U32 u32Size)
{
    (void)AX_SYS_MinvalidateCache(u64PhyAddr, pVirAddr, u32Size);
}

/*==============================================================================
 * Frame type mapping (neutral types <-> SDK types)
 *
 * The public headers expose SDK_HAL_VIDEO_FRAME_S / SDK_HAL_PIXEL_FORMAT_E only; every conversion
 * to the platform frame type happens here or in the consuming sdk_hal_xxx.c through these helpers.
 *============================================================================*/

/**
 * @brief  Map a neutral pixel format to the SDK enum.
 *
 * @param[in] eFormat  Neutral pixel format; input.
 *
 * @return The SDK format, or AX_FORMAT_MAX when the neutral value has no mapping.
 */
AX_IMG_FORMAT_E sdk_hal_format_toAx(SDK_HAL_PIXEL_FORMAT_E eFormat)
{
    switch (eFormat) {
    case SDK_HAL_PIXEL_FORMAT_YUV420_SEMIPLANAR:            return AX_FORMAT_YUV420_SEMIPLANAR;
    case SDK_HAL_PIXEL_FORMAT_YUV420_SEMIPLANAR_VU:         return AX_FORMAT_YUV420_SEMIPLANAR_VU;
    case SDK_HAL_PIXEL_FORMAT_YUV420_PLANAR:                return AX_FORMAT_YUV420_PLANAR;
    case SDK_HAL_PIXEL_FORMAT_YUV420_PLANAR_VU:             return AX_FORMAT_YUV420_PLANAR_VU;
    case SDK_HAL_PIXEL_FORMAT_YUV422_SEMIPLANAR:            return AX_FORMAT_YUV422_SEMIPLANAR;
    case SDK_HAL_PIXEL_FORMAT_YUV422_SEMIPLANAR_VU:         return AX_FORMAT_YUV422_SEMIPLANAR_VU;
    case SDK_HAL_PIXEL_FORMAT_YUV422_PLANAR:                return AX_FORMAT_YUV422_PLANAR;
    case SDK_HAL_PIXEL_FORMAT_YUV422_PLANAR_VU:             return AX_FORMAT_YUV422_PLANAR_VU;
    case SDK_HAL_PIXEL_FORMAT_YUV422_INTERLEAVED_YUYV:      return AX_FORMAT_YUV422_INTERLEAVED_YUYV;
    case SDK_HAL_PIXEL_FORMAT_YUV422_INTERLEAVED_UYVY:      return AX_FORMAT_YUV422_INTERLEAVED_UYVY;
    case SDK_HAL_PIXEL_FORMAT_YUV422_INTERLEAVED_YUVY:      return AX_FORMAT_YUV422_INTERLEAVED_YUVY;
    case SDK_HAL_PIXEL_FORMAT_YUV422_INTERLEAVED_VYUY:      return AX_FORMAT_YUV422_INTERLEAVED_VYUY;
    case SDK_HAL_PIXEL_FORMAT_RGB888:                       return AX_FORMAT_RGB888;
    case SDK_HAL_PIXEL_FORMAT_BGR888:                       return AX_FORMAT_BGR888;
    case SDK_HAL_PIXEL_FORMAT_ARGB8888:                     return AX_FORMAT_ARGB8888;
    case SDK_HAL_PIXEL_FORMAT_RGBA8888:                     return AX_FORMAT_RGBA8888;
    case SDK_HAL_PIXEL_FORMAT_ARGB1555:                     return AX_FORMAT_ARGB1555;
    case SDK_HAL_PIXEL_FORMAT_BAYER_RAW_8BPP:               return AX_FORMAT_BAYER_RAW_8BPP;
    case SDK_HAL_PIXEL_FORMAT_BAYER_RAW_10BPP:              return AX_FORMAT_BAYER_RAW_10BPP;
    case SDK_HAL_PIXEL_FORMAT_BAYER_RAW_10BPP_PACKED:       return AX_FORMAT_BAYER_RAW_10BPP_PACKED;
    case SDK_HAL_PIXEL_FORMAT_BAYER_RAW_12BPP:              return AX_FORMAT_BAYER_RAW_12BPP;
    case SDK_HAL_PIXEL_FORMAT_BAYER_RAW_12BPP_PACKED:       return AX_FORMAT_BAYER_RAW_12BPP_PACKED;
    case SDK_HAL_PIXEL_FORMAT_BAYER_RAW_14BPP:              return AX_FORMAT_BAYER_RAW_14BPP;
    case SDK_HAL_PIXEL_FORMAT_BAYER_RAW_14BPP_PACKED:       return AX_FORMAT_BAYER_RAW_14BPP_PACKED;
    case SDK_HAL_PIXEL_FORMAT_BAYER_RAW_16BPP:              return AX_FORMAT_BAYER_RAW_16BPP;
    case SDK_HAL_PIXEL_FORMAT_BITMAP:                       return AX_FORMAT_BITMAP;
#if defined(PLATFORM_AX615) || defined(PLATFORM_AX637)
    /* AX650 only ships the 1bpp bitmap format, so the 4bpp variant stays unmapped there; the
     * logo overlay is AX615-only anyway (PLAT_RGN_OSD_LOGO). */
    case SDK_HAL_PIXEL_FORMAT_BITMAP_4:                     return AX_FORMAT_BITMAP_4;
#endif
    default:                                                return AX_FORMAT_MAX;
    }
}

/**
 * @brief  Map an SDK pixel format to the neutral enum.
 *
 * @param[in] eFormat  SDK pixel format; input.
 *
 * @return The neutral format, or SDK_HAL_PIXEL_FORMAT_UNKNOWN when the SDK value has no mapping.
 */
SDK_HAL_PIXEL_FORMAT_E sdk_hal_format_fromAx(AX_IMG_FORMAT_E eFormat)
{
    switch (eFormat) {
    case AX_FORMAT_YUV420_SEMIPLANAR:                       return SDK_HAL_PIXEL_FORMAT_YUV420_SEMIPLANAR;
    case AX_FORMAT_YUV420_SEMIPLANAR_VU:                    return SDK_HAL_PIXEL_FORMAT_YUV420_SEMIPLANAR_VU;
    case AX_FORMAT_YUV420_PLANAR:                           return SDK_HAL_PIXEL_FORMAT_YUV420_PLANAR;
    case AX_FORMAT_YUV420_PLANAR_VU:                        return SDK_HAL_PIXEL_FORMAT_YUV420_PLANAR_VU;
    case AX_FORMAT_YUV422_SEMIPLANAR:                       return SDK_HAL_PIXEL_FORMAT_YUV422_SEMIPLANAR;
    case AX_FORMAT_YUV422_SEMIPLANAR_VU:                    return SDK_HAL_PIXEL_FORMAT_YUV422_SEMIPLANAR_VU;
    case AX_FORMAT_YUV422_PLANAR:                           return SDK_HAL_PIXEL_FORMAT_YUV422_PLANAR;
    case AX_FORMAT_YUV422_PLANAR_VU:                        return SDK_HAL_PIXEL_FORMAT_YUV422_PLANAR_VU;
    case AX_FORMAT_YUV422_INTERLEAVED_YUYV:                 return SDK_HAL_PIXEL_FORMAT_YUV422_INTERLEAVED_YUYV;
    case AX_FORMAT_YUV422_INTERLEAVED_UYVY:                 return SDK_HAL_PIXEL_FORMAT_YUV422_INTERLEAVED_UYVY;
    case AX_FORMAT_YUV422_INTERLEAVED_YUVY:                 return SDK_HAL_PIXEL_FORMAT_YUV422_INTERLEAVED_YUVY;
    case AX_FORMAT_YUV422_INTERLEAVED_VYUY:                 return SDK_HAL_PIXEL_FORMAT_YUV422_INTERLEAVED_VYUY;
    case AX_FORMAT_RGB888:                                  return SDK_HAL_PIXEL_FORMAT_RGB888;
    case AX_FORMAT_BGR888:                                  return SDK_HAL_PIXEL_FORMAT_BGR888;
    case AX_FORMAT_ARGB8888:                                return SDK_HAL_PIXEL_FORMAT_ARGB8888;
    case AX_FORMAT_RGBA8888:                                return SDK_HAL_PIXEL_FORMAT_RGBA8888;
    case AX_FORMAT_ARGB1555:                                return SDK_HAL_PIXEL_FORMAT_ARGB1555;
    case AX_FORMAT_BAYER_RAW_8BPP:                          return SDK_HAL_PIXEL_FORMAT_BAYER_RAW_8BPP;
    case AX_FORMAT_BAYER_RAW_10BPP:                         return SDK_HAL_PIXEL_FORMAT_BAYER_RAW_10BPP;
    case AX_FORMAT_BAYER_RAW_10BPP_PACKED:                  return SDK_HAL_PIXEL_FORMAT_BAYER_RAW_10BPP_PACKED;
    case AX_FORMAT_BAYER_RAW_12BPP:                         return SDK_HAL_PIXEL_FORMAT_BAYER_RAW_12BPP;
    case AX_FORMAT_BAYER_RAW_12BPP_PACKED:                  return SDK_HAL_PIXEL_FORMAT_BAYER_RAW_12BPP_PACKED;
    case AX_FORMAT_BAYER_RAW_14BPP:                         return SDK_HAL_PIXEL_FORMAT_BAYER_RAW_14BPP;
    case AX_FORMAT_BAYER_RAW_14BPP_PACKED:                  return SDK_HAL_PIXEL_FORMAT_BAYER_RAW_14BPP_PACKED;
    case AX_FORMAT_BAYER_RAW_16BPP:                         return SDK_HAL_PIXEL_FORMAT_BAYER_RAW_16BPP;
    case AX_FORMAT_BITMAP:                                  return SDK_HAL_PIXEL_FORMAT_BITMAP;
#if defined(PLATFORM_AX615) || defined(PLATFORM_AX637)
    case AX_FORMAT_BITMAP_4:                                return SDK_HAL_PIXEL_FORMAT_BITMAP_4;
#endif
    default:                                                return SDK_HAL_PIXEL_FORMAT_UNKNOWN;
    }
}

/**
 * @brief  Bit depth of a neutral pixel format, classified the way the SDK's FBC paths do.
 *
 *         The SDK splits its FBC rules at AX_FORMAT_YUV400_10BIT (ax_global_type.h): every format
 *         below that value is 8 bit, everything above is 10 bit. VENC's frame check uses the same
 *         comparison to pick VENC_FBDC_8BIT_MIN_ALIGNMENT or VENC_FBDC_10BIT_MIN_ALIGNMENT, so
 *         this helper keeps the neutral layer on the SDK's own classification instead of
 *         hard-coding "8" at every call site.
 *
 * @param[in] eFormat  Neutral pixel format.
 *
 * @return 8 or 10; an unmapped format reports 8, the conservative case.
 *
 * @note   The neutral enum currently carries 8-bit formats only, so every call returns 8 today.
 *         Once a 10-bit neutral format is added, the call sites switch to 512-byte alignment
 *         without further changes.
 */
APP_U32 sdk_hal_format_bit_depth(SDK_HAL_PIXEL_FORMAT_E eFormat)
{
    const AX_IMG_FORMAT_E eAx = sdk_hal_format_toAx(eFormat);

    return ((AX_FORMAT_MAX != eAx) && (eAx >= AX_FORMAT_YUV400_10BIT)) ? 10u : 8u;
}

/**
 * @brief  Map a neutral compression mode to the SDK enum.
 */
APP_S32 sdk_hal_base_query(SDK_HAL_QUERY_E eItem, APP_U32 u32NeutralValue, APP_U32 *pu32RealValue)
{
    SAMPLE_CHECK((!pu32RealValue), APP_ERR_POINTER_INVALID);

    switch (eItem) {
    case SDK_HAL_QUERY_COMPRESS_MODE:
        *pu32RealValue = (APP_U32)sdk_hal_compress_resolve((SDK_HAL_COMPRESS_MODE_E)(APP_S32)u32NeutralValue);
        break;
    case SDK_HAL_QUERY_FBC_POLICY:
        if (0xFFFFFFFFu == u32NeutralValue) {   /* AUTO expressed as -1 */
            *pu32RealValue = (SDK_HAL_COMPRESS_MODE_LOSSY == SDK_HAL_VIN_COMPRESS_MODE) ? 1u : 0u;
        } else {
            *pu32RealValue = (0u != u32NeutralValue) ? 1u : 0u;
        }
        break;
    case SDK_HAL_QUERY_LINK_MEMORY_MODE:
        *pu32RealValue = (SDK_HAL_LINK_MEMORY_LOW == SDK_HAL_LINK_MEMORY_MODE)
                         ? SDK_HAL_LINK_MEMORY_LOW : SDK_HAL_LINK_MEMORY_FULL;
        break;
    case SDK_HAL_QUERY_LINK_RING_LINES:
        *pu32RealValue = SDK_HAL_LINK_RING_LINES;
        break;
    default:
        return APP_ERR_INVALID_PARAM;
    }
    return APP_SUCCESS;
}

SDK_HAL_COMPRESS_MODE_E sdk_hal_compress_resolve(SDK_HAL_COMPRESS_MODE_E eMode)
{
    if (SDK_HAL_COMPRESS_MODE_AUTO != eMode) {
        return eMode;
    }
    return (SDK_HAL_COMPRESS_MODE_LOSSY == SDK_HAL_VIN_COMPRESS_MODE)
           ? SDK_HAL_COMPRESS_MODE_LOSSY : SDK_HAL_COMPRESS_MODE_NONE;
}

APP_U32 sdk_hal_compress_level_resolve(SDK_HAL_COMPRESS_MODE_E eMode, APP_U32 u32Level)
{
    if (SDK_HAL_COMPRESS_MODE_LOSSY == eMode && 0 == u32Level) {
        return SDK_HAL_VIN_COMPRESS_LEVEL;
    }
    return u32Level;
}

AX_COMPRESS_MODE_E sdk_hal_compress_toAx(SDK_HAL_COMPRESS_MODE_E eMode)
{
    switch (eMode) {
    case SDK_HAL_COMPRESS_MODE_LOSSY:    return AX_COMPRESS_MODE_LOSSY;
    case SDK_HAL_COMPRESS_MODE_LOSSLESS: return AX_COMPRESS_MODE_LOSSLESS;
    default:                             return AX_COMPRESS_MODE_NONE;
    }
}

/**
 * @brief  Map an SDK compression mode to the neutral enum.
 */
SDK_HAL_COMPRESS_MODE_E sdk_hal_compress_fromAx(AX_COMPRESS_MODE_E eMode)
{
    switch (eMode) {
    case AX_COMPRESS_MODE_LOSSY:    return SDK_HAL_COMPRESS_MODE_LOSSY;
    case AX_COMPRESS_MODE_LOSSLESS: return SDK_HAL_COMPRESS_MODE_LOSSLESS;
    default:                        return SDK_HAL_COMPRESS_MODE_NONE;
    }
}

/**
 * @brief  Fill an SDK frame from the neutral frame description.
 */
APP_VOID sdk_hal_frame_toAx(const SDK_HAL_VIDEO_FRAME_S *pstHal, AX_VIDEO_FRAME_T *pstAx)
{
    APP_U32 i;

    if (!pstHal || !pstAx) {
        return;
    }

    memset(pstAx, 0, sizeof(*pstAx));
    pstAx->u32Width            = pstHal->u32Width;
    pstAx->u32Height           = pstHal->u32Height;
    pstAx->enImgFormat         = sdk_hal_format_toAx(pstHal->eImgFormat);
    pstAx->stCompressInfo.enCompressMode = sdk_hal_compress_toAx(pstHal->stCompressInfo.enCompressMode);
    pstAx->stCompressInfo.u32CompressLevel = pstHal->stCompressInfo.u32CompressLevel;
    for (i = 0; i < SDK_HAL_MAX_COLOR_COMPONENT; i++) {
        pstAx->u32PicStride[i]  = pstHal->u32PicStride[i];
        pstAx->u64PhyAddr[i]    = pstHal->u64PhyAddr[i];
        pstAx->u64VirAddr[i]    = pstHal->u64VirAddr[i];
        pstAx->u32HeaderSize[i] = pstHal->u32HeaderSize[i];
        pstAx->u32BlkId[i]      = pstHal->u32BlkId[i];
    }
    pstAx->s16CropX      = pstHal->s16CropX;
    pstAx->s16CropY      = pstHal->s16CropY;
    pstAx->s16CropWidth  = pstHal->s16CropWidth;
    pstAx->s16CropHeight = pstHal->s16CropHeight;
    pstAx->u32TimeRef    = pstHal->u32TimeRef;
    pstAx->u64PTS        = pstHal->u64PTS;
    pstAx->u64SeqNum     = pstHal->u64SeqNum;
    pstAx->u64UserData   = pstHal->u64UserData;
    pstAx->u64PrivateData = pstHal->u64PrivateData;
    pstAx->u32FrameFlag  = pstHal->u32FrameFlag;
    pstAx->u32FrameSize  = pstHal->u32FrameSize;
}

/**
 * @brief  Fill the neutral frame description from an SDK frame.
 */
APP_VOID sdk_hal_frame_fromAx(const AX_VIDEO_FRAME_T *pstAx, SDK_HAL_VIDEO_FRAME_S *pstHal)
{
    APP_U32 i;

    if (!pstAx || !pstHal) {
        return;
    }

    memset(pstHal, 0, sizeof(*pstHal));
    pstHal->u32Width     = pstAx->u32Width;
    pstHal->u32Height    = pstAx->u32Height;
    pstHal->eImgFormat   = sdk_hal_format_fromAx(pstAx->enImgFormat);
    pstHal->stCompressInfo.enCompressMode = sdk_hal_compress_fromAx(pstAx->stCompressInfo.enCompressMode);
    pstHal->stCompressInfo.u32CompressLevel = pstAx->stCompressInfo.u32CompressLevel;
    for (i = 0; i < SDK_HAL_MAX_COLOR_COMPONENT; i++) {
        pstHal->u32PicStride[i]  = pstAx->u32PicStride[i];
        pstHal->u64PhyAddr[i]    = pstAx->u64PhyAddr[i];
        pstHal->u64VirAddr[i]    = pstAx->u64VirAddr[i];
        pstHal->u32HeaderSize[i] = pstAx->u32HeaderSize[i];
        pstHal->u32BlkId[i]      = pstAx->u32BlkId[i];
    }
    pstHal->s16CropX      = pstAx->s16CropX;
    pstHal->s16CropY      = pstAx->s16CropY;
    pstHal->s16CropWidth  = pstAx->s16CropWidth;
    pstHal->s16CropHeight = pstAx->s16CropHeight;
    pstHal->u32TimeRef    = pstAx->u32TimeRef;
    pstHal->u64PTS        = pstAx->u64PTS;
    pstHal->u64SeqNum     = pstAx->u64SeqNum;
    pstHal->u64UserData   = pstAx->u64UserData;
    pstHal->u64PrivateData = pstAx->u64PrivateData;
    pstHal->u32FrameFlag  = pstAx->u32FrameFlag;
    pstHal->u32FrameSize  = pstAx->u32FrameSize;
}
