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
 * @file    com_areasize_cal.h
 * @brief   L4 common support layer - interface declarations for resolution-driven area size calculation.
 *
 * This header exposes only pure mathematical conversion capability; it holds no global state
 * and does not depend on SDK runtime state, so it can be called at any stage such as configuration parsing or OSD initialization.
 * Design points:
 * 1. Scaling interfaces pass the original value through when the source size is 0, so callers can omit null checks;
 * 2. Alignment interfaces pass the original value through when the granularity is 0, convenient for optional configuration items;
 * 3. Size scaling provides a keep_nonzero variant for 0-sensitive fields such as OSD areas;
 * 4. The timestamp character-count and font-size convergence interfaces work with the bitmap generation module to estimate OSD footprint.
 */
#ifndef _COM_AREASIZE_CAL_H_
#define _COM_AREASIZE_CAL_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_define.h"
#include "com_bitmap_gen.h"

/**
 * @brief   Convert an unsigned size or coordinate by the destination/source size ratio.
 *
 * @param[in] u32Value  Original size or coordinate.
 * @param[in] u32Src    Source size.
 * @param[in] u32Dst    Destination size.
 *
 * @return  Converted value; returns the original value when the source size is 0.
 *
 * @note    The result is rounded; uses 64-bit intermediate values to prevent overflow; pure and reentrant.
 */
APP_U32 com_areacal_scale_u32(APP_U32 u32Value, APP_U32 u32Src, APP_U32 u32Dst);

/**
 * @brief   Convert a signed coordinate by the destination/source size ratio.
 *
 * @param[in] s32Value  Original coordinate value.
 * @param[in] u32Src    Source size.
 * @param[in] u32Dst    Destination size.
 *
 * @return  Converted coordinate; returns the original value when the source size is 0.
 *
 * @note    The positive and negative branches are rounded separately to avoid the offset introduced by truncation of negative division.
 */
APP_S32 com_areacal_scale_s32(APP_S32 s32Value, APP_U32 u32Src, APP_U32 u32Dst);

/**
 * @brief   Scale a size and ensure a non-zero input is not shrunk to 0.
 *
 * @param[in] u32Value  Original size.
 * @param[in] u32Src    Source size.
 * @param[in] u32Dst    Destination size.
 *
 * @return  Converted size, at least 1 (when the input is non-zero).
 *
 * @note    Suitable for 0-sensitive fields such as OSD area width/height.
 */
APP_U32 com_areacal_scale_size_keep_nonzero(APP_U32 u32Value, APP_U32 u32Src, APP_U32 u32Dst);

/**
 * @brief   Align an unsigned value up to the specified granularity.
 *
 * @param[in] u32Value  Original value.
 * @param[in] u32Align  Alignment granularity.
 *
 * @return  Aligned value; returns the original value when the granularity is 0.
 */
APP_U32 com_areacal_align_up(APP_U32 u32Value, APP_U32 u32Align);

/**
 * @brief   Align a signed coordinate up to the specified granularity.
 *
 * @param[in] s32Value  Original coordinate.
 * @param[in] u32Align  Alignment granularity.
 *
 * @return  Aligned coordinate; returns the original value when the granularity is 0 or the coordinate is non-positive.
 *
 * @note    Negative coordinates pass through unchanged to avoid changing directional semantics such as the OSD offset.
 */
APP_S32 com_areacal_align_s32_up(APP_S32 s32Value, APP_U32 u32Align);

/**
 * @brief   Estimate the character count of a timestamp string in the specified time format.
 *
 * @param[in] eDateFmt  Timestamp format.
 *
 * @return  Estimated character count; unknown formats return 19 characters.
 */
APP_U32 com_areacal_timestamp_char_count(COM_BITMAP_GEN_DATE_FMT_E eDateFmt);

/**
 * @brief   Converge the timestamp font size according to the OSD canvas size.
 *
 * @param[in] u32FontSize  Desired font size; 0 is treated as 16.
 * @param[in] u32CanvasW   OSD canvas width.
 * @param[in] u32CanvasH   OSD canvas height.
 * @param[in] eDateFmt     Timestamp format.
 *
 * @return  Converged font size, an integer multiple of 16.
 *
 * @note    Steps down by 16 until the estimated text width/height fits the canvas; pure computation with no side effects.
 */
APP_U32 com_areacal_fit_timestamp_font(APP_U32 u32FontSize, APP_U32 u32CanvasW,
                                      APP_U32 u32CanvasH, COM_BITMAP_GEN_DATE_FMT_E eDateFmt);

#ifdef __cplusplus
}
#endif

#endif /* _COM_AREASIZE_CAL_H_ */
