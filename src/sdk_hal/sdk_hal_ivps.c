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
 * @file    sdk_hal_ivps.c
 * @brief   L3 SDK adaptation layer - IVPS implementation.
 *
 * Design flow:
 * - sdk_hal_ivps_setup: create each group from the dynamic config table, configure the pipeline, and start it
 * - sdk_hal_ivps_teardown: stop and destroy groups in reverse order
 * - sdk_hal_ivps_setparams / set_chnattr: refresh channel parameters from the cache or an explicit filter
 *
 * Key design points:
 * - Slot 0 of the config table is reserved for the Group root filter (GDC/LDC); channel n uses row n+1;
 * - The handle keeps a deep copy of the config table; teardown and live updates both rely on it to avoid dangling pointers after external free;
 * - No interface creates a thread; the media control thread calls them all serially by convention.
 */
#include <stdlib.h>
#include <string.h>
#include "sdk_hal_ivps.h"
#include "platform.h"
#include "ax_ivps_api.h"
#include "sdk_hal_internal.h"

/* The neutral capacity must cover the per-platform IVPS limits from the caps header. */
APP_STATIC_ASSERT(SDK_HAL_IVPS_MAX_GRP_NUM >= PLAT_IVPS_MAX_GRP_NUM,
                  "IVPS group capacity below the platform limit");
APP_STATIC_ASSERT(SDK_HAL_IVPS_MAX_OUTCHN_NUM >= PLAT_IVPS_MAX_CHN_PER_GRP,
                  "IVPS channel capacity below the platform limit");

static APP_BOOL sdk_hal_ivps_fbc_resolve(SDK_HAL_FBC_POLICY_E ePolicy)
{
    if (SDK_HAL_FBC_POLICY_AUTO != ePolicy) {
        return (SDK_HAL_FBC_POLICY_ON == ePolicy) ? APP_TRUE : APP_FALSE;
    }
    return (SDK_HAL_COMPRESS_MODE_LOSSY == SDK_HAL_VIN_COMPRESS_MODE) ? APP_TRUE : APP_FALSE;
}


/**
 * @brief Destroy an IVPS group.
 *
 * @param[in] s32GrpId IVPS group id.
 *
 * @return APP_SUCCESS on success, otherwise the SDK error code.
 *
 * @note  The two SDKs spell the same call differently: AX650's header says
 *        AX_IVPS_DestoryGrp (sic), AX615/AX637 say AX_IVPS_DestroyGrp. The alias lives
 *        here instead of in the caps header so caps carries no SDK call.
 */
static APP_S32 sdk_hal_ivps_destroyGrp(APP_S32 s32GrpId)
{
#if defined(PLATFORM_AX650)
    return AX_IVPS_DestoryGrp(s32GrpId);
#else
    return AX_IVPS_DestroyGrp(s32GrpId);
#endif
}

/**
 * @brief  Validate that a single Group config meets the group creation requirements.
 *
 * @param[in] pGrpCfg Single Group config.
 *
 * @return APP_SUCCESS             Success (or the group is disabled and needs no validation)
 * @return APP_ERR_POINTER_INVALID Input parameter pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Group ID, channel count, frame rate, or filter parameter out of range
 *
 * @note   Channel config is always read from tSdkHalIvpsFilter[chnIdx + 1][0]: row 0 belongs to the root filter,
 *         so using [chnIdx][0] here would be off by one relative to group creation.
 * @note   A cascaded channel requires the previous stage to be configured too; otherwise the FRC and size chain breaks and the SDK reports an error.
 */
static APP_S32 sdk_hal_ivps_validate_grp_cfg(const SDK_HAL_IVPS_GRP_CFG_S *pGrpCfg)
{
    APP_U32 u32ChnIdx = 0;

    SAMPLE_CHECK((!pGrpCfg), APP_ERR_POINTER_INVALID);

    /* 1. A disabled Group is not created, so treat it as valid */
    if (!pGrpCfg->bGrpEnable) {
        return APP_SUCCESS;
    }

    /* 2. Validate the Group ID and channel count so later create/destroy calls cannot go out of range */
    SAMPLE_CHECK((pGrpCfg->s32IvpsGrp < 0 || pGrpCfg->s32IvpsGrp >= SDK_HAL_IVPS_MAX_GRP_NUM),
                 APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((pGrpCfg->u32IvpsChnNum == 0 || pGrpCfg->u32IvpsChnNum > PLAT_IVPS_MAX_CHN_PER_GRP),
                 APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((pGrpCfg->u32SrcFps == 0 || pGrpCfg->u32SrcFps > 120), APP_ERR_INVALID_PARAM);

    /* 3. Validate each output channel: a zero width / height / frame rate is an upper-layer config error and must be rejected */
    for (u32ChnIdx = 0; u32ChnIdx < pGrpCfg->u32IvpsChnNum; u32ChnIdx++) {
        const SDK_HAL_IVPS_FILTER_CFG_S *pFilterCfg = &pGrpCfg->tSdkHalIvpsFilter[u32ChnIdx + 1][0];

        SAMPLE_CHECK((pGrpCfg->u8OutFifoDepth[u32ChnIdx] > 4), APP_ERR_INVALID_PARAM);
        SAMPLE_CHECK((pFilterCfg->s32IvpsChn < 0 || pFilterCfg->s32IvpsChn >= PLAT_IVPS_MAX_CHN_PER_GRP),
                     APP_ERR_INVALID_PARAM);
        SAMPLE_CHECK(((APP_U32)pFilterCfg->s32IvpsChn != u32ChnIdx), APP_ERR_INVALID_PARAM);
        SAMPLE_CHECK((pFilterCfg->u32Width == 0 || pFilterCfg->u32Height == 0 || pFilterCfg->u32DstFps == 0),
                     APP_ERR_INVALID_PARAM);
        if (pFilterCfg->bCascadePrevChn) {
            const SDK_HAL_IVPS_FILTER_CFG_S *pPrevFilterCfg = NULL;

            SAMPLE_CHECK((0 == u32ChnIdx), APP_ERR_INVALID_PARAM);
            pPrevFilterCfg = &pGrpCfg->tSdkHalIvpsFilter[u32ChnIdx][0];
            SAMPLE_CHECK((pPrevFilterCfg->u32Width == 0 || pPrevFilterCfg->u32Height == 0 || pPrevFilterCfg->u32DstFps == 0),
                         APP_ERR_INVALID_PARAM);
        }
    }

    return APP_SUCCESS;
}

/**
 * @brief  Find the specified Group in the config table cached in the handle.
 *
 * @param[in]  pHandle    IVPS handle.
 * @param[in]  s32IvpsGrp IVPS Group ID.
 * @param[out] ppGrpCfg   Matching Group config; NULL if not found.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input parameter pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Config table is invalid or the Group was not found
 *
 * @note   Only entries with bGrpEnable set are matched: a disabled group is invisible even if its ID matches,
 *         otherwise the upper layer would send commands to a Group that was never created.
 */
static APP_S32 sdk_hal_ivps_find_grp_cfg(const SDK_HAL_IVPS_HANDLE_S *pHandle,
                                        APP_S32 s32IvpsGrp,
                                        const SDK_HAL_IVPS_GRP_CFG_S **ppGrpCfg)
{
    APP_U8 u8GrpIdx = 0;

    SAMPLE_CHECK((!pHandle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!ppGrpCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pHandle->stSetupArgs.pstSdkHalIvpsGrp), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((pHandle->stSetupArgs.u8GrpNum == 0 || pHandle->stSetupArgs.u8GrpNum > SDK_HAL_IVPS_MAX_GRP_NUM),
                 APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((s32IvpsGrp < 0 || s32IvpsGrp >= SDK_HAL_IVPS_MAX_GRP_NUM), APP_ERR_INVALID_PARAM);

    *ppGrpCfg = NULL;

    /* 1. Walk the dynamic config table by index and match on the Group ID */
    for (u8GrpIdx = 0; u8GrpIdx < pHandle->stSetupArgs.u8GrpNum; u8GrpIdx++) {
        const SDK_HAL_IVPS_GRP_CFG_S *pCurGrpCfg = &pHandle->stSetupArgs.pstSdkHalIvpsGrp[u8GrpIdx];

        // APP_LOG_DBG("[find_grp_cfg] idx=%u/%u, target_grp=%d, cur_grp=%d, enable=%d",
        //              u8GrpIdx, pHandle->stSetupArgs.u8GrpNum,
        //              s32IvpsGrp, pCurGrpCfg->s32IvpsGrp, pCurGrpCfg->bGrpEnable);

        if (!pCurGrpCfg->bGrpEnable) {
            continue;
        }

        if (pCurGrpCfg->s32IvpsGrp == s32IvpsGrp) {
            *ppGrpCfg = pCurGrpCfg;
            return APP_SUCCESS;
        }
    }

    APP_LOG_ERR("[find_grp_cfg] group %d not found in %u configs",
                 s32IvpsGrp, pHandle->stSetupArgs.u8GrpNum);

    return APP_ERR_INVALID_PARAM;
}

/**
 * @brief  Find the specified channel in a single Group config.
 *
 * @param[in]  pGrpCfg     Group config.
 * @param[in]  s32IvpsChn  IVPS channel ID.
 * @param[out] ppFilterCfg Matching channel filter config; NULL if not found.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input parameter pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Channel count or channel ID out of range, or the channel was not found
 *
 * @note   Also reads config from [chnIdx + 1][0], consistent with the row convention used at group creation.
 */
static APP_S32 sdk_hal_ivps_find_chn_cfg(const SDK_HAL_IVPS_GRP_CFG_S *pGrpCfg,
                                        APP_S32 s32IvpsChn,
                                        const SDK_HAL_IVPS_FILTER_CFG_S **ppFilterCfg)
{
    APP_U32 u32ChnIdx = 0;

    SAMPLE_CHECK((!pGrpCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!ppFilterCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((pGrpCfg->u32IvpsChnNum == 0 || pGrpCfg->u32IvpsChnNum > PLAT_IVPS_MAX_CHN_PER_GRP),
                 APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((s32IvpsChn < 0 || s32IvpsChn >= PLAT_IVPS_MAX_CHN_PER_GRP), APP_ERR_INVALID_PARAM);

    *ppFilterCfg = NULL;

    /* 1. Walk the output channel configs in the Group and match on the channel ID */
    for (u32ChnIdx = 0; u32ChnIdx < pGrpCfg->u32IvpsChnNum; u32ChnIdx++) {
        const SDK_HAL_IVPS_FILTER_CFG_S *pCurFilterCfg = &pGrpCfg->tSdkHalIvpsFilter[u32ChnIdx + 1][0];

        if (pCurFilterCfg->s32IvpsChn == s32IvpsChn) {
            *ppFilterCfg = pCurFilterCfg;
            return APP_SUCCESS;
        }
    }

    return APP_ERR_INVALID_PARAM;
}

/**
 * @brief  Validate the Group LDC parameters before sending them to the SDK.
 *
 * @param[in] pGrpCfg Group config whose bGrpLdc is already known to be true.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_INVALID_PARAM   Any field is out of range
 *
 * @note   All ranges come from AX_IVPS_LDC_ATTR_T (ax_ivps_type.h), and the kernel driver validates them again;
 *         rejecting here turns a generic 0x8xxxxxx SDK failure into a clear log line.
 * @note   Input size range is 8192 max and 16 min: distortion correction on a tiny image is meaningless and triggers a driver assertion.
 */
#if !defined(PLATFORM_AX637)
static APP_S32 sdk_hal_ivps_validate_ldc_cfg(const SDK_HAL_IVPS_GRP_CFG_S *pGrpCfg)
{
    const SDK_HAL_IVPS_LDC_CFG_S *pLdc = &pGrpCfg->stGrpLdc;

    SAMPLE_CHECK((pGrpCfg->u32SrcWidth == 0 || pGrpCfg->u32SrcHeight == 0), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((pGrpCfg->u32SrcWidth > 8192 || pGrpCfg->u32SrcHeight > 8192), APP_ERR_INVALID_PARAM);
    /* GDC requires 128-byte stride alignment; that is handled when programming the filter, so only the minimum size is checked here */
    SAMPLE_CHECK((pGrpCfg->u32SrcWidth < 16 || pGrpCfg->u32SrcHeight < 16), APP_ERR_INVALID_PARAM);

    if (pLdc->bAspect) {
        SAMPLE_CHECK((pLdc->nXYRatio < 0 || pLdc->nXYRatio > 100), APP_ERR_INVALID_PARAM);
    } else {
        SAMPLE_CHECK((pLdc->nXRatio < 0 || pLdc->nXRatio > 100), APP_ERR_INVALID_PARAM);
        SAMPLE_CHECK((pLdc->nYRatio < 0 || pLdc->nYRatio > 100), APP_ERR_INVALID_PARAM);
    }
    SAMPLE_CHECK((pLdc->nCenterXOffset < -511 || pLdc->nCenterXOffset > 511), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((pLdc->nCenterYOffset < -511 || pLdc->nCenterYOffset > 511), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((pLdc->nDistortionRatio < -10000 || pLdc->nDistortionRatio > 10000), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((pLdc->s8SpreadCoef < -18 || pLdc->s8SpreadCoef > 18), APP_ERR_INVALID_PARAM);

    return APP_SUCCESS;
}

/**
 * @brief  Whether the group root GDC stage has to be engaged for this group.
 *
 * @param[in] pGrpCfg Group config (only its LDC flag is consulted, on AX650).
 *
 * @return APP_TRUE when the root stage must be programmed.
 *
 * @note   AX615 always engages it: the vendor low-memory design builds the channel SCL filters and
 *         the IVPS->VENC HSK link on top of the root stage.
 * @note   AX650 engages it only when LDC is configured; otherwise VIN frames reach the channel
 *         filters directly, saving one DDR write+read round trip.
 */
static APP_BOOL sdk_hal_ivps_root_gdc_needed(const SDK_HAL_IVPS_GRP_CFG_S *pGrpCfg)
{
#if defined(PLATFORM_AX615)
    (void)pGrpCfg;
    return APP_TRUE;
#else
    return pGrpCfg->bGrpLdc;
#endif
}
#endif

/**
 * @brief   Create, configure, and start a single IVPS Group.
 *
 * @param[in] pGrpCfg Single Group config.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input parameter pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Config validation failed
 * @return APP_ERR_INIT_FAILED     AX_IVPS group creation / pipeline configuration / start failed
 *
 * @note   All failures go through EXIT_DESTROY_GRP: Stop then Destory, so no half-configured group is left behind.
 */
static APP_S32 sdk_hal_ivps_grp_setup(const SDK_HAL_IVPS_GRP_CFG_S *pGrpCfg)
{
    APP_S32                         s32Ret          = APP_SUCCESS;
    APP_S32                         nGrpId        = -1;
    APP_U32                         u32ChnIdx     = 0;
    APP_U32                         u32OutChnNum  = 0;
    APP_U32                         u32SrcFps     = 0;
    const SDK_HAL_IVPS_FILTER_CFG_S *pSclCfg = NULL;
    AX_IVPS_GRP_ATTR_T             stGrpAttr     = {0};
    AX_IVPS_PIPELINE_ATTR_T        stPipeAttr    = {0};

    SAMPLE_CHECK((!pGrpCfg), APP_ERR_POINTER_INVALID);

    s32Ret = sdk_hal_ivps_validate_grp_cfg(pGrpCfg);
    SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), s32Ret, EXIT_FUNC);

    /* 1. Read the key fields up front to avoid repeated pointer dereferences in the loop */
    nGrpId       = pGrpCfg->s32IvpsGrp;
    u32OutChnNum = pGrpCfg->u32IvpsChnNum;
    u32SrcFps    = pGrpCfg->u32SrcFps;

    /* 2. Prepare the base attributes before creating the group.
     * nInFifoDepth is the number of input frames the Group can buffer; the SDK doc recommends 1 when memory is tight,
     * because each extra queued frame consumes one more full VIN-sized frame of DDR.
     * AX615 needs 2: the 4K VPP takes about 23ms out of the 33ms frame period, and with depth 1 VIN
     * has no slack and drops frames (PLAT_IVPS_IN_FIFO_DEPTH). */
    stGrpAttr.nInFifoDepth = PLAT_IVPS_IN_FIFO_DEPTH;
    stGrpAttr.ePipeline    = AX_IVPS_PIPELINE_DEFAULT;

    s32Ret = AX_IVPS_CreateGrp(nGrpId, &stGrpAttr);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), APP_ERR_INIT_FAILED);

    /* 3. Each output channel starts at its own tFilter[chn + 1][0]. The group-level root filter
     *    tFilter[0] is programmed in 4.5 only when the platform needs that stage. */
    stPipeAttr.nOutChnNum = (APP_U8)u32OutChnNum;

    /* 4. Fill the scale filter for each output channel */
    for (u32ChnIdx = 0; u32ChnIdx < u32OutChnNum; u32ChnIdx++) {
        /* 4a. Configure FILTER0: the channel main output (scale + FRC + output format) */
        {
            AX_IVPS_FILTER_T *pSclFilter = &stPipeAttr.tFilter[u32ChnIdx + 1][0];

            pSclCfg = &pGrpCfg->tSdkHalIvpsFilter[u32ChnIdx + 1][0];
            /* Validate once more at group creation: validate_grp_cfg already checked, but the config may have changed since,
             * and a zero size would make the SDK build an invalid pipeline */
            s32Ret = APP_ERR_INVALID_PARAM;
            SAMPLE_CHECK_GOTO((pSclCfg->u32Width == 0 || pSclCfg->u32Height == 0 || pSclCfg->u32DstFps == 0),
                              s32Ret, EXIT_DESTROY_GRP);
            SAMPLE_CHECK_GOTO((pSclCfg->s32IvpsChn != (APP_S32)u32ChnIdx), s32Ret, EXIT_DESTROY_GRP);

            pSclFilter->bEngage = APP_TRUE;
#if defined(PLATFORM_AX637)
            /* AX637 offline VIN->IVPS->VENC scaling: the channel scaler is SCL. With a VPP
             * root filter (tFilter[0][0]) acting as the offline mode marker below, the driver
             * rewrites this channel engine to VPP and performs the real downscale. Setting VGP
             * here (as the ADV demo does) only works at native size: a VGP channel filter
             * cannot downscale (every frame fails, OutCnt=0), so multi-resolution paths stall. */
            pSclFilter->eEngine = AX_IVPS_ENGINE_SCL;
#elif defined(PLATFORM_AX615)
            /* AX615: the low-memory IVPS->VENC HSK link is fed by the SCL engine inside VPP;
             * a VPP filter writes whole frames to a normal pool and the encoder ring stays empty. */
            pSclFilter->eEngine = pSclCfg->bVgpEngine ? AX_IVPS_ENGINE_VGP : AX_IVPS_ENGINE_SCL;
#else
            /* AX650 has no AX_IVPS_ENGINE_SCL: its channel filters run on VPP. */
            pSclFilter->eEngine = pSclCfg->bVgpEngine ? AX_IVPS_ENGINE_VGP : AX_IVPS_ENGINE_VPP;
#endif
            pSclFilter->bCrop = APP_FALSE;

            pSclFilter->tCropRect.nX = 0;
            pSclFilter->tCropRect.nY = 0;
            pSclFilter->tCropRect.nW = 0;
            pSclFilter->tCropRect.nH = 0;
            pSclFilter->tFRC.fSrcFrameRate = (APP_F32)u32SrcFps;
            pSclFilter->tFRC.fDstFrameRate = (APP_F32)pSclCfg->u32DstFps;
            pSclFilter->nDstPicWidth = (APP_U16)pSclCfg->u32Width;
            pSclFilter->nDstPicHeight = (APP_U16)pSclCfg->u32Height;
            /* FBC output stride: the filter's own minimum is 128, but the frame goes to the
             * encoder, so use the platform alignment for the output bit depth. The output format
             * is pinned to 8-bit NV12 (eDstPicFormat below), hence the literal 8 - a 10-bit
             * output format would pass 10 and get the wider alignment. */
            {
            const APP_BOOL bFbc = sdk_hal_ivps_fbc_resolve(pSclCfg->eFbcPolicy);

            pSclFilter->nDstPicStride = bFbc ? (APP_U32)ALIGN_UP(pSclCfg->u32Width, SDK_HAL_FBC_STRIDE_ALIGN(8))
                                             : (APP_U32)ALIGN_UP_16(pSclCfg->u32Width);
            pSclFilter->eDstPicFormat = AX_FORMAT_YUV420_SEMIPLANAR;
            pSclFilter->tCompressInfo.enCompressMode = bFbc ? AX_COMPRESS_MODE_LOSSY
                                                             : AX_COMPRESS_MODE_NONE;
            pSclFilter->tCompressInfo.u32CompressLevel = bFbc ? SDK_HAL_IVPS_FBC_LEVEL : 0;
            }

            pSclFilter->bInplace = pSclCfg->bInplace;
#if defined(PLATFORM_AX615)
            /* Only AX615 programs these two fields. Its SDK wants the interpolation algorithm and
             * the cascade link stated explicitly (the 4K low-memory chain relies on both).
             * AX637's AX_IVPS_FILTER_T carries the same fields but deliberately leaves them at the
             * SDK default (eSclType AUTO lets the driver pick the better multi-phase scaler, and no
             * AX637 topology uses the cascade chain), and AX650's AX_IVPS_FILTER_T has neither. */
            pSclFilter->eSclType = (AX_IVPS_SCL_TYPE_E)pSclCfg->eSclType;
            pSclFilter->tVppCfg.bCascadePrevChn = pSclCfg->bCascadePrevChn;
#endif
        }

        /* 4b. Configure FILTER1: overlay channel (OSD etc.), provided on demand by the L2 layer; zero width/height means disabled */
        {
            pSclCfg = &pGrpCfg->tSdkHalIvpsFilter[u32ChnIdx + 1][1];
            if (pSclCfg->u32Width != 0 && pSclCfg->u32Height != 0) {
                AX_IVPS_FILTER_T *pSclFilter1 = &stPipeAttr.tFilter[u32ChnIdx + 1][1];

                pSclFilter1->bEngage = APP_TRUE;
#if defined(PLATFORM_AX637)
                pSclFilter1->eEngine = AX_IVPS_ENGINE_VGP;
#elif defined(PLATFORM_AX615)
                pSclFilter1->eEngine = pSclCfg->bVgpEngine ? AX_IVPS_ENGINE_VGP : AX_IVPS_ENGINE_SCL;
#else
                pSclFilter1->eEngine = pSclCfg->bVgpEngine ? AX_IVPS_ENGINE_VGP : AX_IVPS_ENGINE_VPP;
#endif
                pSclFilter1->bCrop = APP_FALSE;

                pSclFilter1->tCropRect.nX = 0;
                pSclFilter1->tCropRect.nY = 0;
                pSclFilter1->tCropRect.nW = 0;
                pSclFilter1->tCropRect.nH = 0;
                pSclFilter1->tFRC.fSrcFrameRate = (APP_F32)u32SrcFps;
                pSclFilter1->tFRC.fDstFrameRate = (APP_F32)pSclCfg->u32DstFps;
                pSclFilter1->nDstPicWidth = (APP_U16)pSclCfg->u32Width;
                pSclFilter1->nDstPicHeight = (APP_U16)pSclCfg->u32Height;
                {
                const APP_BOOL bFbc = sdk_hal_ivps_fbc_resolve(pSclCfg->eFbcPolicy);

                pSclFilter1->nDstPicStride = bFbc ? (APP_U32)ALIGN_UP(pSclCfg->u32Width, SDK_HAL_FBC_STRIDE_ALIGN(8))
                                                  : (APP_U32)ALIGN_UP_16(pSclCfg->u32Width);
                pSclFilter1->eDstPicFormat = AX_FORMAT_YUV420_SEMIPLANAR;
                pSclFilter1->tCompressInfo.enCompressMode = bFbc ? AX_COMPRESS_MODE_LOSSY
                                                                 : AX_COMPRESS_MODE_NONE;
                pSclFilter1->tCompressInfo.u32CompressLevel = bFbc ? SDK_HAL_IVPS_FBC_LEVEL : 0;
                }

                pSclFilter1->bInplace = pSclCfg->bInplace;
#if defined(PLATFORM_AX615)
                /* Same as FILTER0: AX615 states both fields, AX637 keeps the SDK defaults and
                 * AX650 has no such fields. */
                pSclFilter1->eSclType = (AX_IVPS_SCL_TYPE_E)pSclCfg->eSclType;
                pSclFilter1->tVppCfg.bCascadePrevChn = pSclCfg->bCascadePrevChn;
#endif

            }
        }

        stPipeAttr.nOutFifoDepth[u32ChnIdx] = pGrpCfg->u8OutFifoDepth[u32ChnIdx];
    }

    /* 4.5 Root filter (tFilter[0]): the GDC stage shared by all channels of the group.
     *     Whether it is engaged is platform policy (sdk_hal_ivps_root_gdc_needed).
     *     Note: GDC does not scale here; its output keeps the Group input resolution,
     *     and scaling is still done by each channel filter (SCL/VPP/VGP). */
#if defined(PLATFORM_AX637)
    /* AX637 offline VPP pipeline: the vendor non-ADV sample (msp/sample/vin_ivps, built with
     * AX637_COMMON_FUNC) marks an offline VPP chain by enabling tFilter[0][0] with eEngine=VPP.
     * The driver recognises this marker, clears the root filter's bEngage (the root itself does
     * no work) and rewrites every channel scaler to VPP, which then does the real downscale.
     * A VGP channel filter only passes native size through (no scaling), so without this marker
     * multi-resolution [pathN] channels produce 0 frames. */
    {
        AX_IVPS_FILTER_T *pRootFilter = &stPipeAttr.tFilter[0][0];

        pRootFilter->bEngage       = APP_TRUE;
        pRootFilter->eEngine       = AX_IVPS_ENGINE_VPP;
        pRootFilter->bCrop         = APP_FALSE;
        pRootFilter->tFRC.fSrcFrameRate = (APP_F32)u32SrcFps;
        pRootFilter->tFRC.fDstFrameRate = (APP_F32)u32SrcFps;
        pRootFilter->nDstPicWidth  = (APP_U16)pGrpCfg->u32SrcWidth;
        pRootFilter->nDstPicHeight = (APP_U16)pGrpCfg->u32SrcHeight;
        pRootFilter->nDstPicStride = (APP_U32)ALIGN_UP_16(pGrpCfg->u32SrcWidth);
        pRootFilter->eDstPicFormat = AX_FORMAT_YUV420_SEMIPLANAR;
        pRootFilter->tCompressInfo.enCompressMode  = AX_COMPRESS_MODE_NONE;
        pRootFilter->tCompressInfo.u32CompressLevel = 0;
        pRootFilter->bInplace      = APP_FALSE;
    }
#else
    if (sdk_hal_ivps_root_gdc_needed(pGrpCfg)) {
        AX_IVPS_FILTER_T *pRootFilter = &stPipeAttr.tFilter[0][0];

        pRootFilter->bEngage       = APP_TRUE;
        pRootFilter->eEngine       = AX_IVPS_ENGINE_GDC;
        pRootFilter->bCrop         = APP_FALSE;
        pRootFilter->nDstPicWidth  = (APP_U16)pGrpCfg->u32SrcWidth;
        pRootFilter->nDstPicHeight = (APP_U16)pGrpCfg->u32SrcHeight;
        /* GDC requires stride aligned to 128 pixels (other engines need only 16) */
        pRootFilter->nDstPicStride = (APP_U32)ALIGN_UP_128(pGrpCfg->u32SrcWidth);
        pRootFilter->eDstPicFormat = AX_FORMAT_YUV420_SEMIPLANAR;
        pRootFilter->tCompressInfo.enCompressMode  = AX_COMPRESS_MODE_NONE;
        pRootFilter->tCompressInfo.u32CompressLevel = 0;
        pRootFilter->bInplace      = APP_FALSE;

        if (pGrpCfg->bGrpLdc) {
            const SDK_HAL_IVPS_LDC_CFG_S *pLdc = &pGrpCfg->stGrpLdc;

            s32Ret = sdk_hal_ivps_validate_ldc_cfg(pGrpCfg);
            SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), s32Ret, EXIT_DESTROY_GRP);

            pRootFilter->tGdcCfg.eDewarpType = AX_IVPS_DEWARP_LDC;
            pRootFilter->tGdcCfg.eRotation   = AX_IVPS_ROTATION_0;
            pRootFilter->tGdcCfg.bMirror     = APP_FALSE;
            pRootFilter->tGdcCfg.bFlip       = APP_FALSE;
            pRootFilter->tGdcCfg.tLdcAttr.bAspect          = pLdc->bAspect;
            pRootFilter->tGdcCfg.tLdcAttr.nXRatio          = pLdc->nXRatio;
            pRootFilter->tGdcCfg.tLdcAttr.nYRatio          = pLdc->nYRatio;
            pRootFilter->tGdcCfg.tLdcAttr.nXYRatio         = pLdc->nXYRatio;
            pRootFilter->tGdcCfg.tLdcAttr.nCenterXOffset   = pLdc->nCenterXOffset;
            pRootFilter->tGdcCfg.tLdcAttr.nCenterYOffset   = pLdc->nCenterYOffset;
            pRootFilter->tGdcCfg.tLdcAttr.nDistortionRatio = pLdc->nDistortionRatio;
            pRootFilter->tGdcCfg.tLdcAttr.nSpreadCoef      = pLdc->s8SpreadCoef;

            APP_LOG("LDC: grp=%d src=%ux%u stride=%u aspect=%d xyRatio=%d distortion=%d spread=%d",
                    nGrpId, pGrpCfg->u32SrcWidth, pGrpCfg->u32SrcHeight,
                    pRootFilter->nDstPicStride, pLdc->bAspect, pLdc->nXYRatio,
                    pLdc->nDistortionRatio, pLdc->s8SpreadCoef);
        }
    }
#endif

    /* 5. Send the whole pipeline config to the SDK in one call */
    s32Ret = AX_IVPS_SetPipelineAttr(nGrpId, &stPipeAttr);
    APP_LOG("IVPS grp=%d SetPipelineAttr outChn=%u src=%ux%u@%u ret=0x%x",
            nGrpId, u32OutChnNum, pGrpCfg->u32SrcWidth, pGrpCfg->u32SrcHeight, u32SrcFps, s32Ret);
    SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), APP_ERR_INIT_FAILED, EXIT_DESTROY_GRP);

    /* 6. AX650 requires all output channels to be enabled before the group starts; otherwise the channel produces no frames.
     *    The AX615 SDK enables every channel described by nOutChnNum inside AX_IVPS_StartGrp, and calling
     *    AX_IVPS_EnableChn on the not-yet-started group fails, so the call is compiled out for AX615. */
#if !defined(PLATFORM_AX615)
    for (u32ChnIdx = 0; u32ChnIdx < u32OutChnNum; u32ChnIdx++) {
        s32Ret = AX_IVPS_EnableChn(nGrpId, (IVPS_CHN)u32ChnIdx);
        SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), APP_ERR_INIT_FAILED, EXIT_DESTROY_GRP);
    }
#endif

    /* 7. Start the Group so it enters the working state */
    s32Ret = AX_IVPS_StartGrp(nGrpId);
    SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), APP_ERR_INIT_FAILED, EXIT_DESTROY_GRP);

    return APP_SUCCESS;

EXIT_DESTROY_GRP:
    (void)AX_IVPS_StopGrp(nGrpId);
    (void)sdk_hal_ivps_destroyGrp(nGrpId);
    return s32Ret;

EXIT_FUNC:
    return s32Ret;
}


/**
 * @brief   Complete IVPS initialization (create, configure, and start multiple Groups).
 *
 * @note    Walk all enabled Groups from the L2 config, call sdk_hal_ivps_grp_setup on each
 *          to create and start them, and save the config into the handle. Channel usage is decided by the L2 config;
 *          sdk_hal makes no business decisions.
 *
 * @param[in]  pArgs        Complete IVPS configuration parameters
 * @param[out] ivps_handle  IVPS management handle pointer
 *
 * @return  APP_SUCCESS(0)                       Success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  Input parameter pointer is NULL
 * @return  APP_ERR_MALLOC_FAILED(0x80000003)    Memory allocation failed
 * @return  APP_ERR_INIT_FAILED(0x80000004)      Submodule initialization failed
 *
 * Design flow:
 *   Step 1: validate input parameters
 *   Step 2: allocate the IVPS management handle memory and clear it
 *   Step 3: walk the enabled Groups and call sdk_hal_ivps_grp_setup on each
 *   Step 4: deep-copy the config parameters into the handle
 *   Step 5: output the handle
 *
 * Error handling:
 *   - malloc failure: return the error code directly
 *   - grp_setup failure: destroy the already-created Groups in reverse order, free the config table and handle, and call AX_IVPS_Deinit
 */
APP_S32 sdk_hal_ivps_setup(const SDK_HAL_IVPS_SETUP_ARGS_S *pArgs, IVPS_HANDLE *ivps_handle)
{
    APP_S32                   s32Ret            = APP_SUCCESS;
    APP_U8                    i               = 0;
    SDK_HAL_IVPS_HANDLE_S   *pHandle         = NULL;

    SAMPLE_CHECK((!pArgs), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!ivps_handle), APP_ERR_POINTER_INVALID);
    /* Zero groups is allowed: pure stereo mode has no multimedia IVPS group. */
    SAMPLE_CHECK((pArgs->u8GrpNum > SDK_HAL_IVPS_MAX_GRP_NUM), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((pArgs->u8GrpNum > 0 && !pArgs->pstSdkHalIvpsGrp), APP_ERR_POINTER_INVALID);

    *ivps_handle = NULL;

    /* 0. Global IVPS module initialization */
    s32Ret = AX_IVPS_Init();
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), APP_ERR_INIT_FAILED);

    /* 1. Allocate and clear the handle: all pointers are NULL after clearing, so the rollback path can free unconditionally */
    pHandle = (SDK_HAL_IVPS_HANDLE_S *)malloc(sizeof(SDK_HAL_IVPS_HANDLE_S));
    s32Ret = APP_ERR_MALLOC_FAILED;
    SAMPLE_CHECK_GOTO((!pHandle), s32Ret, EXIT_FUNC);
    memset(pHandle, 0, sizeof(SDK_HAL_IVPS_HANDLE_S));

    /* 2. Cache the input parameters first; teardown relies on them to release in reverse order */
    pHandle->stSetupArgs = *pArgs;

    /* 2.1 Deep-copy the Group config table so the handle holds no dangling pointer after the caller frees the config */
    if (pArgs->pstSdkHalIvpsGrp && pArgs->u8GrpNum > 0) {
        APP_U32 u32GrpSize = sizeof(SDK_HAL_IVPS_GRP_CFG_S) * pArgs->u8GrpNum;
        pHandle->stSetupArgs.pstSdkHalIvpsGrp = (SDK_HAL_IVPS_GRP_CFG_S *)malloc(u32GrpSize);
        s32Ret = APP_ERR_MALLOC_FAILED;
        SAMPLE_CHECK_GOTO((!pHandle->stSetupArgs.pstSdkHalIvpsGrp), s32Ret, EXIT_ROLLBACK_ALLOC);
        memcpy(pHandle->stSetupArgs.pstSdkHalIvpsGrp, pArgs->pstSdkHalIvpsGrp, u32GrpSize);
    }

    /* 3. Walk the dynamic config table by u8GrpNum and create each group; skip disabled ones */
    for (i = 0; i < pArgs->u8GrpNum; i++) {
        const SDK_HAL_IVPS_GRP_CFG_S *pGrpCfg = &pArgs->pstSdkHalIvpsGrp[i];

        if (!pGrpCfg->bGrpEnable) {
            continue;
        }

        s32Ret = sdk_hal_ivps_grp_setup(pGrpCfg);
        SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), s32Ret, EXIT_ROLLBACK_GRP);
    }

    /* 4. Output the handle; teardown releases in reverse order using the cached config */
    *ivps_handle = pHandle;
    return APP_SUCCESS;

EXIT_ROLLBACK_ALLOC:
    AX_IVPS_Deinit();
    free(pHandle);
    pHandle = NULL;

EXIT_ROLLBACK_GRP:
    /* 5. If any group fails, destroy the successfully created groups in reverse index order */
    while (i > 0) {
        const SDK_HAL_IVPS_GRP_CFG_S *pGrpCfg = &pArgs->pstSdkHalIvpsGrp[--i];

        if (!pGrpCfg->bGrpEnable) {
            continue;
        }

        (void)AX_IVPS_StopGrp(pGrpCfg->s32IvpsGrp);
        (void)sdk_hal_ivps_destroyGrp(pGrpCfg->s32IvpsGrp);
    }

    AX_IVPS_Deinit();
    free(pHandle);
    pHandle = NULL;

EXIT_FUNC:
    *ivps_handle = NULL;
    return s32Ret;
}



/**
 * @brief   Complete IVPS deinitialization (stop and destroy all Groups).
 *
 * @note    Stop and destroy all created IVPS Groups in reverse order, then free the management handle memory.
 *          Channels enabled through tFilter[*][*].bEngage=APP_TRUE do not need DisableChn;
 *          they are reclaimed when the Group is destroyed.
 *
 * @param[in] ivps_handle IVPS management handle
 *
 * @return  APP_SUCCESS(0)                       Success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  Input parameter pointer is NULL
 * @return  APP_ERR_INIT_FAILED(0x80000004)      SDK API call failed
 *
 * Design flow:
 *   Step 1: validate input parameters
 *   Step 2: walk all Groups in reverse order, stopping and destroying each
 *   Step 3: free the deep-copied config table and the handle memory
 *   Step 4: global IVPS module deinitialization
 *
 * Error handling:
 *   - StopGrp/DestroyGrp failure: log it and continue with the other Groups
 *   - Finally return the first error code encountered
 */
APP_S32 sdk_hal_ivps_teardown(const IVPS_HANDLE ivps_handle)
{
    APP_S32                     s32Ret      = APP_SUCCESS;
    APP_S32                     nFirstRet = APP_SUCCESS;
    APP_U8                      i         = 0;
    SDK_HAL_IVPS_HANDLE_S     *pHandle   = NULL;
    const SDK_HAL_IVPS_SETUP_ARGS_S *pArgs = NULL;

    SAMPLE_CHECK((!ivps_handle), APP_ERR_POINTER_INVALID);

    /* 1. Cast back to the handle and fetch the dynamic config table cached during setup */
    pHandle = (SDK_HAL_IVPS_HANDLE_S *)ivps_handle;
    pArgs   = &pHandle->stSetupArgs;
    /* Zero groups is allowed: pure stereo mode has no multimedia IVPS group. */
    SAMPLE_CHECK((pArgs->u8GrpNum > SDK_HAL_IVPS_MAX_GRP_NUM), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((pArgs->u8GrpNum > 0 && !pArgs->pstSdkHalIvpsGrp), APP_ERR_POINTER_INVALID);

    /* 2. Stop and destroy all enabled groups in reverse order, strictly symmetric with creation order */
    for (i = pArgs->u8GrpNum; i > 0; i--) {
        const SDK_HAL_IVPS_GRP_CFG_S *pGrpCfg = &pArgs->pstSdkHalIvpsGrp[i - 1];

        if (!pGrpCfg->bGrpEnable) {
            continue;
        }

        s32Ret = AX_IVPS_StopGrp(pGrpCfg->s32IvpsGrp);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("AX_IVPS_StopGrp failed, grp=%d, ret=0x%x", pGrpCfg->s32IvpsGrp, s32Ret);
            if (APP_SUCCESS == nFirstRet) {
                nFirstRet = APP_ERR_INIT_FAILED;
            }
        }

        s32Ret = sdk_hal_ivps_destroyGrp(pGrpCfg->s32IvpsGrp);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_ivps_destroyGrp failed, grp=%d, ret=0x%x", pGrpCfg->s32IvpsGrp, s32Ret);
            if (APP_SUCCESS == nFirstRet) {
                nFirstRet = APP_ERR_INIT_FAILED;
            }
        }
    }

    /* 3. Free the deep-copied Group config table; otherwise it leaks along with the handle */
    if (pHandle->stSetupArgs.pstSdkHalIvpsGrp) {
        free(pHandle->stSetupArgs.pstSdkHalIvpsGrp);
        pHandle->stSetupArgs.pstSdkHalIvpsGrp = NULL;
    }

    free(pHandle);
    pHandle = NULL;

    /* 4. Global IVPS module deinitialization */
    {
        APP_S32 s32DeinitRet = AX_IVPS_Deinit();
        if (APP_SUCCESS != s32DeinitRet) {
            APP_LOG_ERR("AX_IVPS_Deinit failed, ret=0x%x", s32DeinitRet);
            if (APP_SUCCESS == nFirstRet) {
                nFirstRet = APP_ERR_INIT_FAILED;
            }
        }
    }

    return nFirstRet;
}

/**
 * @brief   Set the filter attributes of the specified IVPS channel at runtime.
 *
 * @param[in] s32IvpsGrp   IVPS Group ID.
 * @param[in] s32IvpsChn   IVPS channel ID.
 * @param[in] pFilterCfg   Channel filter config array with two stages, filter0 + filter1.
 *
 * @return  APP_SUCCESS             Success
 * @return  APP_ERR_POINTER_INVALID Config pointer is NULL
 * @return  APP_ERR_INVALID_PARAM   Group / channel ID out of range
 * @return  APP_ERR_INIT_FAILED     Failed to read or apply Pipeline attributes
 *
 * @note    Read-modify-write: fetch the whole pipeline attribute, modify only the engaged filters of the target channel,
 *          then write it back as a whole; filters not engaged keep their state and are not accidentally enabled by this API.
 */
APP_S32 sdk_hal_ivps_set_chnattr(APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn,
                                const SDK_HAL_IVPS_FILTER_CFG_S pFilterCfg[SDK_HAL_IVPS_MAX_FILTER_NUM])
{
    /*============================================================================
     * Step 1: validate input parameters (no resources are allocated here; return directly on failure)
     *============================================================================*/

    /* 1.1 Group / channel ID range validation */
    SAMPLE_CHECK((s32IvpsGrp < 0 || s32IvpsGrp >= SDK_HAL_IVPS_MAX_GRP_NUM), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((s32IvpsChn < 0 || s32IvpsChn >= PLAT_IVPS_MAX_CHN_PER_GRP), APP_ERR_INVALID_PARAM);

    /* 1.2 Config pointer validation */
    SAMPLE_CHECK((!pFilterCfg), APP_ERR_POINTER_INVALID);

    /*============================================================================
     * Local variable definitions (uniformly initialized, aligned on =)
     *============================================================================*/
    AX_IVPS_PIPELINE_ATTR_T stPipeAttr = {0};            /* Pipeline attribute structure */
    APP_S32                  s32Ret       = APP_SUCCESS;     /* SDK API return value */

    /*============================================================================
     * Step 2: read the current Pipeline attributes
     *============================================================================*/
    s32Ret = AX_IVPS_GetPipelineAttr((IVPS_GRP)s32IvpsGrp, &stPipeAttr);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_IVPS_GetPipelineAttr failed, grp=%d ret=0x%x", s32IvpsGrp, s32Ret);
        return APP_ERR_INIT_FAILED;
    }

    /*============================================================================
     * Step 3: modify the Filter attributes of the corresponding output channel
     *
     * Pipeline Filter index rules:
     *   tFilter[0][*] : GDC start filter (Group-wide)
     *   tFilter[1][*] : scale filter of channel 0 (SCL/VGP)
     *   tFilter[2][*] : scale filter of channel 1
     *   and so on
     *============================================================================*/
    {
        APP_U32 u32FilterIdx = 0;

        for (u32FilterIdx = 0; u32FilterIdx < SDK_HAL_IVPS_MAX_FILTER_NUM; u32FilterIdx++) {
            AX_IVPS_FILTER_T *pSclFilter = &stPipeAttr.tFilter[s32IvpsChn + 1][u32FilterIdx];
            const SDK_HAL_IVPS_FILTER_CFG_S *pCurFilterCfg = &pFilterCfg[u32FilterIdx];

            if (!pSclFilter->bEngage) {
                continue;
            }

            if (0 == pCurFilterCfg->u32Width || 0 == pCurFilterCfg->u32Height || 0 == pCurFilterCfg->u32DstFps) {
                continue;
            }

            pSclFilter->tFRC.fDstFrameRate = (APP_F32)pCurFilterCfg->u32DstFps;
            pSclFilter->nDstPicWidth  = (APP_U16)pCurFilterCfg->u32Width;
            pSclFilter->nDstPicHeight = (APP_U16)pCurFilterCfg->u32Height;
            /* Same 8-bit NV12 output as the group-creation path, so the same alignment. */
            {
            const APP_BOOL bFbc = sdk_hal_ivps_fbc_resolve(pCurFilterCfg->eFbcPolicy);

            pSclFilter->nDstPicStride = bFbc ? (APP_U32)ALIGN_UP(pCurFilterCfg->u32Width, SDK_HAL_FBC_STRIDE_ALIGN(8))
                                             : (APP_U32)ALIGN_UP_16(pCurFilterCfg->u32Width);
            pSclFilter->tCompressInfo.enCompressMode = bFbc ? AX_COMPRESS_MODE_LOSSY
                                                            : AX_COMPRESS_MODE_NONE;
            pSclFilter->tCompressInfo.u32CompressLevel = bFbc ? SDK_HAL_IVPS_FBC_LEVEL : 0;
            }
            pSclFilter->bInplace = pCurFilterCfg->bInplace;
#if defined(PLATFORM_AX615)
            /* Same rule as the group-creation path: only AX615 states these two fields. */
            pSclFilter->eSclType = (AX_IVPS_SCL_TYPE_E)pCurFilterCfg->eSclType;
            pSclFilter->tVppCfg.bCascadePrevChn = pCurFilterCfg->bCascadePrevChn;
#endif
        }
    }
    /*============================================================================
     * Step 4: write the modified Pipeline attributes back to the SDK
     *============================================================================*/
    s32Ret = AX_IVPS_SetPipelineAttr((IVPS_GRP)s32IvpsGrp, &stPipeAttr);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_IVPS_SetPipelineAttr failed, grp=%d ret=0x%x", s32IvpsGrp, s32Ret);
        return APP_ERR_INIT_FAILED;
    }

    return APP_SUCCESS;
}

/**
 * @brief   Update the frame rate of every engaged Filter in an IVPS Group at runtime.
 *
 * @return  APP_SUCCESS on success, APP_ERR_* on failure.
 */
APP_S32 sdk_hal_ivps_update_fps(const IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp,
                               APP_F32 fSrcFps, const APP_F32 afDstFps[SDK_HAL_IVPS_MAX_OUTCHN_NUM])
{
    SDK_HAL_IVPS_HANDLE_S  *pHandle      = (SDK_HAL_IVPS_HANDLE_S *)ivps_handle;
    SDK_HAL_IVPS_GRP_CFG_S *pGrpCfg      = NULL;
    AX_IVPS_PIPELINE_ATTR_T stPipeAttr   = {0};
    APP_S32                  s32Ret       = APP_SUCCESS;
    APP_U32                  u32Idx       = 0;
    APP_U32                  u32ChnIdx    = 0;
    APP_U32                  u32FilterIdx = 0;

    SAMPLE_CHECK((!pHandle || !afDstFps), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((s32IvpsGrp < 0 || s32IvpsGrp >= SDK_HAL_IVPS_MAX_GRP_NUM), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((fSrcFps <= 0.0f), APP_ERR_INVALID_PARAM);

    /* The group table is indexed by config order, not by Group ID; locate the matching entry. */
    for (u32Idx = 0; u32Idx < pHandle->stSetupArgs.u8GrpNum; u32Idx++) {
        if (pHandle->stSetupArgs.pstSdkHalIvpsGrp[u32Idx].s32IvpsGrp == s32IvpsGrp) {
            pGrpCfg = &pHandle->stSetupArgs.pstSdkHalIvpsGrp[u32Idx];
            break;
        }
    }
    SAMPLE_CHECK((!pGrpCfg), APP_ERR_INVALID_PARAM);

    /* Skip the Group restart when the requested rates already match the cached configuration. */
    {
        APP_BOOL bChanged = (pGrpCfg->u32SrcFps != (APP_U32)fSrcFps) ? APP_TRUE : APP_FALSE;

        for (u32ChnIdx = 0; u32ChnIdx < pGrpCfg->u32IvpsChnNum; u32ChnIdx++) {
            if (afDstFps[u32ChnIdx] > 0.0f &&
                pGrpCfg->tSdkHalIvpsFilter[u32ChnIdx + 1][0].u32DstFps != (APP_U32)afDstFps[u32ChnIdx]) {
                bChanged = APP_TRUE;
                break;
            }
        }
        if (!bChanged) {
            return APP_SUCCESS;
        }
    }

    /* Pipeline attributes are updated with the Group stopped, matching sdk_hal_ivps_set_chnattr(). */
    s32Ret = sdk_hal_ivps_stop(ivps_handle, s32IvpsGrp);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("IVPS grp%d stop failed, ret=0x%x", s32IvpsGrp, s32Ret);
        return s32Ret;
    }

    s32Ret = AX_IVPS_GetPipelineAttr((IVPS_GRP)s32IvpsGrp, &stPipeAttr);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_IVPS_GetPipelineAttr failed, grp=%d ret=0x%x", s32IvpsGrp, s32Ret);
        (void)sdk_hal_ivps_start(ivps_handle, s32IvpsGrp);
        return APP_ERR_INIT_FAILED;
    }

    for (u32ChnIdx = 0; u32ChnIdx < pGrpCfg->u32IvpsChnNum; u32ChnIdx++) {
        for (u32FilterIdx = 0; u32FilterIdx < SDK_HAL_IVPS_MAX_FILTER_NUM; u32FilterIdx++) {
            AX_IVPS_FILTER_T *pFilter = &stPipeAttr.tFilter[u32ChnIdx + 1][u32FilterIdx];
            SDK_HAL_IVPS_FILTER_CFG_S *pCfg = &pGrpCfg->tSdkHalIvpsFilter[u32ChnIdx + 1][u32FilterIdx];

            if (!pFilter->bEngage) {
                continue;
            }

            pFilter->tFRC.fSrcFrameRate = fSrcFps;
            if (afDstFps[u32ChnIdx] > 0.0f) {
                pFilter->tFRC.fDstFrameRate = afDstFps[u32ChnIdx];
                pCfg->u32DstFps = (APP_U32)afDstFps[u32ChnIdx];
            }
        }
    }
    pGrpCfg->u32SrcFps = (APP_U32)fSrcFps;

    s32Ret = AX_IVPS_SetPipelineAttr((IVPS_GRP)s32IvpsGrp, &stPipeAttr);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_IVPS_SetPipelineAttr failed, grp=%d ret=0x%x", s32IvpsGrp, s32Ret);
        (void)sdk_hal_ivps_start(ivps_handle, s32IvpsGrp);
        return APP_ERR_INIT_FAILED;
    }

    s32Ret = sdk_hal_ivps_start(ivps_handle, s32IvpsGrp);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("IVPS grp%d start failed, ret=0x%x", s32IvpsGrp, s32Ret);
        return s32Ret;
    }

    APP_LOG("IVPS grp%d fps updated: src=%.3f", s32IvpsGrp, fSrcFps);
    return APP_SUCCESS;
}

/**
 * @brief   Swap the filter width and height in the specified IVPS group.
 *
 * @param[in] ivps_handle IVPS management handle.
 * @param[in] s32IvpsGrp  IVPS Group ID.
 *
 * @return  APP_SUCCESS             Success
 * @return  APP_ERR_POINTER_INVALID Handle is NULL
 * @return  APP_ERR_INVALID_PARAM   Group not found or root filter not engaged
 * @return  APP_ERR_INIT_FAILED     Failed to read or apply Pipeline attributes
 *
 * @note    Only the root filter (tFilter[0][0]) is handled; channel filter sizes are not adjusted here.
 * @note    The handle cache is updated only after a successful write-back, keeping SDK and cache consistent.
 */
APP_S32 sdk_hal_ivps_swap_grp_filter_size(IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp)
{
    SDK_HAL_IVPS_HANDLE_S  *pHandle = NULL;
    SDK_HAL_IVPS_GRP_CFG_S *pGrpCfg = NULL;
    AX_IVPS_PIPELINE_ATTR_T stPipeAttr = {0};
    AX_IVPS_FILTER_T       *pRootFilter = NULL;
    APP_U32                  u32Tmp = 0;
    APP_S32                  s32Ret = APP_SUCCESS;

    SAMPLE_CHECK((!ivps_handle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((s32IvpsGrp < 0 || s32IvpsGrp >= SDK_HAL_IVPS_MAX_GRP_NUM), APP_ERR_INVALID_PARAM);

    pHandle = (SDK_HAL_IVPS_HANDLE_S *)ivps_handle;
    s32Ret = sdk_hal_ivps_find_grp_cfg(pHandle, s32IvpsGrp, (const SDK_HAL_IVPS_GRP_CFG_S **)&pGrpCfg);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), s32Ret);

    s32Ret = AX_IVPS_GetPipelineAttr((IVPS_GRP)s32IvpsGrp, &stPipeAttr);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_IVPS_GetPipelineAttr failed, grp=%d ret=0x%x", s32IvpsGrp, s32Ret);
        return APP_ERR_INIT_FAILED;
    }

    pRootFilter = &stPipeAttr.tFilter[0][0];
    if (!pRootFilter->bEngage) {
        /* AX650 only engages the group root filter when LDC is configured; without it the group input
         * follows the VIN channel size and there is nothing to swap here. Returning an error would
         * abort the whole switch, which is what made switch_rot fail on AX650. */
        APP_LOG("grp=%d root filter not engaged, group size follows VIN", s32IvpsGrp);
        return APP_SUCCESS;
    }

    u32Tmp = pRootFilter->nDstPicWidth;
    pRootFilter->nDstPicWidth = pRootFilter->nDstPicHeight;
    pRootFilter->nDstPicHeight = (APP_U16)u32Tmp;
    /* The group's root stage only feeds the channel filters, so it keeps the 16-byte rule the
     * vendor sample uses; the stricter FBC alignment belongs to the channel filters that feed
     * the encoder pools. */
    pRootFilter->nDstPicStride = (APP_U32)ALIGN_UP_16(pRootFilter->nDstPicWidth);

    s32Ret = AX_IVPS_SetPipelineAttr((IVPS_GRP)s32IvpsGrp, &stPipeAttr);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_IVPS_SetPipelineAttr failed, grp=%d root=%ux%u ret=0x%x",
                    s32IvpsGrp, pRootFilter->nDstPicWidth, pRootFilter->nDstPicHeight, s32Ret);
        return APP_ERR_INIT_FAILED;
    }

    u32Tmp = pGrpCfg->tSdkHalIvpsFilter[0][0].u32Width;
    pGrpCfg->tSdkHalIvpsFilter[0][0].u32Width = pGrpCfg->tSdkHalIvpsFilter[0][0].u32Height;
    pGrpCfg->tSdkHalIvpsFilter[0][0].u32Height = u32Tmp;

    return APP_SUCCESS;
}


/**
 * @brief Start an IVPS Group.
 *
 * @note  Start an already created IVPS Group so it begins processing frames.
 *
 * @param[in] ivps_handle IVPS management handle.
 * @param[in] s32IvpsGrp  IVPS Group ID.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Handle is NULL
 * @return APP_ERR_INVALID_PARAM   Group not found
 * @return APP_ERR_INIT_FAILED     AX_IVPS_StartGrp failed
 *
 * @note  Look up the config table before starting: starting a group that is not enabled in the config yields a hard-to-diagnose SDK error.
 */
APP_S32 sdk_hal_ivps_start(const IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp)
{
    SDK_HAL_IVPS_HANDLE_S          *pHandle = NULL;
    const SDK_HAL_IVPS_GRP_CFG_S   *pGrpCfg = NULL;
    APP_S32                          s32Ret  = APP_SUCCESS;

    SAMPLE_CHECK((!ivps_handle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((s32IvpsGrp < 0 || s32IvpsGrp >= SDK_HAL_IVPS_MAX_GRP_NUM), APP_ERR_INVALID_PARAM);

    pHandle = (SDK_HAL_IVPS_HANDLE_S *)ivps_handle;
    s32Ret = sdk_hal_ivps_find_grp_cfg(pHandle, s32IvpsGrp, &pGrpCfg);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), s32Ret);

    s32Ret = AX_IVPS_StartGrp(s32IvpsGrp);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), APP_ERR_INIT_FAILED);


    return APP_SUCCESS;
}

/**
 * @brief Stop an IVPS Group.
 *
 * @note  Stop the IVPS Group processing flow but keep its resources; it can be started again.
 *
 * @param[in] ivps_handle IVPS management handle.
 * @param[in] s32IvpsGrp  IVPS Group ID.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Handle is NULL
 * @return APP_ERR_INVALID_PARAM   Group not found
 * @return APP_ERR_INIT_FAILED     AX_IVPS_StopGrp failed
 *
 * @note  The SDK guarantees idempotent calls; this API does not track a "stopped" state.
 */
APP_S32 sdk_hal_ivps_stop(const IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp)
{
    SDK_HAL_IVPS_HANDLE_S          *pHandle = NULL;
    const SDK_HAL_IVPS_GRP_CFG_S   *pGrpCfg = NULL;
    APP_S32                          s32Ret  = APP_SUCCESS;

    SAMPLE_CHECK((!ivps_handle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((s32IvpsGrp < 0 || s32IvpsGrp >= SDK_HAL_IVPS_MAX_GRP_NUM), APP_ERR_INVALID_PARAM);

    pHandle = (SDK_HAL_IVPS_HANDLE_S *)ivps_handle;
    s32Ret = sdk_hal_ivps_find_grp_cfg(pHandle, s32IvpsGrp, &pGrpCfg);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), s32Ret);

    s32Ret = AX_IVPS_StopGrp(s32IvpsGrp);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), APP_ERR_INIT_FAILED);


    return APP_SUCCESS;
}

/**
 * @brief   Enable the specified IVPS channel (start output).
 *
 * @param[in] ivps_handle IVPS management handle.
 * @param[in] s32IvpsGrp  IVPS Group ID.
 * @param[in] s32IvpsChn  IVPS channel ID.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Handle is NULL
 * @return APP_ERR_INVALID_PARAM   Group not found
 * @return APP_ERR_INIT_FAILED     AX_IVPS_EnableChn failed
 *
 * ======================================
 * Design flow:
 * ======================================
 *   Step 1: validate input parameters
 *   Step 2: look up the config table to confirm the Group exists
 *   Step 3: call AX_IVPS_EnableChn to enable the channel
 */
APP_S32 sdk_hal_ivps_chn_start(IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn)
{
    SDK_HAL_IVPS_HANDLE_S        *pHandle = NULL;
    const SDK_HAL_IVPS_GRP_CFG_S *pGrpCfg = NULL;
    APP_S32                        s32Ret  = APP_SUCCESS;

    SAMPLE_CHECK((!ivps_handle), APP_ERR_POINTER_INVALID);

    pHandle = (SDK_HAL_IVPS_HANDLE_S *)ivps_handle;
    s32Ret = sdk_hal_ivps_find_grp_cfg(pHandle, s32IvpsGrp, &pGrpCfg);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), s32Ret);

    s32Ret = AX_IVPS_EnableChn(s32IvpsGrp, s32IvpsChn);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), APP_ERR_INIT_FAILED);

    return APP_SUCCESS;
}

/**
 * @brief   Disable the specified IVPS channel (stop output).
 *
 * @param[in] ivps_handle IVPS management handle.
 * @param[in] s32IvpsGrp  IVPS Group ID.
 * @param[in] s32IvpsChn  IVPS channel ID.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Handle is NULL
 * @return APP_ERR_INVALID_PARAM   Group not found
 * @return APP_ERR_INIT_FAILED     AX_IVPS_DisableChn failed
 *
 * ======================================
 * Design flow:
 * ======================================
 *   Step 1: validate input parameters
 *   Step 2: look up the config table to confirm the Group exists
 *   Step 3: call AX_IVPS_DisableChn to disable the channel
 *
 * @note   Return fetched frames before disabling; the SDK does not reclaim unreleased blocks on behalf of user space.
 */
APP_S32 sdk_hal_ivps_chn_stop(IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn)
{
    SDK_HAL_IVPS_HANDLE_S        *pHandle = NULL;
    const SDK_HAL_IVPS_GRP_CFG_S *pGrpCfg = NULL;
    APP_S32                        s32Ret  = APP_SUCCESS;

    SAMPLE_CHECK((!ivps_handle), APP_ERR_POINTER_INVALID);

    pHandle = (SDK_HAL_IVPS_HANDLE_S *)ivps_handle;
    s32Ret = sdk_hal_ivps_find_grp_cfg(pHandle, s32IvpsGrp, &pGrpCfg);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), s32Ret);

    s32Ret = AX_IVPS_DisableChn(s32IvpsGrp, s32IvpsChn);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), APP_ERR_INIT_FAILED);

    return APP_SUCCESS;
}

/**
 * @brief   Scale one frame into a pre-allocated destination frame.
 *
 * @note    Synchronous TDP/VPP crop-resize with no IVPS group involved. The aspect-ratio mode matches the
 *          grid display path: stretching keeps pixel alignment for calibration meshes, AUTO preserves the ratio.
 *
 * @param[in]     pstSrc         Source frame
 * @param[in]     pstDst         Destination frame; pre-allocated by the caller and used as is
 * @param[in]     bStretchAspect APP_TRUE stretches to the destination size
 *
 * @return  APP_SUCCESS(0)                       Success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  Input parameter pointer is NULL
 * @return  APP_ERR_INIT_FAILED(0x80000004)      SDK call failed
 */
APP_S32 sdk_hal_ivps_cropResize(const SDK_HAL_VIDEO_FRAME_S *pstSrc, SDK_HAL_VIDEO_FRAME_S *pstDst,
                                APP_BOOL bStretchAspect)
{
    AX_VIDEO_FRAME_T stSrc;
    AX_VIDEO_FRAME_T stDst;
    APP_S32          s32Ret;

    SAMPLE_CHECK((!pstSrc || !pstDst), APP_ERR_POINTER_INVALID);

    sdk_hal_frame_toAx(pstSrc, &stSrc);
    sdk_hal_frame_toAx(pstDst, &stDst);

#if defined(PLATFORM_AX615) || defined(PLATFORM_AX637)
    /* AX615/AX637 do not export the TDP variant; the VPP variant takes the resize attributes wrapper. */
    AX_IVPS_CROP_RESIZE_ATTR_T stResizeAttr;

    memset(&stResizeAttr, 0, sizeof(stResizeAttr));
    stResizeAttr.tAspectRatio.eMode = bStretchAspect ? AX_IVPS_ASPECT_RATIO_STRETCH
                                                    : AX_IVPS_ASPECT_RATIO_AUTO;
    s32Ret = AX_IVPS_CropResizeVpp(&stSrc, &stDst, &stResizeAttr);
#else
    AX_IVPS_ASPECT_RATIO_T stAspect;

    memset(&stAspect, 0, sizeof(stAspect));
    stAspect.eMode = bStretchAspect ? AX_IVPS_ASPECT_RATIO_STRETCH
                                    : AX_IVPS_ASPECT_RATIO_AUTO;
    s32Ret = AX_IVPS_CropResizeTdp(&stSrc, &stDst, &stAspect);
#endif
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("ivps cropResize %ux%u -> %ux%u failed, ret=0x%x",
                    stSrc.u32Width, stSrc.u32Height, stDst.u32Width, stDst.u32Height, s32Ret);
        return APP_ERR_INIT_FAILED;
    }

    return APP_SUCCESS;
}

/**
 * @brief   Fetch one frame from an IVPS channel.
 *
 * @note    Fetch one frame from the specified IVPS group / channel. When the queue is empty, return the SDK error code as is,
 *          and the caller decides whether to keep waiting or do something else first.
 *
 * @param[in]  ivps_handle IVPS management handle
 * @param[in]  s32IvpsGrp  IVPS Group ID
 * @param[in]  s32IvpsChn  IVPS channel ID
 * @param[out] pFrame      Output frame information
 * @param[in]  nMilliSec   Timeout in milliseconds; -1 means block indefinitely
 *
 * @return  APP_SUCCESS(0)                       Success, frame fetched
 * @return  APP_ERR_BUF_EMPTY(0x80000007)        Channel buffer/frame queue is empty
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  Input parameter pointer is NULL
 * @return  APP_ERR_INVALID_PARAM(0x80000001)    Invalid input parameter value
 * @return  APP_ERR_INIT_FAILED(0x80000004)      SDK API call failed
 *
 * Design flow:
 *   Step 1: validate input parameters
 *   Step 2: call AX_IVPS_GetChnFrame to fetch a frame
 *   Step 3: distinguish normal return from the queue-empty state
 *
 * Notes:
 *   - On APP_ERR_BUF_EMPTY the frame data is invalid,
 *     and the caller must not use pFrame
 *   - Look up the config table before fetching so the group / channel really exists and the SDK does not report a context-less error
 */
APP_S32 sdk_hal_ivps_getFrame(const IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn,
                              SDK_HAL_VIDEO_FRAME_S *pFrame, APP_S32 nMilliSec)
{
    /*============================================================================
     * Step 1: validate input parameters (no resources are allocated here; return directly on failure)
     *============================================================================*/

    /* 1.1 Handle pointer validation */
    SAMPLE_CHECK((!ivps_handle), APP_ERR_POINTER_INVALID);

    /* 1.2 Frame structure pointer validation */
    SAMPLE_CHECK((!pFrame), APP_ERR_POINTER_INVALID);

    /* 1.3 Group / channel ID range validation */
    SAMPLE_CHECK((s32IvpsGrp < 0 || s32IvpsGrp >= SDK_HAL_IVPS_MAX_GRP_NUM), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((s32IvpsChn < 0 || s32IvpsChn >= PLAT_IVPS_MAX_CHN_PER_GRP), APP_ERR_INVALID_PARAM);

    /*============================================================================
     * Local variable definitions (uniformly initialized, aligned on =)
     *============================================================================*/
    APP_S32 s32Ret = APP_SUCCESS;                        /* SDK API return value */
    AX_VIDEO_FRAME_T             stAxFrame = {0};       /* SDK frame; converted to the neutral type on success */
    SDK_HAL_IVPS_HANDLE_S        *pHandle = NULL;
    const SDK_HAL_IVPS_GRP_CFG_S *pGrpCfg = NULL;
    const SDK_HAL_IVPS_FILTER_CFG_S *pFilterCfg = NULL;

    /*============================================================================
     * Step 2: call AX_IVPS_GetChnFrame to fetch a frame
     *============================================================================*/
    pHandle = (SDK_HAL_IVPS_HANDLE_S *)ivps_handle;
    s32Ret = sdk_hal_ivps_find_grp_cfg(pHandle, s32IvpsGrp, &pGrpCfg);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), s32Ret);
    s32Ret = sdk_hal_ivps_find_chn_cfg(pGrpCfg, s32IvpsChn, &pFilterCfg);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), s32Ret);

    s32Ret = AX_IVPS_GetChnFrame(s32IvpsGrp, s32IvpsChn, &stAxFrame, nMilliSec);

    /*============================================================================
     * Step 3: distinguish normal return from the queue-empty state
     *============================================================================*/

    /* 3.1 Queue empty: report the neutral "no data yet" status. This is not a failure; the caller decides the retry policy */
    if ((AX_ERR_IVPS_BUF_EMPTY == s32Ret) ||
        (AX_ERR_IVPS_QUEUE_EMPTY == s32Ret)) {
        return APP_ERR_BUF_EMPTY;
    }

    /* 3.2 Other errors: convert to APP error codes */
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), APP_ERR_INIT_FAILED);

    sdk_hal_frame_fromAx(&stAxFrame, pFrame);

    return APP_SUCCESS;
}

/**
 * @brief   Return an IVPS channel frame.
 *
 * @note    Return a frame fetched by sdk_hal_ivps_getFrame to the IVPS channel for reuse.
 *          Must be paired with getFrame and called only with a valid frame.
 *
 * @param[in] ivps_handle IVPS management handle
 * @param[in] s32IvpsGrp  IVPS Group ID
 * @param[in] s32IvpsChn  IVPS channel ID
 * @param[in] pFrame      Frame information to return
 *
 * @return  APP_SUCCESS(0)                       Success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  Input parameter pointer is NULL
 * @return  APP_ERR_INVALID_PARAM(0x80000001)    Invalid input parameter value
 * @return  APP_ERR_INIT_FAILED(0x80000004)      SDK API call failed
 *
 * Design flow:
 *   Step 1: validate input parameters
 *   Step 2: call AX_IVPS_ReleaseChnFrame to return the frame
 *
 * Notes:
 *   - pFrame must be a valid, unmodified frame structure
 *   - Do not use the frame data after returning it; the physical block may be reused by hardware immediately
 */
APP_S32 sdk_hal_ivps_releaseFrame(const IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn,
                                  SDK_HAL_VIDEO_FRAME_S *pFrame)
{
    /*============================================================================
     * Step 1: validate input parameters (no resources are allocated here; return directly on failure)
     *============================================================================*/

    /* 1.1 Handle pointer validation */
    SAMPLE_CHECK((!ivps_handle), APP_ERR_POINTER_INVALID);

    /* 1.2 Frame structure pointer validation */
    SAMPLE_CHECK((!pFrame), APP_ERR_POINTER_INVALID);

    /* 1.3 Group / channel ID range validation */
    SAMPLE_CHECK((s32IvpsGrp < 0 || s32IvpsGrp >= SDK_HAL_IVPS_MAX_GRP_NUM), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((s32IvpsChn < 0 || s32IvpsChn >= PLAT_IVPS_MAX_CHN_PER_GRP), APP_ERR_INVALID_PARAM);

    /*============================================================================
     * Local variable definitions (uniformly initialized, aligned on =)
     *============================================================================*/
    APP_S32 s32Ret = APP_SUCCESS;                        /* SDK API return value */
    AX_VIDEO_FRAME_T             stAxFrame = {0};       /* SDK frame rebuilt from the neutral description */
    SDK_HAL_IVPS_HANDLE_S        *pHandle = NULL;
    const SDK_HAL_IVPS_GRP_CFG_S *pGrpCfg = NULL;
    const SDK_HAL_IVPS_FILTER_CFG_S *pFilterCfg = NULL;

    /*============================================================================
     * Step 2: call AX_IVPS_ReleaseChnFrame to return the frame
     *============================================================================*/
    pHandle = (SDK_HAL_IVPS_HANDLE_S *)ivps_handle;
    s32Ret = sdk_hal_ivps_find_grp_cfg(pHandle, s32IvpsGrp, &pGrpCfg);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), s32Ret);
    s32Ret = sdk_hal_ivps_find_chn_cfg(pGrpCfg, s32IvpsChn, &pFilterCfg);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), s32Ret);

    sdk_hal_frame_toAx(pFrame, &stAxFrame);
    s32Ret = AX_IVPS_ReleaseChnFrame(s32IvpsGrp, s32IvpsChn, &stAxFrame);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), APP_ERR_INIT_FAILED);

    return APP_SUCCESS;
}
