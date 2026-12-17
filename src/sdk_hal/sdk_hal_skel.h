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
 * @file    sdk_hal_skel.h
 * @brief   L3 SDK adaptation layer - declarations for SKEL/NPU detection config, callbacks and frame send interfaces.
 *
 * Responsibility: provide the L2 business layer with per-channel detection handle creation, result callback registration and image frame submission,
 *       and define the channel config and runtime context structures passed across layers.
 *
 * Key design points:
 * - One SKEL channel maps to one camera; the channel index is the array index, which simplifies per-channel resource reclamation;
 * - The callback is a neutral SDK_HAL_SKEL_RESULT_CB; sdk_hal_skel.c registers its own
 *   trampoline with the SDK and converts AX_SKEL_* results before dispatching upward;
 * - The runtime context (handles, configs, statistics) lives in sdk_hal_skel.c so no AX type
 *   reaches this header; the callback thread and the send thread access it concurrently.
 */
#ifndef _SDK_HAL_SKEL_H_
#define _SDK_HAL_SKEL_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_define.h"
#include "sdk_hal_base.h"

/*==============================================================================
 * SDK-neutral mirror types (mapped onto AX_SKEL_* inside sdk_hal_skel.c)
 *============================================================================*/

/* Neutral pipeline id; values come from SDK_HAL_SKEL_PPL_* in platform_caps.h. */
typedef APP_S32 SDK_HAL_SKEL_PPL_E;

/* Detection box in source frame coordinates, mirror of AX_SKEL_RECT_T */
typedef struct {
    APP_F32 fX;
    APP_F32 fY;
    APP_F32 fW;
    APP_F32 fH;
} SDK_HAL_SKEL_RECT_S;

/* One detection object, mirror of the rect part of AX_SKEL_OBJECT_ITEM_T */
typedef struct {
    SDK_HAL_SKEL_RECT_S stRect;
} SDK_HAL_SKEL_OBJECT_ITEM_S;

/* Detection result, mirror of AX_SKEL_RESULT_T */
typedef struct {
    APP_U32                     nObjectSize;      /* number of detection objects */
    SDK_HAL_SKEL_OBJECT_ITEM_S *pstObjectItems;   /* detection object array */
    APP_U32                     nOriginalWidth;   /* source frame width */
    APP_U32                     nOriginalHeight;  /* source frame height */
    APP_U32                     nStreamId;        /* SKEL channel that produced the result */
} SDK_HAL_SKEL_RESULT_S;

/**
 * @brief SKEL management handle (opaque pointer, allocated and freed by the HAL layer).
 */
typedef APP_VOID *SKEL_HANDLE;

/**
 * @brief Detection result callback, mirror of AX_SKEL_RESULT_CALLBACK_FUNC.
 * @note  Invoked from the SDK result thread; the result and its object array are only
 *        valid for the duration of the call.
 */
typedef APP_VOID (*SDK_HAL_SKEL_RESULT_CB)(SKEL_HANDLE skel_handle, SDK_HAL_SKEL_RESULT_S *pstResult,
                                           APP_VOID *pUserData);

/*==============================================================================
 * Constant definitions
 *============================================================================*/

/* Upper bound on SKEL channel count: one detection channel per sensor. */
#ifndef APP_SKEL_CHN_NUM
#define APP_SKEL_CHN_NUM               APP_MAX_CAMERA_NUM
#endif

/*==============================================================================
 * Data structures visible to the L2 layer
 *============================================================================*/

/**
 * @brief SKEL channel configuration.
 */
typedef struct {
    APP_BOOL               bChnEnable            ;   /* Whether the channel is enabled. */
    SDK_HAL_SKEL_PPL_E     ePpl                  ;   /* Algorithm pipeline (PPL) type. */
    APP_U32                u32Width              ;   /* Input width. */
    APP_U32                u32Height             ;   /* Input height. */
    APP_U32                u32FrameDepth         ;   /* Frame send queue depth. */
    APP_U32                u32FrameCacheDepth    ;   /* Reference frame cache depth; a larger value consumes more VB. */
    APP_U32                u32NpuType            ;   /* NPU type. */
    APP_S32                s32SkelChn            ;   /* SKEL channel number. */
    SDK_HAL_SKEL_RESULT_CB func_cb               ;   /* Detection result callback. */
    APP_VOID              *pUserData             ;   /* User data passed through to the detection result callback. */
    }                     SDK_HAL_SKEL_CHN_CFG_S;

/**
 * @brief SKEL initialization parameters.
 */
typedef struct {
    APP_U32 u32ChnCnt                ;       /* Channel count. */
    const SDK_HAL_SKEL_CHN_CFG_S *pChnCfg      ;    /* Channel config table. */
    const APP_CHAR                *pStrModelPath;    /* Model directory (ultimately resolves to the <W>x<H>/{full|part} level). */
    }      SDK_HAL_SKEL_SETUP_ARGS_S;

/*==============================================================================
 * Interfaces visible to the L2 layer
 *============================================================================*/

/**
 * @brief Initialize the SKEL module.
 *
 * @param[in]  pArgs         SKEL initialization parameters.
 * @param[out] skel_handle   Output SKEL management handle.
 *
 * @return APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note  The NPU engine is initialized centrally by sdk_hal_base_init; this interface only handles SKEL module init and handle creation.
 */
APP_S32 sdk_hal_skel_setup(const SDK_HAL_SKEL_SETUP_ARGS_S *pArgs, SKEL_HANDLE *skel_handle);

/**
 * @brief Deinitialize the SKEL module.
 *
 * @param[in] skel_handle  SKEL management handle.
 *
 * @return APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note  Returns success directly when the handle is NULL, and may be called repeatedly; the handle memory is freed after return, so the caller must set it to NULL.
 */
APP_S32 sdk_hal_skel_teardown(SKEL_HANDLE skel_handle);

/**
 * @brief Check whether the platform supports the specified pipeline type.
 *
 * @param[in] ePpl  Pipeline (PPL) type.
 *
 * @return APP_TRUE  Supported
 * @return APP_FALSE Not supported, or capability retrieval failed
 */
APP_BOOL sdk_hal_skel_isPplSupported(SDK_HAL_SKEL_PPL_E ePpl);

/**
 * @brief Send one image frame to SKEL.
 *
 * @param[in] skel_handle  SKEL management handle.
 * @param[in] s32SkelChn   SKEL channel number.
 * @param[in] pFrame       Video frame to be sent for detection, in SDK-neutral form.
 *
 * @return APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note  Returns APP_ERR_BUF_FULL when the queue is full, which is normal backpressure; the caller can drop the frame.
 *        The blkId in the frame must resolve to a virtual address, otherwise SKEL cannot access the data.
 */
APP_S32 sdk_hal_skel_sendFrame(SKEL_HANDLE skel_handle, APP_S32 s32SkelChn, const SDK_HAL_VIDEO_FRAME_S *pFrame);

/**
 * @brief Destroy the SKEL handle of a single channel.
 *
 * @param[in] skel_handle  SKEL management handle.
 * @param[in] s32SkelChn   SKEL channel number.
 *
 * @return APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note  Returns success when the channel is not created (idempotent) and never destroys other channels by mistake.
 */
APP_S32 sdk_hal_skel_destroy(SKEL_HANDLE skel_handle, APP_S32 s32SkelChn);

/**
 * @brief Create the SKEL handle of a single channel.
 *
 * @param[in] skel_handle  SKEL management handle.
 * @param[in] s32SkelChn   SKEL channel number.
 * @param[in] pChnCfg      SKEL channel config pointer.
 *
 * @return APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note  Creating the same channel twice returns a parameter error directly; call the destroy interface first;
 *        on creation failure the allocated handle is rolled back, leaving no partial state.
 */
APP_S32 sdk_hal_skel_creat(SKEL_HANDLE skel_handle, APP_S32 s32SkelChn,
                          const SDK_HAL_SKEL_CHN_CFG_S *pChnCfg);


#ifdef __cplusplus
}
#endif

#endif /* _SDK_HAL_SKEL_H_ */
