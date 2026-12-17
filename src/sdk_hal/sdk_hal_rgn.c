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
 * @file    sdk_hal_rgn.c
 * @brief   L3 SDK adaptation layer - low-level implementation of the IVPS Region (overlay region) wrapper.
 *
 * Responsibility: only handles RGN handle creation, binding to IVPS filters, display attribute refresh, and canvas memory management,
 *       with no business scheduling.
 *
 * Key design points:
 * - this file creates no business threads and generates no timestamp/string/logo bitmaps; all content is filled in by the caller;
 * - bSingleCanvas is passed through to AX_IVPS_RGN_Update only as an SDK RGN channel attribute; the HAL does not allocate double buffers based on it;
 * - the sdk_hal layer allocates one canvas per RGN, the caller fills it through the virtual address, and the copy is performed inside the SDK;
 * - rectangles and OSD on the same IVPS channel are distinguished by different filter ids so their attributes do not overwrite each other.
 */

#include <stdlib.h>
#include <string.h>
#include "sdk_hal_rgn.h"
#include "com_bitmap_gen.h"
#include "sdk_hal_internal.h"
#include "ax_sys_api.h"
#include "ax_ivps_api.h"

/*==============================================================================
 * Module-internal state structures (not exposed to L2)
 *============================================================================*/

/**
 * @brief Runtime state of a single RGN.
 */
typedef struct {
    IVPS_RGN_HANDLE          hRgn                                             ;  /* SDK RGN handle. */
    APP_BOOL                  bCreated                                         ;  /* Whether it has been created. */
    APP_BOOL                  bAttached                                        ;  /* Whether it is bound to an IVPS filter. */
    SDK_HAL_RGN_HANDLE_CFG_S stCfg                                            ;  /* Cached static configuration. */
    SDK_HAL_RGN_DISP_ATTR_S  stDispAttr                                       ;  /* Cached display attributes. */
    SDK_HAL_OSD_BITMAP_S     stCanvas                                         ;  /* The single canvas maintained by the sdk_hal layer for this RGN. */
    APP_BOOL                  bDispAttrValid                                   ;  /* Whether the display attributes are valid. */
    }                       SDK_HAL_RGN_ITEM_S                                ;

/**
 * @brief RGN runtime context.
 */
typedef struct {
    APP_U32                   u32RgnNum                                        ;  /* Total number of regions (including disabled entries). */
    SDK_HAL_RGN_DISP_ATTR_S  stRgnAttr[SDK_HAL_OSD_MAX_REGION_NUM]            ;  /* Cached region attributes. */
    SDK_HAL_RGN_ITEM_S       stRgnItem[SDK_HAL_OSD_MAX_REGION_NUM]            ;  /* Array of per-RGN runtime states. */
    APP_BOOL                  bInited                                          ;  /* Whether initialization is complete. */
    }                        SDK_HAL_RGN_HANDLE_S                             ;


/* Upper limit of the OSD canvas width/height: prevents 32-bit size wraparound from allocating a buffer much smaller than the metadata. */
#define SDK_HAL_RGN_CANVAS_MAX_WH   0xFFFFU

/**
 * @brief  Derive the IVPS filter id from the IVPS channel.
 *
 * @note   The high 4 bits of the filter id hold (channel number + 1), and the low 4 bits hold the filter index;
 *         except that IVPS chn0 uses filter 0, all other channels are fixed to filter 1,
 *         so shifting (channel number + 1) left by 4 bits yields the channel encoding dynamically.
 *
 * @param[in] pCfg  RGN static configuration.
 *
 * @return filter id.
 * @return SDK_HAL_RGN_FILTER_ID  Configuration is NULL, or the bound target is the IVPS GRP (a fixed filter is used in that case)
 *
 * @note   Rectangles always use filter 0; non-rectangle types use 0 on chn0 and 1 on the other channels;
 *         this way OSD and rectangles on the same channel land on different filters and their attributes do not overwrite each other.
 *         A channel that only engages filter 0 (tFilter[chn+1][0]) must set bExplicitFilter, otherwise the region is
 *         attached to a filter that the pipeline never runs and silently never shows up.
 */
/*==============================================================================
 * Neutral-to-SDK conversions
 *============================================================================*/

static AX_IVPS_RGN_TYPE_E sdk_hal_rgn_type_toAx(SDK_HAL_IVPS_RGN_TYPE_E eType)
{
    switch (eType) {
        case SDK_HAL_IVPS_RGN_TYPE_LINE:    return AX_IVPS_RGN_TYPE_LINE;
        case SDK_HAL_IVPS_RGN_TYPE_RECT:    return AX_IVPS_RGN_TYPE_RECT;
        case SDK_HAL_IVPS_RGN_TYPE_POLYGON: return AX_IVPS_RGN_TYPE_POLYGON;
        case SDK_HAL_IVPS_RGN_TYPE_MOSAIC:  return AX_IVPS_RGN_TYPE_MOSAIC;
        case SDK_HAL_IVPS_RGN_TYPE_OSD:     return AX_IVPS_RGN_TYPE_OSD;
        default:                            return AX_IVPS_RGN_TYPE_BUTT;
    }
}

static AX_IVPS_RECT_T sdk_hal_rgn_rect_toAx(SDK_HAL_IVPS_RECT_S stRect)
{
    AX_IVPS_RECT_T stAxRect;

    stAxRect.nX = stRect.nX;
    stAxRect.nY = stRect.nY;
    stAxRect.nW = stRect.nW;
    stAxRect.nH = stRect.nH;
    return stAxRect;
}

static APP_S32 sdk_hal_rgn_make_filter_id(const SDK_HAL_RGN_HANDLE_CFG_S *pCfg)
{
    APP_S32 s32FilterId = 0;

    if (!pCfg || SDK_HAL_RGN_IVPS_GRP_CHN == pCfg->stRgnAttr.s32IvpsChn) {
        return SDK_HAL_RGN_FILTER_ID;
    }
    if (APP_TRUE == pCfg->bExplicitFilter) {
        s32FilterId = pCfg->s32Filter & 0x0F;
    }
    /* Rectangles always use filter 0: their attribute set is incompatible with OSD, so they must be on different filters */
    else if (SDK_HAL_IVPS_RGN_TYPE_RECT == pCfg->stRgnAttr.eType) {

        s32FilterId = 0;
    }
    else{
        s32FilterId = (pCfg->stRgnAttr.s32IvpsChn == 0) ? 0 : 1;
    }
    return (((pCfg->stRgnAttr.s32IvpsChn + 1) << 4) | s32FilterId);
}

/**
 * @brief  Compute the canvas stride for the pixel format.
 *
 * @param[in]  eFormat   RGN canvas image format.
 * @param[in]  u32Width  Bitmap width.
 * @param[out] pStride   Output stride (already 16-byte aligned).
 *
 * @return APP_SUCCESS(0)                       Success
 * @return APP_ERR_POINTER_INVALID(0x80000002)  Output pointer is NULL
 * @return APP_ERR_INVALID_PARAM(0x80000001)    Width is 0, or the pixel format is not supported
 *
 * @note   Canvases in CMM must be 16-byte aligned, otherwise the SDK may read out of bounds or pick the wrong row when accessing them line by line.
 */
static APP_S32 sdk_hal_rgn_calc_stride(SDK_HAL_PIXEL_FORMAT_E eFormat, APP_U32 u32Width, APP_U32 *pStride)
{
    APP_U64 u64RawStride = 0;
    APP_U64 u64Stride    = 0;

    SAMPLE_CHECK((!pStride), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((0 == u32Width), APP_ERR_INVALID_PARAM);

    /* 1. First compute the unaligned byte count per line for the pixel format; a 64-bit intermediate avoids width multiplication wraparound. */
    switch (eFormat) {
        case SDK_HAL_PIXEL_FORMAT_BITMAP:
            /* AX650 provides only a single 1bpp bitmap format with no _2/_4/_8 variants, so round up to whole bytes. */
            u64RawStride = ((APP_U64)u32Width + 7ULL) / 8ULL;
            break;
        case SDK_HAL_PIXEL_FORMAT_BITMAP_4:
            /* 4bpp: four pixels per two bytes. The vendor logo file (256x64 .i4) is 8192 bytes and
             * fills the 128-byte stride exactly, so the canvas buffer and the file agree. */
            u64RawStride = ((APP_U64)u32Width + 1ULL) / 2ULL;
            break;
        case SDK_HAL_PIXEL_FORMAT_ARGB1555:
            u64RawStride = (APP_U64)u32Width * 2ULL;
            break;
        case SDK_HAL_PIXEL_FORMAT_ARGB8888:
        case SDK_HAL_PIXEL_FORMAT_RGBA8888:
            u64RawStride = (APP_U64)u32Width * 4ULL;
            break;
        default:
            APP_LOG_ERR("unsupported rgn canvas format: 0x%x", eFormat);
            return APP_ERR_INVALID_PARAM;
    }

    /* 2. CMM canvases are 16-byte aligned so the SDK can access them line by line; the aligned value must still fit in APP_U32. */
    u64Stride = (u64RawStride + 15ULL) & ~((APP_U64)15ULL);
    SAMPLE_CHECK((0 == u64Stride || u64Stride > 0xFFFFFFFFULL), APP_ERR_INVALID_PARAM);
    *pStride = (APP_U32)u64Stride;

    return APP_SUCCESS;
}

/**
 * @brief  Validate the RGN initialization parameters.
 *
 * @param[in]  pArgs       RGN initialization parameters.
 * @param[out] rgn_handle  Output handle pointer (only checked for non-NULL here).
 *
 * @return APP_SUCCESS(0)                       Success
 * @return APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM(0x80000001)    Invalid value for handle count, channel number, width/height, canvas data source, etc.
 *
 * @note   The full upfront validation is done here so that setup does not fail halfway through
 *         and leave the system in an intermediate state that is hard to roll back.
 */
static APP_S32 sdk_hal_rgn_validate_setup_args(const SDK_HAL_RGN_SETUP_ARGS_S *pArgs, RGN_HANDLE *rgn_handle)
{
    APP_U32 u32Idx = 0;

    SAMPLE_CHECK((!pArgs), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!rgn_handle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((0 == pArgs->u32HandleNum || pArgs->u32HandleNum > SDK_HAL_OSD_MAX_REGION_NUM),
                 APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((!pArgs->pHandleCfg), APP_ERR_POINTER_INVALID);

    /* Validate each static configuration to avoid discovering errors midway through setup and leaving half-initialized resources. */
    for (u32Idx = 0; u32Idx < pArgs->u32HandleNum; u32Idx++) {
        const SDK_HAL_RGN_HANDLE_CFG_S *pCfg = &pArgs->pHandleCfg[u32Idx];

        if (APP_TRUE != pCfg->bEnable) {
            continue;
        }

        SAMPLE_CHECK((pCfg->stRgnAttr.s32IvpsGrp < 0), APP_ERR_INVALID_PARAM);
        SAMPLE_CHECK((pCfg->stRgnAttr.s32IvpsChn < SDK_HAL_RGN_IVPS_GRP_CHN), APP_ERR_INVALID_PARAM);
        SAMPLE_CHECK(((0 == pCfg->u32Width) ^ (0 == pCfg->u32Height)), APP_ERR_INVALID_PARAM);
        SAMPLE_CHECK((pCfg->u32Width > SDK_HAL_RGN_CANVAS_MAX_WH ||
                      pCfg->u32Height > SDK_HAL_RGN_CANVAS_MAX_WH), APP_ERR_INVALID_PARAM);
        SAMPLE_CHECK((pCfg->enCanvasSource >= SDK_HAL_RGN_CANVAS_SOURCE_BUTT), APP_ERR_INVALID_PARAM);
        if (SDK_HAL_RGN_CANVAS_SOURCE_FILE == pCfg->enCanvasSource) {
            SAMPLE_CHECK((0 == pCfg->szBitmapFile[0]), APP_ERR_INVALID_PARAM);
        }
        if (SDK_HAL_RGN_CANVAS_SOURCE_TYPE == pCfg->enCanvasSource) {
            SAMPLE_CHECK((pCfg->stBitmapAttr.eType >= COM_BITMAP_GEN_TYPE_MAX), APP_ERR_INVALID_PARAM);
        }

        /* A zero width or height means this RGN needs no OSD canvas from sdk_hal (for example a pure line or rectangle). */
        if (pCfg->u32Width > 0 && pCfg->u32Height > 0) {
            APP_U32 u32Stride = 0;
            APP_U64 u64Size   = 0;
            APP_S32 s32Ret = sdk_hal_rgn_calc_stride(pCfg->eFormat, pCfg->u32Width, &u32Stride);

            SAMPLE_CHECK((APP_SUCCESS != s32Ret), s32Ret);
            u64Size = (APP_U64)u32Stride * (APP_U64)pCfg->u32Height;
            SAMPLE_CHECK((0 == u64Size || u64Size > 0xFFFFFFFFULL), APP_ERR_INVALID_PARAM);
        }
    }

    return APP_SUCCESS;
}

/**
 * @brief  Check whether the current configuration needs a canvas.
 *
 * @param[in] pCfg  Static configuration of a single RGN.
 *
 * @return APP_TRUE  A canvas is needed (valid width and height are configured)
 * @return APP_FALSE No canvas is needed (configuration is NULL, or width/height is 0)
 *
 * @note   Only OSD regions depend on a bitmap canvas; lines/rectangles/mosaics are drawn by the SDK directly from geometry parameters.
 */
static APP_BOOL sdk_hal_rgn_need_canvas(const SDK_HAL_RGN_HANDLE_CFG_S *pCfg)
{
    if (!pCfg || pCfg->u32Width == 0 || pCfg->u32Height == 0) {
        return APP_FALSE;
    }

    return APP_TRUE;
}

/**
 * @brief  Allocate a canvas for a single RGN.
 *
 * @note   The sdk_hal layer allocates only one canvas; bSingleCanvas is only passed through to the SDK,
 *         which handles the copy/cache policy itself according to that attribute.
 *
 * @param[in]  pCfg     Static configuration of a single RGN.
 * @param[out] pCanvas  Output canvas information (address, width/height, stride, format).
 *
 * @return APP_SUCCESS(0)                       Success
 * @return APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM(0x80000001)    Width or height is 0, or the pixel format is not supported
 * @return APP_ERR_MALLOC_FAILED(0x80000003)    CMM memory allocation failed
 *
 * @note   On success the canvas content is cleared; the caller can fetch the virtual address via get_canvasinfo and fill in the bitmap.
 */
static APP_S32 sdk_hal_rgn_alloc_canvas(const SDK_HAL_RGN_HANDLE_CFG_S *pCfg, SDK_HAL_OSD_BITMAP_S *pCanvas)
{
    APP_S32 s32Ret = APP_SUCCESS;
    APP_U32 u32Stride = 0;
    APP_U32 u32Size = 0;
    APP_U64 u64Size = 0;

    SAMPLE_CHECK((!pCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pCanvas), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((0 == pCfg->u32Width || 0 == pCfg->u32Height), APP_ERR_INVALID_PARAM);

    /* 1. Compute the stride from the OSD format and width, then the byte size of the whole canvas. */
    s32Ret = sdk_hal_rgn_calc_stride(pCfg->eFormat, pCfg->u32Width, &u32Stride);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), s32Ret);

    /* Compute the total size in 64-bit to avoid allocating a too-small buffer after stride x height wraparound. */
    u64Size = (APP_U64)u32Stride * (APP_U64)pCfg->u32Height;
    SAMPLE_CHECK((0 == u64Size || u64Size > 0xFFFFFFFFULL), APP_ERR_INVALID_PARAM);
    u32Size = (APP_U32)u64Size;

    /* 2. Allocate contiguous physical memory from CMM; only the virtual address is given to the SDK, the physical address stays in the local canvas information. */
    s32Ret = AX_SYS_MemAlloc(&pCanvas->u64PhyAddr, &pCanvas->pBitmap,
                             u32Size, SDK_HAL_RGN_MEM_ALIGN, (const APP_S8 *)"rgn_canvas");
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), APP_ERR_MALLOC_FAILED);

    /* 3. Initialize the canvas content and metadata; the caller can get the virtual address via get_canvasinfo and fill in the bitmap. */
    memset(pCanvas->pBitmap, 0, u32Size);
    pCanvas->u16Width  = pCfg->u32Width;
    pCanvas->u16Height = pCfg->u32Height;
    pCanvas->u32Stride = u32Stride;
    pCanvas->eFormat   = pCfg->eFormat;

    return APP_SUCCESS;
}

/**
 * @brief  Release the canvas of a single RGN.
 *
 * @param[in,out] pCanvas  Canvas information; cleared entirely after release.
 *
 * @return APP_SUCCESS(0)                       Success (also returned when the canvas is already empty)
 * @return APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL
 * @return APP_ERR_INIT_FAILED(0x80000004)      AX_SYS_MemFree failed
 *
 * @note   Only canvases allocated by this module through AX_SYS_MemAlloc are released; the structure must be cleared after release,
 *         otherwise a repeated teardown call from the upper layer double-frees the same address.
 */
static APP_S32 sdk_hal_rgn_free_canvas(SDK_HAL_OSD_BITMAP_S *pCanvas)
{
    APP_S32 s32Ret = APP_SUCCESS;

    SAMPLE_CHECK((!pCanvas), APP_ERR_POINTER_INVALID);

    /* Only release canvases allocated by this module through AX_SYS_MemAlloc. */
    if (pCanvas->pBitmap) {
        s32Ret = AX_SYS_MemFree(pCanvas->u64PhyAddr, pCanvas->pBitmap);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("AX_SYS_MemFree failed, phy=0x%llx, ret=0x%x", pCanvas->u64PhyAddr, s32Ret);
            return APP_ERR_INIT_FAILED;
        }
    }

    memset(pCanvas, 0, sizeof(SDK_HAL_OSD_BITMAP_S));

    return APP_SUCCESS;
}

/**
 * @brief  Prefill the RGN canvas from the external configuration.
 *
 * @param[in]     pCfg     Static configuration of a single RGN.
 * @param[in,out] pCanvas  Already allocated canvas; its content is written here.
 *
 * @return APP_SUCCESS(0)                       Success (returned directly when the data source is NONE)
 * @return APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL, or the canvas is not allocated
 * @return APP_ERR_INVALID_PARAM(0x80000001)    Invalid data source type
 * @return Others                                      Error codes returned by com_bitmap_gen_*
 *
 * @note   Called only once during setup; runtime refresh should go through sdk_hal_rgn_update,
 *         otherwise every refresh would reread the file or regenerate the bitmap at excessive cost.
 */
static APP_S32 sdk_hal_rgn_fill_canvas(const SDK_HAL_RGN_HANDLE_CFG_S *pCfg, SDK_HAL_OSD_BITMAP_S *pCanvas)
{
    APP_U32 u32BufSize = 0;
    APP_U64 u64BufSize = 0;
    APP_U32 u32ReadSize = 0;
    COM_BITMAP_GEN_RESULT_S stResult = {0};

    SAMPLE_CHECK((!pCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pCanvas || !pCanvas->pBitmap), APP_ERR_POINTER_INVALID);

    if (SDK_HAL_RGN_CANVAS_SOURCE_NONE == pCfg->enCanvasSource) {
        return APP_SUCCESS;
    }

    /* Same 64-bit computation as alloc_canvas to prevent stride x height wraparound. */
    u64BufSize = (APP_U64)pCanvas->u32Stride * (APP_U64)pCanvas->u16Height;
    SAMPLE_CHECK((0 == u64BufSize || u64BufSize > 0xFFFFFFFFULL), APP_ERR_INVALID_PARAM);
    u32BufSize = (APP_U32)u64BufSize;

    switch (pCfg->enCanvasSource) {
        case SDK_HAL_RGN_CANVAS_SOURCE_FILE:
            return com_bitmap_gen_fromfile(pCfg->szBitmapFile, pCanvas->pBitmap, u32BufSize, &u32ReadSize);
        case SDK_HAL_RGN_CANVAS_SOURCE_TYPE:
            return com_bitmap_gen_fromtype(&pCfg->stBitmapAttr, pCanvas->pBitmap, u32BufSize, &stResult);
        default:
            return APP_ERR_INVALID_PARAM;
    }
}

/**
 * @brief  Get the bitmap information to submit to the SDK this time.
 *
 * @param[in] pItem    Runtime state of a single RGN.
 * @param[in] pBitmap  Externally passed bitmap; the internal canvas is used when NULL.
 *
 * @return Bitmap information pointer; NULL on failure
 *
 * @note   The external bitmap takes precedence to support the refresh mode where "the caller manages multiple buffers itself";
 *         the internal canvas is only the default fallback path.
 */
static const SDK_HAL_OSD_BITMAP_S *sdk_hal_rgn_get_update_bitmap(const SDK_HAL_RGN_ITEM_S *pItem,
                                                                 const SDK_HAL_OSD_BITMAP_S *pBitmap)
{
    if (pBitmap) {
        return pBitmap;
    }

    if (!pItem || !pItem->stCanvas.pBitmap) {
        return NULL;
    }

    return &pItem->stCanvas;
}

/**
 * @brief  Convert the HAL display attributes into an SDK IVPS RGN display group.
 *
 * @param[in]  pItem    Runtime state of a single RGN (including the cached display attributes).
 * @param[in]  pBitmap  Bitmap used for this refresh; may be NULL for non-OSD types.
 * @param[out] pDispGrp Output SDK RGN display group.
 *
 * @return APP_SUCCESS(0)                       Success
 * @return APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM(0x80000001)    Display attributes not initialized, invalid region type, or OSD bitmap is NULL
 *
 * @note   For OSD only the virtual address is given to the SDK, which performs the video memory copy internally, so the caller can reuse the buffer immediately after filling it.
 */
static APP_S32 sdk_hal_rgn_build_disp_group(const SDK_HAL_RGN_ITEM_S *pItem,
                                           const SDK_HAL_OSD_BITMAP_S *pBitmap,
                                           AX_IVPS_RGN_DISP_GROUP_T *pDispGrp)
{
    const SDK_HAL_RGN_HANDLE_CFG_S *pCfg = NULL;
    const SDK_HAL_RGN_DISP_ATTR_S *pAttr = NULL;
    const SDK_HAL_OSD_BITMAP_S *pUpdateBitmap = NULL;
    AX_IVPS_RGN_DISP_T *pDisp = NULL;

    SAMPLE_CHECK((!pItem), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pDispGrp), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pItem->bDispAttrValid), APP_ERR_INVALID_PARAM);

    pCfg  = &pItem->stCfg;
    pAttr = &pItem->stDispAttr;

    memset(pDispGrp, 0, sizeof(AX_IVPS_RGN_DISP_GROUP_T));

    /* 1. Fill the RGN channel attributes: bSingleCanvas is passed through verbatim and the SDK decides the copy policy. */
    pDispGrp->nNum                            = 1;
    pDispGrp->tChnAttr.nZindex                = pCfg->s16Zindex;
    pDispGrp->tChnAttr.bSingleCanvas          = pCfg->bSingleCanvas;
    pDispGrp->tChnAttr.nAlpha                 = (0 == pCfg->u16Alpha) ? SDK_HAL_RGN_DEFAULT_ALPHA : pCfg->u16Alpha;
    pDispGrp->tChnAttr.eFormat                = sdk_hal_format_toAx(pCfg->eFormat);
    pDispGrp->tChnAttr.nBitColor.nColor       = pAttr->stOsdAttr.u32Color;
#if defined(PLATFORM_AX615) || defined(PLATFORM_AX637)
    pDispGrp->tChnAttr.nBitColor.bColorInv    = pAttr->stOsdAttr.bColorInv;
#else
    pDispGrp->tChnAttr.nBitColor.bColorInvEn  = pAttr->stOsdAttr.bColorInv;
#endif
    pDispGrp->tChnAttr.nBitColor.nColorInv    = pAttr->stOsdAttr.u32ColorInv;
    pDispGrp->tChnAttr.nBitColor.nColorInvThr = pAttr->stOsdAttr.u16ColorInvThrHi;

    /* 2. By default each SDK RGN handle maintains one display target; RECT/POLYGON can extend to multiple targets via u32DispNum. */
    pDisp        = &pDispGrp->arrDisp[0];
    pDisp->bShow = pAttr->bShow;
    pDisp->eType = sdk_hal_rgn_type_toAx(pAttr->eType);

    /* 3. Map the union fields according to the RGN type. */
    switch (pAttr->eType) {
        case SDK_HAL_IVPS_RGN_TYPE_LINE:
            memcpy(pDisp->uDisp.tLine.tPTs, pAttr->stLine.tPTs, sizeof(pDisp->uDisp.tLine.tPTs));
            pDisp->uDisp.tLine.nLineWidth = pAttr->stLine.nLineWidth;
            pDisp->uDisp.tLine.nColor     = pAttr->stLine.nColor;
            pDisp->uDisp.tLine.nAlpha     = pAttr->stLine.nAlpha;
            break;
        case SDK_HAL_IVPS_RGN_TYPE_RECT:
        case SDK_HAL_IVPS_RGN_TYPE_POLYGON:
        {
            APP_U32 u32DispNum = pAttr->u32DispNum;
            /* The target count must be clamped to the SDK array capacity, otherwise arrDisp[] is written with an out-of-bounds index */
            if (u32DispNum > SDK_HAL_IVPS_REGION_MAX_DISP_NUM) {
                u32DispNum = SDK_HAL_IVPS_REGION_MAX_DISP_NUM;
            }
            if (u32DispNum > 0) {
                pDispGrp->nNum = u32DispNum;
                for (APP_U32 i = 0; i < u32DispNum; i++) {
                    pDisp = &pDispGrp->arrDisp[i];
                    pDisp->bShow = pAttr->bShow;
                    pDisp->eType = sdk_hal_rgn_type_toAx(pAttr->eType);
                    if (SDK_HAL_IVPS_RGN_TYPE_RECT == pAttr->eType) {
                        pDisp->uDisp.tPolygon.tRect = sdk_hal_rgn_rect_toAx(pAttr->stPolygonAttr[i].stRect);
                    } else {
                        memcpy(pDisp->uDisp.tPolygon.tPTs, pAttr->stPolygonAttr[i].tPTs,
                               sizeof(pDisp->uDisp.tPolygon.tPTs));
                    }
                    pDisp->uDisp.tPolygon.nPointNum  = pAttr->stPolygonAttr[i].u8PointNum;
                    pDisp->uDisp.tPolygon.nLineWidth = pAttr->stPolygonAttr[i].nLineWidth;
                    pDisp->uDisp.tPolygon.nColor     = pAttr->stPolygonAttr[i].nColor;
                    pDisp->uDisp.tPolygon.nAlpha     = pAttr->stPolygonAttr[i].nAlpha;
                    pDisp->uDisp.tPolygon.bSolid     = pAttr->stPolygonAttr[i].bSolid;
                    /* AX_IVPS_RGN_POLYGON_T on AX650 has no eMaskMode field, so it is not assigned. */
                }
            } else {
                if (SDK_HAL_IVPS_RGN_TYPE_RECT == pAttr->eType) {
                    pDisp->uDisp.tPolygon.tRect = sdk_hal_rgn_rect_toAx(pAttr->stPolygon.stRect);
                } else {
                    memcpy(pDisp->uDisp.tPolygon.tPTs, pAttr->stPolygon.tPTs,
                           sizeof(pDisp->uDisp.tPolygon.tPTs));
                }
                pDisp->uDisp.tPolygon.nPointNum  = pAttr->stPolygon.u8PointNum;
                pDisp->uDisp.tPolygon.nLineWidth = pAttr->stPolygon.nLineWidth;
                pDisp->uDisp.tPolygon.nColor     = pAttr->stPolygon.nColor;
                pDisp->uDisp.tPolygon.nAlpha     = pAttr->stPolygon.nAlpha;
                pDisp->uDisp.tPolygon.bSolid     = pAttr->stPolygon.bSolid;
                /* AX_IVPS_RGN_POLYGON_T on AX650 has no eMaskMode field, so it is not assigned. */
            }
            break;
        }
        case SDK_HAL_IVPS_RGN_TYPE_MOSAIC:
            pDisp->uDisp.tMosaic.tRect    = sdk_hal_rgn_rect_toAx(pAttr->stMosaic.stRect);
            pDisp->uDisp.tMosaic.eBklSize = (AX_IVPS_MOSAIC_BLK_SIZE_E)pAttr->stMosaic.eBklSize;
            break;
        case SDK_HAL_IVPS_RGN_TYPE_OSD:
            pUpdateBitmap = sdk_hal_rgn_get_update_bitmap(pItem, pBitmap);
            SAMPLE_CHECK((!pUpdateBitmap || !pUpdateBitmap->pBitmap), APP_ERR_INVALID_PARAM);

            pDisp->uDisp.tOSD.u16Alpha         = pAttr->stOsdAttr.u16Alpha;
            pDisp->uDisp.tOSD.enRgbFormat      = sdk_hal_format_toAx(pUpdateBitmap->eFormat);
            pDisp->uDisp.tOSD.pBitmap          = (APP_U8 *)pUpdateBitmap->pBitmap;
            /* The IVPS RGN path moves the template through DMA, so the physical
             * address must be provided; a zero address silently yields an empty OSD. */
            pDisp->uDisp.tOSD.u64PhyAddr       = pUpdateBitmap->u64PhyAddr;

            pDisp->uDisp.tOSD.u32BmpWidth      = pUpdateBitmap->u16Width;
            pDisp->uDisp.tOSD.u32BmpHeight     = pUpdateBitmap->u16Height;
            pDisp->uDisp.tOSD.u32DstXoffset    = (APP_U32)pAttr->stOsdAttr.s32StartX;
            pDisp->uDisp.tOSD.u32DstYoffset    = (APP_U32)pAttr->stOsdAttr.s32StartY;
            pDisp->uDisp.tOSD.u32Color         = pAttr->stOsdAttr.u32Color;
            pDisp->uDisp.tOSD.bColorInv        = pAttr->stOsdAttr.bColorInv;
            pDisp->uDisp.tOSD.u32ColorInv      = pAttr->stOsdAttr.u32ColorInv;
#if defined(PLATFORM_AX615)
            /* AX615 keeps the lo/hi luma thresholds; AX650 has only a single 24-bit threshold. */
            pDisp->uDisp.tOSD.u16ColorInvThrLo = pAttr->stOsdAttr.u16ColorInvThrLo;
            pDisp->uDisp.tOSD.u16ColorInvThrHi = pAttr->stOsdAttr.u16ColorInvThrHi;
#else
            /* AX650 has only a single 24-bit threshold, without the lo/hi bounds and block size fields of AX615,
             * so the 0..255 upper-limit value is expanded into three RGB888 bytes. */
            pDisp->uDisp.tOSD.u32ColorInvThr   = (APP_U32)pAttr->stOsdAttr.u16ColorInvThrHi * 0x010101;
#endif
            break;
        default:
            APP_LOG_ERR("invalid rgn type: %d", pAttr->eType);
            return APP_ERR_INVALID_PARAM;
    }

    return APP_SUCCESS;
}

/**
 * @brief  Clean up a single RGN handle.
 *
 * @param[in,out] pItem  Runtime state of a single RGN.
 *
 * @return APP_SUCCESS(0)                       Success
 * @return APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL
 * @return APP_ERR_INIT_FAILED(0x80000004)      Failed to unbind or destroy the handle
 *
 * @note   The order is fixed as "release canvas -> detach from filter -> destroy RGN handle";
 *         releasing local memory first avoids leaving a dangling pointer after the RGN is destroyed.
 *         A failing step does not stop the remaining steps; the first error code is returned.
 */
static APP_S32 sdk_hal_rgn_cleanup_one(SDK_HAL_RGN_ITEM_S *pItem)
{
    APP_S32 s32Ret = APP_SUCCESS;
    APP_S32 nFirstRet = APP_SUCCESS;
    APP_S32 s32IvpsFilter = -1;

    SAMPLE_CHECK((!pItem), APP_ERR_POINTER_INVALID);

    /* 1. Release the canvas first to avoid leaving unmanaged memory behind after the RGN is destroyed. */
    s32Ret = sdk_hal_rgn_free_canvas(&pItem->stCanvas);
    if (APP_SUCCESS != s32Ret && APP_SUCCESS == nFirstRet) {
        nFirstRet = s32Ret;
    }

    /* 2. Then detach the RGN from the IVPS filter (skipped if it was never attached). */
    if (pItem->bAttached) {
        s32IvpsFilter = sdk_hal_rgn_make_filter_id(&pItem->stCfg);
        s32Ret = AX_IVPS_RGN_DetachFromFilter(pItem->hRgn, pItem->stCfg.stRgnAttr.s32IvpsGrp, s32IvpsFilter);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("AX_IVPS_RGN_DetachFromFilter failed, grp=%d, chn=%d, filter=%d, handle=%d, ret=0x%x",
                        pItem->stCfg.stRgnAttr.s32IvpsGrp, pItem->stCfg.stRgnAttr.s32IvpsChn, s32IvpsFilter, pItem->hRgn, s32Ret);
            if (APP_SUCCESS == nFirstRet) {
                nFirstRet = APP_ERR_INIT_FAILED;
            }
        }
        pItem->bAttached = APP_FALSE;
    }

    /* 3. Finally destroy the SDK RGN handle and reset it to the invalid handle. */
    if (pItem->bCreated) {
        s32Ret = AX_IVPS_RGN_Destroy(pItem->hRgn);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("AX_IVPS_RGN_Destroy failed, handle=%d, ret=0x%x", pItem->hRgn, s32Ret);
            if (APP_SUCCESS == nFirstRet) {
                nFirstRet = APP_ERR_INIT_FAILED;
            }
        }
        pItem->bCreated = APP_FALSE;
        pItem->hRgn = AX_IVPS_INVALID_REGION_HANDLE;
    }

    return nFirstRet;
}

/**
 * @brief Initialize and configure the RGN management handle.
 *
 * @note  This API creates SDK RGN handles, binds them to IVPS filters, and allocates one canvas for each RGN that needs an OSD bitmap,
 *        and pushes the initial display attributes from the configuration table once.
 *        bSingleCanvas does not affect the canvas count in the sdk_hal layer; it is only passed through to the SDK.
 *
 * @param[in]  pArgs       RGN initialization configuration parameters.
 * @param[out] rgn_handle  Output RGN management handle.
 *
 * @return APP_SUCCESS(0)                       Success
 * @return APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM(0x80000001)    Invalid configuration value
 * @return APP_ERR_MALLOC_FAILED(0x80000003)    Context memory allocation failed
 * @return APP_ERR_INIT_FAILED(0x80000004)      Failed to create/bind the RGN or push its attributes
 *
 * @note  On failure the created resources are rolled back in reverse order and *rgn_handle is guaranteed to be NULL;
 *         handle indexes map strictly one-to-one to configuration table indexes (including disabled entries), and the upper layer uses the same index.
 *         Therefore the handle IDs configured by the upper layer must be a contiguous range 0..u32HandleNum-1 without gaps,
 *         otherwise accesses by ID map to the wrong table entry.
 *
 * Processing flow:
 * 1. Validate the input parameters and clear the output handle;
 * 2. Allocate and initialize the RGN management context;
 * 3. Create SDK RGN handles one by one, computing the filter id as (chn << 4) | filter and binding;
 * 4. Allocate one canvas for each RGN that has width and height configured;
 * 5. Call AX_IVPS_RGN_Update once with the initial display attributes from the configuration;
 * 6. If any step fails, roll back the created resources in reverse order.
 */
APP_S32 sdk_hal_rgn_setup(SDK_HAL_RGN_SETUP_ARGS_S *pArgs, RGN_HANDLE *rgn_handle)
{
    APP_S32 s32Ret = APP_SUCCESS;
    APP_S32 s32IvpsFilter = -1;
    APP_U32 u32Idx = 0;
    SDK_HAL_RGN_HANDLE_S *pCtx = NULL;

    s32Ret = sdk_hal_rgn_validate_setup_args(pArgs, rgn_handle);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), s32Ret);

    /* 1. Clear the output handle first so no failure path returns a dangling pointer. */
    *rgn_handle = NULL;

    pCtx = (SDK_HAL_RGN_HANDLE_S *)malloc(sizeof(SDK_HAL_RGN_HANDLE_S));
    SAMPLE_CHECK((!pCtx), APP_ERR_MALLOC_FAILED);
    memset(pCtx, 0, sizeof(SDK_HAL_RGN_HANDLE_S));

    pCtx->u32RgnNum = pArgs->u32HandleNum;

    /* 2. Create SDK RGN handles one by one from the configuration and bind them to the specified IVPS group/channel/filter. */
    for (u32Idx = 0; u32Idx < pArgs->u32HandleNum; u32Idx++) {
        SDK_HAL_RGN_ITEM_S *pItem = &pCtx->stRgnItem[u32Idx];
        AX_IVPS_RGN_DISP_GROUP_T stDispGrp = {0};

        pItem->hRgn = AX_IVPS_INVALID_REGION_HANDLE;
        pItem->stCfg = pArgs->pHandleCfg[u32Idx];
        pItem->stDispAttr = pItem->stCfg.stRgnAttr;
        pItem->bDispAttrValid = APP_TRUE;
        pCtx->stRgnAttr[u32Idx] = pItem->stCfg.stRgnAttr;

        if (APP_TRUE != pItem->stCfg.bEnable) {
            continue;
        }

        pItem->hRgn = AX_IVPS_RGN_Create();
        SAMPLE_CHECK_GOTO((AX_IVPS_INVALID_REGION_HANDLE == pItem->hRgn), APP_ERR_INIT_FAILED, EXIT_ROLLBACK);
        pItem->bCreated = APP_TRUE;

        s32IvpsFilter = sdk_hal_rgn_make_filter_id(&pItem->stCfg);
        s32Ret = AX_IVPS_RGN_AttachToFilter(pItem->hRgn, pItem->stCfg.stRgnAttr.s32IvpsGrp, s32IvpsFilter);
        SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), APP_ERR_INIT_FAILED, EXIT_ROLLBACK);
        pItem->bAttached = APP_TRUE;

        /* 3. Only OSD bitmap cases need a canvas preallocated by sdk_hal. */
        if (sdk_hal_rgn_need_canvas(&pItem->stCfg)) {
            s32Ret = sdk_hal_rgn_alloc_canvas(&pItem->stCfg, &pItem->stCanvas);
            SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), s32Ret, EXIT_ROLLBACK);
            s32Ret = sdk_hal_rgn_fill_canvas(&pItem->stCfg, &pItem->stCanvas);
            SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), s32Ret, EXIT_ROLLBACK);
        }

        /* 4. During setup push the user-configured initial attributes once per handle so the first frame on the board is not empty. */
        s32Ret = sdk_hal_rgn_build_disp_group(pItem, NULL, &stDispGrp);
        SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), s32Ret, EXIT_ROLLBACK);
        s32Ret = AX_IVPS_RGN_Update(pItem->hRgn, &stDispGrp);
        SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), APP_ERR_INIT_FAILED, EXIT_ROLLBACK);
    }

    pCtx->bInited = APP_TRUE;
    *rgn_handle = (RGN_HANDLE)pCtx;

    return APP_SUCCESS;

EXIT_ROLLBACK:
    /* Error handling: release the created resources in reverse order starting from the current index. */
    while (u32Idx < pArgs->u32HandleNum) {
        (APP_VOID)sdk_hal_rgn_cleanup_one(&pCtx->stRgnItem[u32Idx]);
        if (0 == u32Idx) {
            break;
        }
        u32Idx--;
    }
    free(pCtx);
    *rgn_handle = NULL;

    return s32Ret;
}

/**
 * @brief Deinitialize the RGN management handle.
 *
 * @param[in] rgn_handle  RGN management handle.
 *
 * @return APP_SUCCESS(0)                       Success (also returned when the handle is NULL)
 * @return APP_ERR_INIT_FAILED(0x80000004)      Failed to clean up some handles
 *
 * @note  The handle memory is released on return; the caller must clear its own copy.
 *
 * Processing flow:
 * 1. Idempotent calls with a NULL handle are supported;
 * 2. Release the canvas, detach the RGN, and destroy the RGN in reverse order of setup;
 * 3. If releasing one resource fails, record the first error and continue cleaning up the rest;
 * 4. Release the RGN management context.
 */
APP_S32 sdk_hal_rgn_teardown(RGN_HANDLE rgn_handle)
{
    APP_S32 s32Ret = APP_SUCCESS;
    APP_S32 nFirstRet = APP_SUCCESS;
    APP_S32 s32Idx = 0;
    SDK_HAL_RGN_HANDLE_S *pCtx = (SDK_HAL_RGN_HANDLE_S *)rgn_handle;

    if (!pCtx) {
        return APP_SUCCESS;
    }

    /* Reverse-order cleanup, symmetric with the setup creation order. */
    for (s32Idx = (APP_S32)pCtx->u32RgnNum - 1; s32Idx >= 0; s32Idx--) {
        s32Ret = sdk_hal_rgn_cleanup_one(&pCtx->stRgnItem[s32Idx]);
        if (APP_SUCCESS != s32Ret && APP_SUCCESS == nFirstRet) {
            nFirstRet = s32Ret;
        }
    }

    pCtx->bInited = APP_FALSE;
    free(pCtx);

    return nFirstRet;
}

/**
 * @brief Get the canvas information of the specified RGN handle.
 *
 * @note  The sdk_hal layer maintains only one canvas per RGN, so the one returned here is that canvas.
 *        The caller fills the bitmap through the returned virtual address and then refreshes the SDK with sdk_hal_rgn_update or sdk_hal_rgn_set_dispattr.
 *
 * @param[in]  rgn_handle   RGN management handle.
 * @param[in]  u32HandleId  RGN handle ID.
 * @param[out] pCanvasInfo  Output canvas information.
 *
 * @return APP_SUCCESS(0)                       Success
 * @return APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL
 * @return APP_ERR_INIT_FAILED(0x80000004)      The context is not initialized or the RGN is not created
 * @return APP_ERR_INVALID_PARAM(0x80000001)    Handle ID out of range, or no canvas configured for this RGN
 *
 * @note  A copy of the internal canvas information (including addresses) is returned; do not free the copy.
 */
APP_S32 sdk_hal_rgn_get_canvasinfo(RGN_HANDLE rgn_handle, APP_U32 u32HandleId, SDK_HAL_OSD_BITMAP_S *pCanvasInfo)
{
    SDK_HAL_RGN_HANDLE_S *pCtx = (SDK_HAL_RGN_HANDLE_S *)rgn_handle;
    SDK_HAL_RGN_ITEM_S *pItem = NULL;

    SAMPLE_CHECK((!pCtx), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pCanvasInfo), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pCtx->bInited), APP_ERR_INIT_FAILED);
    SAMPLE_CHECK((u32HandleId >= pCtx->u32RgnNum), APP_ERR_INVALID_PARAM);

    pItem = &pCtx->stRgnItem[u32HandleId];
    SAMPLE_CHECK((!pItem->bCreated), APP_ERR_INIT_FAILED);
    SAMPLE_CHECK((!sdk_hal_rgn_need_canvas(&pItem->stCfg)), APP_ERR_INVALID_PARAM);

    /* Return the internal canvas metadata directly; the caller writes the bitmap content to the virtual address in pBitmap. */
    *pCanvasInfo = pItem->stCanvas;

    return APP_SUCCESS;
}

/**
 * @brief Dynamically set the display attributes of a single RGN region.
 *
 * @note  This API caches the display attributes first, then immediately calls AX_IVPS_RGN_Update to push them.
 *        The OSD type reuses the current canvas virtual address; other types only refresh the line/polygon/mosaic attributes.
 *
 * @param[in] rgn_handle      RGN management handle.
 * @param[in] u32HandleId     RGN handle ID.
 * @param[in] pstRgnDispAttr  RGN display attributes.
 *
 * @return APP_SUCCESS(0)                       Success
 * @return APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL
 * @return APP_ERR_INIT_FAILED(0x80000004)      The context is not initialized, the RGN is not created, or the push failed
 * @return APP_ERR_INVALID_PARAM(0x80000001)    Handle ID out of range
 *
 * @note  This API refreshes the SDK synchronously; do not call it per frame from an interrupt or a high-frequency path.
 */
APP_S32 sdk_hal_rgn_set_dispattr(RGN_HANDLE rgn_handle, APP_U32 u32HandleId, SDK_HAL_RGN_DISP_ATTR_S *pstRgnDispAttr)
{
    APP_S32 s32Ret = APP_SUCCESS;
    SDK_HAL_RGN_HANDLE_S *pCtx = (SDK_HAL_RGN_HANDLE_S *)rgn_handle;
    SDK_HAL_RGN_ITEM_S *pItem = NULL;
    AX_IVPS_RGN_DISP_GROUP_T stDispGrp = {0};

    SAMPLE_CHECK((!pCtx), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstRgnDispAttr), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pCtx->bInited), APP_ERR_INIT_FAILED);
    SAMPLE_CHECK((u32HandleId >= pCtx->u32RgnNum), APP_ERR_INVALID_PARAM);

    pItem = &pCtx->stRgnItem[u32HandleId];
    SAMPLE_CHECK((!pItem->bCreated), APP_ERR_INIT_FAILED);

    /* 1. Cache the attributes first so they can be reused directly when only the canvas content changes later. */
    pItem->stDispAttr = *pstRgnDispAttr;
    pItem->bDispAttrValid = APP_TRUE;
    pCtx->stRgnAttr[u32HandleId] = *pstRgnDispAttr;

    /* 2. Convert the HAL attributes into an SDK display group and push it. */
    s32Ret = sdk_hal_rgn_build_disp_group(pItem, NULL, &stDispGrp);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), s32Ret);

    s32Ret = AX_IVPS_RGN_Update(pItem->hRgn, &stDispGrp);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), APP_ERR_INIT_FAILED);

    return APP_SUCCESS;
}

/**
 * @brief Refresh a single RGN region.
 *
 * @note  This API does no canvas ping-pong switching. If the caller passes pBitmap, that address is refreshed;
 *        otherwise the virtual address of the canvas maintained by the sdk_hal layer is submitted.
 *
 * @param[in] rgn_handle   RGN management handle.
 * @param[in] u32HandleId  RGN handle ID.
 * @param[in] pUpdateData  Pass SDK_HAL_OSD_BITMAP_S for the OSD type, or SDK_HAL_RGN_DISP_ATTR_S for RECT/POLYGON/MOSAIC; may be NULL.
 *
 * @return APP_SUCCESS(0)                       Success
 * @return APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL
 * @return APP_ERR_INIT_FAILED(0x80000004)      The context is not initialized, the RGN is not created, or the push failed
 * @return APP_ERR_INVALID_PARAM(0x80000001)    Handle ID out of range, or the display attributes have not been initialized
 *
 * @note  The passed pBitmap must stay valid until the next refresh of this region: the SDK only copies during Update,
 *        but the timing guarantees differ between versions, so the conservative approach is to reuse it only after the next frame.
 */
APP_S32 sdk_hal_rgn_update(RGN_HANDLE rgn_handle, APP_U32 u32HandleId, APP_VOID *pUpdateData)
{
    APP_S32 s32Ret = APP_SUCCESS;
    SDK_HAL_RGN_HANDLE_S *pCtx = (SDK_HAL_RGN_HANDLE_S *)rgn_handle;
    SDK_HAL_RGN_ITEM_S *pItem = NULL;
    const SDK_HAL_OSD_BITMAP_S *pBitmap = NULL;
    AX_IVPS_RGN_DISP_GROUP_T stDispGrp = {0};

    SAMPLE_CHECK((!pCtx), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pCtx->bInited), APP_ERR_INIT_FAILED);
    SAMPLE_CHECK((u32HandleId >= pCtx->u32RgnNum), APP_ERR_INVALID_PARAM);

    pItem = &pCtx->stRgnItem[u32HandleId];
    SAMPLE_CHECK((!pItem->bCreated), APP_ERR_INIT_FAILED);
    SAMPLE_CHECK((!pItem->bDispAttrValid), APP_ERR_INVALID_PARAM);

    if (pUpdateData) {
        if (SDK_HAL_IVPS_RGN_TYPE_OSD == pItem->stDispAttr.eType) {
            pBitmap = (const SDK_HAL_OSD_BITMAP_S *)pUpdateData;
        } else {
            pItem->stDispAttr = *(const SDK_HAL_RGN_DISP_ATTR_S *)pUpdateData;
            pItem->bDispAttrValid = APP_TRUE;
            pCtx->stRgnAttr[u32HandleId] = pItem->stDispAttr;
        }
    }

    /* 1. Rebuild the SDK display group from the cached attributes plus this refresh data. */
    s32Ret = sdk_hal_rgn_build_disp_group(pItem, pBitmap, &stDispGrp);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), s32Ret);

    /* 2. Submit to the SDK; the OSD bitmap uses the virtual address and the data copy is done inside the SDK. */
    s32Ret = AX_IVPS_RGN_Update(pItem->hRgn, &stDispGrp);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_IVPS_RGN_Update failed, handle=%d, ret=0x%x", pItem->hRgn, s32Ret);
        return APP_ERR_INIT_FAILED;
    }

    return APP_SUCCESS;
}

APP_S32 sdk_hal_rgn_fill_text_canvas(RGN_HANDLE rgn_handle, APP_U32 u32HandleId,
                                    const COM_BITMAP_GEN_ATTR_S *pAttr)
{
    SDK_HAL_RGN_HANDLE_S  *pCtx   = (SDK_HAL_RGN_HANDLE_S *)rgn_handle;
    SDK_HAL_RGN_ITEM_S    *pItem  = NULL;
    SDK_HAL_OSD_BITMAP_S  *pCanvas = NULL;
    APP_U8  *pPacked = NULL;
    APP_U32  u32Pixels;
    APP_U32  u32PackedSize;
    APP_U32  u32WidthBytes;
    APP_U32  x;
    APP_U32  y;
    APP_S32  s32Ret;

    SAMPLE_CHECK((!pCtx), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pAttr), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pCtx->bInited), APP_ERR_INIT_FAILED);
    SAMPLE_CHECK((u32HandleId >= pCtx->u32RgnNum), APP_ERR_INVALID_PARAM);

    pItem = &pCtx->stRgnItem[u32HandleId];
    SAMPLE_CHECK((!pItem->bCreated), APP_ERR_INIT_FAILED);

    pCanvas = &pItem->stCanvas;
    SAMPLE_CHECK((!pCanvas->pBitmap || 0 == pCanvas->u16Width || 0 == pCanvas->u16Height),
                 APP_ERR_INVALID_PARAM);

    u32Pixels     = pCanvas->u16Width * pCanvas->u16Height;
    u32PackedSize = (u32Pixels + 7u) / 8u;
    u32WidthBytes = (pCanvas->u16Width + 7u) / 8u;

    pPacked = (APP_U8 *)malloc(u32PackedSize);
    SAMPLE_CHECK((!pPacked), APP_ERR_MALLOC_FAILED);
    memset(pPacked, 0, u32PackedSize);

    s32Ret = com_bitmap_gen_fromtype(pAttr, pPacked, u32PackedSize, NULL);
    if (APP_SUCCESS != s32Ret) {
        free(pPacked);
        return s32Ret;
    }

    /* Clear the whole canvas first so the previous text cannot survive a shorter label. */
    memset(pCanvas->pBitmap, 0, pCanvas->u32Stride * pCanvas->u16Height);

    switch (pCanvas->eFormat) {
        case SDK_HAL_PIXEL_FORMAT_ARGB8888:
            for (y = 0; y < pCanvas->u16Height; y++) {
                APP_U32 *pRow = (APP_U32 *)((APP_U8 *)pCanvas->pBitmap + y * pCanvas->u32Stride);

                for (x = 0; x < pCanvas->u16Width; x++) {
                    APP_U32 u32Idx = y * pCanvas->u16Width + x;

                    pRow[x] = (pPacked[u32Idx >> 3] & (1u << (u32Idx & 7u))) ? 0xFFFFFFFFu : 0u;
                }
            }
            break;
        case SDK_HAL_PIXEL_FORMAT_ARGB1555:
            for (y = 0; y < pCanvas->u16Height; y++) {
                APP_U16 *pRow = (APP_U16 *)((APP_U8 *)pCanvas->pBitmap + y * pCanvas->u32Stride);

                for (x = 0; x < pCanvas->u16Width; x++) {
                    APP_U32 u32Idx = y * pCanvas->u16Width + x;

                    pRow[x] = (pPacked[u32Idx >> 3] & (1u << (u32Idx & 7u))) ? 0xFFFFu : 0u;
                }
            }
            break;
        case SDK_HAL_PIXEL_FORMAT_BITMAP:
            /* com_bitmap_gen emits a compact LSB-first bit stream (bit index = y * width + x,
             * no per-row padding). Straight row copies are only valid when the width is a
             * multiple of 8; otherwise the row offset drifts and the read runs past
             * u32PackedSize. Expand bit by bit in that case. */
            if (0u == (pCanvas->u16Width & 7u)) {
                for (y = 0; y < pCanvas->u16Height; y++) {
                    memcpy((APP_U8 *)pCanvas->pBitmap + y * pCanvas->u32Stride,
                           pPacked + y * u32WidthBytes, u32WidthBytes);
                }
            } else {
                for (y = 0; y < pCanvas->u16Height; y++) {
                    APP_U8 *pRow = (APP_U8 *)pCanvas->pBitmap + y * pCanvas->u32Stride;

                    for (x = 0; x < pCanvas->u16Width; x++) {
                        APP_U32 u32Idx = y * pCanvas->u16Width + x;

                        if (pPacked[u32Idx >> 3] & (1u << (u32Idx & 7u))) {
                            pRow[x >> 3] |= (APP_U8)(1u << (x & 7u));
                        }
                    }
                }
            }
            break;
        default:
            free(pPacked);
            APP_LOG_ERR("rgn canvas format 0x%x is not supported for text", pCanvas->eFormat);
            return APP_ERR_INVALID_PARAM;
    }

    free(pPacked);

    /* The SDK consumes the canvas through DMA, so the CPU writes must be pushed
     * out of the cache before the next RGN update. */
    (void)AX_SYS_MflushCache(pCanvas->u64PhyAddr, pCanvas->pBitmap,
                             pCanvas->u32Stride * pCanvas->u16Height);
    return APP_SUCCESS;
}

/**
 * @brief  Query the IVPS filter id used by a single RGN.
 *
 * @param[in]  rgn_handle  RGN management handle.
 * @param[in]  u32HandleId RGN handle ID.
 * @param[out] pFilter     Output filter id.
 *
 * @return APP_SUCCESS(0)                       Success
 * @return APP_ERR_POINTER_INVALID(0x80000002)  Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM(0x80000001)    Handle ID out of range
 *
 * @note  The upper layer needs this id when calling AX_IVPS_RGN_Attach/Detach manually,
 *        and its computation rule must match the internal binding, so make_filter_id is used consistently.
 */
APP_S32 sdk_hal_rgn_get_filter(RGN_HANDLE rgn_handle, APP_U32 u32HandleId, APP_S32 *pFilter)
{
    SDK_HAL_RGN_HANDLE_S *pCtx = (SDK_HAL_RGN_HANDLE_S *)rgn_handle;

    SAMPLE_CHECK((!pCtx), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pFilter), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((u32HandleId >= pCtx->u32RgnNum), APP_ERR_INVALID_PARAM);

    *pFilter = sdk_hal_rgn_make_filter_id(&pCtx->stRgnItem[u32HandleId].stCfg);
    return APP_SUCCESS;
}
