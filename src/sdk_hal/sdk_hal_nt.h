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
 * @file    sdk_hal_nt.h
 * @brief   L3 SDK HAL - NT debug network utility init/de-init interface declarations.
 *
 * Provides board-side access registration for host debugging tools such as AxTuner: each sensor corresponds to one VIN pipe,
 * and this module registers the association between the pipe and its preview VENC channels with the NT Stream service.
 * The configuration structure is filled by media_front_ppl from the ini; this layer parses no configuration files.
 * Note that the VIN pipe number must come from the ini nPipeId, not the sensor array index (cam0->pipe0, cam1->pipe2).
 *
 * This header is SDK-neutral: it exposes only APP_* types and the opaque handle below, so upper layers never see ax_*.h.
 */
#ifndef _SDK_HAL_NT_H_
#define _SDK_HAL_NT_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_define.h"

#define SDK_HAL_NT_SENSOR_MAX_NUM  8    /**< Maximum number of sensors registered with NT (must cover APP_MAX_CAMERA_NUM). */
#define SDK_HAL_NT_MOD_MAX_NUM     16   /**< Maximum number of channels registered per module type (IVPS/VENC/VPP). */

/**
 * @brief NT VENC channel configuration information.
 */
typedef struct {
    APP_U32 u32VencChn           ;  /* VENC channel number. */
    APP_U8  bJpeg                ;  /* APP_TRUE for JPEG channels; they have no rate control and are skipped. */
    APP_U32 u32PipeId            ;  /* Owning pipe (sensor) number, used to filter registration by pipe. */
    }      SDK_HAL_NT_VENC_CHN_CFG_S;

/**
 * @brief NT IVPS channel configuration information.
 */
typedef struct {
    APP_U32 u32IvpsChn           ;  /* IVPS channel number. */
    APP_U32 s32GrpId             ;  /* IVPS group ID. */
    }      SDK_HAL_NT_IVPS_CHN_CFG_S;

/**
 * @brief NT VPP channel configuration information.
 */
typedef struct {
    APP_U32 u32VppChn           ;   /* VPP channel number. */
    APP_U8  bVppEnable          ;   /* Whether to enable VPP debug registration. */
    }      SDK_HAL_NT_VPP_CHN_CFG_S;

/**
 * @brief NT sensor channel configuration information.
 */
typedef struct {
    APP_U32  u32PipeId                          ;  /* VIN pipe number bound to this sensor (from ini nPipeId). */
    APP_U32  u32StreamPort                      ;  /* NT Stream service port; 0 means this channel is not configured. */
    APP_U32  u32CtrlPort                        ;  /* NT Ctrl service port; 0 means this channel is not configured. */
    APP_CHAR strTuningBin[APP_PATH_LEN]         ;  /* Normal sensor tuning bin path. */
    APP_CHAR strLongFrameTuningBin[APP_PATH_LEN];  /* Long-frame sensor tuning bin path (used in HDR scenarios). */
    }       SDK_HAL_NT_SENSOR_CFG_S               ;

/**
 * @brief NT service input configuration information.
 *
 * @note The valid entries of each array are determined by the corresponding u32XxxCnt; sensor entries are considered valid when StreamPort/CtrlPort are non-zero.
 */
typedef struct {
    APP_U32                       u32SensorCnt                            ;  /* Number of NT sensors. */
    APP_U32                       u32IvpsCnt                              ;  /* Number of NT IVPS channels. */
    APP_U32                       u32VencCnt                              ;  /* Number of NT VENC channels. */
    APP_U32                       u32VppCnt                               ;  /* Number of NT VPP channels. */
    SDK_HAL_NT_SENSOR_CFG_S       stSensorCfg[SDK_HAL_NT_SENSOR_MAX_NUM]   ;  /* NT sensor configuration array. */
    SDK_HAL_NT_IVPS_CHN_CFG_S     stIvpsChnCfg[SDK_HAL_NT_MOD_MAX_NUM]     ;  /* NT IVPS configuration array. */
    SDK_HAL_NT_VENC_CHN_CFG_S     stVencChnCfg[SDK_HAL_NT_MOD_MAX_NUM]     ;  /* NT VENC configuration array. */
    SDK_HAL_NT_VPP_CHN_CFG_S      stVppChnCfg[SDK_HAL_NT_MOD_MAX_NUM]      ;  /* NT VPP configuration array. */
    }                             SDK_HAL_NT_CFG_S                        ;

/**
 * @brief NT service handle (opaque pointer; the session context is private to sdk_hal_nt.c).
 */
typedef APP_VOID *SDK_HAL_NT_HANDLE;

/**
 * @brief Initialize the NT debug service.
 *
 * @param[in]  pstNtCfg  NT service configuration parameters (including sensor/IVPS/VENC/VPP channel configuration).
 * @param[out] nt_handle Output NT management handle; set to NULL on failure.
 *
 * @return APP_SUCCESS Initialization succeeded (also returns success when there is no valid sensor, with a NULL handle).
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL.
 * @return APP_ERR_INVALID_PARAM No valid sensor configuration is available.
 * @return APP_ERR_MALLOC_FAILED Handle memory allocation failed.
 * @return APP_ERR_INIT_FAILED NT Stream/Ctrl initialization failed.
 *
 * @note Must be called before VIN/VENC stream creation; the SDK-side Stream/Ctrl services are initialized only once.
 * @note The returned handle must be released by sdk_hal_nt_deInit, otherwise handle memory leaks and the NT service stays resident.
 */
APP_S32 sdk_hal_nt_init(const SDK_HAL_NT_CFG_S *pstNtCfg, SDK_HAL_NT_HANDLE *nt_handle);

/**
 * @brief De-initialize the NT debug service.
 *
 * @param[in] nt_handle NT management handle, may be NULL (returns an error directly when NULL).
 *
 * @return APP_SUCCESS Release succeeded.
 * @return APP_ERR_POINTER_INVALID The handle is NULL.
 *
 * @note Internally stops the SDK-side Ctrl/Stream services before freeing the handle memory; the handle becomes invalid after the call and must not be reused.
 */
APP_S32 sdk_hal_nt_deInit(SDK_HAL_NT_HANDLE nt_handle);

#ifdef __cplusplus
}
#endif

#endif /* _SDK_HAL_NT_H_ */
