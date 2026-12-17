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
 * @file    com_stereo_tool.h
 * @brief   L4 common support layer - stereo tool set (independent of any ppl, reusable by business layers).
 *
 * Currently provides depth map pseudo-color rendering: renders a U16 depth/disparity map into BGR888 for grid preview,
 * dumping, or subsequent encoding. Implemented as pure C lookup tables with no OpenCV/C++ dependency.
 */
#ifndef _COM_STEREO_TOOL_H_
#define _COM_STEREO_TOOL_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_define.h"

/**
 * @brief Render a U16 depth map into a BGR888 image.
 *
 * Rules match the reference sample:
 *   1. d == 0 is invalid depth and is set to black;
 *   2. otherwise normalize to 0..255 as min(d, u16MaxValue) * 255 / u16MaxValue;
 *   3. look up the TURBO color table with the normalized index to get three BGR bytes.
 *
 * @param[in]  pDepth      U16 depth/disparity map; input.
 * @param[in]  u32Pixels   Number of pixels in pDepth (width * height); input.
 * @param[in]  u16MaxValue Normalization upper limit; input, treated as 2048 when 0.
 * @param[out] pBgrOut     BGR888 output buffer, size u32Pixels * 3; output.
 */
APP_VOID com_stereo_tool_depth_render(const APP_U16 *pDepth, APP_U32 u32Pixels,
                                     APP_U16 u16MaxValue, APP_U8 *pBgrOut);

#ifdef __cplusplus
}
#endif

#endif /* _COM_STEREO_TOOL_H_ */
