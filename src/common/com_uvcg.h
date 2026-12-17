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
 * @file    com_uvcg.h
 * @brief   L4 common support layer - in-process USB UVC gadget builder (configfs).
 *
 * flex_vision used to depend on data/sh/uvc-gadget-composite.sh being started (and stopped in the
 * right order) before/after the application. A wrong script argument or a stale gadget made the USB
 * controller hang. This module builds the gadget from inside the process instead:
 *
 *   gadget "flex_vision_uvc" on UDC 30c00000.dwc3
 *     uvc.0 : one encoded color stream (grid canvas), exactly ONE format / ONE frame size
 * The stereo depth result is composed into the grid canvas, so the gadget exposes no uvc.1.
 *
 * Only one format/frame is advertised on purpose: the VENC output geometry and codec are fixed,
 * and advertising extra formats made Windows select a combination the encoder could not produce.
 */
#ifndef _COM_UVCG_H_
#define _COM_UVCG_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_define.h"

/** Codec carried by the color UVC stream, matching [Encode] nEncoderType. */
typedef enum {
    COM_UVCG_CODEC_H264 = 0,     /* framebased, H.264 GUID */
    COM_UVCG_CODEC_H265 = 1,     /* framebased, H.265 GUID */
    COM_UVCG_CODEC_MJPEG = 2,    /* mjpeg */
} COM_UVCG_CODEC_E;

/**
 * @brief Gadget description derived from the ini and the media configuration.
 *
 * This is the gadget-side projection of the color entry in COM_UVC_CFG_S: only what configfs
 * must advertise is kept here. The depth result is composed into the grid canvas, so the gadget
 * exposes uvc.0 only.
 */
typedef struct {
    APP_BOOL bColorEnable ;       /* Create uvc.0 (encoded grid canvas). */
    APP_S32 s32Codec     ;       /* COM_UVCG_CODEC_E. */
    APP_U32 u32Width     ;       /* Color stream geometry (grid canvas). */
    APP_U32 u32Height    ;
    APP_U32 u32Fps       ;
    APP_U32 u32MaxFrameSize;     /* Upper bound of one encoded frame. */
} COM_UVCG_CFG_S;

/**
 * @brief Build and bind the UVC gadget.
 *
 * The function is idempotent for its own gadget: a stale "flex_vision_uvc" is unbound and removed
 * first. If another gadget (for example sample_multi_cam_uvc) currently owns the UDC, it refuses to
 * touch it and returns an error, so the running sample keeps working.
 *
 * @param[in] pCfg Gadget description; the color stream must be enabled.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 */
APP_S32 com_uvcg_start(const COM_UVCG_CFG_S *pCfg);

/**
 * @brief Unbind and remove the gadget created by com_uvcg_start().
 *
 * Safe to call when nothing was created; it only touches the fixed "flex_vision_uvc" directory.
 *
 * @return APP_SUCCESS always.
 */
APP_S32 com_uvcg_stop(APP_VOID);

#ifdef __cplusplus
}
#endif

#endif /* _COM_UVCG_H_ */
