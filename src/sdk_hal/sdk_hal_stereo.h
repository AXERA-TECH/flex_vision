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
 * @file    sdk_hal_stereo.h
 * @brief   L3 SDK adaptation layer - stereo depth (GDC undistortion + NPU inference) interface.
 *
 * Responsibility: hide AX_ENGINE / AX_IVPS_GDC / AX_POOL usage details from the L2 layer and
 *       expose only the four actions setup / run / release / teardown.
 *
 * Design notes:
 * - the depth model takes two independent NV12 frames (left/right), not a stitched panorama;
 * - undistortion uses AX_IVPS_GdcWorkRun with one calibration mesh per view;
 *   when the input resolution differs from the calibration resolution, AX_IVPS_CropResizeTdp scales it to the calibration size first;
 * - the model outputs a float disparity map; callers usually convert with value*16 to U16 (U12.4).
 */
#ifndef _SDK_HAL_STEREO_H_
#define _SDK_HAL_STEREO_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_define.h"
#include "sdk_hal_base.h"

#define SDK_HAL_STEREO_EYE_NUM        2      /* number of views: left and right */
#define SDK_HAL_STEREO_MODEL_W        640    /* model input width */
#define SDK_HAL_STEREO_MODEL_H        384    /* model input height */

/**
 * @brief Stereo depth setup parameters, filled by the L2 layer from the ini file.
 */
typedef struct {
    APP_BOOL bEnableGdc                          ;  /* whether to run GDC undistortion before inference. */
    APP_CHAR szModelPath[APP_PATH_LEN]           ;  /* NPU model file path. */
    APP_CHAR szLeftMesh[APP_PATH_LEN]            ;  /* left view calibration mesh (hex text). */
    APP_CHAR szRightMesh[APP_PATH_LEN]           ;  /* right view calibration mesh (hex text). */
    APP_U32  u32CalibWidth                       ;  /* input width used when calibrating the mesh. */
    APP_U32  u32CalibHeight                      ;  /* input height used when calibrating the mesh. */
    APP_U32  u32OutWidth                         ;  /* model input width (640). */
    APP_U32  u32OutHeight                        ;  /* model input height (384). */
    }       SDK_HAL_STEREO_SETUP_ARGS_S         ;

/**
 * @brief Stereo inference result.
 *
 * pDisparity points to a block of memory in the handle's internal output pool; the caller must call
 * sdk_hal_stereo_release() after consuming it.
 */
typedef struct {
    APP_U32          u32Width                    ;  /* model output width. */
    APP_U32          u32Height                   ;  /* model output height. */
    const APP_F32   *pDisparity                  ;  /* float disparity map with w*h elements. */
    APP_U32          u32DisparityBytes           ;  /* disparity map size in bytes. */
    const APP_VOID  *pConfidence                 ;  /* optional confidence map; may be NULL. */
    APP_U32          u32ConfidenceBytes          ;  /* confidence map size in bytes. */
    APP_U32         nBlockId                    ;  /* POOL block ID holding the output; opaque to the caller. */
    }               SDK_HAL_STEREO_RESULT_S     ;

/* Stereo depth handle; actually points to SDK_HAL_STEREO_S in sdk_hal_stereo.c. */
typedef APP_VOID *STEREO_HANDLE;

/**
 * @brief Create the stereo depth pipeline (load model, create GDC on demand, create output pool).
 *
 * @param[in]  pArgs    setup parameters; in.
 * @param[out] phStereo stereo handle; out.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note   Any resource creation failure goes through a unified rollback path and leaves no half-initialized handle;
 *         once created, the model data stays resident in memory and no file is read at runtime.
 * @note   u32CalibWidth/u32CalibHeight of 0 means the model size is used; when bEnableGdc is APP_FALSE
 *         no mesh is loaded and only scaling is done.
 */
APP_S32 sdk_hal_stereo_setup(const SDK_HAL_STEREO_SETUP_ARGS_S *pArgs, STEREO_HANDLE *phStereo);

/**
 * @brief Destroy the stereo depth pipeline and release all resources.
 *
 * @param[in] hStereo stereo handle; in.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note   The release order matters: destroy the GDC handles first, then free the mesh memory they reference,
 *         and finally destroy the output pool and inference engine; reversing the order leaves dangling physical addresses.
 * @note   The handle is invalid after this call and must not be passed to run/release. Not idempotent (the handle is freed).
 */
APP_S32 sdk_hal_stereo_teardown(STEREO_HANDLE hStereo);

/**
 * @brief Run one stereo inference (scale/undistort, then NPU inference).
 *
 * @param[in]  hStereo stereo handle; in.
 * @param[in]  pLeft   left NV12 frame; in.
 * @param[in]  pRight  right NV12 frame; in.
 * @param[out] pResult disparity result; out. Call sdk_hal_stereo_release() when done.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note   Fixed intermediate frame buffers are reused internally, so one handle must not be called concurrently from multiple threads.
 * @note   A successful return does not mean resources were returned: the block in pResult must be released,
 *         otherwise inference breaks once the 4 output blocks are exhausted and AX_POOL_GetBlock fails.
 */
APP_S32 sdk_hal_stereo_run(STEREO_HANDLE hStereo,
                          const SDK_HAL_VIDEO_FRAME_S *pLeft,
                          const SDK_HAL_VIDEO_FRAME_S *pRight,
                          SDK_HAL_STEREO_RESULT_S *pResult);

/**
 * @brief Return the output pool block held by one inference.
 *
 * @param[in] hStereo stereo handle; in.
 * @param[in] pResult result returned by sdk_hal_stereo_run(); in.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note   Idempotent: repeated calls only see nBlockId already reset to the invalid value and do not return it twice.
 * @note   After release, the disparity data pointed to by pResult is invalid immediately; the caller must consume it first.
 */
APP_S32 sdk_hal_stereo_release(STEREO_HANDLE hStereo, SDK_HAL_STEREO_RESULT_S *pResult);

#ifdef __cplusplus
}
#endif

#endif /* _SDK_HAL_STEREO_H_ */
