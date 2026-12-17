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
 * @file    sdk_hal_ives.h
 * @brief   L3 SDK adaptation layer - interface declarations for IVES motion detection (MD) configuration and result statistics.
 *
 * Responsibility: provide the L2 business layer with the ability to "create/destroy MD channels, send frames for detection, and count motion macro blocks",
 *       and define the channel configuration and runtime context structures passed across layers.
 *
 * Key design points:
 * - MD channel count maps one-to-one to the camera count; the channel index is the array index, which simplifies per-camera release;
 * - macro block size determines detection granularity and cannot be changed after channel creation; changing resolution requires destroy and recreate;
 * - the context stores macro block row/column counts and motion statistics so the upper layer can derive the motion area ratio.
 */
#ifndef _SDK_HAL_IVES_H_
#define _SDK_HAL_IVES_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_define.h"
#include "sdk_hal_base.h"

/*==============================================================================
 * SDK-neutral mirror types (mapped onto AX_* inside sdk_hal_ives.c)
 *============================================================================*/

/* MD channel number; the SDK treats it as a plain integer channel index. */
typedef APP_S32 SDK_HAL_IVES_MD_CHN;

/* Motion detection algorithm mode; the mirror reuses the SDK numeric order. */
typedef enum {
    SDK_HAL_IVES_ALG_MODE_REF = 0,
    SDK_HAL_IVES_ALG_MODE_BUTT,
} SDK_HAL_IVES_ALG_MODE_E;

/* Macro block threshold descriptor: one 0/1 flag per macro block. */
typedef struct {
    APP_U32 u32Count;   /* Macro block count */
    APP_U8 *pMbThrs;    /* Threshold of each macro block */
} SDK_HAL_IVES_MB_THR_S;

/* Connected component result; only the region count is exposed to L2. */
typedef struct {
    APP_U32 u32AreaThrs;    /* Area threshold in pixels */
    APP_U32 u32RegionNum;   /* Number of valid regions */
} SDK_HAL_IVES_CCBLOB_S;

/*==============================================================================
 * Constant definitions
 *============================================================================*/

/* Upper limit of MD channels: one detection channel per sensor (AX615 supports 2). */
#ifndef APP_MD_CHN_NUM
#define APP_MD_CHN_NUM                 (APP_MAX_CAMERA_NUM)  /* upper bound; the real per-chip limit is checked in sdk_hal_ives.c */
#endif

/* Default MD macro block width. */
#define APP_MD_DEF_MB_SIZE_W           32
/* Default MD macro block height. */
#define APP_MD_DEF_MB_SIZE_H           32

/*==============================================================================
 * Data structures visible to the L2 layer
 *============================================================================*/

/**
 * @brief MD channel configuration.
 */
typedef struct {
    APP_BOOL          bChnEnable               ;  /* Whether this channel is enabled. */
    APP_S32          mdChn                    ;  /* MD channel number. */
    SDK_HAL_IVES_ALG_MODE_E enAlgMode         ;  /* Algorithm mode. */
    APP_U32           u32Width                 ;  /* Input width (also the detection region width). */
    APP_U32           u32Height                ;  /* Input height (also the detection region height). */
    APP_U32           u32MbSize                ;  /* Macro block size (width equals height); cannot be changed after channel creation. */
    APP_U8            u8ThrY                   ;  /* Y component threshold used to decide whether a macro block contains motion. */
    }                SDK_HAL_IVES_MD_CHN_CFG_S;

/**
 * @brief MD initialization parameters.
 */
typedef struct {
    APP_U32 u32ChnCnt                   ;    /* Number of channels. */
    const SDK_HAL_IVES_MD_CHN_CFG_S *pChnCfg ;    /* Channel configuration table. */
    }      SDK_HAL_IVES_MD_SETUP_ARGS_S;

/*==============================================================================
 * L3 internal data structures
 *============================================================================*/

/**
 * @brief IVES management handle (opaque pointer allocated and released by the HAL layer).
 */
typedef APP_VOID *IVES_HANDLE;

/**
 * @brief IVES runtime context.
 */
typedef struct {
    APP_BOOL                   bIvesInited                       ;  /* Whether IVES is initialized. */
    APP_BOOL                   bMdInited                         ;  /* Whether MD is initialized. */
    APP_BOOL                   bChnCreated[APP_MD_CHN_NUM]       ;  /* Creation state of each MD channel. */
    SDK_HAL_IVES_MD_CHN_CFG_S stChnCfg[APP_MD_CHN_NUM]          ;  /* Cached configuration of each MD channel. */
    APP_U32                    u32ChnCnt                         ;  /* Number of configured channels. */
    APP_U32                    nMbCols[APP_MD_CHN_NUM]           ;  /* Macro block column count of each channel. */
    APP_U32                    nMbRows[APP_MD_CHN_NUM]           ;  /* Macro block row count of each channel. */
    APP_U64                    nProcessCount[APP_MD_CHN_NUM]     ;  /* Accumulated processed frame count of each channel. */
    APP_U64                    nMotionCount[APP_MD_CHN_NUM]      ;  /* Accumulated number of frames judged as motion for each channel. */
    APP_U32                    nLastMotionMbCount[APP_MD_CHN_NUM];  /* Motion macro block count from the latest run of each channel. */
    }                         SDK_HAL_IVES_CTX_S                ;

/*==============================================================================
 * Interfaces visible to the L2 layer
 *============================================================================*/

/**
 * @brief Initialize IVES MD channels.
 *
 * @param[in]  pArgs         MD initialization configuration parameters.
 * @param[out] ives_handle   Output IVES management handle.
 *
 * @return APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note  On failure the resources are rolled back in reverse order; a half-initialized handle is never returned.
 */
APP_S32 sdk_hal_ives_md_setup(const SDK_HAL_IVES_MD_SETUP_ARGS_S *pArgs, IVES_HANDLE *ives_handle);

/**
 * @brief Deinitialize IVES MD channels.
 *
 * @param[in] ives_handle  IVES management handle.
 *
 * @return APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note  Returns success immediately when the handle is NULL and may be called repeatedly; the handle memory is released on return, so the caller must clear its own copy.
 */
APP_S32 sdk_hal_ives_md_teardown(IVES_HANDLE ives_handle);

/**
 * @brief Run one IVES motion detection pass.
 *
 * @param[in]  ives_handle  IVES management handle.
 * @param[in]  nMdChn       MD channel number.
 * @param[in]  pstCur       Current input image (the Y plane virtual address is filled in internally).
 * @param[out] pstResult    Output MD result (macro block threshold array).
 * @param[out] pstBlob      Output connected component (CCBLOB) result.
 *
 * @return APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note  The first frame is treated as the reference frame and all threshold results are 0; the frame must be released with AX_IVPS_ReleaseChnFrame after processing.
 */
APP_S32 sdk_hal_ives_process(IVES_HANDLE ives_handle, APP_S32 nMdChn,
                            const SDK_HAL_VIDEO_FRAME_S *pstCur, SDK_HAL_IVES_MB_THR_S *pstResult,
                            SDK_HAL_IVES_CCBLOB_S *pstBlob);

/**
 * @brief Count motion macro blocks.
 *
 * @param[in]  ives_handle     IVES management handle.
 * @param[in]  pResult         MD processing result.
 * @param[out] pMotionMbCount  Output motion macro block count.
 *
 * @return APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note  Read-only statistics; the MD result is not modified. Combine with the macro block row/column counts in the context to derive the motion area ratio.
 */
APP_S32 sdk_hal_ives_md_countMotionMb(IVES_HANDLE ives_handle, const SDK_HAL_IVES_MB_THR_S *pResult,
                                     APP_U32 *pMotionMbCount);

/**
 * @brief Destroy a single MD channel.
 *
 * @param[in] ives_handle  IVES management handle.
 * @param[in] nMdChn       MD channel number.
 *
 * @return APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note  The creation state flag inside the handle is not updated; after a channel created by setup is destroyed, the caller must synchronize the state itself.
 */
APP_S32 sdk_hal_ives_md_destroy(IVES_HANDLE ives_handle, APP_S32 nMdChn);

/**
 * @brief Create a single MD channel.
 *
 * @param[in] ives_handle  IVES management handle.
 * @param[in] nMdChn       MD channel number.
 * @param[in] pChnCfg      Pointer to the MD channel configuration.
 *
 * @return APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note  Returns success without creating the channel when it is disabled in the configuration; macro block size cannot be changed after channel creation.
 */
APP_S32 sdk_hal_ives_md_creat(IVES_HANDLE ives_handle, APP_S32 nMdChn,
                             const SDK_HAL_IVES_MD_CHN_CFG_S *pChnCfg);

#ifdef __cplusplus
}
#endif

#endif /* _SDK_HAL_IVES_H_ */
