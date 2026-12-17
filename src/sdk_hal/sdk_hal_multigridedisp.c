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
 * @file    sdk_hal_multigridedisp.c
 * @brief   L3 SDK adaptation layer - multi-grid display implementation.
 *
 * Reference implementation: msp/sample/multi_cam_uvc (IvpsMosaic::Compose + init_nv12_frame).
 *
 * Mechanism: maintain N rotating NV12 canvases in contiguous memory. When processing tile i, copy the
 * canvas frame descriptor, offset PhyAddr/VirAddr to the tile origin, and shrink the width/height to the tile size,
 * then pass it as the destination frame to the IVPS crop-resize call; one call thus does
 * "scale + place into the tile".
 *
 * The runtime context is owned by this module and referenced through MULTIGRIDEDISP_HANDLE,
 * so the service has no lifetime coupling with any other L3 handle.
 *
 * Key design points:
 * - The canvas must come from a VB pool and carry a valid BlkId; otherwise VENC cannot return the frame after encoding;
 * - The canvas is pre-filled with NV12 black (Y=0, UV=128), so unwritten tiles show no green band;
 * - Composition is synchronous; the result can be sent to encoding on return with no extra completion callback.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "sdk_hal_multigridedisp.h"
#include "com_bitmap_gen.h"
#include "sdk_hal_internal.h"
#include "ax_ivps_api.h"

#include "ax_sys_api.h"
#include "ax_pool_type.h"
#include "platform.h"

/*==============================================================================
 * Module-internal state structures (not exposed to L2)
 *============================================================================*/

#define SDK_HAL_MULTIGRIDEDISP_OSD_GROUP_MAX   2   /* Tile ids + dynamic labels. */

/**
 * @brief Runtime state of one OSD group.
 */
typedef struct {
    APP_BOOL                     bUsed;
    SDK_HAL_MULTIGRIDEDISP_OSD_CFG_S stCfg;
    APP_U32                      u32AllocSize;
    APP_U32                      u32PackedSize;   /* Scratch size of the 1bpp render buffer */
    APP_U8                      *pPacked;         /* Reused per text update, no per-frame allocation */
    APP_U64                      au64Phy[SDK_HAL_MULTIGRIDEDISP_MAX_TILE_NUM];
    APP_U8                      *apVir[SDK_HAL_MULTIGRIDEDISP_MAX_TILE_NUM];
    AX_OSD_BMP_ATTR_T            astBmp[SDK_HAL_MULTIGRIDEDISP_MAX_TILE_NUM];
} SDK_HAL_MULTIGRIDEDISP_OSD_GROUP_S;

/**
 * @brief Multi-camera composition runtime context.
 *
 * Owned by this module; MULTIGRIDEDISP_HANDLE points at it. Callers release it
 * with sdk_hal_multigridedisp_teardown() before their own IVPS teardown.
 */
typedef struct SDK_HAL_MULTIGRIDEDISP_CTX_S {
    SDK_HAL_MULTIGRIDEDISP_CFG_S stCfg;
    APP_BOOL                  bInited;
    APP_U32                   u32CanvasIndex;                          /* Rotation cursor pointing to the canvas writable this time */
    APP_U32                   u32CanvasCount;
    AX_POOL                  u32CanvasPool;                           /* VB pool the canvases come from; VENC uses it to return frames */
    APP_U64                   au64CanvasBlk[SDK_HAL_MULTIGRIDEDISP_CANVAS_MAX];   /* Pool block ID for each canvas */
    APP_U64                   au64CanvasSpan[SDK_HAL_MULTIGRIDEDISP_CANVAS_MAX];
    SDK_HAL_VIDEO_FRAME_S    astCanvas[SDK_HAL_MULTIGRIDEDISP_CANVAS_MAX];
    APP_U32                   u32OsdGroupNum;
    SDK_HAL_MULTIGRIDEDISP_OSD_GROUP_S astOsdGroup[SDK_HAL_MULTIGRIDEDISP_OSD_GROUP_MAX];
} SDK_HAL_MULTIGRIDEDISP_CTX_S;


/*==============================================================================
 * Public APIs
 *============================================================================*/
/**
 * @brief  Allocate the rotating canvases and initialize the composition service.
 *
 * @param[in]  pCfg    Layout configuration.
 * @param[out] pHandle Multi-grid display handle; NULL on failure.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input parameter pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Invalid size / column count / tile count
 * @return APP_ERR_MALLOC_FAILED   Context, pool, or pool block allocation failed
 *
 * @note   Failure paths release any pool blocks and pool allocated so far, leaving no half-initialized state.
 * @note   The caller must ensure the canvas size matches the tile layout (width = columns * tile width);
 *         this function does not validate divisibility, and an inconsistent config shows up as a misaligned image.
 */
APP_S32 sdk_hal_multigridedisp_setup(const SDK_HAL_MULTIGRIDEDISP_CFG_S *pCfg, MULTIGRIDEDISP_HANDLE *pHandle)
{
    SDK_HAL_MULTIGRIDEDISP_CTX_S   *pCtx        = NULL;
    APP_U32 u32FrameSize;
    APP_U32 u32CanvasSpan;
    APP_U32 i;

    SAMPLE_CHECK((!pHandle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pCfg), APP_ERR_POINTER_INVALID);
    *pHandle = NULL;
    SAMPLE_CHECK((0 == pCfg->u32CanvasWidth || 0 == pCfg->u32CanvasHeight), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((0 == pCfg->u32TileWidth || 0 == pCfg->u32TileHeight), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((0 == pCfg->u32Columns), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((0 == pCfg->u32TileCount || pCfg->u32TileCount > SDK_HAL_MULTIGRIDEDISP_MAX_TILE_NUM),
                 APP_ERR_INVALID_PARAM);
    pCtx = (SDK_HAL_MULTIGRIDEDISP_CTX_S *)malloc(sizeof(*pCtx));
    SAMPLE_CHECK((!pCtx), APP_ERR_MALLOC_FAILED);
    memset(pCtx, 0, sizeof(*pCtx));

    pCtx->stCfg = *pCfg;
    pCtx->u32CanvasCount = (0 == pCfg->u32CanvasCount) ? SDK_HAL_MULTIGRIDEDISP_CANVAS_MAX : pCfg->u32CanvasCount;
    if (pCtx->u32CanvasCount < SDK_HAL_MULTIGRIDEDISP_CANVAS_MIN) {
        pCtx->u32CanvasCount = SDK_HAL_MULTIGRIDEDISP_CANVAS_MIN;
    }
    if (pCtx->u32CanvasCount > SDK_HAL_MULTIGRIDEDISP_CANVAS_MAX) {
        pCtx->u32CanvasCount = SDK_HAL_MULTIGRIDEDISP_CANVAS_MAX;
    }

    /* One canvas = NV12 data of canvasWidth * canvasHeight.
     * The span is aligned to 64KB so each canvas starts on a fresh alignment boundary, easing hardware access and cache operations. */
    u32FrameSize  = pCfg->u32CanvasWidth * pCfg->u32CanvasHeight * 3 / 2;
    u32CanvasSpan = ALIGN_UP(u32FrameSize, 65536);

    /* The composition canvas must come from a real VB pool and carry a valid u32BlkId: after encoding, VENC returns the input frame
     * to the pool, whereas a plain AX_SYS_MemAlloc buffer (blkId 0) makes the return fail and prints
     *     "Get poolid fail!BlockId :0x0 invalid!"
     * once per composed frame, exactly at the VENC4 frame rate - which is what the board syslog shows.
     * Reference: the canvas pool in multi_cam_uvc main.cpp. */
    {
        AX_POOL_CONFIG_T stPoolCfg;

        memset(&stPoolCfg, 0, sizeof(stPoolCfg));
        /* MetaSize must not be zero: the AX615 pool driver ioremaps the metadata area unconditionally,
         * and a zero length makes that mapping fail, so CreatePool fails even with plenty of CMM free.
         * 4KB matches COMMON_SYS_CalcPool and the vendor samples. */
        stPoolCfg.MetaSize  = 4 * 1024;
        stPoolCfg.BlkSize   = u32CanvasSpan;
        stPoolCfg.BlkCnt    = pCtx->u32CanvasCount;
        stPoolCfg.CacheMode = SDK_HAL_POOL_CACHE_NONCACHE;
        strncpy((APP_CHAR *)stPoolCfg.PartitionName, "anonymous", sizeof(stPoolCfg.PartitionName) - 1);
        strncpy((APP_CHAR *)stPoolCfg.PoolName, "flex_vision_griddisp_canvas", sizeof(stPoolCfg.PoolName) - 1);

        pCtx->u32CanvasPool = AX_POOL_CreatePool(&stPoolCfg);
        if (AX_INVALID_POOLID == pCtx->u32CanvasPool) {
            APP_LOG_ERR("griddisp: AX_POOL_CreatePool failed (blk %u x %u)",
                        u32CanvasSpan, pCtx->u32CanvasCount);
            free(pCtx);
            return APP_ERR_MALLOC_FAILED;
        }
    }

    for (i = 0; i < pCtx->u32CanvasCount; i++) {
        AX_BLK   block;
        APP_U64   u64Phy;
        APP_VOID *pVir;
        SDK_HAL_VIDEO_FRAME_S *pFrame = &pCtx->astCanvas[i];
        const APP_U32 u32LumaSize = pCfg->u32CanvasWidth * pCfg->u32CanvasHeight;

        block = AX_POOL_GetBlock(pCtx->u32CanvasPool, u32CanvasSpan, NULL);
        if (AX_INVALID_BLOCKID == block) {
            APP_LOG_ERR("griddisp: AX_POOL_GetBlock %u failed", i);
            while (i > 0) {
                i--;
                (void)AX_POOL_ReleaseBlock(pCtx->au64CanvasBlk[i]);
                pCtx->au64CanvasBlk[i] = AX_INVALID_BLOCKID;
            }
            (void)AX_POOL_DestroyPool(pCtx->u32CanvasPool);
            pCtx->u32CanvasPool = AX_INVALID_POOLID;
            free(pCtx);
            return APP_ERR_MALLOC_FAILED;
        }

        u64Phy = AX_POOL_Handle2PhysAddr(block);
        pVir   = AX_POOL_GetBlockVirAddr(block);
        if (0 == u64Phy || !pVir) {
            APP_LOG_ERR("griddisp: canvas block %u map failed", i);
            (void)AX_POOL_ReleaseBlock(block);
            (void)AX_POOL_DestroyPool(pCtx->u32CanvasPool);
            pCtx->u32CanvasPool = AX_INVALID_POOLID;
            free(pCtx);
            return APP_ERR_INIT_FAILED;
        }

        pCtx->au64CanvasBlk[i]  = block;
        pCtx->au64CanvasSpan[i] = u32CanvasSpan;

        /* Build the NV12 frame descriptor on the raw canvas buffer: the UV plane follows the Y plane,
         * and both planes use the luma stride (stride == width in this configuration). */
        memset(pFrame, 0, sizeof(*pFrame));
        pFrame->u32Width       = pCfg->u32CanvasWidth;
        pFrame->u32Height      = pCfg->u32CanvasHeight;
        pFrame->u32PicStride[0] = pCfg->u32CanvasWidth;
        pFrame->u32PicStride[1] = pCfg->u32CanvasWidth;
        pFrame->u32FrameSize    = u32FrameSize;
        pFrame->eImgFormat      = SDK_HAL_PIXEL_FORMAT_YUV420_SEMIPLANAR;
        pFrame->stCompressInfo.enCompressMode = SDK_HAL_COMPRESS_MODE_NONE;
        pFrame->u64PhyAddr[0] = u64Phy;
        pFrame->u64PhyAddr[1] = u64Phy + (APP_U64)u32LumaSize;
        pFrame->u64VirAddr[0] = (APP_U64)(uintptr_t)pVir;
        pFrame->u64VirAddr[1] = (APP_U64)(uintptr_t)pVir + (APP_U64)u32LumaSize;
        /* Hand the owning block ID to the encoder so it can return the frame to the pool after encoding */
        pFrame->u32BlkId[0]   = block;

        /* Pre-fill true NV12 black: Y = 0, U = V = 128. A plain memset(0) would make U = V = 0,
         * which decodes as green - this is the cause of the green edges on unwritten canvas areas.
         * Only areas without an input tile keep this color; the canvas size is determined by the L2 layer
         * media_cfg_griddisp_init() based on the number of tiles actually used. */
        memset(pVir, 0, u32LumaSize);
        memset((APP_U8 *)pVir + u32LumaSize, 128, u32FrameSize - u32LumaSize);
        AX_SYS_MflushCache(u64Phy, pVir, u32FrameSize);
    }

    pCtx->u32CanvasIndex = 0;
    pCtx->bInited = APP_TRUE;
    *pHandle = (MULTIGRIDEDISP_HANDLE)pCtx;

    APP_LOG("griddisp: %u canvas x %ux%u (tile %ux%u, %u cols, %u tiles)",
            pCtx->u32CanvasCount, pCfg->u32CanvasWidth, pCfg->u32CanvasHeight,
            pCfg->u32TileWidth, pCfg->u32TileHeight, pCfg->u32Columns, pCfg->u32TileCount);
    return APP_SUCCESS;
}

/**
 * @brief  Scale each source frame into its own tile and return the composed canvas.
 *
 * @param[in]  handle IVPS handle.
 * @param[in]  pstSrc      Source frame array; each element corresponds to one tile.
 * @param[in]  u32Num      Number of source frames.
 * @param[out] pstCanvas   Composed canvas; can be sent to VENC directly after return.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input parameter pointer is NULL or the service is not initialized
 * @return APP_ERR_INVALID_PARAM   Number of valid source frames is 0
 * @return SDK error code          AX_IVPS_CropResizeTdp failed
 *
 * @note   Not thread-safe: the rotation cursor is shared state, so concurrent calls from multiple threads interleave on the same canvas.
 * @note   If one scale fails the function returns immediately; already written tiles are not rolled back and the caller must not use that canvas.
 */
APP_S32 sdk_hal_multigridedisp_compose(MULTIGRIDEDISP_HANDLE handle, const SDK_HAL_VIDEO_FRAME_S *pstSrc[],
                                  APP_U32 u32Num, SDK_HAL_VIDEO_FRAME_S *pstCanvas)
{
    SDK_HAL_MULTIGRIDEDISP_CTX_S *pCtx = (SDK_HAL_MULTIGRIDEDISP_CTX_S *)handle;
    SDK_HAL_VIDEO_FRAME_S *pCurrent = NULL;
    APP_U32 u32Count;
    APP_U32 i;

    SAMPLE_CHECK((!pCtx || !pCtx->bInited), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstSrc || !pstCanvas), APP_ERR_POINTER_INVALID);

    u32Count = (u32Num < pCtx->stCfg.u32TileCount) ? u32Num : pCtx->stCfg.u32TileCount;
    SAMPLE_CHECK((0 == u32Count), APP_ERR_INVALID_PARAM);

    /* Rotation cursor: increment then pick a block so this write does not hit the block handed to the encoder last time */
    pCtx->u32CanvasIndex = (pCtx->u32CanvasIndex + 1) % pCtx->u32CanvasCount;
    pCurrent = &pCtx->astCanvas[pCtx->u32CanvasIndex];

    for (i = 0; i < u32Count; i++) {
        const SDK_HAL_VIDEO_FRAME_S *pstSrcFrame = pstSrc[i];
        AX_VIDEO_FRAME_T stSrcAx;
        AX_VIDEO_FRAME_T stTile;
        const APP_U32 u32X = (i % pCtx->stCfg.u32Columns) * pCtx->stCfg.u32TileWidth;
        const APP_U32 u32Y = (i / pCtx->stCfg.u32Columns) * pCtx->stCfg.u32TileHeight;
        APP_S32 s32Ret;

        if (!pstSrcFrame) {
            continue;
        }

        /* 1) Point the destination frame at this tile inside the canvas: shrink the width to the tile size and offset the address to the tile origin.
         *    Note the UV plane is offset by y/2 because NV12 chroma is 2x2 downsampled. */
        sdk_hal_frame_toAx(pCurrent, &stTile);
        stTile.u32Width  = pCtx->stCfg.u32TileWidth;
        stTile.u32Height = pCtx->stCfg.u32TileHeight;
        /* Match the reference implementation: the tile u32FrameSize keeps the whole canvas size
         * (in multi_cam_uvc, tile.u32FrameSize = canvas frameSize) rather than the tile's own byte count. */
        stTile.u32FrameSize = pCurrent->u32FrameSize;
        stTile.u64PhyAddr[0] = pCurrent->u64PhyAddr[0] + (APP_U64)u32Y * pCurrent->u32PicStride[0] + u32X;
        stTile.u64PhyAddr[1] = pCurrent->u64PhyAddr[1] + (APP_U64)(u32Y / 2) * pCurrent->u32PicStride[1] + u32X;
        stTile.u64VirAddr[0] = pCurrent->u64VirAddr[0] + (APP_U64)u32Y * pCurrent->u32PicStride[0] + u32X;
        stTile.u64VirAddr[1] = pCurrent->u64VirAddr[1] + (APP_U64)(u32Y / 2) * pCurrent->u32PicStride[1] + u32X;

        /* 2) One call performs both scaling and placement; failures are logged only for the first 5 times to avoid per-frame log spam */
#if defined(PLATFORM_AX615) || defined(PLATFORM_AX637)
        /* AX615/AX637 do not export the TDP variant; the VPP variant takes the resize attributes wrapper. */
        AX_IVPS_CROP_RESIZE_ATTR_T stResizeAttr;
        memset(&stResizeAttr, 0, sizeof(stResizeAttr));
        stResizeAttr.tAspectRatio.eMode = pCtx->stCfg.bStretchAspect ? AX_IVPS_ASPECT_RATIO_STRETCH
                                                                     : AX_IVPS_ASPECT_RATIO_AUTO;
        sdk_hal_frame_toAx(pstSrcFrame, &stSrcAx);
        s32Ret = AX_IVPS_CropResizeVpp(&stSrcAx, &stTile, &stResizeAttr);
#else
        AX_IVPS_ASPECT_RATIO_T stAspect;
        memset(&stAspect, 0, sizeof(stAspect));
        stAspect.eMode = pCtx->stCfg.bStretchAspect ? AX_IVPS_ASPECT_RATIO_STRETCH
                                                    : AX_IVPS_ASPECT_RATIO_AUTO;
        sdk_hal_frame_toAx(pstSrcFrame, &stSrcAx);
        s32Ret = AX_IVPS_CropResizeTdp(&stSrcAx, &stTile, &stAspect);
#endif
        if (APP_SUCCESS != s32Ret) {
            static APP_U32 s_u32LogCnt = 0;
            if (s_u32LogCnt < 5) {
                APP_LOG_ERR("griddisp: AX_IVPS_CropResizeTdp tile%u failed, ret=0x%x", i, s32Ret);
                s_u32LogCnt++;
            }
            return s32Ret;
        }
    }

    *pstCanvas = *pCurrent;
    return APP_SUCCESS;
}

/*==============================================================================
 * OSD groups
 *
 * The composer used to allocate the OSD canvases and call AX_IVPS_DrawOsdTdp from
 * the L2 thread, which forced media_thread_base.c to include ax_sys_api.h. The
 * whole lifecycle now lives here: L2 only supplies text and asks for one draw.
 *============================================================================*/

/**
 * @brief Draw the OSD bitmaps onto a canvas.
 *
 * @note  The SDKs spell the same call differently: AX650 has AX_IVPS_DrawOsdTdp without an
 *        engine argument, AX615/AX637 take the engine explicitly. The alias lives here so
 *        the rest of this file stays platform-neutral.
 */
static APP_S32 sdk_hal_multigridedisp_drawOsdTdp(const AX_VIDEO_FRAME_T *pstFrame,
                                            const AX_OSD_BMP_ATTR_T arrBmp[], APP_U32 u32Num)
{
#if defined(PLATFORM_AX650)
    return AX_IVPS_DrawOsdTdp(pstFrame, arrBmp, u32Num);
#else
    return AX_IVPS_DrawOsd(AX_IVPS_ENGINE_TDP, pstFrame, arrBmp, u32Num);
#endif
}

/**
 * @brief Release every canvas and the scratch buffer of one OSD group.
 */
static APP_VOID sdk_hal_multigridedisp_osd_group_free(SDK_HAL_MULTIGRIDEDISP_OSD_GROUP_S *pGroup)
{
    APP_U32 i;

    for (i = 0; i < SDK_HAL_MULTIGRIDEDISP_MAX_TILE_NUM; i++) {
        if (pGroup->au64Phy[i] && pGroup->apVir[i]) {
            (void)AX_SYS_MemFree(pGroup->au64Phy[i], pGroup->apVir[i]);
        }
        pGroup->au64Phy[i] = 0;
        pGroup->apVir[i] = NULL;
        memset(&pGroup->astBmp[i], 0, sizeof(pGroup->astBmp[i]));
    }
    if (pGroup->pPacked) {
        free(pGroup->pPacked);
        pGroup->pPacked = NULL;
    }
    memset(&pGroup->stCfg, 0, sizeof(pGroup->stCfg));
    pGroup->u32AllocSize  = 0;
    pGroup->u32PackedSize = 0;
    pGroup->bUsed         = APP_FALSE;
}

APP_S32 sdk_hal_multigridedisp_osd_add(MULTIGRIDEDISP_HANDLE handle,
                                   const SDK_HAL_MULTIGRIDEDISP_OSD_CFG_S *pCfg, APP_U32 *pOsdId)
{
    SDK_HAL_MULTIGRIDEDISP_CTX_S *pCtx = (SDK_HAL_MULTIGRIDEDISP_CTX_S *)handle;
    SDK_HAL_MULTIGRIDEDISP_OSD_GROUP_S *pGroup  = NULL;
    APP_U32 u32Idx;
    APP_U32 u32Tile;
    APP_S32 s32Ret = APP_ERR_MALLOC_FAILED;

    SAMPLE_CHECK((!pCtx || !pCfg || !pOsdId), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pCtx->bInited), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((0 == pCfg->u32Width || 0 == pCfg->u32Height), APP_ERR_INVALID_PARAM);

    for (u32Idx = 0; u32Idx < SDK_HAL_MULTIGRIDEDISP_OSD_GROUP_MAX; u32Idx++) {
        if (!pCtx->astOsdGroup[u32Idx].bUsed) {
            break;
        }
    }
    SAMPLE_CHECK((u32Idx >= SDK_HAL_MULTIGRIDEDISP_OSD_GROUP_MAX), APP_ERR_INVALID_PARAM);

    pGroup = &pCtx->astOsdGroup[u32Idx];
    memset(pGroup, 0, sizeof(*pGroup));
    pGroup->stCfg        = *pCfg;
    pGroup->u32AllocSize = (pCfg->u32Width * pCfg->u32Height * 4u + 63u) & ~63u;
    pGroup->u32PackedSize = (pCfg->u32Width * pCfg->u32Height + 7u) / 8u;
    pGroup->pPacked      = (APP_U8 *)malloc(pGroup->u32PackedSize);
    SAMPLE_CHECK_GOTO((!pGroup->pPacked), APP_ERR_MALLOC_FAILED, FAIL);

    for (u32Tile = 0; u32Tile < pCtx->stCfg.u32TileCount && u32Tile < SDK_HAL_MULTIGRIDEDISP_MAX_TILE_NUM;
         u32Tile++) {
        APP_U64   u64Phy = 0;
        APP_VOID *pVir   = NULL;

        s32Ret = AX_SYS_MemAlloc(&u64Phy, &pVir, pGroup->u32AllocSize, 64,
                                 (const APP_S8 *)"grid_osd");
        SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), APP_ERR_MALLOC_FAILED, FAIL);
        memset(pVir, 0, pGroup->u32AllocSize);

        pGroup->au64Phy[u32Tile] = u64Phy;
        pGroup->apVir[u32Tile]   = (APP_U8 *)pVir;

        pGroup->astBmp[u32Tile].u16Alpha      = 255;
        pGroup->astBmp[u32Tile].enRgbFormat   = AX_FORMAT_ARGB8888;
        pGroup->astBmp[u32Tile].pBitmap       = (APP_U8 *)pVir;
        pGroup->astBmp[u32Tile].u64PhyAddr    = u64Phy;
        pGroup->astBmp[u32Tile].u32BmpWidth   = pCfg->u32Width;
        pGroup->astBmp[u32Tile].u32BmpHeight  = pCfg->u32Height;
        if (pCtx->stCfg.u32Columns > 0) {
            pGroup->astBmp[u32Tile].u32DstXoffset =
                (u32Tile % pCtx->stCfg.u32Columns) * pCtx->stCfg.u32TileWidth + pCfg->u32PosX;
            pGroup->astBmp[u32Tile].u32DstYoffset =
                (u32Tile / pCtx->stCfg.u32Columns) * pCtx->stCfg.u32TileHeight + pCfg->u32PosY;
        }
    }

    pGroup->bUsed = APP_TRUE;
    pCtx->u32OsdGroupNum++;
    *pOsdId = u32Idx;

    APP_LOG("griddisp OSD: group %u, %ux%u, %u tiles (pos %u,%u)",
            u32Idx, pCfg->u32Width, pCfg->u32Height,
            pCtx->stCfg.u32TileCount, pCfg->u32PosX, pCfg->u32PosY);
    return APP_SUCCESS;

FAIL:
    sdk_hal_multigridedisp_osd_group_free(pGroup);
    return s32Ret;
}

APP_S32 sdk_hal_multigridedisp_osd_set_text(MULTIGRIDEDISP_HANDLE handle, APP_U32 u32OsdId,
                                        APP_U32 u32TileIdx, const APP_CHAR *pText)
{
    SDK_HAL_MULTIGRIDEDISP_CTX_S       *pCtx = (SDK_HAL_MULTIGRIDEDISP_CTX_S *)handle;
    SDK_HAL_MULTIGRIDEDISP_OSD_GROUP_S *pGroup      = NULL;
    COM_BITMAP_GEN_ATTR_S           stAttr;
    APP_U32 *pArgb;
    APP_U32  u32Pixels;
    APP_U32  p;

    SAMPLE_CHECK((!pCtx || !pText), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pCtx->bInited), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((u32OsdId >= SDK_HAL_MULTIGRIDEDISP_OSD_GROUP_MAX), APP_ERR_INVALID_PARAM);

    pGroup = &pCtx->astOsdGroup[u32OsdId];
    SAMPLE_CHECK((!pGroup->bUsed), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((u32TileIdx >= pCtx->stCfg.u32TileCount ||
                  u32TileIdx >= SDK_HAL_MULTIGRIDEDISP_MAX_TILE_NUM), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((!pGroup->apVir[u32TileIdx]), APP_ERR_INVALID_PARAM);

    u32Pixels = pGroup->stCfg.u32Width * pGroup->stCfg.u32Height;
    pArgb     = (APP_U32 *)pGroup->apVir[u32TileIdx];

    if ('\0' == pText[0]) {
        memset(pArgb, 0, pGroup->u32AllocSize);
    } else {
        memset(&stAttr, 0, sizeof(stAttr));
        stAttr.eType         = COM_BITMAP_GEN_TYPE_TEXT;
        stAttr.eAlign        = COM_BITMAP_GEN_ALIGN_LEFT_TOP;
        stAttr.u32OsdWidth   = pGroup->stCfg.u32Width;
        stAttr.u32OsdHeight  = pGroup->stCfg.u32Height;
        stAttr.s32StartX     = pGroup->stCfg.s32GlyphX;
        stAttr.s32StartY     = pGroup->stCfg.s32GlyphY;
        stAttr.u32FontSize   = pGroup->stCfg.u32FontSize;
        snprintf(stAttr.szText, sizeof(stAttr.szText), "%s", pText);

        if (APP_SUCCESS != com_bitmap_gen_fromtype(&stAttr, pGroup->pPacked,
                                                   pGroup->u32PackedSize, NULL)) {
            return APP_ERR_INVALID_PARAM;
        }

        /* 1bpp -> ARGB8888: set = opaque white, clear = transparent. */
        for (p = 0; p < u32Pixels; p++) {
            pArgb[p] = (pGroup->pPacked[p >> 3] & (1u << (p & 7u))) ? 0xFFFFFFFFu : 0u;
        }
    }

    (void)AX_SYS_MflushCache(pGroup->au64Phy[u32TileIdx], pGroup->apVir[u32TileIdx],
                             pGroup->u32AllocSize);
    return APP_SUCCESS;
}

APP_S32 sdk_hal_multigridedisp_osd_draw(MULTIGRIDEDISP_HANDLE handle, const SDK_HAL_VIDEO_FRAME_S *pstCanvas)
{
    SDK_HAL_MULTIGRIDEDISP_CTX_S *pCtx = (SDK_HAL_MULTIGRIDEDISP_CTX_S *)handle;
    AX_VIDEO_FRAME_T         stCanvasAx;
    AX_OSD_BMP_ATTR_T astAll[SDK_HAL_MULTIGRIDEDISP_OSD_GROUP_MAX * SDK_HAL_MULTIGRIDEDISP_MAX_TILE_NUM];
    APP_U32 u32Group;
    APP_U32 u32Tile;
    APP_U32 u32Num = 0;
    APP_S32 s32Ret;

    SAMPLE_CHECK((!pCtx || !pstCanvas), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pCtx->bInited), APP_ERR_POINTER_INVALID);

    for (u32Group = 0; u32Group < SDK_HAL_MULTIGRIDEDISP_OSD_GROUP_MAX; u32Group++) {
        SDK_HAL_MULTIGRIDEDISP_OSD_GROUP_S *pGroup = &pCtx->astOsdGroup[u32Group];

        if (!pGroup->bUsed) {
            continue;
        }
        for (u32Tile = 0; u32Tile < pCtx->stCfg.u32TileCount &&
                          u32Tile < SDK_HAL_MULTIGRIDEDISP_MAX_TILE_NUM; u32Tile++) {
            if (!pGroup->apVir[u32Tile]) {
                continue;
            }
            astAll[u32Num++] = pGroup->astBmp[u32Tile];
        }
    }

    if (0 == u32Num) {
        return APP_SUCCESS;
    }

    sdk_hal_frame_toAx(pstCanvas, &stCanvasAx);
    s32Ret = sdk_hal_multigridedisp_drawOsdTdp(&stCanvasAx, astAll, u32Num);
    if (APP_SUCCESS != s32Ret) {
        static APP_U32 s_u32LogCnt = 0;
        if (s_u32LogCnt < 5) {
            APP_LOG_ERR("griddisp: AX_IVPS_DrawOsd failed, ret=0x%x", s32Ret);
            s_u32LogCnt++;
        }
        return APP_ERR_INIT_FAILED;
    }
    return APP_SUCCESS;
}

APP_S32 sdk_hal_multigridedisp_osd_del(MULTIGRIDEDISP_HANDLE handle, APP_U32 u32OsdId)
{
    SDK_HAL_MULTIGRIDEDISP_CTX_S *pCtx = (SDK_HAL_MULTIGRIDEDISP_CTX_S *)handle;

    SAMPLE_CHECK((!pCtx || !pCtx->bInited), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((u32OsdId >= SDK_HAL_MULTIGRIDEDISP_OSD_GROUP_MAX), APP_ERR_INVALID_PARAM);

    if (!pCtx->astOsdGroup[u32OsdId].bUsed) {
        return APP_SUCCESS;
    }
    sdk_hal_multigridedisp_osd_group_free(&pCtx->astOsdGroup[u32OsdId]);
    if (pCtx->u32OsdGroupNum > 0) {
        pCtx->u32OsdGroupNum--;
    }
    return APP_SUCCESS;
}

/**
 * @brief  Release all canvases and destroy the composition service.
 *
 * @param[in] handle Multi-grid display handle.
 *
 * @return APP_SUCCESS Success; also returned when the handle or context is NULL.
 *
 * @note   Release pool blocks one by one before destroying the pool; the reverse order would leave occupied blocks as dangling references.
 * @note   Idempotent; the context memory is freed here, so the caller drops its handle afterwards.
 */
APP_S32 sdk_hal_multigridedisp_teardown(MULTIGRIDEDISP_HANDLE handle)
{
    SDK_HAL_MULTIGRIDEDISP_CTX_S *pCtx = (SDK_HAL_MULTIGRIDEDISP_CTX_S *)handle;
    APP_U32 i;

    if (!pCtx) {
        return APP_SUCCESS;
    }

    /* OSD groups own plain AX_SYS buffers, so they are released before the canvas pool goes away. */
    for (i = 0; i < SDK_HAL_MULTIGRIDEDISP_OSD_GROUP_MAX; i++) {
        if (pCtx->astOsdGroup[i].bUsed) {
            sdk_hal_multigridedisp_osd_group_free(&pCtx->astOsdGroup[i]);
        }
    }
    pCtx->u32OsdGroupNum = 0;

    /* Return blocks first, then destroy the pool: destroying the pool with blocks still in use leaves dangling block IDs */
    for (i = 0; i < pCtx->u32CanvasCount; i++) {
        if (AX_INVALID_BLOCKID != pCtx->au64CanvasBlk[i]) {
            (void)AX_POOL_ReleaseBlock(pCtx->au64CanvasBlk[i]);
            pCtx->au64CanvasBlk[i] = AX_INVALID_BLOCKID;
        }
    }
    if (AX_INVALID_POOLID != pCtx->u32CanvasPool) {
        (void)AX_POOL_DestroyPool(pCtx->u32CanvasPool);
        pCtx->u32CanvasPool = AX_INVALID_POOLID;
    }

    pCtx->bInited = APP_FALSE;
    APP_LOG("griddisp: teardown done");
    free(pCtx);
    return APP_SUCCESS;
}
