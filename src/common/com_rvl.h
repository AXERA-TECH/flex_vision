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
 * @file    com_rvl.h
 * @brief   L4 common support layer - RVL depth frame packer for the UVC YUY2 depth carrier.
 *
 * The stereo depth result is a 640x384 U16 map. It is compressed with the RVLD lossless codec
 * (same format as msp/sample/multi_cam_uvc/rvl.c and pc_python_rcv) and placed at the head of a
 * fixed YUY2-sized carrier buffer, so the host can receive it through a standard YUY2 UVC stream.
 */
#ifndef _COM_RVL_H_
#define _COM_RVL_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_define.h"

#define COM_RVL_HEADER_SIZE     30u   /* RVLD header: magic(4) ver(1) bit(1) w(2) h(2) raw(4) comp(4) seq(4) ts(8) */
#define COM_RVL_VERSION         2u

/**
 * @brief Upper bound of the compressed data of one frame (worst case).
 */
APP_U32 com_rvl_max_compressed(APP_U32 u32Width, APP_U32 u32Height);

/**
 * @brief Compress a U16 depth map into one RVLD frame.
 *
 * @param[out] pu8Out       Output frame buffer (header + compressed payload).
 * @param[in]  u32OutCap    Capacity of pu8Out; must be >= HEADER_SIZE + compressed length.
 * @param[in]  pu8Scratch   Scratch buffer for raw compression; capacity must be com_rvl_max_compressed().
 * @param[in]  pu16Depth    U16 depth map, u32Width * u32Height pixels.
 * @param[in]  u32Width     Depth map width.
 * @param[in]  u32Height    Depth map height.
 * @param[in]  u32Seq       Frame sequence number written into the header.
 * @param[in]  u64TsUs      Timestamp in nanoseconds written into the header.
 *
 * @return Total frame length (header + payload); 0 when compression fails or the frame does not fit.
 */
/**
 * @brief Arguments of com_rvl_build_depth().
 */
typedef struct {
    APP_U8         *pu8Out    ;  /* Output buffer: header followed by the compressed payload */
    APP_U32         u32OutCap ;  /* Capacity of pu8Out in bytes */
    APP_U8         *pu8Scratch;  /* Scratch buffer sized by com_rvl_max_compressed() */
    const APP_U16  *pu16Depth ;  /* U16 depth map, u32Width * u32Height pixels */
    APP_U32         u32Width  ;  /* Depth map width in pixels */
    APP_U32         u32Height ;  /* Depth map height in pixels */
    APP_U32         u32Seq    ;  /* Frame sequence number written into the header */
    APP_U64         u64TsUs   ;  /* Timestamp written into the header, microseconds */
} COM_RVL_DEPTH_ARGS_S;

/**
 * @brief Build one RVLD frame from a U16 depth map.
 *
 * @param[in] pstArgs Argument block; see COM_RVL_DEPTH_ARGS_S.
 *
 * @return Total frame length (header + payload); 0 when compression fails or the frame does not fit.
 */
APP_U32 com_rvl_build_depth(const COM_RVL_DEPTH_ARGS_S *pstArgs);

#ifdef __cplusplus
}
#endif

#endif /* _COM_RVL_H_ */
