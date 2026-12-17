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
 * @file    sdk_hal_ives.c
 * @brief   L3 SDK adaptation layer - IVES motion detection (MD) module implementation.
 *
 * Responsibility: wrap AX_IVES_MD_* channel creation/destruction and single-frame processing, and expose the ability to "run motion detection per channel and count macro blocks".
 *
 * Key design points:
 * - MD channel count maps one-to-one to the camera count; the channel index is the array index, which simplifies per-camera release;
 * - macro block size stMbSize is a static parameter and cannot be changed after channel creation; changing resolution requires destroying and recreating the channel;
 * - frames from IVPS carry only blkId; MD reads the Y plane through u64VirAddr[0], so the address must be filled in before detection;
 * - the first frame is the reference frame; all threshold results are 0, so it is never judged as a motion frame.
 *
 * Main flow:
 * - sdk_hal_ives_md_setup: create MD channels in batch (IVES/MD module initialization is handled by sdk_hal_base_init)
 * - sdk_hal_ives_md_teardown: destroy MD channels (module deinitialization is handled by sdk_hal_base_deinit)
 * - sdk_hal_ives_process: send one frame for motion detection
 *
 * Resolution switching support:
 * - after MD channel creation, stArea (detection region) can be modified dynamically, but IVPS must be stopped and reconfigured first;
 * - macro block size stMbSize is a static parameter and cannot be changed after channel creation;
 * - when switching resolution, recreate the MD channel directly.
 */
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "sdk_hal_ives.h"
#include "platform.h"
#include "sdk_hal_internal.h"

#if PLAT_HAS_IVES

#include "ax_ives_api.h"
#include "ax_sys_api.h"

/**
 * @brief   MD channel creation and configuration.
 *
 * @note    Create MD channels in batch from the pArgs passed in by the L2 layer.
 *          Note: IVES/MD module initialization is handled by sdk_hal_module_initAll; this function only creates channels.
 *          Each channel can configure its algorithm mode, macro block size, detection region, and threshold.
 *
 * @param   pArgs           [in] Complete MD configuration parameters
 * @param   ives_handle     [out] Pointer to the IVES management handle
 *
 * @return  APP_SUCCESS(0)                       Success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL
 * @return  APP_ERR_INVALID_PARAM(0x80000001)    Invalid parameter value (channel count, macro block size, width/height)
 * @return  APP_ERR_MALLOC_FAILED(0x80000003)    Memory allocation failed
 * @return  APP_ERR_INIT_FAILED(0x80000004)      Sub-module initialization failed
 *
 * @note    On failure, destroy the created channels in reverse order and free the handle memory; *ives_handle is left unwritten;
 *          macro block row/column counts are floor(width/mbSize) and floor(height/mbSize); edge pixels that do not fill a macro block are not part of detection.
 *
 * Processing flow:
 *   Step 1 : Validate input parameters
 *   Step 2 : Allocate IVES management handle memory
 *   Step 3 : Save channel configuration
 *   Step 4 : Iterate the configuration and create MD channels one by one
 *   Step 5 : Return the handle
 *
 * Error handling:
 *   - malloc failure: return the error code directly
 *   - channel creation failure: destroy the successfully created channels and free the handle memory
 */
APP_S32 sdk_hal_ives_md_setup(const SDK_HAL_IVES_MD_SETUP_ARGS_S *pArgs, IVES_HANDLE *ives_handle)
{
    /*============================================================================
     * Step 1 : Validate input parameters (no resources allocated yet, may return directly)
     *============================================================================*/

    /* 1.1 Pointer validation */
    SAMPLE_CHECK((!pArgs), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!ives_handle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pArgs->pChnCfg), APP_ERR_POINTER_INVALID);

    /* 1.2 Channel count range validation */
    if ((0 == pArgs->u32ChnCnt) || (pArgs->u32ChnCnt > APP_MD_CHN_NUM)) {
        APP_LOG_ERR("md chn cnt %u exceeds valid range [1, %u]", pArgs->u32ChnCnt, APP_MD_CHN_NUM);
        SAMPLE_CHECK((APP_TRUE), APP_ERR_INVALID_PARAM);
    }

    /*============================================================================
     * Local variable definitions (initialized uniformly and aligned on =)
     *============================================================================*/
    APP_S32  s32Ret            = -1;                      /* SDK API return value */
    APP_U32  i                 = 0;                     /* Loop counter */

    /* IVES management handle */
    SDK_HAL_IVES_CTX_S *ptSdkHalIvesHandle = NULL;

    /* 1.3 Global IVES module initialization (IVES Init + MD Init; initialization is complete only if both succeed) */
    s32Ret = AX_IVES_Init();
    SAMPLE_CHECK_GOTO((0 != s32Ret), (s32Ret = APP_ERR_INIT_FAILED), EXIT_FUNC);

    s32Ret = AX_IVES_MD_Init();
    SAMPLE_CHECK_GOTO((0 != s32Ret), (s32Ret = APP_ERR_INIT_FAILED), EXIT_FUNC);

    /*============================================================================
     * Step 2 : Allocate IVES management handle memory
     *============================================================================*/
    ptSdkHalIvesHandle = (SDK_HAL_IVES_CTX_S*)malloc(sizeof(SDK_HAL_IVES_CTX_S));
    SAMPLE_CHECK_GOTO((!ptSdkHalIvesHandle), APP_ERR_MALLOC_FAILED, EXIT_FUNC);

    /* 2.1 Clear the handle memory */
    memset(ptSdkHalIvesHandle, 0, sizeof(SDK_HAL_IVES_CTX_S));

    /* 2.2 Save the channel count */
    ptSdkHalIvesHandle->u32ChnCnt = pArgs->u32ChnCnt;

    /*============================================================================
     * Step 3 & 4 : Save configuration and create MD channels one by one
     *============================================================================*/
    /* IVES/MD module initialization is already done by sdk_hal_base_init, so it is not repeated here */

    for (i = 0; i < ptSdkHalIvesHandle->u32ChnCnt; i++) {
        /* 4.1 Get the current channel configuration */
        const SDK_HAL_IVES_MD_CHN_CFG_S *pChnCfg = &pArgs->pChnCfg[i];

        if (!pChnCfg->bChnEnable) {
            continue;
        }

        /* 4.2 Validate the channel configuration: a zero macro block size/width/height would break the later division, so reject it here */
        if (pChnCfg->u32MbSize == 0 || pChnCfg->u32Width == 0 || pChnCfg->u32Height == 0) {
            APP_LOG_ERR("invalid MD cfg: chn=%d mdChn=%d area=%ux%u mbSize=%u",
                        i, pChnCfg->mdChn, pChnCfg->u32Width, pChnCfg->u32Height, pChnCfg->u32MbSize);
            s32Ret = APP_ERR_INVALID_PARAM;
            goto EXIT_FREE_HANDLE;
        }

        /* 4.3 Save the channel configuration (teardown relies on it for per-index release) */
        ptSdkHalIvesHandle->stChnCfg[i] = *pChnCfg;

        /* 4.4 Compute macro block row/column counts (rounded down, used by the upper layer to derive the motion region ratio) */
        ptSdkHalIvesHandle->nMbCols[i] = pChnCfg->u32Width / pChnCfg->u32MbSize;
        ptSdkHalIvesHandle->nMbRows[i] = pChnCfg->u32Height / pChnCfg->u32MbSize;

        /* 4.5 Build the channel attributes */
        AX_MD_CHN_ATTR_T stChnAttr;
        memset(&stChnAttr, 0, sizeof(AX_MD_CHN_ATTR_T));
        stChnAttr.mdChn                     = (MD_CHN)pChnCfg->mdChn;
        stChnAttr.enAlgMode                 = (AX_MD_ALG_MODE_E)pChnCfg->enAlgMode;
#if defined(PLATFORM_AX615)
        /* AX615 wraps the reference-mode parameters in stRefParam. */
        stChnAttr.stRefParam.stMbSize.u32W = pChnCfg->u32MbSize;
        stChnAttr.stRefParam.stMbSize.u32H = pChnCfg->u32MbSize;
        stChnAttr.stRefParam.stArea.u32X   = 0;
        stChnAttr.stRefParam.stArea.u32Y   = 0;
        stChnAttr.stRefParam.stArea.u32W   = pChnCfg->u32Width;
        stChnAttr.stRefParam.stArea.u32H   = pChnCfg->u32Height;
        stChnAttr.stRefParam.u8ThrY        = pChnCfg->u8ThrY;
#else
        stChnAttr.stMbSize.u32W  = pChnCfg->u32MbSize;
        stChnAttr.stMbSize.u32H  = pChnCfg->u32MbSize;
        stChnAttr.stArea.u32X    = 0;
        stChnAttr.stArea.u32Y    = 0;
        stChnAttr.stArea.u32W    = pChnCfg->u32Width;
        stChnAttr.stArea.u32H    = pChnCfg->u32Height;
        stChnAttr.u8ThrY         = pChnCfg->u8ThrY;
#endif

        /* 4.6 Create the MD channel */
        s32Ret = AX_IVES_MD_CreateChn(pChnCfg->mdChn, &stChnAttr);
        SAMPLE_CHECK_GOTO((0 != s32Ret), s32Ret, EXIT_FREE_HANDLE);

        /* 4.7 Mark the channel as created */
        ptSdkHalIvesHandle->bChnCreated[i] = APP_TRUE;
    }

    /*============================================================================
     * Step 5 : Return the handle
     *============================================================================*/
    *ives_handle = ptSdkHalIvesHandle;


    return APP_SUCCESS;

    /*============================================================================
     * Error handling
     *============================================================================*/
EXIT_FREE_HANDLE:
    /* Error path: channel creation failed; destroy the successfully created channels first, then free the handle memory */

    /* 5.1 Destroy the successfully created channels in reverse order (opposite to the creation order):
     * i is APP_U32; decrementing below 0 wraps to 0xFFFFFFFF, which converts to exactly -1 as APP_S32,
     * so the loop terminates correctly without an infinite loop or out-of-bounds access. */
    for (; (APP_S32)i >= 0; i--) {
        if (ptSdkHalIvesHandle->bChnCreated[i]) {
            /* Destroy the channel (return value ignored) */
            (void)AX_IVES_MD_DestoryChn(ptSdkHalIvesHandle->stChnCfg[i].mdChn);
            ptSdkHalIvesHandle->bChnCreated[i] = APP_FALSE;
        }
    }

    /* 5.2 Free the handle memory */
    free(ptSdkHalIvesHandle);
    ptSdkHalIvesHandle = NULL;

EXIT_FUNC:
    if (APP_SUCCESS != s32Ret) {
        AX_IVES_MD_DeInit();
        AX_IVES_DeInit();
    }
    return s32Ret;
}

/**
 * @brief   MD channel destruction.
 *
 * @note    Destroy the MD channels in reverse order and free the management handle memory.
 *          Note: IVES/MD module deinitialization is handled by sdk_hal_base_deinit.
 *          Resolution switching support: after teardown, sdk_hal_ives_md_setup can be called again to create new channels.
 *          Idempotent; returns success directly when not initialized.
 *
 * @param   ives_handle     [in] IVES management handle
 *
 * @return  APP_SUCCESS(0)                       Success (also returned when the handle is NULL or the channel count is 0)
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL
 * @return  APP_ERR_INIT_FAILED(0x80000004)      Some channels failed to be destroyed or module deinitialization failed
 *
 * @note    The handle memory is released on return; the caller must clear its own copy;
 *          A single channel failure does not stop the remaining cleanup; the first error code is returned.
 *
 * Processing flow:
 *   Step 1 : Validate input parameters
 *   Step 2 : Traverse all channels in reverse order and destroy them
 *   Step 3 : Free the handle memory
 *
 * Error handling:
 *   - DestoryChn failure: log the error and continue with the other channels
 *   - return the first error code encountered
 */
APP_S32 sdk_hal_ives_md_teardown(IVES_HANDLE ives_handle)
{
    /*============================================================================
     * Step 1 : Validate input parameters (no resources allocated yet, may return directly)
     *============================================================================*/

    /* 1.1 Handle pointer validation: NULL means not initialized, so return success to stay idempotent */
    if (!ives_handle) {
        return APP_SUCCESS;
    }

    /*============================================================================
     * Local variable definitions (initialized uniformly and aligned on =)
     *============================================================================*/
    APP_S32  s32Ret    = -1;                      /* SDK API return value */
    APP_S32  nFirstRet = APP_SUCCESS;             /* First error code recorded */

    /* Handle pointer */
    SDK_HAL_IVES_CTX_S *ptSdkHalIvesHandle = NULL;

    /*============================================================================
     * Step 2 : Traverse all channels in reverse order and destroy them
     *============================================================================*/

    /* 2.1 Get the handle pointer */
    ptSdkHalIvesHandle = (SDK_HAL_IVES_CTX_S*)ives_handle;

    /* 2.2 A zero channel count means initialization did not complete; return to avoid using an unfilled configuration table */
    if (0 == ptSdkHalIvesHandle->u32ChnCnt) {
        return APP_SUCCESS;
    }

    /* 2.3 Reverse traversal (from u32ChnCnt-1 down to 0), opposite to the creation order */
    for (APP_S32 i = (APP_S32)ptSdkHalIvesHandle->u32ChnCnt - 1; i >= 0; i--) {
        /* 2.4 Check whether the channel has been created */
        if (!ptSdkHalIvesHandle->bChnCreated[i]) {
            continue;
        }

        /* 2.5 Destroy the channel (log failures only and continue with the other channels to avoid a leak) */
        s32Ret = AX_IVES_MD_DestoryChn(ptSdkHalIvesHandle->stChnCfg[i].mdChn);
        if (0 != s32Ret) {
            APP_LOG_ERR("AX_IVES_MD_DestoryChn failed, chn=%d ret=0x%x",
                        ptSdkHalIvesHandle->stChnCfg[i].mdChn, s32Ret);
            if (APP_SUCCESS == nFirstRet) {
                nFirstRet = APP_ERR_INIT_FAILED;
            }
        }

        /* 2.6 Clear the channel creation flag */
        ptSdkHalIvesHandle->bChnCreated[i] = APP_FALSE;
    }

    /*============================================================================
     * Step 3 : Free the handle memory
     *============================================================================*/
    memset(ptSdkHalIvesHandle, 0, sizeof(SDK_HAL_IVES_CTX_S));
    free(ptSdkHalIvesHandle);
    ptSdkHalIvesHandle = NULL;

    /* Step 4 : Global IVES/MD module deinitialization (MD first, then IVES; reverse of the initialization order) */
    {
        APP_S32 s32DeinitRet = AX_IVES_MD_DeInit();
        if (0 != s32DeinitRet) {
            APP_LOG_ERR("AX_IVES_MD_DeInit failed, ret=0x%x", s32DeinitRet);
            if (APP_SUCCESS == nFirstRet) {
                nFirstRet = APP_ERR_INIT_FAILED;
            }
        }
    }
    {
        APP_S32 s32DeinitRet = AX_IVES_DeInit();
        if (0 != s32DeinitRet) {
            APP_LOG_ERR("AX_IVES_DeInit failed, ret=0x%x", s32DeinitRet);
            if (APP_SUCCESS == nFirstRet) {
                nFirstRet = APP_ERR_INIT_FAILED;
            }
        }
    }


    return nFirstRet;
}

/**
 * @brief   Process one image frame for motion detection.
 *
 * @note    Wraps AX_IVES_MD_Process and feeds the current frame into the MD channel.
 *          The first frame is the reference frame and its threshold results are all 0; later frames are compared against the reference to produce motion detection results.
 *
 * @param   ives_handle     [in] IVES management handle
 * @param   nMdChn          [in] MD channel number
 * @param   pstCur          [in] Current frame image (the Y plane address is filled in by this function)
 * @param   pstResult       [out] Output detection result (macro block threshold array)
 * @param   pstBlob         [out] Output connected component information
 *
 * @return  APP_SUCCESS(0)                       Success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL, or the frame virtual address cannot be resolved
 * @return  APP_ERR_INVALID_PARAM(0x80000001)    Invalid channel number or invalid line stride
 * @return  APP_ERR_INIT_FAILED(0x80000004)      SDK API call failed
 *
 * @note    The first frame (reference frame) has all-zero threshold results and does not count as a motion frame;
 *          the frame must be released with AX_IVPS_ReleaseChnFrame after processing, otherwise the VB pool is exhausted quickly.
 *
 * Usage:
 *   - an L2 thread fetches a frame from an IVPS channel and calls this API to feed it to MD
 *   - release the frame with AX_IVPS_ReleaseChnFrame after processing
 *
 * Processing flow:
 *   Step 1 : Validate input parameters
 *   Step 2 : Initialize output parameters
 *   Step 3 : Call AX_IVES_MD_Process
 *
 * Notes:
 *   - the threshold results of the first (reference) frame are all 0, so it is not counted as a motion frame
 *   - release the frame with AX_IVPS_ReleaseChnFrame after processing
 */
APP_S32 sdk_hal_ives_process(IVES_HANDLE ives_handle, APP_S32 nMdChn,
                            const SDK_HAL_VIDEO_FRAME_S *pstCur, SDK_HAL_IVES_MB_THR_S *pstResult,
                            SDK_HAL_IVES_CCBLOB_S *pstBlob)
{
    /*============================================================================
     * Step 1 : Validate input parameters (no resources allocated yet, may return directly)
     *============================================================================*/

    /* 1.1 Handle pointer validation */
    SAMPLE_CHECK((!ives_handle), APP_ERR_POINTER_INVALID);

    /* 1.2 Validate input/output parameter pointers */
    SAMPLE_CHECK((!pstCur || !pstResult || !pstBlob), APP_ERR_POINTER_INVALID);
    /* 1.3 Channel number range validation (IVES MD channel range: 0~APP_MD_CHN_NUM) */
    SAMPLE_CHECK(((nMdChn < 0) || (nMdChn >= APP_MD_CHN_NUM)),
                 APP_ERR_INVALID_PARAM);

    /*============================================================================
     * Local variable definitions (initialized uniformly and aligned on =)
     *============================================================================*/
    APP_S32 s32Ret = -1;                                 /* SDK API return value */
    AX_IVES_IMAGE_T stImage = {0};                       /* SDK frame rebuilt from the neutral description */
    AX_MD_MB_THR_T  stMbThr = {0};                       /* SDK macro block result, converted on return */
    AX_IVES_CCBLOB_T stBlob = {0};                       /* SDK connected-component result, converted on return */
#if defined(PLATFORM_AX615)
    /* AX615 wraps the macro block threshold descriptor in AX_MD_RESULT_T, while
     * AX650 passes AX_MD_MB_THR_T directly; the two SDKs have different signatures. */
    AX_MD_RESULT_T stMdResult = {0};
#endif

    /*============================================================================
     * Step 2 : Initialize output parameters
     *============================================================================*/
    memset(pstResult, 0, sizeof(*pstResult));
    memset(pstBlob, 0, sizeof(*pstBlob));
    stBlob.enMode = IVES_CCL_MODE_8C;                  /* 8-connected component labeling mode */
    sdk_hal_frame_toAx(pstCur, &stImage);

    /* 2.1 Frames from IVPS carry only the block id, while MD reads the Y plane through u64VirAddr[0],
     *     so the address must be filled in here (same conversion as the SKEL path);
     *     otherwise MD dereferences a NULL pointer internally. */
    if (0 == stImage.u64VirAddr[0] && AX_INVALID_BLOCKID != stImage.u32BlkId[0]) {
        stImage.u64VirAddr[0] = (APP_U64)(uintptr_t)AX_POOL_GetBlockVirAddr(stImage.u32BlkId[0]);
        if (0 == stImage.u64PhyAddr[0]) {
            stImage.u64PhyAddr[0] = AX_POOL_Handle2PhysAddr(stImage.u32BlkId[0]);
        }
    }
    SAMPLE_CHECK((0 == stImage.u64VirAddr[0]), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((0 == stImage.u32PicStride[0]), APP_ERR_INVALID_PARAM);

    /*============================================================================
     * Step 3 : Call AX_IVES_MD_Process
     *============================================================================*/
#if defined(PLATFORM_AX615)
    s32Ret = AX_IVES_MD_Process((MD_CHN)nMdChn, &stImage, &stMdResult, &stBlob);
    if (0 == s32Ret) {
        stMbThr = stMdResult.stRefResult.stMbThr;
    }
#else
    s32Ret = AX_IVES_MD_Process((MD_CHN)nMdChn, &stImage, &stMbThr, &stBlob);
#endif
    SAMPLE_CHECK((0 != s32Ret), s32Ret);

    /* Copy only the neutral fields the L2 layer can see */
    pstResult->u32Count   = stMbThr.u32Count;
    pstResult->pMbThrs    = stMbThr.pMbThrs;
    pstBlob->u32AreaThrs  = stBlob.u32AreaThrs;
    pstBlob->u32RegionNum = stBlob.u32RegionNum;

    return APP_SUCCESS;
}

/**
 * @brief   Count the motion macro blocks in an MD result.
 *
 * @note    Walk the macro block threshold array in the MD result and count the motion macro blocks (value > 0).
 *          The first (reference) frame has all-zero threshold results, so it is never counted as a motion frame.
 *
 * @param   ives_handle     [in] IVES management handle
 * @param   pResult         [in] MD processing result
 * @param   pMotionMbCount  [out] Output motion macro block count
 *
 * @return  APP_SUCCESS(0)                       Success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL
 * @return  APP_ERR_INVALID_PARAM(0x80000001)    Invalid macro block data (NULL array or zero count)
 *
 * @note    This function only counts and does not modify the MD result; the caller can compute the motion area ratio as "motion macro block count / total macro block count".
 *
 * Processing flow:
 *   Step 1 : Validate input parameters
 *   Step 2 : Get the macro block threshold array pointer
 *   Step 3 : Traverse and count the motion macro blocks
 */
APP_S32 sdk_hal_ives_md_countMotionMb(IVES_HANDLE ives_handle, const SDK_HAL_IVES_MB_THR_S *pResult, APP_U32 *pMotionMbCount)
{
    /*============================================================================
     * Step 1 : Validate input parameters (no resources allocated yet, may return directly)
     *============================================================================*/

    /* 1.1 Handle pointer validation */
    SAMPLE_CHECK((!ives_handle), APP_ERR_POINTER_INVALID);

    /* 1.2 Validate the result and output parameter pointers */
    SAMPLE_CHECK((!pResult || !pMotionMbCount), APP_ERR_POINTER_INVALID);

    /*============================================================================
     * Local variable definitions (initialized uniformly and aligned on =)
     *============================================================================*/
    APP_U32 i = 0;                                      /* Loop counter */

    /* Macro block threshold array pointer, rebuilt in the SDK layout */
    AX_MD_MB_THR_T stMbThr = {0};
    AX_MD_MB_THR_T *pstMbThr = &stMbThr;

    /*============================================================================
     * Step 2 : Get the macro block threshold array pointer
     *============================================================================*/
    /* On AX650, AX_MD_MB_THR_T itself is the macro block threshold descriptor;
     * on AX615 sdk_hal_ives_process() copies AX_MD_RESULT_T.stRefResult.stMbThr into it,
     * so the caller can use the descriptor directly on both chips. */
    pstMbThr->u32Count = pResult->u32Count;
    pstMbThr->pMbThrs  = pResult->pMbThrs;

    /* 2.1 Validate the macro block threshold array (error out if the array is NULL or the count is 0) */
    SAMPLE_CHECK((!pstMbThr->pMbThrs || 0 == pstMbThr->u32Count),
                 APP_ERR_INVALID_PARAM);

    /* 2.2 Initialize output parameters */
    *pMotionMbCount = 0;

    /*============================================================================
     * Step 3 : Traverse and count the motion macro blocks
     *============================================================================*/
    for (i = 0; i < pstMbThr->u32Count; i++) {
        /* A macro block threshold > 0 means the macro block belongs to a motion region */
        if (pstMbThr->pMbThrs[i] > 0) {
            (*pMotionMbCount)++;
        }
    }

    return APP_SUCCESS;
}

/**
 * @brief   Destroy a single MD channel.
 *
 * @note    Destroy the given MD channel by channel number; suitable for releasing a single camera independently.
 *
 * @param   ives_handle     [in] IVES management handle
 * @param   nMdChn          [in] MD channel number
 *
 * @return  APP_SUCCESS(0)                       Success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL
 * @return  APP_ERR_INVALID_PARAM(0x80000001)    Invalid channel number
 * @return  APP_ERR_INIT_FAILED(0x80000004)      SDK API call failed
 *
 * @note    This function does not update bChnCreated[] inside the handle; after destroying a channel created by setup, the caller must synchronize the state itself.
 *
 * Processing flow:
 *   Step 1 : Validate input parameters
 *   Step 2 : Destroy the MD channel
 */
APP_S32 sdk_hal_ives_md_destroy(IVES_HANDLE ives_handle, APP_S32 nMdChn)
{
    /*============================================================================
     * Step 1 : Validate input parameters (no resources allocated yet, may return directly)
     *============================================================================*/

    /* 1.1 Handle pointer validation */
    SAMPLE_CHECK((!ives_handle), APP_ERR_POINTER_INVALID);

    /* 1.2 Channel number range validation (IVES MD channel range: 0~APP_MD_CHN_NUM) */
    SAMPLE_CHECK(((nMdChn < 0) || (nMdChn >= APP_MD_CHN_NUM)),
                 APP_ERR_INVALID_PARAM);

    /*============================================================================
     * Local variable definitions (initialized uniformly and aligned on =)
     *============================================================================*/
    APP_S32 s32Ret = -1;                                 /* SDK API return value */

    /*============================================================================
     * Step 2 : Destroy the MD channel
     *============================================================================*/
    s32Ret = AX_IVES_MD_DestoryChn(nMdChn);
    if (0 != s32Ret) {
        APP_LOG_ERR("AX_IVES_MD_DestoryChn failed, chn=%d ret=0x%x", nMdChn, s32Ret);
        return APP_ERR_INIT_FAILED;
    }


    return APP_SUCCESS;
}

/**
 * @brief   Create a single MD channel.
 *
 * @note    Build the attributes from the given channel configuration and create the MD channel.
 *          The caller may index into the configuration memory, modify some fields, and then pass it in.
 *          Suitable for creating a single camera independently.
 *
 * @param   ives_handle     [in] IVES management handle
 * @param   nMdChn          [in] MD channel number
 * @param   pChnCfg         [in] Pointer to the MD channel configuration
 *
 * @return  APP_SUCCESS(0)                       Success (also returned when the channel is disabled in the configuration)
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL
 * @return  APP_ERR_INVALID_PARAM(0x80000001)    Invalid parameter value
 * @return  APP_ERR_INIT_FAILED(0x80000004)      SDK API call failed
 *
 * @note    This function does not update bChnCreated[] inside the handle; the caller must maintain the channel state itself.
 *          Macro block size is a static parameter; changing it after creation has no effect, so the channel must be destroyed and recreated.
 *
 * Processing flow:
 *   Step 1 : Validate input parameters
 *   Step 2 : Build the channel attributes
 *   Step 3 : Create the MD channel
 */
APP_S32 sdk_hal_ives_md_creat(IVES_HANDLE ives_handle, APP_S32 nMdChn,
                             const SDK_HAL_IVES_MD_CHN_CFG_S *pChnCfg)
{
    /*============================================================================
     * Step 1 : Validate input parameters (no resources allocated yet, may return directly)
     *============================================================================*/

    /* 1.1 Handle pointer validation */
    SAMPLE_CHECK((!ives_handle), APP_ERR_POINTER_INVALID);

    /* 1.2 Validate the channel configuration pointer */
    SAMPLE_CHECK((!pChnCfg), APP_ERR_POINTER_INVALID);

    if (!pChnCfg->bChnEnable) {
        APP_LOG_WAR("IVES MD chn %d disabled, skip create", nMdChn);
        return APP_SUCCESS;
    }

    /* 1.3 Channel number range validation (IVES MD channel range: 0~APP_MD_CHN_NUM) */
    SAMPLE_CHECK(((nMdChn < 0) || (nMdChn >= APP_MD_CHN_NUM)),
                 APP_ERR_INVALID_PARAM);

    /*============================================================================
     * Local variable definitions (initialized uniformly and aligned on =)
     *============================================================================*/
    APP_S32           s32Ret    = -1;                   /* SDK API return value */
    AX_MD_CHN_ATTR_T stChnAttr = {0};                  /* Channel attribute structure */

    /*============================================================================
     * Step 2 : Validate the configuration and build the channel attributes
     *============================================================================*/

    /* 2.1 Validate the channel configuration: a zero macro block size/width/height would break later computations, so reject it here */
    if (pChnCfg->u32MbSize == 0 || pChnCfg->u32Width == 0 || pChnCfg->u32Height == 0) {
        APP_LOG_ERR("invalid MD cfg: mdChn=%d area=%ux%u mbSize=%u",
                    pChnCfg->mdChn, pChnCfg->u32Width, pChnCfg->u32Height, pChnCfg->u32MbSize);
        return APP_ERR_INVALID_PARAM;
    }

    /* 2.2 Clear the attribute structure */
    memset(&stChnAttr, 0, sizeof(AX_MD_CHN_ATTR_T));

    /* 2.3 Fill the channel attributes: stArea comes directly from u32Width/u32Height,
     * note that stMbSize is not set here (unlike sdk_hal_ives_md_setup), so the SDK default is used. */
    stChnAttr.mdChn                     = pChnCfg->mdChn;
    stChnAttr.enAlgMode                 = pChnCfg->enAlgMode;
#if defined(PLATFORM_AX615)
    /* AX615 wraps the reference-mode parameters in stRefParam. */
    stChnAttr.stRefParam.stMbSize.u32W = pChnCfg->u32MbSize;
    stChnAttr.stRefParam.stMbSize.u32H = pChnCfg->u32MbSize;
    stChnAttr.stRefParam.stArea.u32X   = 0;
    stChnAttr.stRefParam.stArea.u32Y   = 0;
    stChnAttr.stRefParam.stArea.u32W   = pChnCfg->u32Width;
    stChnAttr.stRefParam.stArea.u32H   = pChnCfg->u32Height;
    stChnAttr.stRefParam.u8ThrY        = pChnCfg->u8ThrY;
#else
    stChnAttr.stMbSize.u32W  = pChnCfg->u32MbSize;
    stChnAttr.stMbSize.u32H  = pChnCfg->u32MbSize;
    stChnAttr.stArea.u32X    = 0;
    stChnAttr.stArea.u32Y    = 0;
    stChnAttr.stArea.u32W    = pChnCfg->u32Width;
    stChnAttr.stArea.u32H    = pChnCfg->u32Height;
    stChnAttr.u8ThrY         = pChnCfg->u8ThrY;
#endif

    /*============================================================================
     * Step 3 : Create the MD channel
     *============================================================================*/
    s32Ret = AX_IVES_MD_CreateChn(nMdChn, &stChnAttr);
    if (0 != s32Ret) {
        APP_LOG_ERR("AX_IVES_MD_CreateChn failed, chn=%d ret=0x%x", nMdChn, s32Ret);
        return APP_ERR_INIT_FAILED;
    }


    return APP_SUCCESS;
}

#else /* !PLAT_HAS_IVES */

/* AX637 ships no AX_IVES library. The L2 layer only reaches these entry points
 * when an IVES channel is enabled in the ini; return success without detection so
 * the shared pipeline keeps streaming and the MD tap stays compiled out. */
APP_S32 sdk_hal_ives_md_setup(const SDK_HAL_IVES_MD_SETUP_ARGS_S *pArgs, IVES_HANDLE *ives_handle)
{
    (void)pArgs;
    if (ives_handle) { *ives_handle = NULL; }
    APP_LOG_WAR("IVES is not supported on %s, motion detection disabled", SDK_HAL_PLAT_NAME);
    return APP_SUCCESS;
}

APP_S32 sdk_hal_ives_md_teardown(IVES_HANDLE ives_handle)
{
    (void)ives_handle;
    return APP_SUCCESS;
}

APP_S32 sdk_hal_ives_process(IVES_HANDLE ives_handle, APP_S32 nMdChn,
                            const SDK_HAL_VIDEO_FRAME_S *pstCur, SDK_HAL_IVES_MB_THR_S *pstResult,
                            SDK_HAL_IVES_CCBLOB_S *pstBlob)
{
    (void)ives_handle;
    (void)nMdChn;
    (void)pstCur;
    if (pstResult) { memset(pstResult, 0, sizeof(*pstResult)); }
    if (pstBlob) { memset(pstBlob, 0, sizeof(*pstBlob)); }
    return APP_SUCCESS;
}

APP_S32 sdk_hal_ives_md_countMotionMb(IVES_HANDLE ives_handle, const SDK_HAL_IVES_MB_THR_S *pResult,
                                     APP_U32 *pMotionMbCount)
{
    (void)ives_handle;
    (void)pResult;
    if (pMotionMbCount) { *pMotionMbCount = 0; }
    return APP_SUCCESS;
}

APP_S32 sdk_hal_ives_md_destroy(IVES_HANDLE ives_handle, APP_S32 nMdChn)
{
    (void)ives_handle;
    (void)nMdChn;
    return APP_SUCCESS;
}

APP_S32 sdk_hal_ives_md_creat(IVES_HANDLE ives_handle, APP_S32 nMdChn,
                             const SDK_HAL_IVES_MD_CHN_CFG_S *pChnCfg)
{
    (void)ives_handle;
    (void)nMdChn;
    (void)pChnCfg;
    return APP_SUCCESS;
}

#endif /* PLAT_HAS_IVES */
