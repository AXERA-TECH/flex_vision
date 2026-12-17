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
 * @file    sdk_hal_stereo.c
 * @brief   L3 SDK adaptation layer - stereo depth implementation.
 *
 * Single-frame processing flow:
 *   left/right NV12 frames -> [scale to calibration size] -> [GDC mesh undistortion]
 *                -> model input (640x384) -> AX_ENGINE_RunSync -> float disparity
 *
 * GDC and NPU resources are created once at setup and reused; the only per-frame dynamic allocation is
 * one POOL block that carries the model output.
 *
 * Key design points:
 * - all intermediate frames are allocated with AX_SYS_MemAlloc (physically contiguous) and GDC/NPU access data by physical address;
 * - the output block comes from a CACHED pool; a cache operation is done before and after inference so the CPU reads data written by hardware;
 * - the handle is lock-free internally; a single fetch-frame thread must call run/release serially.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "platform.h"
#include "sdk_hal_stereo.h"
#include "sdk_hal_internal.h"

#include "ax_engine_api.h"
#include "ax_ivps_api.h"
#include "ax_pool_type.h"
#include "ax_sys_api.h"

/* Calibration mesh geometry, mirroring sdk_hal_stereo_gdc_init() below: 33x33 nodes, rows padded
 * to 36 columns. The calibration tool prints one node per line as 32 hex digits (payload uint64
 * plus a zero pad uint64), and GDC reads two uint64 per node, so the hardware table is exactly
 * 2 * 33 * 36 = 2376 uint64 = 19008 bytes. The loader allocates that fixed table and requires the
 * file to fill it exactly, so the allocation size never depends on the file length. */
#if SDK_HAL_HAS_STEREO

#define SDK_HAL_STEREO_MESH_GRID        33u
#define SDK_HAL_STEREO_MESH_PAD         3u
#define SDK_HAL_STEREO_MESH_ENTRY      (((APP_U32)SDK_HAL_STEREO_MESH_GRID + SDK_HAL_STEREO_MESH_PAD) \
                                        * (APP_U32)SDK_HAL_STEREO_MESH_GRID)
#define SDK_HAL_STEREO_MESH_U64        (SDK_HAL_STEREO_MESH_ENTRY * 2u)
#define SDK_HAL_STEREO_MESH_BYTES      (SDK_HAL_STEREO_MESH_U64 * (APP_U32)sizeof(APP_U64))

/**
 * @brief All resources held inside a single stereo handle.
 */
typedef struct {
    /* ---------- NPU related ---------- */
    AX_ENGINE_HANDLE            hEngine                         ;
    AX_ENGINE_IO_INFO_T        *pIoInfo                         ;
    AX_ENGINE_IO_T              stIo                            ;
    AX_ENGINE_IO_BUFFER_T      *pInputs                         ;
    AX_ENGINE_IO_BUFFER_T      *pOutputs                        ;
    AX_POOL                     poolId                          ;
    APP_BOOL                     bPoolMapped                     ;
    APP_CHAR                    *pModelData                      ;
    APP_U32                      u32ModelSize                    ;

    /* ---------- GDC: one work handle per left/right view ---------- */
    APP_BOOL                     bGdc                            ;
    GDC_HANDLE                  hGdc[SDK_HAL_STEREO_EYE_NUM]    ;
    APP_U64                      u64MeshPhy[SDK_HAL_STEREO_EYE_NUM];
    APP_VOID                    *pMeshVir[SDK_HAL_STEREO_EYE_NUM];

    /* ---------- temporary frames: calibration-size input frame, model-size output frame ---------- */
    AX_VIDEO_FRAME_T            stCalib[SDK_HAL_STEREO_EYE_NUM] ;
    AX_VIDEO_FRAME_T            stModel[SDK_HAL_STEREO_EYE_NUM] ;

    APP_U32                      u32CalibW                       ;
    APP_U32                      u32CalibH                       ;
    APP_U32                      u32OutW                         ;
    APP_U32                      u32OutH                         ;
} SDK_HAL_STEREO_S;

/**
 * @brief Allocate one NV12 frame from the system heap and fill in the frame descriptor.
 *
 * Stride is aligned to 128 and the Y/UV planes are physically contiguous; this memory is used for GDC output or scaled intermediate frames.
 *
 * @param[in,out] pFrame frame descriptor to fill in; in/out.
 * @param[in]     u32W    width; in.
 * @param[in]     u32H    height; in.
 * @param[in]     pName   allocation tag (used for debugging); in.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 */
static APP_S32 sdk_hal_stereo_alloc_frame(AX_VIDEO_FRAME_T *pFrame, APP_U32 u32W, APP_U32 u32H,
                                         const APP_CHAR *pName)
{
    APP_U64   u64Phy = 0;
    APP_VOID *pVir   = NULL;
    APP_U64   u64Stride;
    APP_U64   u64YBytes;
    APP_U64   u64FrameBytes;
    APP_U32   u32Stride;
    APP_U32   u32FrameSize;

    SAMPLE_CHECK((!pFrame), APP_ERR_POINTER_INVALID);

    /* The NV12 size arithmetic runs in 64 bits: on 32-bit operands stride * height * 3 / 2 can
     * wrap to a small allocation while the UV plane offset stays far outside it */
    u64Stride = ((APP_U64)u32W + 127u) & ~(APP_U64)127u;
    SAMPLE_CHECK((0 == u64Stride || u64Stride > 0xFFFFFFFFULL || 0 == u32H), APP_ERR_INVALID_PARAM);
    u64YBytes = u64Stride * (APP_U64)u32H;
    SAMPLE_CHECK((u64YBytes > 0xFFFFFFFFULL), APP_ERR_INVALID_PARAM);
    u64FrameBytes = u64YBytes + u64YBytes / 2u;
    SAMPLE_CHECK((u64FrameBytes > 0xFFFFFFFFULL), APP_ERR_INVALID_PARAM);
    u32Stride    = (APP_U32)u64Stride;
    u32FrameSize = (APP_U32)u64FrameBytes;

    memset(pFrame, 0, sizeof(*pFrame));
    pFrame->u32Width          = u32W;
    pFrame->u32Height         = u32H;
    pFrame->u32PicStride[0]   = u32Stride;
    pFrame->u32PicStride[1]   = u32Stride;
    pFrame->u32FrameSize      = u32FrameSize;
    pFrame->enImgFormat       = AX_FORMAT_YUV420_SEMIPLANAR;
    pFrame->stCompressInfo.enCompressMode = AX_COMPRESS_MODE_NONE;

    if (APP_SUCCESS != AX_SYS_MemAlloc(&u64Phy, &pVir, u32FrameSize, 128,
                                      (APP_S8 *)pName)) {
        APP_LOG_ERR("AX_SYS_MemAlloc(%s, %ux%u) failed", pName, u32W, u32H);
        return APP_ERR_MALLOC_FAILED;
    }
    pFrame->u64PhyAddr[0] = u64Phy;
    pFrame->u64PhyAddr[1] = u64Phy + u64YBytes;
    pFrame->u64VirAddr[0] = (APP_U64)pVir;
    pFrame->u64VirAddr[1] = (APP_U64)pVir + u64YBytes;
    return APP_SUCCESS;
}

/**
 * @brief Release frame memory allocated by sdk_hal_stereo_alloc_frame().
 *
 * @param[in,out] pFrame frame descriptor to release; cleared after release to prevent double free.
 *
 * @return None.
 *
 * @note  Calling twice in a row is safe: the physical address has been cleared by memset, so the second call does not enter the free branch.
 */
static APP_VOID sdk_hal_stereo_free_frame(AX_VIDEO_FRAME_T *pFrame)
{
    if (!pFrame) {
        return;
    }
    if (pFrame->u64PhyAddr[0] && pFrame->u64VirAddr[0]) {
        (void)AX_SYS_MemFree(pFrame->u64PhyAddr[0], (APP_VOID *)pFrame->u64VirAddr[0]);
    }
    memset(pFrame, 0, sizeof(*pFrame));
}

/**
 * @brief Load a calibration mesh in hexadecimal text format into physically contiguous memory.
 *
 * The mesh file is generated by the calibration tool with one 64-bit hex value per line; GDC needs a physical address,
 * so it is allocated here with AX_SYS_MemAlloc followed by a cache flush.
 *
 * @param[in]  pPath mesh text file path.
 * @param[out] ppVir output virtual address.
 * @param[out] pPhy  output physical address.
 *
 * @return APP_SUCCESS             success
 * @return APP_ERR_POINTER_INVALID input pointer is NULL
 * @return APP_ERR_INVALID_PARAM   file cannot be opened / has invalid content / does not hold exactly one 33x36 node table
 * @return APP_ERR_MALLOC_FAILED   physical memory allocation failed
 *
 * @note  The table size is fixed by the GDC grid (SDK_HAL_STEREO_MESH_BYTES); the file must fill it
 *         exactly, so a truncated or oversized mesh is rejected instead of being partially loaded.
 * @note   Failure paths close the file and free allocated memory; the output pointers are never left half-initialized.
 */
static APP_S32 sdk_hal_stereo_load_mesh(const APP_CHAR *pPath, APP_VOID **ppVir, APP_U64 *pPhy)
{
    FILE    *pFile = NULL;
    APP_U64  u64Phy = 0;
    APP_VOID *pVir = NULL;
    APP_U64 *pValues = NULL;
    APP_U32  u32Cnt = 0;
    APP_U64  u64Value = 0;
    APP_S32  s32Ret;

    SAMPLE_CHECK((!pPath || !ppVir || !pPhy), APP_ERR_POINTER_INVALID);

    pFile = fopen(pPath, "r");
    if (!pFile) {
        APP_LOG_ERR("open stereo mesh failed: %s", pPath);
        return APP_ERR_INVALID_PARAM;
    }

    s32Ret = AX_SYS_MemAlloc(&u64Phy, &pVir, SDK_HAL_STEREO_MESH_BYTES, 1, (APP_S8 *)"stereo_mesh");
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_SYS_MemAlloc(mesh, %u) failed", SDK_HAL_STEREO_MESH_BYTES);
        fclose(pFile);
        return APP_ERR_MALLOC_FAILED;
    }
    pValues = (APP_U64 *)pVir;

    /* One node is printed as 32 hex digits (payload then zero pad), i.e. two 64-bit words, so the
     * field width is limited to 16 digits: a wider conversion would read the whole node as one word */
    while ((u32Cnt < SDK_HAL_STEREO_MESH_U64) && (1 == fscanf(pFile, "%16llx", &u64Value))) {
        pValues[u32Cnt++] = (APP_U64)u64Value;
    }
    if ((SDK_HAL_STEREO_MESH_U64 != u32Cnt) || (1 == fscanf(pFile, "%16llx", &u64Value))) {
        APP_LOG_ERR("mesh table size mismatch: %s (%u/%u words)", pPath, u32Cnt, SDK_HAL_STEREO_MESH_U64);
        fclose(pFile);
        (void)AX_SYS_MemFree(u64Phy, pVir);
        return APP_ERR_INVALID_PARAM;
    }
    fclose(pFile);

    (void)AX_SYS_MflushCache(u64Phy, pVir, SDK_HAL_STEREO_MESH_BYTES);
    *ppVir = pVir;
    *pPhy  = u64Phy;
    APP_LOG("stereo mesh loaded: %s (%u words)", pPath, u32Cnt);
    return APP_SUCCESS;
}

/**
 * @brief Create a GDC work handle for one view and bind the calibration mesh.
 *
 * The mesh calibration resolution is given by u32CalibW/u32CalibH and the output is fixed to the model size.
 * On failure, the created handle and mesh memory are rolled back.
 *
 * @param[in,out] pCtx      stereo context.
 * @param[in]     u32Eye    view index, 0=left, 1=right; used as the index into the handle and mesh arrays.
 * @param[in]     pMeshPath mesh file path for this view.
 *
 * @return APP_SUCCESS         success
 * @return APP_ERR_*           mesh load failed or GDC creation failed
 *
 * @note   The mesh grid is fixed at 33x33; mesh width and height are derived from the model output size rounded up to a multiple of 32,
 *         so the mesh must be re-calibrated whenever the model input size changes.
 * @note   Source and destination width/height are aligned to 2 because GDC requires even sizes.
 */
static APP_S32 sdk_hal_stereo_gdc_init(SDK_HAL_STEREO_S *pCtx, APP_U32 u32Eye, const APP_CHAR *pMeshPath)
{
    AX_IVPS_GDC_ATTR_T stAttr;
    APP_S32 s32Ret;

    s32Ret = sdk_hal_stereo_load_mesh(pMeshPath, &pCtx->pMeshVir[u32Eye], &pCtx->u64MeshPhy[u32Eye]);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), s32Ret);

    memset(&stAttr, 0, sizeof(stAttr));
    stAttr.eGdcType = AX_IVPS_GDC_MAP_USER;
    stAttr.tMapUserAttr.nMeshStartX = 0;
    stAttr.tMapUserAttr.nMeshStartY = 0;
    stAttr.tMapUserAttr.nMeshWidth  = (APP_U16)ALIGN_UP_16((pCtx->u32OutW + 31u) / 32u);
    stAttr.tMapUserAttr.nMeshHeight = (APP_U16)ALIGN_UP_16((pCtx->u32OutH + 31u) / 32u);
    stAttr.tMapUserAttr.nMeshNumH   = 33;
    stAttr.tMapUserAttr.nMeshNumV   = 33;
    stAttr.tMapUserAttr.pUserMap    = NULL;
    stAttr.tMapUserAttr.nMeshTablePhyAddr = pCtx->u64MeshPhy[u32Eye];
    stAttr.nSrcWidth   = (APP_U16)ALIGN_UP(pCtx->u32CalibW, 2);
    stAttr.nSrcHeight  = (APP_U16)ALIGN_UP(pCtx->u32CalibH, 2);
    stAttr.nDstWidth   = (APP_U16)ALIGN_UP(pCtx->u32OutW, 2);
    stAttr.nDstHeight  = (APP_U16)ALIGN_UP(pCtx->u32OutH, 2);
    stAttr.nDstStride  = (APP_U16)ALIGN_UP_128(pCtx->u32OutW);
    stAttr.eDstFormat  = AX_FORMAT_YUV420_SEMIPLANAR;

    s32Ret = AX_IVPS_GdcWorkCreate(&pCtx->hGdc[u32Eye]);
    if (APP_SUCCESS == s32Ret) {
        s32Ret = AX_IVPS_GdcWorkAttrSet(pCtx->hGdc[u32Eye], &stAttr);
    }
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("stereo GDC init failed, eye=%u ret=0x%x", u32Eye, s32Ret);
        if (pCtx->hGdc[u32Eye]) {
            (void)AX_IVPS_GdcWorkDestroy(pCtx->hGdc[u32Eye]);
            pCtx->hGdc[u32Eye] = 0;
        }
        if (pCtx->u64MeshPhy[u32Eye] && pCtx->pMeshVir[u32Eye]) {
            (void)AX_SYS_MemFree(pCtx->u64MeshPhy[u32Eye], pCtx->pMeshVir[u32Eye]);
            pCtx->u64MeshPhy[u32Eye] = 0;
            pCtx->pMeshVir[u32Eye] = NULL;
        }
        return APP_ERR_INIT_FAILED;
    }
    return APP_SUCCESS;
}

/**
 * @brief Read the whole NPU model file into memory.
 *
 * AX_ENGINE_CreateHandle requires the model data to stay resident, so it is read in one shot here.
 *
 * @param[in,out] pCtx  stereo context; the loaded data is stored in pModelData.
 * @param[in]     pPath model file path.
 *
 * @return APP_SUCCESS             success
 * @return APP_ERR_INVALID_PARAM   file cannot be opened / is empty / read length mismatch
 * @return APP_ERR_MALLOC_FAILED   heap memory allocation failed
 *
 * @note   Heap memory is used instead of physical memory: the inference engine only needs CPU-accessible model data,
 *         and AX_ENGINE handles the transfer internally.
 */
static APP_S32 sdk_hal_stereo_load_model(SDK_HAL_STEREO_S *pCtx, const APP_CHAR *pPath)
{
    FILE   *pFile = NULL;
    long    nSize = 0;

    pFile = fopen(pPath, "rb");
    if (!pFile) {
        APP_LOG_ERR("open stereo model failed: %s", pPath);
        return APP_ERR_INVALID_PARAM;
    }
    if (0 != fseek(pFile, 0, SEEK_END) || (nSize = ftell(pFile)) <= 0 || 0 != fseek(pFile, 0, SEEK_SET)) {
        fclose(pFile);
        return APP_ERR_INVALID_PARAM;
    }

    pCtx->pModelData = (APP_CHAR *)malloc((size_t)nSize);
    if (!pCtx->pModelData) {
        fclose(pFile);
        return APP_ERR_MALLOC_FAILED;
    }
    if ((size_t)nSize != fread(pCtx->pModelData, 1, (size_t)nSize, pFile)) {
        free(pCtx->pModelData);
        pCtx->pModelData = NULL;
        fclose(pFile);
        return APP_ERR_INVALID_PARAM;
    }
    fclose(pFile);
    pCtx->u32ModelSize = (APP_U32)nSize;
    return APP_SUCCESS;
}

/**
 * @brief Initialize the NPU engine and create the output POOL.
 *
 * The output pool block size is the sum of all output tensors (128-byte aligned); each model inference
 * allocates one block to carry all outputs.
 *
 * @param[in,out] pCtx stereo context.
 *
 * @return APP_SUCCESS             success
 * @return APP_ERR_INVALID_PARAM   model input/output count does not meet stereo requirements
 * @return APP_ERR_MALLOC_FAILED   IO buffer array allocation failed
 * @return APP_ERR_INIT_FAILED     engine creation or pool create/map failed
 *
 * @note   The pool has a fixed 4 blocks, matching the maximum number of frames in flight; the caller must release in time,
 *         otherwise the 5th frame fails because no block is available.
 * @note   The pool must be MmapPool'ed before results can be read from virtual addresses; mapping failure makes the data inaccessible.
 */
static APP_S32 sdk_hal_stereo_engine_init(SDK_HAL_STEREO_S *pCtx)
{
    AX_POOL_CONFIG_T stPoolCfg;
    APP_SIZE_T u32OutTotal = 0;
    APP_U32 i;
    APP_S32 s32Ret;

    /* Engine, context, and IO info have a creation-order dependency: IO descriptors cannot be obtained without a context,
     * so any failing step returns immediately and the upper layer teardown reclaims everything */
    s32Ret = AX_ENGINE_CreateHandle(&pCtx->hEngine, pCtx->pModelData, pCtx->u32ModelSize);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_ENGINE_CreateHandle failed, ret=0x%x", s32Ret);
        return APP_ERR_INIT_FAILED;
    }
    s32Ret = AX_ENGINE_CreateContext(pCtx->hEngine);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_ENGINE_CreateContext failed, ret=0x%x", s32Ret);
        return APP_ERR_INIT_FAILED;
    }
    s32Ret = AX_ENGINE_GetIOInfo(pCtx->hEngine, &pCtx->pIoInfo);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_ENGINE_GetIOInfo failed, ret=0x%x", s32Ret);
        return APP_ERR_INIT_FAILED;
    }
    /* The stereo model must have exactly two inputs (left/right) and at least one disparity
     * output. Only the two eyes are bound at inference time, so an extra model input would reach
     * AX_ENGINE_RunSync() as an empty descriptor; a missing one would read out of bounds at pInputs[1] */
    if (pCtx->pIoInfo->nInputSize != SDK_HAL_STEREO_EYE_NUM || pCtx->pIoInfo->nOutputSize < 1) {
        APP_LOG_ERR("stereo model IO mismatch: inputs=%u outputs=%u",
                    pCtx->pIoInfo->nInputSize, pCtx->pIoInfo->nOutputSize);
        return APP_ERR_INVALID_PARAM;
    }

    pCtx->pInputs  = (AX_ENGINE_IO_BUFFER_T *)calloc(pCtx->pIoInfo->nInputSize, sizeof(AX_ENGINE_IO_BUFFER_T));
    pCtx->pOutputs = (AX_ENGINE_IO_BUFFER_T *)calloc(pCtx->pIoInfo->nOutputSize, sizeof(AX_ENGINE_IO_BUFFER_T));
    if (!pCtx->pInputs || !pCtx->pOutputs) {
        return APP_ERR_MALLOC_FAILED;
    }
    pCtx->stIo.nInputSize  = pCtx->pIoInfo->nInputSize;
    pCtx->stIo.nOutputSize = pCtx->pIoInfo->nOutputSize;
    pCtx->stIo.pInputs     = pCtx->pInputs;
    pCtx->stIo.pOutputs    = pCtx->pOutputs;

    for (i = 0; i < pCtx->pIoInfo->nOutputSize; i++) {
        u32OutTotal += ALIGN_UP_128((APP_U32)pCtx->pIoInfo->pOutputs[i].nSize);
    }

    /* BlkSize keeps 10% headroom and is then aligned up to 128: the sum of individually aligned tensors may be
     * slightly larger than the plain sum, and the headroom keeps some models from failing to get a block on boundary alignment */
    memset(&stPoolCfg, 0, sizeof(stPoolCfg));
    stPoolCfg.MetaSize  = 0x1000;
    stPoolCfg.BlkSize   = (APP_U32)((u32OutTotal * 11u / 10u + 127u) & ~127u);
    stPoolCfg.BlkCnt    = 4;
    stPoolCfg.CacheMode = SDK_HAL_POOL_CACHE_CACHED;
    strncpy((APP_CHAR *)stPoolCfg.PartitionName, "anonymous", sizeof(stPoolCfg.PartitionName) - 1);
    strncpy((APP_CHAR *)stPoolCfg.PoolName, "stereo_out", sizeof(stPoolCfg.PoolName) - 1);
    pCtx->poolId = AX_POOL_CreatePool(&stPoolCfg);
    if (AX_INVALID_POOLID == pCtx->poolId) {
        APP_LOG_ERR("AX_POOL_CreatePool(stereo_out) failed");
        return APP_ERR_INIT_FAILED;
    }
    /* mmap is required to get pool block virtual addresses in user space; DestroyPool without Munmap leaves a stale mapping */
    s32Ret = AX_POOL_MmapPool(pCtx->poolId);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_POOL_MmapPool failed, ret=0x%x", s32Ret);
        return APP_ERR_INIT_FAILED;
    }
    pCtx->bPoolMapped = APP_TRUE;

    APP_LOG("stereo engine ready: %u input(s), %u output(s), out=%uB",
            pCtx->pIoInfo->nInputSize, pCtx->pIoInfo->nOutputSize, (APP_U32)u32OutTotal);
    return APP_SUCCESS;
}

/**
 * @brief Create the stereo depth pipeline (load model, create GDC on demand, create output pool).
 *
 * @param[in]  pArgs    setup parameters, filled by the L2 layer from the ini file.
 * @param[out] phStereo output stereo handle.
 *
 * @return APP_SUCCESS             success
 * @return APP_ERR_POINTER_INVALID input pointer is NULL
 * @return APP_ERR_INVALID_PARAM   model path is empty
 * @return APP_ERR_MALLOC_FAILED   memory allocation failed
 * @return APP_ERR_*               sub-module initialization failed
 *
 * @note   Failures all go through the EXIT branch and call teardown, so once calloc succeeds,
 *         every resource in use is reclaimed correctly.
 */
APP_S32 sdk_hal_stereo_setup(const SDK_HAL_STEREO_SETUP_ARGS_S *pArgs, STEREO_HANDLE *phStereo)
{
    SDK_HAL_STEREO_S *pCtx = NULL;
    APP_S32 s32Ret;
    APP_U32 i;

    SAMPLE_CHECK((!pArgs || !phStereo), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pArgs->szModelPath[0]), APP_ERR_INVALID_PARAM);
    *phStereo = NULL;

    pCtx = (SDK_HAL_STEREO_S *)calloc(1, sizeof(SDK_HAL_STEREO_S));
    SAMPLE_CHECK((!pCtx), APP_ERR_MALLOC_FAILED);

    /* Zero size fields fall back to the model size: the stereo model is bound to 640x384, so defaults work when unset */
    pCtx->bGdc       = pArgs->bEnableGdc;
    pCtx->u32CalibW  = pArgs->u32CalibWidth  ? pArgs->u32CalibWidth  : SDK_HAL_STEREO_MODEL_W;
    pCtx->u32CalibH  = pArgs->u32CalibHeight ? pArgs->u32CalibHeight : SDK_HAL_STEREO_MODEL_H;
    pCtx->u32OutW    = pArgs->u32OutWidth    ? pArgs->u32OutWidth    : SDK_HAL_STEREO_MODEL_W;
    pCtx->u32OutH    = pArgs->u32OutHeight   ? pArgs->u32OutHeight   : SDK_HAL_STEREO_MODEL_H;

    s32Ret = sdk_hal_stereo_load_model(pCtx, pArgs->szModelPath);
    SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), s32Ret, EXIT);

    s32Ret = sdk_hal_stereo_engine_init(pCtx);
    SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), s32Ret, EXIT);

    /* The model-size temporary frame is always needed: it is the NPU input buffer. */
    for (i = 0; i < SDK_HAL_STEREO_EYE_NUM; i++) {
        s32Ret = sdk_hal_stereo_alloc_frame(&pCtx->stModel[i], pCtx->u32OutW, pCtx->u32OutH, "stereo_model");
        SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), s32Ret, EXIT);
    }

    if (pCtx->bGdc) {
        /* The mesh is calibrated at u32CalibW x u32CalibH; scaled frames are allocated only when the input size differs. */
        for (i = 0; i < SDK_HAL_STEREO_EYE_NUM; i++) {
            s32Ret = sdk_hal_stereo_alloc_frame(&pCtx->stCalib[i], pCtx->u32CalibW, pCtx->u32CalibH, "stereo_calib");
            SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), s32Ret, EXIT);
        }
        s32Ret = sdk_hal_stereo_gdc_init(pCtx, 0, pArgs->szLeftMesh);
        SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), s32Ret, EXIT);
        s32Ret = sdk_hal_stereo_gdc_init(pCtx, 1, pArgs->szRightMesh);
        SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), s32Ret, EXIT);
    }

    *phStereo = (STEREO_HANDLE)pCtx;
    APP_LOG("stereo setup done: gdc=%d calib=%ux%u model=%ux%u",
            pCtx->bGdc, pCtx->u32CalibW, pCtx->u32CalibH, pCtx->u32OutW, pCtx->u32OutH);
    return APP_SUCCESS;

EXIT:
    (void)sdk_hal_stereo_teardown((STEREO_HANDLE)pCtx);
    return s32Ret;
}

/**
 * @brief Destroy the stereo depth pipeline and release all resources.
 *
 * @param[in] hStereo stereo handle.
 *
 * @return APP_SUCCESS             success
 * @return APP_ERR_POINTER_INVALID handle is NULL
 *
 * @note   The release order is fixed: GDC handles -> mesh physical memory -> temporary frames -> output pool -> engine -> heap memory.
 *         GDC still holds the mesh physical address; reversing the order makes the driver access freed memory.
 * @note   This API is not idempotent; the handle is invalid after release.
 */
APP_S32 sdk_hal_stereo_teardown(STEREO_HANDLE hStereo)
{
    SDK_HAL_STEREO_S *pCtx = (SDK_HAL_STEREO_S *)hStereo;
    APP_U32 i;

    SAMPLE_CHECK((!pCtx), APP_ERR_POINTER_INVALID);

    /* GDC first, then mesh: the GDC handle still holds the mesh physical address,
     * and freeing the mesh first makes the next hardware access hit reclaimed memory */
    for (i = 0; i < SDK_HAL_STEREO_EYE_NUM; i++) {
        if (pCtx->hGdc[i]) {
            (void)AX_IVPS_GdcWorkDestroy(pCtx->hGdc[i]);
            pCtx->hGdc[i] = 0;
        }
        if (pCtx->u64MeshPhy[i] && pCtx->pMeshVir[i]) {
            (void)AX_SYS_MemFree(pCtx->u64MeshPhy[i], pCtx->pMeshVir[i]);
            pCtx->u64MeshPhy[i] = 0;
            pCtx->pMeshVir[i] = NULL;
        }
        sdk_hal_stereo_free_frame(&pCtx->stCalib[i]);
        sdk_hal_stereo_free_frame(&pCtx->stModel[i]);
    }

    if (AX_INVALID_POOLID != pCtx->poolId) {
        if (pCtx->bPoolMapped) {
            (void)AX_POOL_MunmapPool(pCtx->poolId);
        }
        (void)AX_POOL_DestroyPool(pCtx->poolId);
        pCtx->poolId = AX_INVALID_POOLID;
    }
    if (pCtx->hEngine) {
        (void)AX_ENGINE_DestroyHandle(pCtx->hEngine);
        pCtx->hEngine = NULL;
    }
    free(pCtx->pInputs);
    free(pCtx->pOutputs);
    free(pCtx->pModelData);
    free(pCtx);
    return APP_SUCCESS;
}

/**
 * @brief Scale the source frame into the temporary frame using TDP.
 *
 * Called only when the input resolution differs from the calibration size, keeping the GDC mesh valid.
 *
 * @param[in]  pSrc source NV12 frame.
 * @param[out] pDst destination frame (pre-allocated temporary frame).
 *
 * @return APP_SUCCESS         success
 * @return APP_ERR_INIT_FAILED TDP scaling failed
 *
 * @note   AX_IVPS_ASPECT_RATIO_STRETCH is always used: input and calibration sizes must align pixel by pixel,
 *         and preserving the aspect ratio adds black borders that break the mesh mapping.
 */
static APP_S32 sdk_hal_stereo_scale(const AX_VIDEO_FRAME_T *pSrc, AX_VIDEO_FRAME_T *pDst)
{
    AX_IVPS_ASPECT_RATIO_T stAspect;
    APP_S32 s32Ret;

    memset(&stAspect, 0, sizeof(stAspect));
    stAspect.eMode = AX_IVPS_ASPECT_RATIO_STRETCH;

    s32Ret = AX_IVPS_CropResizeTdp(pSrc, pDst, &stAspect);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("stereo CropResizeTdp %ux%u -> %ux%u failed, ret=0x%x",
                    pSrc->u32Width, pSrc->u32Height, pDst->u32Width, pDst->u32Height, s32Ret);
        return APP_ERR_INIT_FAILED;
    }
    return APP_SUCCESS;
}

/**
 * @brief Preprocess the left/right view images into model input format (scale / GDC undistortion).
 *
 * Internal helper called by sdk_hal_stereo_run(). Input frames are no longer referenced after this returns.
 *
 * @param[in] hStereo stereo handle; in.
 * @param[in] pLeft   left NV12 frame; in.
 * @param[in] pRight  right NV12 frame; in.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 */
static APP_S32 sdk_hal_stereo_prepare(STEREO_HANDLE hStereo,
                              const AX_VIDEO_FRAME_T *pLeft,
                              const AX_VIDEO_FRAME_T *pRight)
{
    SDK_HAL_STEREO_S *pCtx = (SDK_HAL_STEREO_S *)hStereo;
    const AX_VIDEO_FRAME_T *pEye[SDK_HAL_STEREO_EYE_NUM];
    APP_U32 i;
    APP_S32 s32Ret;

    SAMPLE_CHECK((!pCtx || !pLeft || !pRight), APP_ERR_POINTER_INVALID);
    pEye[0] = pLeft;
    pEye[1] = pRight;

    /* Convert the left/right views to model input format (640x384 NV12).
     * VIN frames are no longer referenced after the loop, so the caller may return the original frames afterwards. */
    for (i = 0; i < SDK_HAL_STEREO_EYE_NUM; i++) {
        if (pCtx->bGdc) {
            const AX_VIDEO_FRAME_T *pCalibSrc = pEye[i];

            if (pEye[i]->u32Width != pCtx->u32CalibW || pEye[i]->u32Height != pCtx->u32CalibH) {
                s32Ret = sdk_hal_stereo_scale(pEye[i], &pCtx->stCalib[i]);
                SAMPLE_CHECK((APP_SUCCESS != s32Ret), s32Ret);
                pCalibSrc = &pCtx->stCalib[i];
            }
            s32Ret = AX_IVPS_GdcWorkRun(pCtx->hGdc[i], pCalibSrc, &pCtx->stModel[i]);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_ERR("stereo GDC run failed, eye=%u ret=0x%x", i, s32Ret);
                return APP_ERR_INIT_FAILED;
            }
        } else {
            s32Ret = sdk_hal_stereo_scale(pEye[i], &pCtx->stModel[i]);
            SAMPLE_CHECK((APP_SUCCESS != s32Ret), s32Ret);
        }
    }

    return APP_SUCCESS;
}

/**
 * @brief Run NPU inference on the preprocessed left/right frames.
 *
 * Internal helper called by sdk_hal_stereo_run(); each inference allocates one output POOL block
 * and the caller returns it via sdk_hal_stereo_release().
 *
 * @param[in]  hStereo stereo handle; in.
 * @param[out] pResult disparity result; out.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 */
static APP_S32 sdk_hal_stereo_infer(STEREO_HANDLE hStereo, SDK_HAL_STEREO_RESULT_S *pResult)
{
    SDK_HAL_STEREO_S *pCtx = (SDK_HAL_STEREO_S *)hStereo;
    APP_SIZE_T u32OutTotal = 0;
    APP_SIZE_T u32Offset = 0;
    AX_BLK   nBlock = AX_INVALID_BLOCKID;
    APP_VOID *pBaseVir = NULL;
    APP_U64   u64BasePhy = 0;
    APP_U32   i;
    APP_S32   s32Ret;

    SAMPLE_CHECK((!pCtx || !pResult), APP_ERR_POINTER_INVALID);
    memset(pResult, 0, sizeof(*pResult));

    /* 1. Bind model inputs directly to the preprocessed frames. */
    for (i = 0; i < SDK_HAL_STEREO_EYE_NUM; i++) {
        pCtx->pInputs[i].pVirAddr = (APP_VOID *)pCtx->stModel[i].u64VirAddr[0];
        pCtx->pInputs[i].phyAddr  = pCtx->stModel[i].u64PhyAddr[0];
        pCtx->pInputs[i].nSize    = pCtx->pIoInfo->pInputs[i].nSize;
        pCtx->pInputs[i].pStride  = NULL;
        pCtx->pInputs[i].nStrideSize = 0;
    }

    /* 2. One POOL block carries all output tensors; tensors are 128-byte aligned within it.
     * The model may report any number of outputs, so the running offset is recomputed while
     * binding instead of being kept in a fixed-size array. */
    for (i = 0; i < pCtx->pIoInfo->nOutputSize; i++) {
        u32OutTotal += ALIGN_UP_128((APP_U32)pCtx->pIoInfo->pOutputs[i].nSize);
    }
    nBlock = AX_POOL_GetBlock(pCtx->poolId, (APP_U32)u32OutTotal, NULL);
    if (AX_INVALID_BLOCKID == nBlock) {
        APP_LOG_ERR("stereo AX_POOL_GetBlock(%u) failed", (APP_U32)u32OutTotal);
        return APP_ERR_MALLOC_FAILED;
    }
    pBaseVir = AX_POOL_GetBlockVirAddr(nBlock);
    if (!pBaseVir) {
        (void)AX_POOL_ReleaseBlock(nBlock);
        return APP_ERR_MALLOC_FAILED;
    }
    u64BasePhy = AX_POOL_Handle2PhysAddr(nBlock);
    (void)AX_SYS_MinvalidateCache(u64BasePhy, pBaseVir, (APP_U32)u32OutTotal);

    for (i = 0; i < pCtx->pIoInfo->nOutputSize; i++) {
        pCtx->pOutputs[i].pVirAddr = (APP_VOID *)((APP_U8 *)pBaseVir + u32Offset);
        pCtx->pOutputs[i].phyAddr  = u64BasePhy + u32Offset;
        pCtx->pOutputs[i].nSize    = pCtx->pIoInfo->pOutputs[i].nSize;
        pCtx->pOutputs[i].pStride  = NULL;
        pCtx->pOutputs[i].nStrideSize = 0;
        u32Offset += ALIGN_UP_128((APP_U32)pCtx->pOutputs[i].nSize);
    }

    s32Ret = AX_ENGINE_RunSync(pCtx->hEngine, &pCtx->stIo);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("stereo AX_ENGINE_RunSync failed, ret=0x%x", s32Ret);
        (void)AX_POOL_ReleaseBlock(nBlock);
        return APP_ERR_INIT_FAILED;
    }
    /* The pool is CACHED, so after the NPU writes via DMA the CPU cache still holds stale data;
     * each tensor must be invalidated to read the real results */
    for (i = 0; i < pCtx->pIoInfo->nOutputSize; i++) {
        (void)AX_SYS_MinvalidateCache(pCtx->pOutputs[i].phyAddr, pCtx->pOutputs[i].pVirAddr,
                                      (APP_U32)pCtx->pOutputs[i].nSize);
    }

    pResult->u32Width    = pCtx->u32OutW;
    pResult->u32Height   = pCtx->u32OutH;
    pResult->pDisparity  = (const APP_F32 *)pCtx->pOutputs[0].pVirAddr;
    pResult->u32DisparityBytes = (APP_U32)pCtx->pOutputs[0].nSize;
    if (pCtx->pIoInfo->nOutputSize > 1) {
        pResult->pConfidence      = pCtx->pOutputs[1].pVirAddr;
        pResult->u32ConfidenceBytes = (APP_U32)pCtx->pOutputs[1].nSize;
    }
    pResult->nBlockId = nBlock;
    return APP_SUCCESS;
}

/**
 * @brief Run one stereo inference (scale/undistort, then NPU inference).
 *
 * @param[in]  hStereo stereo handle.
 * @param[in]  pLeft   left NV12 frame.
 * @param[in]  pRight  right NV12 frame.
 * @param[out] pResult disparity result; call sdk_hal_stereo_release() when done.
 *
 * @return APP_SUCCESS             success
 * @return APP_ERR_POINTER_INVALID input pointer is NULL
 * @return APP_ERR_*               preprocess or inference failed
 *
 * @note   Input frames are not referenced after prepare returns, so the caller may return the VIN frames right after that.
 * @note   The result block occupies the output pool; repeated calls without release gradually drain the pool.
 */
APP_S32 sdk_hal_stereo_run(STEREO_HANDLE hStereo,
                          const SDK_HAL_VIDEO_FRAME_S *pLeft,
                          const SDK_HAL_VIDEO_FRAME_S *pRight,
                          SDK_HAL_STEREO_RESULT_S *pResult)
{
    AX_VIDEO_FRAME_T stLeft;
    AX_VIDEO_FRAME_T stRight;
    APP_S32 s32Ret;

    SAMPLE_CHECK((!pLeft || !pRight), APP_ERR_POINTER_INVALID);
    sdk_hal_frame_toAx(pLeft, &stLeft);
    sdk_hal_frame_toAx(pRight, &stRight);

    s32Ret = sdk_hal_stereo_prepare(hStereo, &stLeft, &stRight);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), s32Ret);

    return sdk_hal_stereo_infer(hStereo, pResult);
}

/**
 * @brief Return the output pool block held by one inference.
 *
 * @param[in] hStereo stereo handle (currently unused; kept to match the run API shape).
 * @param[in] pResult result structure returned by run.
 *
 * @return APP_SUCCESS             success
 * @return APP_ERR_POINTER_INVALID result pointer is NULL
 *
 * @note   Idempotent: nBlockId is set to AX_INVALID_BLOCKID immediately, so repeated calls do not double free.
 */
APP_S32 sdk_hal_stereo_release(STEREO_HANDLE hStereo, SDK_HAL_STEREO_RESULT_S *pResult)
{
    (void)hStereo;
    SAMPLE_CHECK((!pResult), APP_ERR_POINTER_INVALID);

    if (AX_INVALID_BLOCKID != pResult->nBlockId) {
        (void)AX_POOL_ReleaseBlock(pResult->nBlockId);
    }
    memset(pResult, 0, sizeof(*pResult));
    pResult->nBlockId = AX_INVALID_BLOCKID;
    return APP_SUCCESS;
}

#else /* !SDK_HAL_HAS_STEREO */

/* No GDC Work / stereo component on this platform: keep the API linkable and let L2
 * treat the feature as unsupported. */
APP_S32 sdk_hal_stereo_setup(const SDK_HAL_STEREO_SETUP_ARGS_S *pArgs, STEREO_HANDLE *phStereo)
{
    (void)pArgs;
    SAMPLE_CHECK((!phStereo), APP_ERR_POINTER_INVALID);
    *phStereo = NULL;
    return APP_ERR_NOT_SUPPORT;
}

APP_S32 sdk_hal_stereo_teardown(STEREO_HANDLE hStereo)
{
    (void)hStereo;
    return APP_SUCCESS;
}

APP_S32 sdk_hal_stereo_run(STEREO_HANDLE hStereo, const SDK_HAL_VIDEO_FRAME_S *pLeft,
                          const SDK_HAL_VIDEO_FRAME_S *pRight, SDK_HAL_STEREO_RESULT_S *pResult)
{
    (void)hStereo;
    (void)pLeft;
    (void)pRight;
    (void)pResult;
    return APP_ERR_NOT_SUPPORT;
}

APP_S32 sdk_hal_stereo_release(STEREO_HANDLE hStereo, SDK_HAL_STEREO_RESULT_S *pResult)
{
    (void)hStereo;
    (void)pResult;
    return APP_SUCCESS;
}

#endif /* SDK_HAL_HAS_STEREO */
