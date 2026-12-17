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
 * @file    com_bitmap_gen.h
 * @brief   L4 common support layer - interface declarations for bitmap generation and bitmap file loading.
 *
 * Provides OSD bitmap (1bpp) asset generation for the media_front_ppl business layer, hiding underlying IVPS/VENC details.
 * Target memory is pre-allocated by the caller; this layer allocates no buffers, making it easy to connect directly to VB blocks or MMAP physical memory.
 * Supports two bitmap sources: timestamp/text rendered with the built-in 8x16 ASCII dot-matrix font, and raw bitmap files read from disk.
 * Bitmaps use a 1bpp row-major, low-bit-first layout, and the generated result can be submitted directly as an OSD bitmap.
 * The module has no global mutable state; the font is a read-only constant and can be called concurrently by multiple threads.
 */
#ifndef _COM_BITMAP_GEN_H_
#define _COM_BITMAP_GEN_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_define.h"

/*==============================================================================
 * Constant definitions
 *============================================================================*/

#define COM_BITMAP_GEN_TEXT_MAX_LEN      128    /**< Maximum length of a single rendered text (including terminator). */

/*==============================================================================
 * Data structure definitions
 *============================================================================*/

/**
 * @brief Bitmap generation type.
 */
typedef enum {
    COM_BITMAP_GEN_TYPE_TIME_STAMP = 0,                                      /* Timestamp bitmap, content is the current system time. */
    COM_BITMAP_GEN_TYPE_TEXT       = 1,                                      /* Text bitmap, content comes from szText. */
    COM_BITMAP_GEN_TYPE_MAX
} COM_BITMAP_GEN_TYPE_E;

/**
 * @brief Bitmap alignment.
 *
 * @note The alignment reference is the OSD canvas; s32StartX/s32StartY are the origin for top-left alignment,
 *       and the margin from the right/bottom edge for right/bottom alignment.
 */
typedef enum {
    COM_BITMAP_GEN_ALIGN_LEFT_TOP     = 0,                                  /* Top-left alignment. */
    COM_BITMAP_GEN_ALIGN_RIGHT_TOP    = 1,                                  /* Top-right alignment. */
    COM_BITMAP_GEN_ALIGN_LEFT_BOTTOM  = 2,                                  /* Bottom-left alignment. */
    COM_BITMAP_GEN_ALIGN_RIGHT_BOTTOM = 3,                                  /* Bottom-right alignment. */
    COM_BITMAP_GEN_ALIGN_MAX
} COM_BITMAP_GEN_ALIGN_E;

/**
 * @brief Timestamp format.
 */
typedef enum {
    COM_BITMAP_GEN_DATE_YYMMDD_HHmmSS = 0,                                  /* Date+time: YYYY/MM/DD HH:MM:SS. */
    COM_BITMAP_GEN_DATE_YYMMDD        = 1,                                  /* Date only: YYYY/MM/DD. */
    COM_BITMAP_GEN_DATE_HHmmSS        = 2,                                  /* Time only: HH:MM:SS. */
    COM_BITMAP_GEN_DATE_MAX
} COM_BITMAP_GEN_DATE_FMT_E;

/**
 * @brief Bitmap generation attributes.
 */
typedef struct {
    COM_BITMAP_GEN_TYPE_E     eType                                         ;  /* Bitmap generation type. */
    COM_BITMAP_GEN_ALIGN_E    eAlign                                        ;  /* Alignment. */
    COM_BITMAP_GEN_DATE_FMT_E eDateFmt                                      ;  /* Time format, valid only for the timestamp type. */
    APP_U32                    u32OsdWidth                                   ;  /* OSD canvas width, also the bitmap row width. */
    APP_U32                    u32OsdHeight                                  ;  /* OSD canvas height. */
    APP_S32                    s32StartX                                     ;  /* X offset or margin. */
    APP_S32                    s32StartY                                     ;  /* Y offset or margin. */
    APP_U32                    u32FontSize                                   ;  /* Font size, scaled by an integer multiple of the 16-pixel base font. */
    APP_CHAR                   szText[COM_BITMAP_GEN_TEXT_MAX_LEN]           ;  /* Text content, valid only for the text type. */
} COM_BITMAP_GEN_ATTR_S;

/**
 * @brief Bitmap generation result.
 *
 * @note All three fields are actual values, not requested values: when the text is clipped by the canvas, u32ActualWidth/Height still report the full text size.
 */
typedef struct {
    APP_U32 u32ActualWidth                                                   ;  /* Actual width of the text bitmap (pixels). */
    APP_U32 u32ActualHeight                                                  ;  /* Actual height of the text bitmap (pixels). */
    APP_U32 u32BytesWritten                                                  ;  /* Actual number of bytes written to the target memory. */
} COM_BITMAP_GEN_RESULT_S;

/*==============================================================================
 * Interface declarations
 *============================================================================*/

/**
 * @brief Generate a 1bpp bitmap by type and write it into caller-allocated memory.
 *
 * @param[in]  pAttr       Bitmap generation attributes (type, alignment, canvas size, font size, text).
 * @param[out] pBitmapBuf  Caller-allocated target memory; the function first clears it as a whole according to the canvas size.
 * @param[in]  u32BufSize  Target memory size in bytes, must be no smaller than the canvas 1bpp size.
 * @param[out] pResult     Generation result, may be NULL (pass NULL when the caller does not care about the actual size).
 *
 * @return APP_SUCCESS on success.
 * @return APP_ERR_POINTER_INVALID when an input pointer is NULL.
 * @return APP_ERR_INVALID_PARAM when parameters are invalid, the text is empty, the canvas size is out of range, or the target memory is insufficient.
 *
 * @note The bitmap fills the whole canvas with a row width of pAttr->u32OsdWidth; out-of-bounds glyphs are clipped rather than reported as errors.
 */
APP_S32 com_bitmap_gen_fromtype(const COM_BITMAP_GEN_ATTR_S *pAttr,
                               APP_VOID *pBitmapBuf,
                               APP_U32 u32BufSize,
                               COM_BITMAP_GEN_RESULT_S *pResult);

/**
 * @brief Read raw bitmap content from a file into caller-allocated memory.
 *
 * @param[in]  pFilePath   Bitmap file path.
 * @param[out] pBitmapBuf  Caller-allocated target memory.
 * @param[in]  u32BufSize  Target memory size in bytes, must be no smaller than the actual file size.
 * @param[out] pReadSize   Actual number of bytes read, may be NULL.
 *
 * @return APP_SUCCESS on success.
 * @return APP_ERR_POINTER_INVALID when an input pointer is NULL.
 * @return APP_ERR_INVALID_PARAM when the target memory size is 0, the file is empty, or the file is larger than the target memory.
 * @return APP_ERR_INIT_FAILED when opening, seeking, or reading the file fails.
 *
 * @note Does not parse file headers such as BMP/i4; moves raw bytes directly, and the caller must ensure the file content has the correct format.
 * @note Uses synchronous fopen/fread internally; not suitable for per-frame calls on high-frame-rate paths.
 */
APP_S32 com_bitmap_gen_fromfile(const APP_CHAR *pFilePath,
                               APP_VOID *pBitmapBuf,
                               APP_U32 u32BufSize,
                               APP_U32 *pReadSize);

#ifdef __cplusplus
}
#endif

#endif /* _COM_BITMAP_GEN_H_ */
