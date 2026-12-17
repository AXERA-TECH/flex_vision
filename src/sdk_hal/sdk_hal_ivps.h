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
 * @file    sdk_hal_ivps.h
 * @brief   L3 SDK adaptation layer - IVPS data structures and API declarations.
 *
 * Responsibility: translate the L2 "group / channel / filter" config into AX_IVPS Group and Pipeline attributes,
 *       and provide start/stop, live parameter update, and frame fetch / return APIs for the channel path.
 *
 * Key design points:
 * - One IVPS Group can have multiple output channels, all described by tSdkHalIvpsFilter[chn+1][filter],
 *   with slot 0 reserved for the Group root filter (GDC) and channels starting at 1;
 * - Each channel has at most two filter stages: stage 0 is the main scale output, stage 1 is for secondary overlays such as OSD;
 * - SDK enums do not leak out: the L2 layer uses only this file's HAL structures, and the mapping is done inside the .c file.
 */
#ifndef _SDK_HAL_IVPS_H_
#define _SDK_HAL_IVPS_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_define.h"
#include "sdk_hal_base.h"

/*==============================================================================
 * Constant definitions
 *============================================================================*/

/* Capacity of the IVPS group-ID space, not a topology policy: the media layer decides the
 * actual groups and PLAT_IVPS_MAX_GRP_NUM bounds them. Kept generous for data-driven layouts. */
#define SDK_HAL_IVPS_MAX_GRP_NUM            (4 * APP_MAX_CAMERA_NUM)

/* Maximum output channels per IVPS Group. This is the cross-platform capacity; the effective
 * limit is PLAT_IVPS_MAX_CHN_PER_GRP. The filter table has one extra row for the group root. */
#define SDK_HAL_IVPS_MAX_OUTCHN_NUM         6

/* Maximum number of filter stages per channel. */
#define SDK_HAL_IVPS_MAX_FILTER_NUM         2

/* Maximum vertex count of a polygon region. */
#define SDK_HAL_IVPS_MAX_POLYGON_POINT_NUM  10

/* Maximum number of display targets in one region group. */
#define SDK_HAL_IVPS_REGION_MAX_DISP_NUM    32

/*==============================================================================
 * Data structures visible to the L2 layer
 *============================================================================*/

/**
 * @brief IVPS channel usage enum (note).
 *
 * MEIDA_IVPS_CHN_FUNC_E is defined in media_ctrl/media_cfg.h and is not redefined here,
 * to avoid the two enums drifting apart; it is visible through the media_cfg.h -> sdk_hal_ivps.h include chain.
 */



/**
 * @brief IVPS feature switch configuration.
 */
typedef struct {
    APP_BOOL bGrpCrop               ;        /* Group-level crop switch */
    APP_BOOL bGrpLdc                ;        /* Group-level LDC distortion correction switch */
    APP_BOOL bGrpPool               ;        /* Group-level memory pool switch */

    APP_BOOL bChnPool               ;        /* Channel-level memory pool switch */
    APP_BOOL bChnCrop               ;        /* Channel-level crop switch */
    APP_BOOL bChnAttr               ;        /* Channel attribute setting switch */
    APP_BOOL bChnCompress           ;        /* Channel compression mode switch */

    APP_BOOL bCsc                   ;        /* Color space conversion switch */
    APP_BOOL bSharpen               ;        /* Sharpen switch */
    APP_BOOL bMosaic                ;        /* Mosaic switch */
    APP_BOOL bOsd                   ;        /* OSD overlay switch */

    APP_BOOL bRegion                ;        /* Region overlay switch */
    }       SDK_HAL_IVPS_FUNC_CFG_S;

/**
 * @brief LDC distortion correction parameters.
 */
typedef struct {
    APP_BOOL bAspect               ;         /* Keep aspect ratio */
    APP_S16  nXRatio               ;         /* Horizontal field-of-view ratio [0, 100] */
    APP_S16  nYRatio               ;         /* Vertical field-of-view ratio [0, 100] */
    APP_S16  nXYRatio              ;         /* Combined field-of-view ratio [0, 100], used when bAspect is true */
    APP_S16  nCenterXOffset        ;         /* Horizontal distortion center offset [-511, 511] */
    APP_S16  nCenterYOffset        ;         /* Vertical distortion center offset [-511, 511] */
    APP_S16  nDistortionRatio      ;         /* Distortion coefficient [-10000, 10000] */
    APP_S8   s8SpreadCoef          ;         /* Spread coefficient [-18, 18] */
    }       SDK_HAL_IVPS_LDC_CFG_S;

/* Coordinate mode of a crop/region rectangle; the mirror reuses the SDK numeric order. */
typedef enum {
    SDK_HAL_IVPS_COORD_ABS = 0,
    SDK_HAL_IVPS_COORD_RATIO,
    SDK_HAL_IVPS_COORD_BUTT,
} SDK_HAL_IVPS_COORD_E;

/* Rectangle in the SDK crop/region convention (signed origin, unsigned size). */
typedef struct {
    APP_S16 nX;
    APP_S16 nY;
    APP_U16 nW;
    APP_U16 nH;
} SDK_HAL_IVPS_RECT_S;

/* Point in the SDK crop/region convention. */
typedef struct {
    APP_S16 nX;
    APP_S16 nY;
} SDK_HAL_IVPS_POINT_S;

/**
 * @brief IVPS crop parameters.
 */
typedef struct {
    APP_BOOL                  bEnable                ;  /* Enable crop */
    SDK_HAL_IVPS_COORD_E      eCoordMode             ;  /* Coordinate mode (absolute / relative) */
    SDK_HAL_IVPS_RECT_S       tCropRect              ;  /* Crop region */
    }                         SDK_HAL_IVPS_CROP_CFG_S;

/* Scaler interpolation type; the numeric value mirrors the SDK AX_IVPS_SCL_TYPE_E so the value
 * can be cast straight through. AUTO is deliberately omitted: its behaviour is undefined per
 * platform, and the data-driven topology only needs the two explicit modes. */
typedef enum {
    SDK_HAL_IVPS_SCL_BILINEAR    = 1,  /* bilinear; falls back to the multi-phase scaler when short of it */
    SDK_HAL_IVPS_SCL_PHASE_FILTER = 2, /* force the multi-phase scaler; errors when none is available */
} SDK_HAL_IVPS_SCL_TYPE_E;

/** FBC policy for one IVPS output stage. AUTO is resolved by sdk_hal_ivps.c. */
typedef enum {
    SDK_HAL_FBC_POLICY_AUTO = -1,
    SDK_HAL_FBC_POLICY_OFF  = 0,
    SDK_HAL_FBC_POLICY_ON   = 1,
} SDK_HAL_FBC_POLICY_E;

/**
 * @brief IVPS Filter configuration.
 *
 * Notes:
 * - Most channel-level configs defined by the SDK are ultimately mapped onto Filters;
 * - This structure describes a single Filter's output resolution, cascade relation, and compression attributes.
 */
typedef struct {
    APP_S32  s32IvpsChn               ;      /* IVPS channel ID; must equal the containing row index - 1 */
    APP_U32  u32Width                 ;      /* Output width */
    APP_U32  u32Height                ;      /* Output height */
    APP_U32  u32DstFps                ;      /* Target frame rate (together with the Group input frame rate it determines FRC) */
    APP_BOOL bCascadePrevChn          ;      /* Cascade the previous channel stage output (meaningful only for filter stage 1) */
    APP_BOOL bInplace                 ;      /* Process in place (saves one memory round trip) */
    APP_BOOL bVgpEngine               ;      /* Output via the VGP engine (weaker scaling but fewer resources) */
    SDK_HAL_FBC_POLICY_E eFbcPolicy    ;      /* FBC output policy: AUTO lets L3 apply the platform default */
    SDK_HAL_IVPS_SCL_TYPE_E eSclType  ;      /* Scaler interpolation type; PHASE_FILTER only valid on channels whose engine + scaler support it (see PLAT_IVPS_PHASE_CHN_MASK) */
    }       SDK_HAL_IVPS_FILTER_CFG_S;

/**
 * @brief IVPS Group configuration. Filter 0 is reserved for GDC; row n+1 corresponds to output channel n.
 */
typedef struct {
    APP_S32  s32IvpsGrp                                 ;  /* IVPS Group ID */
    APP_BOOL bGrpEnable                                 ;  /* Whether this Group is enabled */
    APP_U32  u32IvpsChnNum                              ;  /* Number of output channels */
    APP_U32  u32SrcFps                                  ;  /* Input source frame rate, used for FRC conversion */
    APP_U32  u32SrcWidth                                ;  /* Group input width (= VIN channel output), also the GDC input size */
    APP_U32  u32SrcHeight                               ;  /* Group input height (= VIN channel output), also the GDC input size */
    APP_BOOL bGrpLdc                                    ;  /* Enable the root filter for GDC + LDC */
    SDK_HAL_IVPS_LDC_CFG_S stGrpLdc                    ;  /* LDC parameters, effective only when bGrpLdc is true */
    APP_U8   u8OutFifoDepth[SDK_HAL_IVPS_MAX_OUTCHN_NUM];  /* FIFO depth per output channel; larger tolerates jitter better but uses more memory */
    /* Filter config table indexed by [channel + 1][stage]; row 0 is reserved for the Group root filter (GDC) */
    SDK_HAL_IVPS_FILTER_CFG_S tSdkHalIvpsFilter[SDK_HAL_IVPS_MAX_OUTCHN_NUM + 1][SDK_HAL_IVPS_MAX_FILTER_NUM]; /* table */
    }       SDK_HAL_IVPS_GRP_CFG_S                     ;

/**
 * @brief IVPS initialization configuration.
 */
typedef struct {
    APP_U8 u8GrpNum                 ;        /* Number of Groups */
    SDK_HAL_IVPS_GRP_CFG_S *pstSdkHalIvpsGrp;    /* Dynamic config table of all Groups, iterated by array index */
    }     SDK_HAL_IVPS_SETUP_ARGS_S;

/*==============================================================================
 * L3 internal data structures
 *============================================================================*/
/**
 * @brief IVPS handle internal data.
 *
 * Multi-grid display is a separate module (sdk_hal_multigridedisp.c) with its own
 * handle; nothing here refers to it.
 */
typedef struct {
    SDK_HAL_IVPS_SETUP_ARGS_S             stSetupArgs ;  /* Initialization parameter cache; teardown uses it for cleanup */
    }                                     SDK_HAL_IVPS_HANDLE_S;

/**
 * @brief IVPS management handle; actually points to SDK_HAL_IVPS_HANDLE_S.
 */
typedef APP_VOID *IVPS_HANDLE;



/*==============================================================================
 * APIs called by the L2 layer
 *============================================================================*/

/**
 * @brief  Create, configure, and start all IVPS Groups.
 *
 * @param[in]  pArgs       Complete IVPS configuration parameters, including u8GrpNum and pstSdkHalIvpsGrp.
 * @param[out] ivps_handle Output IVPS management handle.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input parameter pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Group count exceeds the limit
 * @return APP_ERR_MALLOC_FAILED   Memory allocation failed
 * @return APP_ERR_INIT_FAILED     AX_IVPS initialization or group creation failed
 *
 * @note   u8GrpNum may be 0: pure stereo mode has no multimedia IVPS group.
 * @note   The config table is deep-copied into the handle, so the caller may free its own config memory after setup returns.
 */
APP_S32 sdk_hal_ivps_setup(const SDK_HAL_IVPS_SETUP_ARGS_S *pArgs, IVPS_HANDLE *ivps_handle);

/**
 * @brief  Complete IVPS deinitialization.
 *
 * @param[in] ivps_handle  IVPS management handle.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input parameter pointer is NULL
 * @return APP_ERR_INIT_FAILED     StopGrp / destroyGrp / Deinit failed
 *
 * @note   Groups are stopped and destroyed in reverse order; a single failure is only logged and the other Groups are still reclaimed.
 */
APP_S32 sdk_hal_ivps_teardown(IVPS_HANDLE ivps_handle);

/**
 * @brief  Update the filter attributes of the specified IVPS channel (read-modify-write).
 *
 * @param[in] s32IvpsGrp   IVPS Group ID.
 * @param[in] s32IvpsChn   IVPS channel ID.
 * @param[in] pFilterCfg   Channel filter config table with two stages, filter0 + filter1.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Config pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Group / channel ID out of range
 * @return APP_ERR_INIT_FAILED     Failed to read or apply Pipeline attributes
 *
 * @note   Only engaged filters are modified: disabled stages are skipped and are not enabled as a side effect.
 * @note   A zero width / height / frame rate means "do not update this field"; the original value is kept.
 */
APP_S32 sdk_hal_ivps_set_chnattr(APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn,
                                const SDK_HAL_IVPS_FILTER_CFG_S pFilterCfg[SDK_HAL_IVPS_MAX_FILTER_NUM]);

/**
 * @brief  Update the frame rate of every engaged Filter in an IVPS Group at runtime.
 *
 * Used when the sensor's current frame rate changes (e.g. VTS-based reduction): the Group source rate and
 * every channel's destination rate are rewritten in one AX_IVPS_SetPipelineAttr call.
 *
 * @param[in] ivps_handle  IVPS management handle.
 * @param[in] s32IvpsGrp   IVPS Group ID.
 * @param[in] fSrcFps      Current source (sensor) frame rate, applied to every engaged Filter's fSrcFrameRate.
 * @param[in] afDstFps     Destination frame rate per IVPS channel; 0 keeps the channel rate unchanged.
 *
 * @return APP_SUCCESS on success, APP_ERR_* on failure.
 */
APP_S32 sdk_hal_ivps_update_fps(const IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp,
                               APP_F32 fSrcFps, const APP_F32 afDstFps[SDK_HAL_IVPS_MAX_OUTCHN_NUM]);

/**
 * @brief  Swap the output width and height of the starting filter of the specified IVPS Group.
 *
 * @param[in] ivps_handle  IVPS management handle.
 * @param[in] s32IvpsGrp   IVPS Group ID.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Handle is NULL
 * @return APP_ERR_INVALID_PARAM   Group does not exist, or the root filter is not engaged
 * @return APP_ERR_INIT_FAILED     Failed to read or apply Pipeline attributes
 *
 * @note   Used for rotation: when the image orientation changes, the root filter output size must be transposed accordingly.
 * @note   The stride is recomputed with 16 alignment, consistent with the non-GDC use of the root filter.
 * @note   The config table cached in the handle is swapped along with it so later setparams calls read consistent values.
 */
APP_S32 sdk_hal_ivps_swap_grp_filter_size(IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp);

/**
 * @brief  Update the specified IVPS channel parameters (apply the config cached in the handle).
 *
 * @param[in] ivps_handle  IVPS management handle.
 * @param[in] s32IvpsGrp   IVPS Group ID.
 * @param[in] s32IvpsChn   IVPS channel ID.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Handle is NULL
 * @return APP_ERR_INVALID_PARAM   Group / channel ID out of range or not found
 * @return APP_ERR_INIT_FAILED     SDK call failed
 *
 * @note   Difference from setparams: this API takes the parameters from the handle cache, so the caller need not pass a filter config.
 */
APP_S32 sdk_hal_ivps_setchnparams(IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn);

/**
 * @brief  Refresh the specified IVPS channel parameters from the cached config.
 *
 * @param[in] ivps_handle  IVPS management handle.
 * @param[in] s32IvpsGrp   IVPS Group ID.
 * @param[in] s32IvpsChn   IVPS channel ID.
 * @param[in] pSclFilter   Channel filter parameters, may be NULL; when NULL only the cached config is applied.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Handle is NULL
 * @return APP_ERR_INVALID_PARAM   Group / channel ID out of range or not found
 * @return APP_ERR_INIT_FAILED     SDK call failed
 *
 * @note   Entry point for changing resolution at runtime; a non-NULL pSclFilter overrides filter0 of that channel.
 */
/**
 * @brief  Start the specified IVPS Group.
 *
 * @param[in] ivps_handle  IVPS management handle.
 * @param[in] s32IvpsGrp   IVPS Group ID.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Handle is NULL
 * @return APP_ERR_INVALID_PARAM   Group ID out of range, or the Group is not enabled in the config table
 * @return APP_ERR_INIT_FAILED     AX_IVPS_StartGrp failed
 *
 * @note   The Group must already be created by setup; channel enable state is determined by tFilter[][].bEngage.
 */
APP_S32 sdk_hal_ivps_start(IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp);

/**
 * @brief  Stop the specified IVPS Group.
 *
 * @param[in] ivps_handle  IVPS management handle.
 * @param[in] s32IvpsGrp   IVPS Group ID.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Handle is NULL
 * @return APP_ERR_INVALID_PARAM   Group ID out of range, or the Group is not enabled in the config table
 * @return APP_ERR_INIT_FAILED     AX_IVPS_StopGrp failed
 *
 * @note   Stops streaming without destroying resources and can be started again; use in pairs with start.
 */
APP_S32 sdk_hal_ivps_stop(IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp);

/**
 * @brief   Enable the specified IVPS channel (start output).
 *
 * @param[in] ivps_handle  IVPS management handle.
 * @param[in] s32IvpsGrp   IVPS Group ID.
 * @param[in] s32IvpsChn   IVPS channel ID.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Handle is NULL
 * @return APP_ERR_INVALID_PARAM   Group not found or invalid channel ID
 * @return APP_ERR_INIT_FAILED     AX_IVPS_EnableChn failed
 *
 * @note   Only the channel is touched; the Group run state is unchanged, and the channel produces no frames while the Group is stopped.
 */
APP_S32 sdk_hal_ivps_chn_start(IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn);

/**
 * @brief   Disable the specified IVPS channel (stop output).
 *
 * @param[in] ivps_handle  IVPS management handle.
 * @param[in] s32IvpsGrp   IVPS Group ID.
 * @param[in] s32IvpsChn   IVPS channel ID.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Handle is NULL
 * @return APP_ERR_INVALID_PARAM   Group not found or invalid channel ID
 * @return APP_ERR_INIT_FAILED     AX_IVPS_DisableChn failed
 *
 * @note   Return frames already fetched from the channel before disabling; otherwise those blocks stay held in user space.
 */
APP_S32 sdk_hal_ivps_chn_stop(IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn);

/**
 * @brief   Scale one frame into a pre-allocated destination frame (synchronous crop / resize).
 *
 * @param[in]  pstSrc          Source frame.
 * @param[in]  pstDst          Destination frame; pre-allocated by the caller and used as is.
 * @param[in]  bStretchAspect  APP_TRUE stretches to the destination size, APP_FALSE keeps the aspect ratio.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input parameter pointer is NULL
 * @return APP_ERR_INIT_FAILED     SDK call failed
 *
 * @note   Used by the stereo visualization path, which must not call the SDK directly from L2.
 * @note   Both frames are plain memory descriptors without a VB block: the destination must be allocated
 *         by the caller and must be physically contiguous.
 */
APP_S32 sdk_hal_ivps_cropResize(const SDK_HAL_VIDEO_FRAME_S *pstSrc, SDK_HAL_VIDEO_FRAME_S *pstDst,
                                APP_BOOL bStretchAspect);

/**
 * @brief   Fetch one frame from the specified IVPS channel.
 *
 * @param[in]  ivps_handle  IVPS management handle.
 * @param[in]  s32IvpsGrp   IVPS Group ID.
 * @param[in]  s32IvpsChn   IVPS channel ID.
 * @param[out] pFrame       Output frame information, in SDK-neutral form.
 * @param[in]  nMilliSec    Timeout in milliseconds; -1 means block indefinitely.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input parameter pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Group / channel ID out of range or not found
 * @return APP_ERR_INIT_FAILED     SDK call failed
 * @return APP_ERR_BUF_EMPTY       Queue empty (normal "no data yet" status)
 *
 * @note   An empty queue is not an error; the HAL returns APP_ERR_BUF_EMPTY and the caller decides whether to keep waiting.
 * @note   Every fetched frame must be returned with a paired sdk_hal_ivps_releaseFrame() call.
 */
APP_S32 sdk_hal_ivps_getFrame(IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn,
                             SDK_HAL_VIDEO_FRAME_S *pFrame, APP_S32 nMilliSec);

/**
 * @brief  Return the specified IVPS frame.
 *
 * @param[in] ivps_handle  IVPS management handle.
 * @param[in] s32IvpsGrp   IVPS Group ID.
 * @param[in] s32IvpsChn   IVPS channel ID.
 * @param[in] pFrame       Frame information to return, as filled by getFrame.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input parameter pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Group / channel ID out of range or not found
 * @return APP_ERR_INIT_FAILED     AX_IVPS_ReleaseChnFrame failed
 *
 * @note   Must be paired with getFrame, and the frame contents must not be modified; the frame cannot be read or written after return.
 */
APP_S32 sdk_hal_ivps_releaseFrame(IVPS_HANDLE ivps_handle, APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn,
                                 SDK_HAL_VIDEO_FRAME_S *pFrame);

#ifdef __cplusplus
}
#endif

#endif /* _SDK_HAL_IVPS_H_ */
