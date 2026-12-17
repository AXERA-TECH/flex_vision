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
 * @file    com_areasize_cal.c
 * @brief   L4 common support layer - resolution-driven area size calculation implementation.
 *
 * This file serves the media_front_ppl business layer upward and does not depend on any
 * specific SDK module downward; it only provides pure integer arithmetic: converting OSD area
 * coordinates and sizes by the source/destination resolution ratio, and offering common capabilities such as alignment, timestamp character-count estimation, and timestamp font-size convergence.
 * Design points:
 * 1. All conversions use 64-bit intermediate values to avoid 32-bit multiplication overflow;
 * 2. Division uniformly rounds (add half the denominator for positives, subtract for negatives) so scaling is symmetric;
 * 3. When the source size or alignment granularity is 0, the original value passes through; callers need no extra checks;
 * 4. Size conversion preserves non-zero results, preventing OSD areas from collapsing to 0 at small resolutions and invalidating the RGN.
 */

#include "com_areasize_cal.h"

/**
 * @brief   Convert an unsigned value by the destination/source size ratio, rounding the result.
 *
 * @param[in] u32Value  Original value to convert, such as a coordinate or width/height.
 * @param[in] u32Src    Source size, used as the denominator.
 * @param[in] u32Dst    Destination size, used as the numerator.
 *
 * @return  Converted value; returns u32Value directly when u32Src is 0.
 *
 * @note    Uses APP_U64 for the product first to prevent 32-bit multiplication overflow; pure function, no side effects, reentrant.
 */
APP_U32 com_areacal_scale_u32(APP_U32 u32Value, APP_U32 u32Src, APP_U32 u32Dst)
{
    APP_U64 u64Value = (APP_U64)u32Value * u32Dst;

    if (0 == u32Src) {
        /* Cannot convert when the source size is unknown; degrade to the original value to avoid division by zero */
        return u32Value;
    }

    /* Add u32Src/2 to implement rounding */
    return (APP_U32)((u64Value + u32Src / 2) / u32Src);
}

/**
 * @brief   Convert a signed coordinate by the destination/source size ratio, rounding the result.
 *
 * @param[in] s32Value  Original coordinate to convert.
 * @param[in] u32Src    Source size, used as the denominator.
 * @param[in] u32Dst    Destination size, used as the numerator.
 *
 * @return  Converted coordinate; returns s32Value directly when u32Src is 0.
 *
 * @note    The positive and negative branches add/subtract half the denominator separately, avoiding the systematic offset
 *          caused by C truncation of negative division; pure function, no side effects, reentrant.
 */
APP_S32 com_areacal_scale_s32(APP_S32 s32Value, APP_U32 u32Src, APP_U32 u32Dst)
{
    APP_S64 s64Value = (APP_S64)s32Value * u32Dst;

    if (0 == u32Src) {
        /* Cannot convert when the source size is unknown; degrade to the original value to avoid division by zero */
        return s32Value;
    }

    /* Round non-negative and negative values separately to keep symmetry about zero */
    if (s64Value >= 0) {
        return (APP_S32)((s64Value + u32Src / 2) / u32Src);
    }

    return (APP_S32)((s64Value - (APP_S64)u32Src / 2) / (APP_S64)u32Src);
}

/**
 * @brief   Scale a size and ensure a non-zero input is not rounded down to 0.
 *
 * @param[in] u32Value  Original size.
 * @param[in] u32Src    Source size.
 * @param[in] u32Dst    Destination size.
 *
 * @return  Converted size.
 *
 * @note    OSD area width/height fields are sensitive to 0 (0 makes the RGN area invalid),
 *          so when the input is non-zero and the result truncates to 0, it is forced to 1.
 */
APP_U32 com_areacal_scale_size_keep_nonzero(APP_U32 u32Value, APP_U32 u32Src, APP_U32 u32Dst)
{
    APP_U32 u32Scaled = com_areacal_scale_u32(u32Value, u32Src, u32Dst);

    /* Lower-bound protection: avoid shrinking a valid size to 0 at small resolutions */
    if (u32Value > 0 && 0 == u32Scaled) {
        u32Scaled = 1;
    }

    return u32Scaled;
}

/**
 * @brief   Align an unsigned value up to the specified granularity.
 *
 * @param[in] u32Value  Original value.
 * @param[in] u32Align  Alignment granularity.
 *
 * @return  Aligned value; returns the original value when the granularity is 0.
 *
 * @note    SDK stride/width/height fields usually require specific alignment; callers use this interface before configuration.
 */
APP_U32 com_areacal_align_up(APP_U32 u32Value, APP_U32 u32Align)
{
    if (0 == u32Align) {
        /* Invalid granularity; skip the computation to avoid division by zero */
        return u32Value;
    }

    return ((u32Value + u32Align - 1) / u32Align) * u32Align;
}

/**
 * @brief   Align a signed coordinate up to the specified granularity.
 *
 * @param[in] s32Value  Original coordinate.
 * @param[in] u32Align  Alignment granularity.
 *
 * @return  Aligned coordinate; returns the original value when the granularity is 0 or the coordinate is non-positive.
 *
 * @note    Negative coordinates pass through unchanged, because aligning a negative value upward changes its spatial semantics (for example, an OSD offset).
 */
APP_S32 com_areacal_align_s32_up(APP_S32 s32Value, APP_U32 u32Align)
{
    if (0 == u32Align || s32Value <= 0) {
        return s32Value;
    }

    return (APP_S32)com_areacal_align_up((APP_U32)s32Value, u32Align);
}

/**
 * @brief   Estimate the number of characters needed for a timestamp string in the specified time format.
 *
 * @param[in] eDateFmt  Timestamp format.
 *
 * @return  Estimated character count; unknown formats return the 19 characters of YYMMDD_HHmmSS.
 *
 * @note    Used to estimate text width during later font-size convergence; it is not a strict actual display width.
 */
APP_U32 com_areacal_timestamp_char_count(COM_BITMAP_GEN_DATE_FMT_E eDateFmt)
{
    switch (eDateFmt) {
        case COM_BITMAP_GEN_DATE_YYMMDD_HHmmSS:
            return 19;
        case COM_BITMAP_GEN_DATE_YYMMDD:
            return 10;
        case COM_BITMAP_GEN_DATE_HHmmSS:
            return 8;
        default:
            /* Treat unknown formats as the longest format; prefer a smaller font over text overflow */
            return 19;
    }
}

/**
 * @brief   Converge the timestamp font size according to the OSD canvas size.
 *
 * @param[in] u32FontSize  Desired font size.
 * @param[in] u32CanvasW   OSD canvas width.
 * @param[in] u32CanvasH   OSD canvas height.
 * @param[in] eDateFmt     Timestamp format.
 *
 * @return  Converged font size, an integer multiple of the base 16.
 *
 * @note    The font size steps down by 16 until the estimated text width does not exceed the canvas width
 *          and the line height does not exceed the canvas height; an input font size of 0 is treated as 16; pure computation, no side effects.
 */
APP_U32 com_areacal_fit_timestamp_font(APP_U32 u32FontSize, APP_U32 u32CanvasW,
                                      APP_U32 u32CanvasH, COM_BITMAP_GEN_DATE_FMT_E eDateFmt)
{
    APP_U32 u32Scale = 0;
    APP_U32 u32CharCnt = com_areacal_timestamp_char_count(eDateFmt);

    if (0 == u32FontSize) {
        /* Use the minimum base font size when none is specified */
        u32FontSize = 16;
    }

    /* Convert to an integer scaling factor based on 16, rounding up */
    u32Scale = (u32FontSize + 15) / 16;

    /* Step down until the estimated font footprint (8 pixels per character, line height equal to the font size) fits the canvas */
    while (u32Scale > 1 &&
           ((u32CharCnt * 8 * u32Scale) > u32CanvasW || (16 * u32Scale) > u32CanvasH)) {
        u32Scale--;
    }

    return u32Scale * 16;
}
