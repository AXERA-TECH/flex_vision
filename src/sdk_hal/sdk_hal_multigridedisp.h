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
 * @file    sdk_hal_multigridedisp.h
 * @brief   L3 SDK adaptation layer - multi-grid display service.
 *
 * Packs N camera views into one canvas: each input is scaled into its own cell
 * (tile) of a shared NV12 buffer and the canvas is handed to the encoder. This
 * is a display composition, not AVS stitching: there is no calibration,
 * blending or seam handling between views.
 *
 * The service owns its own handle (MULTIGRIDEDISP_HANDLE) and lifecycle; the L2
 * layer never has to pair it with an IVPS handle. The IVPS engine is only the
 * accelerator used inside the implementation.
 *
 * Reference implementation: msp/sample/multi_cam_uvc (IvpsMosaic::Compose).
 */
#ifndef _SDK_HAL_MULTIGRIDEDISP_H_
#define _SDK_HAL_MULTIGRIDEDISP_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_define.h"
#include "sdk_hal_base.h"   /* SDK_HAL_VIDEO_FRAME_S only; no IVPS type leaks out */

/*==============================================================================
 * Handle
 *============================================================================*/

/**
 * @brief Multi-grid display handle; points to the module-private runtime context.
 *
 * Opaque on purpose: the caller never sees the context layout or the SDK types
 * used inside, and the module is not tied to any other L3 handle's lifetime.
 */
typedef APP_VOID *MULTIGRIDEDISP_HANDLE;

/*==============================================================================
 * Constant definitions
 *============================================================================*/
#define SDK_HAL_MULTIGRIDEDISP_MAX_TILE_NUM     16   /* Maximum number of tiles (for example a 4x4 layout). */
#define SDK_HAL_MULTIGRIDEDISP_CANVAS_MIN       2    /* Number of rotating canvases: 2 or 3; at least 2 avoids overwriting the previous frame. */
#define SDK_HAL_MULTIGRIDEDISP_CANVAS_MAX       3

/*==============================================================================
 * Data structures visible to the L2 layer
 *============================================================================*/

/**
 * @brief Canvas and tile layout configuration.
 */
typedef struct {
    APP_U32 u32CanvasWidth  ;   /* Whole canvas width = u32Columns * u32TileWidth */
    APP_U32 u32CanvasHeight ;   /* Whole canvas height = rows * u32TileHeight */
    APP_U32 u32TileWidth    ;   /* Width of a single tile */
    APP_U32 u32TileHeight   ;   /* Height of a single tile */
    APP_U32 u32Columns      ;   /* Tiles per row; determines where the tile index wraps */
    APP_U32 u32TileCount    ;   /* Number of tiles actually filled (<= SDK_HAL_MULTIGRIDEDISP_MAX_TILE_NUM) */
    APP_U32 u32CanvasCount  ;   /* Number of rotating canvases; 0 means use the default of 3 */
    APP_BOOL bStretchAspect ;   /* APP_TRUE: stretch to fill the tile (same as the multi_cam_uvc default) */
    APP_U32 u32OsdEnable    ;   /* Non-zero: overlay the tile index as debug OSD */

} SDK_HAL_MULTIGRIDEDISP_CFG_S;

/**
 * @brief One OSD group template, repeated on every grid tile.
 *
 * All tiles share the same canvas geometry; only the tile origin differs. The group is
 * allocated once and its text is refreshed at runtime, so the L2 layer never touches
 * physical memory or bitmap layout internals.
 */
typedef struct {
    APP_U32 u32Width    ;   /* OSD canvas width, ARGB8888 */
    APP_U32 u32Height   ;   /* OSD canvas height */
    APP_U32 u32FontSize ;   /* Font size used by com_bitmap_gen */
    APP_S32 s32GlyphX   ;   /* First glyph offset inside the canvas */
    APP_S32 s32GlyphY   ;
    APP_U32 u32PosX     ;   /* Canvas offset from the tile origin */
    APP_U32 u32PosY     ;
} SDK_HAL_MULTIGRIDEDISP_OSD_CFG_S;

/*==============================================================================
 * L3 internal data structures
 *============================================================================*/


/*==============================================================================
 * Public API declarations
 *============================================================================*/

/**
 * @brief  Allocate the rotating canvases and initialize the composition service.
 *
 * @param   pCfg     [in]  Layout configuration (size, tile count, column count, canvas count).
 * @param   pHandle  [out] Multi-grid display handle; NULL on failure.
 *
 * @return  APP_SUCCESS            Success
 * @return  APP_ERR_POINTER_INVALID Input parameter pointer is NULL
 * @return  APP_ERR_INVALID_PARAM   Invalid size / column count / tile count
 * @return  APP_ERR_MALLOC_FAILED   Pool or pool block allocation failed
 *
 * @note   Canvases are pre-filled with NV12 black, so unwritten tiles are black instead of green.
 * @note   On failure every partially allocated resource is released and *pHandle stays NULL.
 */
APP_S32 sdk_hal_multigridedisp_setup(const SDK_HAL_MULTIGRIDEDISP_CFG_S *pCfg, MULTIGRIDEDISP_HANDLE *pHandle);

/**
 * @brief  Scale each source frame into its own tile and return the composed canvas.
 *
 * @note   Canvases rotate (3 by default) so the frame handed out last time is not overwritten before the encoder finishes reading it.
 *
 * @param   handle [in]  Multi-grid display handle.
 * @param   pstSrc      [in]  Source frame array; each element corresponds to one tile, NULL elements are skipped.
 * @param   u32Num      [in]  Number of source frames (<= cfg.u32TileCount; extras are ignored).
 * @param   pstCanvas   [out] Composed canvas (NV12), valid until the next call.
 *
 * @return  APP_SUCCESS            Success
 * @return  APP_ERR_POINTER_INVALID Input parameter pointer is NULL or the service is not initialized
 * @return  APP_ERR_INVALID_PARAM   Number of valid source frames is 0
 * @return  SDK error code          the underlying IVPS crop-resize call failed
 *
 * @note   Composition is synchronous; the data is already in the canvas on return and can be sent to VENC directly.
 * @note   If one stream fails the function returns immediately; the canvas then holds partially updated content and the caller must not use it further.
 */
APP_S32 sdk_hal_multigridedisp_compose(MULTIGRIDEDISP_HANDLE handle, const SDK_HAL_VIDEO_FRAME_S *pstSrc[],
                                  APP_U32 u32Num, SDK_HAL_VIDEO_FRAME_S *pstCanvas);

/**
 * @brief  Allocate one OSD group: one ARGB8888 canvas per grid tile.
 *
 * @param   handle [in]  Multi-grid display handle.
 * @param   pCfg        [in]  Canvas geometry and tile-relative position.
 * @param   pOsdId      [out] Group id used by the set_text/draw/del calls.
 *
 * @return  APP_SUCCESS             Success
 * @return  APP_ERR_POINTER_INVALID Input pointer is NULL or the service is not initialized
 * @return  APP_ERR_INVALID_PARAM   Geometry is zero or the group table is full
 * @return  APP_ERR_MALLOC_FAILED   Physical canvas allocation failed
 *
 * @note   The canvas is left blank; the caller fills it through sdk_hal_multigridedisp_osd_set_text().
 * @note   Allocated canvases are released by sdk_hal_multigridedisp_osd_del() or by service teardown.
 */
APP_S32 sdk_hal_multigridedisp_osd_add(MULTIGRIDEDISP_HANDLE handle,
                                   const SDK_HAL_MULTIGRIDEDISP_OSD_CFG_S *pCfg, APP_U32 *pOsdId);

/**
 * @brief  Render one text string into a tile's OSD canvas and flush the cache.
 *
 * @param   handle [in] Multi-grid display handle.
 * @param   u32OsdId    [in] Group id returned by sdk_hal_multigridedisp_osd_add().
 * @param   u32TileIdx  [in] Tile index (0 .. cfg.u32TileCount-1).
 * @param   pText       [in] NUL-terminated text; an empty string clears the tile.
 *
 * @return  APP_SUCCESS             Success
 * @return  APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return  APP_ERR_INVALID_PARAM   Group or tile index out of range
 *
 * @note   Only the text content is redrawn; the canvas geometry is fixed at add time.
 */
APP_S32 sdk_hal_multigridedisp_osd_set_text(MULTIGRIDEDISP_HANDLE handle, APP_U32 u32OsdId,
                                        APP_U32 u32TileIdx, const APP_CHAR *pText);

/**
 * @brief  Overlay every registered OSD group onto the composed canvas in one call.
 *
 * @param   handle [in] Multi-grid display handle.
 * @param   pstCanvas   [in] Composed canvas returned by sdk_hal_multigridedisp_compose().
 *
 * @return  APP_SUCCESS             Success (also when no OSD group is registered)
 * @return  APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return  APP_ERR_INIT_FAILED     the underlying IVPS OSD draw call failed
 */
APP_S32 sdk_hal_multigridedisp_osd_draw(MULTIGRIDEDISP_HANDLE handle,
                                    const SDK_HAL_VIDEO_FRAME_S *pstCanvas);

/**
 * @brief  Release one OSD group and its canvases.
 *
 * @param   handle [in] Multi-grid display handle.
 * @param   u32OsdId    [in] Group id returned by sdk_hal_multigridedisp_osd_add().
 *
 * @return  APP_SUCCESS             Success (also for an unused id)
 * @return  APP_ERR_POINTER_INVALID Handle is NULL or the service is not initialized
 * @return  APP_ERR_INVALID_PARAM   Group id out of range
 *
 * @note   Idempotent: releasing an already released group returns success.
 */
APP_S32 sdk_hal_multigridedisp_osd_del(MULTIGRIDEDISP_HANDLE handle, APP_U32 u32OsdId);

/**
 * @brief  Release all canvases and destroy the composition service.
 *
 * @param   handle [in] Multi-grid display handle.
 *
 * @return  APP_SUCCESS            Success
 * @return  APP_ERR_POINTER_INVALID Handle is NULL (success is returned directly in that case)
 *
 * @note   Idempotent: returns success directly when the handle is NULL, so the teardown path can call it unconditionally.
 * @note   The caller must drop its handle afterwards; the context memory is freed here.
 */
APP_S32 sdk_hal_multigridedisp_teardown(MULTIGRIDEDISP_HANDLE handle);

#ifdef __cplusplus
}
#endif

#endif /* _SDK_HAL_MULTIGRIDEDISP_H_ */
