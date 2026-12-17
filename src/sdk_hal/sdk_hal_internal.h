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
 * @file    sdk_hal_internal.h
 * @brief   L3 internal helpers shared by the sdk_hal_xxx.c translation units.
 *
 * Only sdk_hal_xxx.c may include this file: it pulls in the SDK type headers, so exposing it
 * from a public header would leak the SDK into L2/L4 (rule R5). It is not part of the HAL API.
 *
 * Content:
 *   - compile-time width checks for the APP_* / AX_* base types that cross the SDK boundary;
 *   - declarations of the SDK-neutral <-> SDK frame/format/compression conversions implemented
 *     in sdk_hal_base.c (field-by-field on the mirrored subset; unmirrored fields are zeroed).
 */
#ifndef _SDK_HAL_INTERNAL_H_
#define _SDK_HAL_INTERNAL_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "ax_base_type.h"
#include "ax_global_type.h"
#include "ax_ivps_api.h"
#include "ax_ivps_type.h"
#include "sdk_hal_base.h"
#include "sdk_hal_ivps.h"

/* If an SDK changes a base-type width, the plain assignment at the boundary would silently
 * truncate; turn that into a build failure (coding standard 10.6). */
APP_TYPE_WIDTH_EQ(APP_U8, AX_U8);
APP_TYPE_WIDTH_EQ(APP_U16, AX_U16);
APP_TYPE_WIDTH_EQ(APP_U32, AX_U32);
APP_TYPE_WIDTH_EQ(APP_U64, AX_U64);
APP_TYPE_WIDTH_EQ(APP_S8, AX_S8);
APP_TYPE_WIDTH_EQ(APP_S16, AX_S16);
APP_TYPE_WIDTH_EQ(APP_S32, AX_S32);
APP_TYPE_WIDTH_EQ(APP_S64, AX_S64);
APP_TYPE_WIDTH_EQ(APP_F32, AX_F32);
APP_TYPE_WIDTH_EQ(APP_F64, AX_F64);
APP_TYPE_WIDTH_EQ(APP_BOOL, AX_BOOL);
APP_TYPE_WIDTH_EQ(APP_SIZE_T, AX_SIZE_T);
APP_TYPE_WIDTH_EQ(APP_CHAR, AX_CHAR);
APP_TYPE_WIDTH_EQ(APP_LONG, AX_LONG);
APP_TYPE_WIDTH_EQ(APP_ULONG, AX_ULONG);
APP_TYPE_WIDTH_EQ(APP_ADDR, AX_ADDR);

/* IVPS ABI mirrors: the neutral capacity must cover the SDK struct dimensions. */
APP_STATIC_ASSERT(SDK_HAL_IVPS_MAX_OUTCHN_NUM >= AX_IVPS_MAX_OUTCHN_NUM,
                  "IVPS channel capacity below the SDK maximum");
APP_STATIC_ASSERT(SDK_HAL_IVPS_MAX_FILTER_NUM == AX_IVPS_MAX_FILTER_NUM_PER_OUTCHN,
                  "IVPS filter-stage count diverges from the SDK");
APP_STATIC_ASSERT(SDK_HAL_IVPS_MAX_POLYGON_POINT_NUM == AX_IVPS_MAX_POLYGON_POINT_NUM,
                  "IVPS polygon vertex count diverges from the SDK");
APP_STATIC_ASSERT(SDK_HAL_IVPS_REGION_MAX_DISP_NUM == AX_IVPS_REGION_MAX_DISP_NUM,
                  "IVPS region display-target count diverges from the SDK");

/**
 * @brief  Fill an SDK frame from the neutral frame description.
 *
 * @param[in]  pstHal  Neutral frame; input.
 * @param[out] pstAx   SDK frame; output, fully overwritten.
 */
APP_VOID sdk_hal_frame_toAx(const SDK_HAL_VIDEO_FRAME_S *pstHal, AX_VIDEO_FRAME_T *pstAx);

/**
 * @brief  Fill the neutral frame description from an SDK frame.
 *
 * @param[in]  pstAx   SDK frame; input.
 * @param[out] pstHal  Neutral frame; output, fully overwritten.
 */
APP_VOID sdk_hal_frame_fromAx(const AX_VIDEO_FRAME_T *pstAx, SDK_HAL_VIDEO_FRAME_S *pstHal);

/**
 * @brief  Map a neutral pixel format to the SDK enum.
 *
 * @return The SDK format, or AX_FORMAT_MAX when the neutral value has no mapping.
 */
AX_IMG_FORMAT_E sdk_hal_format_toAx(SDK_HAL_PIXEL_FORMAT_E eFormat);

/**
 * @brief  Map an SDK pixel format to the neutral enum.
 *
 * @return The neutral format, or SDK_HAL_PIXEL_FORMAT_UNKNOWN when the SDK value has no mapping.
 */
SDK_HAL_PIXEL_FORMAT_E sdk_hal_format_fromAx(AX_IMG_FORMAT_E eFormat);

/**
 * @brief  Bit depth of a neutral pixel format, classified the way the SDK's FBC paths do.
 *
 *         The SDK splits FBC alignment / buffer sizing at AX_FORMAT_YUV400_10BIT: every format
 *         below it is 8-bit, everything above is 10-bit. Callers use this to feed the bit depth
 *         into SDK_HAL_FBC_STRIDE_ALIGN().
 *
 * @param[in] eFormat  Neutral pixel format.
 *
 * @return 8 or 10; an unmapped format is reported as 8-bit, which is the conservative case.
 */
APP_U32 sdk_hal_format_bit_depth(SDK_HAL_PIXEL_FORMAT_E eFormat);

/**
 * @brief  Map a neutral compression mode to the SDK enum.
 */
AX_COMPRESS_MODE_E sdk_hal_compress_toAx(SDK_HAL_COMPRESS_MODE_E eMode);

/**
 * @brief  Map an SDK compression mode to the neutral enum.
 */
SDK_HAL_COMPRESS_MODE_E sdk_hal_compress_fromAx(AX_COMPRESS_MODE_E eMode);

#ifdef __cplusplus
}
#endif

#endif /* _SDK_HAL_INTERNAL_H_ */
