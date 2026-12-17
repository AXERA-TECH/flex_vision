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
 * @file    media_cfg.h
 * @brief   L2 media control layer - media service configuration interfaces and data structures.
 *
 * This file defines the configuration types and lifecycle interfaces exposed by media_cfg.c:
 * - VB pool planning constants (public pools split by geometry, private pools used for VIN RAW);
 * - channel layout constants for IVPS/VENC/RGN/grid canvas and so on;
 * - the aggregate structure MEDIA_CFG_S holding the Setup parameter pointers of each sub-module;
 * - the two lifecycle entries media_cfg_init() / media_cfg_deinit().
 *
 * Key design points:
 * - channel numbers are derived from the sensor count N (VENC[0..N-1] main streams, VENC[N] grid canvas),
 *   and the derivation rules live in the macros of this file so modules do not each invent their own;
 * - all configuration memory is allocated by media_cfg_init and released in reverse order by media_cfg_deinit,
 *   and is read-only at runtime with no dynamic growth.
 */
#ifndef _MEDIA_CFG_H_
#define _MEDIA_CFG_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_cfg_parse.h"
#include "com_uvc.h"
#include "com_uvcg.h"
#include "sdk_hal_nt.h"
#include "com_rtsp.h"

#include "sdk_hal_base.h"
#include "sdk_hal_sensor.h"
#include "sdk_hal_serdes.h"
#include "sdk_hal_ivps.h"
#include "sdk_hal_venc.h"
#include "sdk_hal_ives.h"
#include "sdk_hal_skel.h"
#include "sdk_hal_audio.h"
#include "sdk_hal_rgn.h"
#include "sdk_hal_multigridedisp.h"


/*==============================================================================
 * Macro definitions
 *
 * Upper bounds follow the multi-platform redundancy rule: every count is sized from the
 * compile-time maximum (APP_MAX_CAMERA_NUM / APP_MAX_PATH_NUM) so one source builds on every
 * chip; per-chip tuning (VB block counts, capabilities) lives in
 * sdk_hal/platform/<chip>/platform_caps.h.
 *============================================================================*/
/* VB pool planning. The AX650 allocator satisfies a request from the smallest pool that can hold the frame, so pools must be declared for every
 * distinct geometry in the pipeline. With a single 4K-sized pool, every small tap
 * (IVES 640x360, sub 1080p) would occupy a whole 4K block and quickly exhaust DDR.
 * COMMON_SYS_CalcPool still merges entries with the same BlkSize. */
/* Capacity of the L2 pool-geometry table, not the number of pools created: media_cfg_mem_init()
 * fills u32PoolCnt entries (today: one per distinct camera geometry, the grid canvas, upscaled
 * [pathN] outputs and the SKEL/IVES taps, at most ~27) and only those are handed to
 * sdk_hal_base_create_comvb(). Spare slots therefore allocate no VB memory and cost only this
 * array (72 bytes/entry).
 * 64 is also the SDK ceiling: the count crosses the boundary as APP_U8 and sdk_hal_base rejects
 * u8PoolCfgCnt > AX_MAX_COMM_POOLS (64, ax_pool_type.h). The headroom also covers the MEDIA_ADD_POOL
 * calls that run without their own capacity check (grid, SKEL, IVES). */
#define MEDIA_PUBLIC_POOL_CNT           64

/* Append one YUV420 geometry to the public pool table.
 *   _pPool        : SDK_HAL_VB_POOL_CFG_S array
 *   _pu32PoolCnt  : APP_U32*, array write cursor
 *   _tCfg         : reused SDK_HAL_VB_POOL_CFG_S temporary entry
 * The entry is only appended when _cnt > 0, so callers can pass a geometry conditionally. */
#define MEDIA_ADD_POOL(_pPool, _pu32PoolCnt, _tCfg, _w, _h, _cnt)       \
    do {                                                               \
        (_tCfg).u32Width       = (_w);                                 \
        (_tCfg).u32Height      = (_h);                                 \
        (_tCfg).u32WidthStride = (_w);                                 \
        (_tCfg).nFmt           = SDK_HAL_PIXEL_FORMAT_YUV420_SEMIPLANAR;          \
        (_tCfg).u32BlkCnt      = (_cnt);                               \
        if ((_cnt) > 0) {                                              \
            (_pPool)[*(_pu32PoolCnt)] = (_tCfg);                       \
            (*(_pu32PoolCnt))++;                                       \
        }                                                              \
    } while (0)

/* Sensor output frame rate: [sensor_top] sync_fps if configured, else L3 default (30fps). */
#define MEDIA_CFG_SENSOR_FPS(ini) \
    ((ini)->u32SyncFps ? (ini)->u32SyncFps : SDK_HAL_SENSOR_SYNC_DEFAULT_FPS)

/* Capacity of the L2 IVPS tables and of stStreamChnMap[]: 7 channels per camera in front_ppl
 * (SKEL, IVES, VENC main, timed JPEG, manual JPEG, VENC sub, grid tap). This is an L2 scene
 * layout bound, not an SDK capability: sdk_hal only limits channels per group
 * (PLAT_IVPS_MAX_CHN_PER_GRP) and groups per setup (SDK_HAL_IVPS_MAX_GRP_NUM), so the total
 * table size has to be defined here. */
#define MEDIA_IVPS_CHN_NUM        (7 * APP_MAX_CAMERA_NUM)

/* VENC table size in the media layer: the platform VENC ceiling (APP_VENC_CHN_NUM, injected by
 * platform.mk: AX650 64 / AX615 16 / AX637 8). sdk_hal_venc sizes its per-channel state with the
 * same macro and rejects a larger u32ChnCnt; the data-driven [pathN] mode indexes this table by
 * vencChn, which com_cfg_paths_finalize already bounds by APP_VENC_CHN_NUM. */
#define MEDIA_VENC_CHN_NUM        APP_VENC_CHN_NUM
/* Role-driven RGN layout and handle count are built in media_cfg.c; the handle table is
 * allocated to the exact number of entries (sdk_hal_rgn indexes it by position, so ids must
 * stay contiguous 0..N-1). */

/* Camera-id and PTS OSD layout constants live in media_thread_base.c: they are private
 * to the grid composer and are not part of the media configuration contract. */


/* SKEL input channel: an uncompressed IVPS output consumed by software (not linked).
 * The tap keeps the source aspect ratio and is capped at these bounds; the library scales it
 * to the model size internally, so a full-resolution tap only wastes VPP time and VB. */
#define MEDIA_SKEL_CHN_WIDTH    1280 /* SKEL tap maximum width */
#define MEDIA_SKEL_CHN_HEIGHT    720 /* SKEL tap maximum height */
#define MEDIA_SKEL_CHN_FPS      12   /* SKEL source frame rate */


/* === Multi-camera grid canvas (media_front_ppl) ==================================
 * Every camera's grid tap is scaled down from the capture resolution by
 * MEDIA_GRIDDISP_TILE_SCALE_NUM / MEDIA_GRIDDISP_TILE_SCALE_DEN and keeps the capture
 * aspect ratio; the canvas is the smallest tile
 * grid covering the cells, so every canvas pixel belongs to some tile.
 *
 * Only the ratio is fixed here: tile width = capture width * NUM / DEN, tile height keeps the
 * capture aspect ratio, and the canvas follows (tileW * columns x tileH * rows). 960/1600 keeps
 * the previous 8-camera tile size (1600x1200 -> 960x720) and applies the same ratio to other
 * capture sizes (1920x1080 -> 1152x648). The resulting canvas must stay within the platform's
 * VPP/VENC limits, so an unusually large source may need a smaller ratio.
 *
 * The row/column count comes from [multiGrideDisplay] grideLine/grideRow when both are set;
 * otherwise it adapts to the cell count (1 -> 1x1, <=2 -> 2x1, <=4 -> 2x2, <=6 -> 3x2, else 3x3).
 * ============================================================================== */
#define MEDIA_GRIDDISP_TILE_SCALE_NUM    960
#define MEDIA_GRIDDISP_TILE_SCALE_DEN   1600

/* IVES motion detection input: one non-linked 640x360 IVPS tap per sensor, consumed by software.
 * Keep 5fps: motion detection does not need a higher frame rate, and every extra VPP frame competes with the 30fps encoding tap
 * for the VPP (the VPP is already the busiest engine in the pipeline). */
#define MEDIA_IVES_MD_WIDTH     640  /* IVES motion detection window width */
#define MEDIA_IVES_MD_HEIGHT    352  /* IVES motion detection window height */
#define MEDIA_IVES_CHN_FPS      5    /* IVES motion detection source frame rate */

/* SKEL model input size: used to select the /opt/etc/skelModels/<W>x<H> subdirectory.
 * The library scales the source frame to this size internally. */
#define MEDIA_SKEL_MODEL_WIDTH  1024
#define MEDIA_SKEL_MODEL_HEIGHT 576

/**
 * @brief IVPS channel purpose enumeration (managed by the L2 layer, moved here from sdk_hal_ivps.h).
 *
 * Extend it here when a new PPL service scenario needs additional channel types.
 */
typedef enum {
    MEIDA_IVPS_CHN_FUNC_VENC_MAIN = 0,   /* Main stream VENC channel */
    MEIDA_IVPS_CHN_FUNC_JPEG,            /* JPEG snapshot channel */
    MEIDA_IVPS_CHN_FUNC_VENC_SUB,        /* Sub-stream VENC channel */
    MEIDA_IVPS_CHN_FUNC_VENC_SUB2,       /* Second sub-stream VENC channel */
    MEIDA_IVPS_CHN_FUNC_SKEL,            /* SKEL target channel */
    MEIDA_IVPS_CHN_FUNC_IVES,            /* IVES target channel */
    MEIDA_IVPS_CHN_FUNC_AVS,             /* Grid stitch tap (input of the multi-camera mosaic) */
    MEIDA_IVPS_CHN_FUNC_JPEG_MANUAL,     /* On-demand JPEG snapshot tap (capjpeg command) */
    MEIDA_IVPS_CHN_FUNC_BUTT
} MEIDA_IVPS_CHN_FUNC_E;

/**
 * @brief IVPS channel Filter configuration (for L2 layer orchestration only, not a direct SDK HAL input).
 */
typedef struct {
    APP_S32              s32IvpsGrp      ;  /* IVPS group number */
    APP_S32              s32IvpsChn      ;  /* IVPS channel number */
    APP_S32              s32FilterId     ;  /* Filter ID */
    APP_BOOL             bChnEnable      ;  /* Whether the channel is enabled */
    MEIDA_IVPS_CHN_FUNC_E eFunc           ;  /* Channel purpose */
    APP_U32              u32Width        ;  /* Output width */
    APP_U32              u32Height       ;  /* Output height */
    APP_U32              u32DstFps       ;  /* Target frame rate */
    APP_BOOL             bLinked         ;  /* Whether a link is established */
    APP_BOOL             bCascadePrevChn ;  /* Whether to cascade from the previous channel */
    APP_BOOL             bVgpEngine      ;  /* Whether to output through the VGP engine */
    APP_BOOL             bInplace        ;  /* Whether to process in place */
    SDK_HAL_FBC_POLICY_E eFbcPolicy      ;  /* FBC output policy (AUTO resolved by sdk_hal_ivps) */
    SDK_HAL_IVPS_SCL_TYPE_E eSclType     ;  /* Scaler interpolation type; PHASE_FILTER only valid on channels whose scaler supports it (see PLAT_IVPS_PHASE_CHN_MASK) */
    }                   MEIDA_CFG_IVPS_FILTER_CFG_S;

/**
 * @brief IVPS channel configuration (with 2 Filter slots, for L2 layer orchestration only).
 */
typedef struct {
    MEIDA_CFG_IVPS_FILTER_CFG_S  stIvpsFilter[2];
    }                   MEIDA_CFG_IVPS_CHN_CFG_S;


/**
 * @brief SKEL smart analysis box result RGN configuration.
 */
typedef struct {
    APP_BOOL bEnable;        /* Whether the box RGN of this camera is enabled */
    APP_S32  s32IvpsGrp;     /* IVPS group number for the overlay */
    APP_S32  s32IvpsChn;     /* IVPS channel number for the overlay */
    APP_U32  u32RgnHandleId; /* RGN handle ID (indexed by position, must be contiguous with the rgn configuration) */
    APP_U32  u32Width;       /* Overlay target width (used to convert detection box coordinates from the source frame) */
    APP_U32  u32Height;      /* Overlay target height */
} MEDIA_CFG_SKEL_RGN_CFG_S;

/**
 * @brief SKEL result callback user data.
 *
 * @note hRgn is filled in by media_flow_setup(); during teardown it must be set to NULL before tearing down RGN,
 *       otherwise the callback may receive an already released handle.
 */
typedef struct {
    RGN_HANDLE hRgn;                                            /* RGN management handle (filled in at runtime) */
    APP_U32 u32RgnCnt;                                           /* Number of valid RGN configurations */
    APP_BOOL bFilterByStream;                                    /* Role-driven only: match each result to the RGN of the camera that produced it via nStreamId. */
    MEDIA_CFG_SKEL_RGN_CFG_S stRgnCfg[];  /* Flexible array: the creator allocates u32RgnCnt entries
                                           * (one per camera in role mode, one per drawable path in
                                           * data-driven mode); the whole block is freed as one pointer. */
} MEDIA_CFG_SKEL_CB_PARAM_S;

/**
 * @brief Mapping between media-layer stream channels and actual service channels.
 *
 * Records the real IVPS, VENC, SKEL and IVES channel number of each stream channel, so runtime operations such as resolution switching
 * can look up the table directly instead of deriving it again by traversal.
 */
typedef struct {
    MEIDA_IVPS_CHN_FUNC_E enFunc      ;         /* Service function type */
    APP_U32              u32SdkChnIdx;         /* SDK channel number */
} MEDIA_STREAM_CHN_MAP_S;

/**
 * @brief Configuration parsing output.
 *
 * Generated automatically after media_cfg_init completes, for external queries.
 */
typedef struct {
    APP_U32 u32H26xChnCnt;                                         /* Number of streamable video channels (H.264/H.265/MJPEG) */
    APP_U32 u32IvpsChnCnt;                                         /* Number of IVPS channel configuration entries */
    APP_U32 au32H26xChnIndices[MEDIA_VENC_CHN_NUM];                /* Indices of the streamable channels in the VENC table */
    APP_U32 u32VencChnCnt;                                         /* Number of VENC channels */
    APP_U32 u32LinkTableCnt;                                       /* Number of Link table entries */
    APP_U32 u32RgnHandleCnt;                                       /* Number of RGN handle configurations */
    APP_U32 u32PublicPoolCnt;                                      /* Number of public VB pools */
    APP_U32 u32SkelChnCnt;                                         /* Number of enabled SKEL channels */
    APP_U32 u32IvesMdChnCnt;                                       /* Number of enabled IVES motion detection channels */
    MEDIA_STREAM_CHN_MAP_S stStreamChnMap[MEDIA_IVPS_CHN_NUM];    /* Stream channel mapping table */
}      MEDIA_CFG_OUTPUT_S;

/*==============================================================================
 * Manual (on-demand) JPEG snapshot
 *
 * Triggered by the "capjpeg" command. AX_VENC_JpegEncodeOneFrame() does not need a VENC channel,
 * so this feature only adds one non-linked IVPS tap per camera as the frame source; the application fetches one frame and encodes it directly.
 *============================================================================*/
typedef struct {
    APP_BOOL bEnable    ;  /* APP_TRUE when the snapshot tap of this camera exists */
    APP_S32  s32IvpsGrp ;  /* IVPS group of the snapshot tap */
    APP_S32  s32IvpsChn ;  /* IVPS channel number of the snapshot tap (not linked, frames fetched in user space) */
    APP_U32  u32Width   ;  /* Source frame width */
    APP_U32  u32Height  ;  /* Source frame height */
    APP_U32  u32Qfactor ;  /* JPEG quality 1..99 */
} MEDIA_CFG_JPEG_MANUAL_S;

/*==============================================================================
 * Stereo depth
 *
 * This feature is assembled entirely from the ini:
 *   [sensorN] stereo_role = left|right   selects the left/right eye
 *   [StereoDepth]                        provides the model, mesh and output geometry
 * VIN frames are taken directly (without going through IVPS), so the depth pipeline always sees the raw sensor image
 * and is not affected by the IVPS LDC settings.
 *============================================================================*/
typedef struct {
    APP_BOOL bEnable     ;  /* ini: [StereoDepth] enable */
    APP_BOOL bHasLeft    ;  /* One sensor declared stereo_role=left */
    APP_BOOL bHasRight   ;  /* One sensor declared stereo_role=right */
    APP_U8   u8LeftPipe  ;  /* VIN pipe of the left eye */
    APP_U8   u8RightPipe ;  /* VIN pipe of the right eye */
    APP_S32  s32LeftSensor ;  /* Left eye sensor index */
    APP_S32  s32RightSensor;  /* Right eye sensor index */
    APP_U32  u32CalibWidth ;  /* Calibration mesh input width */
    APP_U32  u32CalibHeight;  /* Calibration mesh input height */
    APP_U32  u32OutWidth  ;  /* Model input width */
    APP_U32  u32OutHeight ;  /* Model input height */
    APP_U32  u32Fps       ;  /* Inference frame rate limit */
    APP_U32  u32PtsTolMs  ;  /* Maximum PTS difference between left and right */
    APP_BOOL bEnableGdc   ;  /* Whether to run GDC mesh undistortion before inference */
    APP_BOOL bDisplay     ;  /* Whether to put the depth visualization frame into the grid canvas */
    APP_U32  u32PtsSyncEnable;  /* ini: pts_sync_enable, 1 = match taps by PTS to the stereo tile */
    APP_U32  u32VizWidth  ;  /* Visualization tile width (left image + depth map) */
    APP_U32  u32VizHeight ;  /* Visualization tile height */
    APP_S32  eStreamOutMode; /* 0=RTSP (pseudo-color on its own VENC channel), 1=UVC (YUY2 RVL carrier) */
    APP_S32  s32VencChn   ;  /* VENC channel fed with the NV12 depth visualization when eStreamOutMode=RTSP; -1 otherwise */
    APP_CHAR szModelPath[APP_PATH_LEN]  ;  /* NPU model file */
    APP_CHAR szLeftMesh[APP_PATH_LEN]   ;  /* Left eye calibration mesh */
    APP_CHAR szRightMesh[APP_PATH_LEN]  ;  /* Right eye calibration mesh */
} MEDIA_CFG_STEREO_S;

/**
 * @brief SerDes board runtime context, allocated only when the ini enables [serdes].
 *
 * Owns the probed board handle, the deserializer I2C bus and the camera table derived from the
 * locked links. media_cfg_init allocates it before the other sub-modules; media_cfg_deinit closes
 * the board and releases the context.
 */
typedef struct {
    SDK_HAL_SERDES_HANDLE hSerdes        ;  /* Probed board handle */
    APP_U8                u8SerdesBus    ;  /* SoC I2C bus of the deserializer */
    COM_CFG_INI_S        *pstEffectiveCfg;  /* SerDes-derived camera table (owned) */
} MEDIA_CFG_SERDES_S;


/**
 * @brief Media configuration structure.
 *
 * Owns the dynamic configuration memory of all modules, allocated by media_cfg_init and released by media_cfg_deinit.
 * Runtime parameters (camera count, resolution, etc.) are read directly from COM_CFG_INI_S and not duplicated here.
 *
 * Grouping:
 *   1. L2 layer orchestration configuration -- media_cfg.c internal data, not a direct SDK HAL input
 *   2. SDK HAL Setup parameters -- per-module initialization parameters, passed to SDK HAL unchanged
 *   3. Common utility module configuration -- configuration of common components such as RTSP/UVC
 *   4. Configuration parsing output -- key data derived automatically after init
 */
typedef struct {
    /*==========================================================================
     * 1. L2 layer orchestration configuration (media_cfg.c internal, not a direct SDK HAL input)
     *==========================================================================*/
    MEIDA_CFG_IVPS_CHN_CFG_S        *pIvpsChnCfg    ;  /* IVPS channel configuration table; NULL in pure stereo mode */
    /* Per-camera manual snapshot tap table. Allocated by media_cfg_venc_init() only when the IVPS layout really contains a MEIDA_IVPS_CHN_FUNC_JPEG_MANUAL
     * channel, and then filled in by media_cfg_jpeg_manual_init();
     * NULL means the feature is disabled. */
    MEDIA_CFG_JPEG_MANUAL_S         *pstJpegManual  ;
    MEDIA_CFG_STEREO_S              *pstStereo      ;  /* Stereo depth configuration (allocated by media_cfg_stereo_init) */
    /* SerDes board context: probed before every other sub-module because its link list fixes the
     * effective camera count, the sensor aliases and the shared MIPI RX/CSI parameters.
     * NULL in direct-connect mode. */
    MEDIA_CFG_SERDES_S              *pstSerdes;

    /*==========================================================================
     * 2. SDK HAL module Setup parameter pointers
     *==========================================================================*/
    SDK_HAL_BASE_INIT_ARGS_S        *pstBaseArgs   ;  /* Base pre-init parameters: sync hardware + IMU driver */
    SDK_HAL_VENC_SETUP_ARGS_S       *pstVencArgs    ;  /* VENC Setup parameters */
    SDK_HAL_SENSOR_INIT_ARGS_S      *pstSensorArgs  ;  /* Sensor initialization parameters */
    SDK_HAL_SKEL_SETUP_ARGS_S       *pstSkelArgs    ;  /* SKEL Setup parameters */
    SDK_HAL_IVES_MD_SETUP_ARGS_S    *pstIvesMdArgs  ;  /* IVES motion detection Setup parameters */
    SDK_HAL_IVPS_SETUP_ARGS_S       *pstIvpsArgs    ;  /* IVPS Setup parameters */
    SDK_HAL_AUDIO_AI_SETUP_ARGS_S   *pstAudioAiArgs ;  /* Audio AI Setup parameters */
    SDK_HAL_AUDIO_AO_SETUP_ARGS_S   *pstAudioAoArgs ;  /* Audio AO Setup parameters */
    SDK_HAL_RGN_SETUP_ARGS_S        *pstRgnArgs     ;  /* RGN Setup parameters */
    SDK_HAL_MULTIGRIDEDISP_CFG_S        *pstGridDispCfg    ;   /* Multi-camera grid canvas */
    SDK_HAL_LINK_TABLE_S            *pstLinkTable     ;  /* Link table */
    SDK_HAL_VB_POOL_ARGS_S          *pstPrivatePoolArgs;  /* Private VB pool parameters (VIN RAW) */
    SDK_HAL_VB_POOL_ARGS_S          *pstPublicPoolArgs;   /* Public VB pool parameters (VIN/IVPS output) */
    SDK_HAL_NT_CFG_S                *pstNtCfg       ;  /* NT debug service configuration */

    /*==========================================================================
     * 3. Common utility module configuration
     *==========================================================================*/
    COM_RTSP_TABLE_S                 *pstRtspTable ;  /* RTSP sessions (UVC mode: the grid canvas is excluded) */
    /* Single shared UVC profile table, built by media_cfg_uvc_init() when stream_out_mode = UVC.
     * com_uvc_init() consumes it in one call to create all channels. */
    COM_UVC_TABLE_S                   stUvcTable   ;  /* UVC channels; count is 0 when UVC is off */
    /* In-process gadget description (com_uvcg.c): projection of the color entry above. */
    COM_UVCG_CFG_S                   stUvcGadgetCfg ;

    /*==========================================================================
     * 4. Configuration parsing output
     *==========================================================================*/
    MEDIA_CFG_OUTPUT_S              stOutput        ;  /* Parsing output (channel counts and mapping table) */
    }      MEDIA_CFG_S     ;


#ifdef __cplusplus
}
#endif

#endif /* _MEDIA_CFG_H_ */

/*==============================================================================
 * Interface declarations
 *============================================================================*/

/**
 * @brief Initialize the media configuration.
 *
 * Builds the media-layer configuration from COM_CFG_INI_S, constructing the configuration and Setup parameters of the VB Pool, IVPS, VENC, SKEL, IVES, Audio,
 * RGN, Link, RTSP/NT and other sub-modules in order.
 *
 * @param[in]  pComCfgCtx  Configuration context (parsed INI result).
 * @param[out] pstMediaCfg Media configuration structure pointer.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure (the structure is already rolled back and cleared).
 *
 * @note Sub-modules are called in a fixed order, and any failure triggers media_cfg_deinit() for a full rollback,
 *       so the caller need not release the internal pointers of pstMediaCfg after a failure.
 * @note This function only builds configuration data and does not touch hardware; the real SDK initialization happens in media_flow_setup().
 */
APP_S32 media_cfg_init(const COM_CFG_INI_S *pComCfgCtx, MEDIA_CFG_S *pstMediaCfg);

/**
 * @brief Deinitialize the media configuration.
 *
 * Releases all memory allocated by media_cfg_init in reverse allocation order and clears the structure.
 *
 * @param[in] pstMediaCfg Media configuration structure pointer.
 *
 * @return APP_SUCCESS on success; APP_ERR_POINTER_INVALID when the input is NULL.
 *
 * @note Safe to call repeatedly: each pointer is set to NULL right after release, so a second call skips it.
 * @note Release order is the reverse of allocation, and an outer structure is released later than its inner arrays,
 *       otherwise freeing the container before accessing its members would cause a use-after-free.
 */
APP_S32 media_cfg_deinit(MEDIA_CFG_S *pstMediaCfg);

