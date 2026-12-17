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
 * @file    sdk_hal_base.h
 * @brief   L3 SDK adaptation layer - SDK base component interface declarations.
 *
 * Responsibilities:
 * - global initialization and deinitialization of the SDK system / compression library / inference engine
 * - establishing and tearing down Link relationships between modules
 * - submitting and querying Link table configuration
 * - creation and release of the common VB memory pool
 *
 * Key design points:
 * - the xxxInited flags in the handle map one-to-one to real SDK resources and are checked to skip repeated init/deinit,
 *   so a partially successful initialization is still safely reclaimed;
 * - the Link table comes from L2; this layer caches the pointer without copying and traverses it in reverse order on teardown;
 * - this layer only validates parameters and wraps the SDK; it creates no service threads and makes no business decisions.
 */
#ifndef _SDK_HAL_BASE_H_
#define _SDK_HAL_BASE_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_define.h"

/*==============================================================================
 * Constants
 *============================================================================*/

/* Link table capacity, not a topology policy: the media layer decides the actual count in
 * u32LinkCnt. The bound covers both layouts: role-driven uses two links per camera
 * (VIN->IVPS, IVPS->VENC); data-driven uses one VIN->IVPS per group plus one IVPS->VENC
 * per linked [pathN], with groups <= cameras and paths <= APP_MAX_PATH_NUM. */
#define SDK_HAL_MAX_LINK_NUM            (2 * APP_MAX_CAMERA_NUM + APP_MAX_PATH_NUM)

/*==============================================================================
 * L3 internal data structures
 *============================================================================*/

/*==============================================================================
 * Data structures visible to L2
 *============================================================================*/

/* Upper bound of color components (Y, U, V or R, G, B) a frame can carry. */
#define SDK_HAL_MAX_COLOR_COMPONENT     3

/**
 * @brief Pixel format of a video frame, in SDK-neutral terms.
 *
 * Only the formats the flex_vision pipeline produces or consumes are listed. The mapping to the
 * platform SDK enum (AX_FORMAT_*) lives in sdk_hal_base.c, so L2 never needs the SDK headers.
 */
typedef enum {
    SDK_HAL_PIXEL_FORMAT_UNKNOWN = 0        ,
    SDK_HAL_PIXEL_FORMAT_YUV420_SEMIPLANAR  ,  /* NV12: YYYY... UVUVUV... */
    SDK_HAL_PIXEL_FORMAT_YUV420_SEMIPLANAR_VU, /* NV21 */
    SDK_HAL_PIXEL_FORMAT_YUV420_PLANAR      ,
    SDK_HAL_PIXEL_FORMAT_YUV420_PLANAR_VU   ,
    SDK_HAL_PIXEL_FORMAT_YUV422_SEMIPLANAR  ,
    SDK_HAL_PIXEL_FORMAT_YUV422_SEMIPLANAR_VU,
    SDK_HAL_PIXEL_FORMAT_YUV422_PLANAR      ,
    SDK_HAL_PIXEL_FORMAT_YUV422_PLANAR_VU   ,
    SDK_HAL_PIXEL_FORMAT_YUV422_INTERLEAVED_YUYV,
    SDK_HAL_PIXEL_FORMAT_YUV422_INTERLEAVED_UYVY,
    SDK_HAL_PIXEL_FORMAT_YUV422_INTERLEAVED_YUVY,
    SDK_HAL_PIXEL_FORMAT_YUV422_INTERLEAVED_VYUY,
    SDK_HAL_PIXEL_FORMAT_RGB888             ,
    SDK_HAL_PIXEL_FORMAT_BGR888             ,
    SDK_HAL_PIXEL_FORMAT_ARGB8888           ,
    SDK_HAL_PIXEL_FORMAT_RGBA8888           ,
    SDK_HAL_PIXEL_FORMAT_ARGB1555           ,
    SDK_HAL_PIXEL_FORMAT_BAYER_RAW_8BPP     ,
    SDK_HAL_PIXEL_FORMAT_BAYER_RAW_10BPP    ,
    SDK_HAL_PIXEL_FORMAT_BAYER_RAW_10BPP_PACKED,
    SDK_HAL_PIXEL_FORMAT_BAYER_RAW_12BPP    ,
    SDK_HAL_PIXEL_FORMAT_BAYER_RAW_12BPP_PACKED,
    SDK_HAL_PIXEL_FORMAT_BAYER_RAW_14BPP    ,
    SDK_HAL_PIXEL_FORMAT_BAYER_RAW_14BPP_PACKED,
    SDK_HAL_PIXEL_FORMAT_BAYER_RAW_16BPP    ,
    SDK_HAL_PIXEL_FORMAT_BITMAP             ,
    SDK_HAL_PIXEL_FORMAT_BITMAP_4           ,  /* 4bpp palette bitmap; the vendor logo is stored as this */
    SDK_HAL_PIXEL_FORMAT_MAX
    }       SDK_HAL_PIXEL_FORMAT_E;

/**
 * @brief Frame compression mode, in SDK-neutral terms.
 */
typedef enum {
    SDK_HAL_COMPRESS_MODE_AUTO = -1,   /* L3 resolves from the platform caps */
    SDK_HAL_COMPRESS_MODE_NONE = 0     ,
    SDK_HAL_COMPRESS_MODE_LOSSY        ,
    SDK_HAL_COMPRESS_MODE_LOSSLESS     ,
    SDK_HAL_COMPRESS_MODE_MAX
    }       SDK_HAL_COMPRESS_MODE_E;

/* Link memory mode: full-frame links or the low-memory slice ring.
 * Macros (not enum) so the same neutral value works in preprocessor #if inside L3 .c. */
#define SDK_HAL_LINK_MEMORY_FULL     0
#define SDK_HAL_LINK_MEMORY_LOW      1

/** VIN RAW packing accepted by the ISP. */
typedef enum {
    SDK_HAL_RAW_PACKING_UNPACKED = 0,
    SDK_HAL_RAW_PACKING_PACKED,
} SDK_HAL_RAW_PACKING_E;

/**
 * @brief Frame compression attributes.
 */
typedef struct {
    SDK_HAL_COMPRESS_MODE_E enCompressMode  ;  /* Compression mode. */
    APP_U32                 u32CompressLevel;  /* Compression level; valid only in LOSSY mode. */
    }       SDK_HAL_FRAME_COMPRESS_INFO_S;

/**
 * @brief Rectangle in pixel coordinates.
 */
typedef struct {
    APP_S32 s32X                            ;
    APP_S32 s32Y                            ;
    APP_U32 u32W                            ;
    APP_U32 u32H                            ;
    }       SDK_HAL_RECT_S;

/**
 * @brief Video frame description, in SDK-neutral terms.
 *
 * Carries the plane addresses / strides / block IDs that IVPS, VENC, VIN and the analysis taps need.
 * The SDK-specific fields with no business meaning on this product (scan order, dynamic range, color gamut,
 * extended planes) are not mirrored: the HAL rebuilds them as zeros when converting back to the SDK type.
 */
typedef struct {
    APP_U32                 u32Width                 ;  /* Frame width in pixels. */
    APP_U32                 u32Height                ;  /* Frame height in pixels. */
    SDK_HAL_PIXEL_FORMAT_E  eImgFormat               ;  /* Pixel format. */
    SDK_HAL_FRAME_COMPRESS_INFO_S stCompressInfo     ;  /* Compression attributes. */
    APP_U32                 u32PicStride[SDK_HAL_MAX_COLOR_COMPONENT];  /* Row stride per plane. */
    APP_U64                 u64PhyAddr[SDK_HAL_MAX_COLOR_COMPONENT];    /* Physical address per plane. */
    APP_U64                 u64VirAddr[SDK_HAL_MAX_COLOR_COMPONENT];    /* Virtual address per plane. */
    APP_U32                 u32HeaderSize[SDK_HAL_MAX_COLOR_COMPONENT]; /* Plane header size. */
    APP_U32                 u32BlkId[SDK_HAL_MAX_COLOR_COMPONENT];      /* VB block ID per plane. */
    APP_S16                 s16CropX                 ;
    APP_S16                 s16CropY                 ;
    APP_S16                 s16CropWidth             ;
    APP_S16                 s16CropHeight            ;
    APP_U32                 u32TimeRef               ;
    APP_U64                 u64PTS                   ;  /* Payload timestamp, in microseconds. */
    APP_U64                 u64SeqNum                ;  /* Frame sequence number. */
    APP_U64                 u64UserData              ;
    APP_U64                 u64PrivateData           ;
    APP_U32                 u32FrameFlag             ;
    APP_U32                 u32FrameSize             ;  /* Frame size in bytes. */
    }       SDK_HAL_VIDEO_FRAME_S;

/**
 * @brief Video frame info: the frame plus the stream-end flag.
 */
typedef struct {
    SDK_HAL_VIDEO_FRAME_S  stVFrame                  ;  /* Frame description. */
    APP_BOOL               bEndOfStream              ;  /* Last frame of the stream. */
    }       SDK_HAL_VIDEO_FRAME_INFO_S;

/**
 * @brief Module ID of a Link endpoint, in SDK-neutral terms.
 *
 * Only the modules that appear in the flex_vision Link table are listed; the mapping to the
 * platform SDK enum (AX_MOD_ID_E / AX_ID_*) stays inside sdk_hal_base.c.
 */
typedef enum {
    SDK_HAL_MOD_ID_NONE = 0,
    SDK_HAL_MOD_ID_VIN,
    SDK_HAL_MOD_ID_IVPS,
    SDK_HAL_MOD_ID_VENC,
    SDK_HAL_MOD_ID_VDEC,
    SDK_HAL_MOD_ID_VO,
    SDK_HAL_MOD_ID_AI,
    SDK_HAL_MOD_ID_AENC,
    SDK_HAL_MOD_ID_ADEC,
    SDK_HAL_MOD_ID_AO,
    SDK_HAL_MOD_ID_IVES,
    SDK_HAL_MOD_ID_SKEL,
    SDK_HAL_MOD_ID_VPP,
    SDK_HAL_MOD_ID_TDP,
} SDK_HAL_MOD_ID_E;

/**
 * @brief Link endpoint description (module ID + group/channel number).
 */
typedef struct {
    SDK_HAL_MOD_ID_E enModId ;  /* Module ID. */
    APP_S32          s32GrpId;  /* Group / pipe number. */
    APP_S32          s32ChnId;  /* Channel number. */
} SDK_HAL_MOD_INFO_S;

/**
 * @brief Link data-flow mode (AX615 low-memory / offline link only).
 */
typedef enum {
    SDK_HAL_MOD_DATA_FLOW_SW_LOW_MEM = 0,
    SDK_HAL_MOD_DATA_FLOW_SW_OFFLINE,
} SDK_HAL_MOD_DATA_FLOW_E;

/**
 * @brief Engine used by a low-memory Link endpoint (AX615 only).
 */
typedef enum {
    SDK_HAL_ENGINE_NONE = 0,
    SDK_HAL_ENGINE_VPP,
    SDK_HAL_ENGINE_VENC,
    SDK_HAL_ENGINE_VPP_VGP,   /* AX615 VGP ring source (overlay engine after the SCL/VPP stage) */
    SDK_HAL_ENGINE_JENC,      /* AX615 JPEG encoder ring destination (VGP ring only reaches JPEG) */
} SDK_HAL_ENGINE_E;

/**
 * @brief Extended Link attributes for AX_SYS_Link_V2 (AX615 low-memory flow).
 */
typedef struct {
    SDK_HAL_MOD_DATA_FLOW_E eDataFlowMode;  /* Software offline or low-memory flow. */
    APP_U32                 nRingLineCnt ;  /* Ring line count for the low-memory link. */
    SDK_HAL_ENGINE_E        eSrcEngine   ;  /* Source engine. */
    SDK_HAL_ENGINE_E        eDstEngine   ;  /* Destination engine. */
} SDK_HAL_MOD_LINK_ATTR_S;

/**
 * @brief Configuration item for a single Link.
 */
typedef struct {
    APP_BOOL            bChnEnable         ;  /* Whether this Link participates in setup; APP_FALSE skips it. */
    SDK_HAL_MOD_INFO_S stSrcMod           ;  /* Source module info (module ID + device/channel number). */
    SDK_HAL_MOD_INFO_S stDstMod           ;  /* Destination module info. */
    APP_BOOL            bLinked            ;  /* Runtime flag: whether this Link was established; rollback removes only set entries. */
    APP_BOOL            bUseLinkV2         ;  /* Use AX_SYS_Link_V2 with stLinkAttr; ignored where the platform has no LinkV2. */
    SDK_HAL_MOD_LINK_ATTR_S stLinkAttr     ;  /* Flow mode, ring lines and source/destination engine. */
    }                  SDK_HAL_LINK_ITEM_S;

/**
 * @brief Full Link table configuration, assembled by L2 and passed in.
 */
typedef struct SDK_HAL_LINK_TABLE_S {
    APP_U32              u32LinkCnt                    ;  /* Number of valid Link entries; exceeding SDK_HAL_MAX_LINK_NUM is an error. */
    SDK_HAL_LINK_ITEM_S astLinks[SDK_HAL_MAX_LINK_NUM];  /* Link entry array; indexes map one-to-one to the runtime abLinkState[]. */
    }                   SDK_HAL_LINK_TABLE_S          ;

/**
 * @brief SDK base component handle; actually points to SDK_HAL_BASE_HANDLE_S.
 */
typedef APP_VOID *BASE_HANDLE;

/**
 * @brief Runtime context of the SDK base component.
 */
typedef struct {
    APP_BOOL bSysInited           ;          /* Whether the SDK system (AX_SYS_Init) is initialized. */
    APP_BOOL bPoolInited          ;          /* Whether the common/private VB memory pool is initialized. */
    APP_BOOL bLinkInited          ;          /* Whether Link relationships are established in bulk. */
    APP_BOOL bGzipInited          ;          /* Whether the Gzip compression library is initialized. */
    APP_BOOL bNpuInited           ;          /* Whether the NPU inference engine is initialized. */
    APP_BOOL bCamInited           ;          /* Whether the VIN/MIPI global common layer is initialized. */
    APP_BOOL abLinkState[SDK_HAL_MAX_LINK_NUM];  /* Runtime setup result for each Link, used for failure rollback and ordered teardown. */
    const SDK_HAL_LINK_TABLE_S *pstLinkTable   ;    /* Cached Link table pointer; refers to the static table passed from L2, not copied here. */
    }       SDK_HAL_BASE_HANDLE_S;

/* Upper bound of a private pool name, matching the SDK pool-name length. */
#define SDK_HAL_MAX_POOL_NAME_LEN       32

/** Role of one VB pool entry: L3 uses it to apply platform layout/extra pools. */
typedef enum {
    SDK_HAL_POOL_ROLE_OTHER = 0,
    SDK_HAL_POOL_ROLE_SRC,          /* VIN source-resolution frame pool */
    SDK_HAL_POOL_ROLE_IVPS_OUT,     /* IVPS output / analysis / grid tap pool */
    SDK_HAL_POOL_ROLE_GRID,         /* grid canvas tap pool */
    SDK_HAL_POOL_ROLE_RING,         /* low-memory HSK slice ring pool (planned explicitly by L2) */
} SDK_HAL_POOL_ROLE_E;

/**
 * @brief Configuration parameters for one VB memory pool entry.
 */
typedef struct {
    APP_U32             u32Width                        ;  /* Image width */
    APP_U32             u32Height                       ;  /* Image height */
    APP_U32             u32WidthStride                  ;  /* Image stride (byte span after row alignment) */
    SDK_HAL_PIXEL_FORMAT_E nFmt                         ;  /* Image pixel format */
    APP_U32             u32BlkCnt                       ;  /* Number of blocks in the pool */
    SDK_HAL_POOL_ROLE_E eRole                           ;  /* Pool role, used by L3 for platform policies */
    APP_U32             u32MergedCamCnt                 ;  /* Cameras merged into this pool (SRC role) */
    SDK_HAL_COMPRESS_MODE_E enCompressMode              ;  /* Compression mode; RAW frames often use LOSSY to save bandwidth */
    APP_U32             u32CompressLevel                ;  /* Compression level; valid only in LOSSY/compression mode */
    APP_U32             u32VinLowMemMode                ;  /* VIN low-memory mode flag */
    APP_S8              szPoolName[SDK_HAL_MAX_POOL_NAME_LEN];  /* Private pool name, helps identify the pool during debugging */
    }                  SDK_HAL_VB_POOL_CFG_S           ;

/**
 * @brief Wrapper parameters for the VB memory pool configuration table.
 */
typedef struct {
    APP_U8 u8PoolCfgCnt;                     /* Number of configuration table entries, range [1, AX_MAX_COMM_POOLS] */
    APP_BOOL bExplicitRing;                  /* APP_TRUE: L2 already planned exact RING pools; L3 skips legacy SRC-based ring synthesis */
    SDK_HAL_VB_POOL_CFG_S* pPoolCfg;        /* Start address of the configuration table, owned by the caller */
} SDK_HAL_VB_POOL_ARGS_S;

/* Upper bound of hardware common pools reported by the SDK floorplan query. */
#define SDK_HAL_MAX_HW_POOL_NUM         32

/**
 * @brief Hardware common-pool information, mapped from the SDK floorplan query.
 */
typedef struct {
    APP_BOOL bUsed          ;  /* APP_FALSE means the entry is unused and must be skipped. */
    APP_U64  u64BlkSize     ;  /* Bytes per block. */
    APP_U32  u32BlkCnt      ;  /* Number of blocks. */
    APP_U64  u64MetaSize    ;  /* Bytes of metadata per block. */
    APP_BOOL bCached        ;  /* APP_TRUE when the pool uses the cached cache mode. */
    APP_S32  s32MergeMode   ;  /* SDK merge-mode flag, reported as-is for debug output. */
    }        SDK_HAL_POOL_HW_INFO_S;


/**
 * @brief Convenience pre-init parameters applied by sdk_hal_base_init() before any SDK module exists.
 *
 * The multi-camera sync source (pinmux + ax_vsync_ctrl/ax_ftc module) and the IMU kernel module must be
 * loaded before VIN/sensor setup, so they are handled here instead of in the media layer.
 */
typedef struct {
    APP_S32 s32SyncMode;                     /* ini [sensor_top] sync_mode: 0=off, 2=PWM, 3=GPIO */
    APP_U32 u32SyncFps;                      /* ini [sensor_top] sync_fps: 0=default 30fps */
    APP_BOOL bWirelessSyncEnable;            /* ini [wireless_sync] enable: load ax_frame_pulse.ko */
    APP_BOOL bImuEnable;                     /* ini [IMU] enable */
    APP_S32 s32ImuType;                      /* ini [IMU] chip_type: 1=SCS3302, 2=BMI088, 3=ICM45686 */
    APP_S32 s32ImuMode;                      /* ini [IMU] mode: 0=chip default, 1=IRQ, 2=FIFO */
} SDK_HAL_BASE_INIT_ARGS_S;

/** Neutral-value query IDs: input a neutral value, output the platform-effective one. */
typedef enum {
    SDK_HAL_QUERY_COMPRESS_MODE = 0,   /* in: SDK_HAL_COMPRESS_MODE_E (AUTO allowed), out: NONE/LOSSY */
    SDK_HAL_QUERY_FBC_POLICY,          /* in: FBC policy (-1 AUTO / 0 OFF / 1 ON), out: 0/1 */
    SDK_HAL_QUERY_LINK_MEMORY_MODE,    /* out: SDK_HAL_LINK_MEMORY_FULL/LOW */
    SDK_HAL_QUERY_LINK_RING_LINES,     /* out: configured ring line count */
    SDK_HAL_QUERY_MAX
} SDK_HAL_QUERY_E;

/**
 * @brief Query the platform-effective value of a neutral configuration item.
 */
APP_S32 sdk_hal_base_query(SDK_HAL_QUERY_E eItem, APP_U32 u32NeutralValue, APP_U32 *pu32RealValue);

/**
 * @brief Resolve a compression mode: AUTO becomes the platform default (NONE or LOSSY).
 */
SDK_HAL_COMPRESS_MODE_E sdk_hal_compress_resolve(SDK_HAL_COMPRESS_MODE_E eMode);

/**
 * @brief Resolve a compression level for the resolved mode (LOSSY with level 0 uses the platform level).
 */
APP_U32 sdk_hal_compress_level_resolve(SDK_HAL_COMPRESS_MODE_E eMode, APP_U32 u32Level);

/*==============================================================================
 * Interfaces called by L2
 *============================================================================*/

/**
 * @brief  Initialize the SDK base component and output the base handle.
 *
 * Performs global initialization in the dependency order SYS -> NPU -> VIN/MIPI; service modules (IVPS/VENC/Audio, etc.)
 * are handled by their own setup interfaces, and this interface only lays the foundation.
 *
 * @param[out] base_handle  Output base handle; set to NULL on failure.
 * @param[in]  pstArgs      Optional convenience pre-init parameters (sync hardware + IMU kernel module);
 *                          NULL skips them.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_MALLOC_FAILED   Handle memory allocation failed
 * @return APP_ERR_INIT_FAILED     Any stage failed to initialize
 *
 * @note   The handle is released by sdk_hal_base_deinit(); rollback is internal, so a failure does not leak the handle.
 */
APP_S32 sdk_hal_base_init(BASE_HANDLE *base_handle, const SDK_HAL_BASE_INIT_ARGS_S *pstArgs);


/**
 * @brief  Deinitialize the SDK base component and release the handle.
 *
 * @param[in] base_handle  Base handle returned by sdk_hal_base_init.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 *
 * @note   Reclaims in reverse setup order (VB pool -> SDK system -> VIN/MIPI); a single-stage failure only logs,
 *         and the first error code is returned; the handle is freed either way and must not be used afterwards.
 */
APP_S32 sdk_hal_base_deinit(BASE_HANDLE base_handle);

/**
 * @brief  Create the common VB memory pool (COM_VB) from a configuration table.
 *
 * @param[in] base_handle  Base handle.
 * @param[in] pstPoolArgs  Pool parameters, including the configuration table pointer and entry count.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Entry count is 0 or exceeds AX_MAX_COMM_POOLS
 * @return APP_ERR_INIT_FAILED     An AX_POOL interface failed
 *
 * @note   Pool planning is computed by COMMON_SYS_CalcPool; on failure AX_POOL_Exit rolls back automatically.
 */
APP_S32 sdk_hal_base_create_comvb(BASE_HANDLE base_handle, SDK_HAL_VB_POOL_ARGS_S *pstPoolArgs);

/**
 * @brief  Destroy the common VB memory pool (COM_VB).
 *
 * @param[in] base_handle  Base handle.
 *
 * @return APP_SUCCESS             Success, or the pool was never initialized
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_INIT_FAILED     AX_POOL_Exit failed
 *
 * @note   Must be called after all modules using the common pool (IVPS/VENC, etc.) are torn down, or blocks still in use are destroyed.
 */
APP_S32 sdk_hal_base_destroy_comvb(BASE_HANDLE base_handle);

/**
 * @brief  Query the hardware common pools currently configured in the SDK.
 *
 * @param[out] pstInfo   Output array, at least u32MaxNum entries.
 * @param[in]  u32MaxNum Capacity of pstInfo, at most SDK_HAL_MAX_HW_POOL_NUM.
 * @param[out] pu32Num   Number of valid entries written.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Capacity is 0 or exceeds SDK_HAL_MAX_HW_POOL_NUM
 * @return APP_ERR_INIT_FAILED     The SDK floorplan query failed
 *
 * @note Used by the status command only; entries with bUsed == APP_FALSE are unused pool slots.
 */
APP_S32 sdk_hal_base_queryHwPools(SDK_HAL_POOL_HW_INFO_S *pstInfo, APP_U32 u32MaxNum, APP_U32 *pu32Num);

/**
 * @brief  Register the Link table before the downstream modules are created.
 *
 * @param[in] base_handle   Base handle.
 * @param[in] pstLinkTable  Link table configuration; cached without copying, so the caller must keep it alive for the runtime.
 *
 * @return APP_SUCCESS Always on platforms that register their Links after all modules exist
 * @return APP_ERR_*   As returned by sdk_hal_base_linkInit() on platforms that link here
 *
 * @note   Platforms whose Link API accepts modules that do not exist yet register here; on the others this is a no-op
 *         and the table is applied by sdk_hal_base_linkInit() instead. L2 calls both unconditionally.
 */
APP_S32 sdk_hal_base_linkInitEarly(BASE_HANDLE base_handle, const SDK_HAL_LINK_TABLE_S *pstLinkTable);

/**
 * @brief  Establish module bindings in bulk from a Link table.
 *
 * @param[in] base_handle   Base handle.
 * @param[in] pstLinkTable  Link table configuration; this layer caches the pointer without copying, so the caller must keep it alive for the runtime.
 *
 * @return APP_SUCCESS             Success, or the Link table is empty
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Link entry count exceeds the limit
 * @return APP_ERR_INIT_FAILED     AX_SYS_Link failed
 *
 * @note   Any single failure rolls back the established Links in reverse order, avoiding a partial graph.
 */
APP_S32 sdk_hal_base_linkInit(BASE_HANDLE base_handle, const SDK_HAL_LINK_TABLE_S *pstLinkTable);

/**
 * @brief  Tear down module Link bindings.
 *
 * @param[in] base_handle  Base handle.
 *
 * @return APP_SUCCESS             Success, or nothing to tear down
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 *
 * @note   Unbinds in reverse setup order; an uninitialized handle returns success directly, so repeated calls are allowed.
 */
APP_S32 sdk_hal_base_linkDeInit(BASE_HANDLE base_handle);

/**
 * @brief  Read the current SDK PTS in microseconds, for frames constructed outside the pipeline.
 *
 * @note   Frames produced in ordinary memory (e.g. a multi-camera grid stitch canvas) carry no PTS from an upstream module,
 *         so the caller must apply a timestamp before sending them to VENC.
 * @note   L2 must not call AX_SYS_GetCurPTS() directly; it goes through this interface to keep a single time base source.
 *
 * @param[out] pu64Pts  Output current PTS in microseconds.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_INIT_FAILED     SDK call failed
 */
APP_S32 sdk_hal_base_getCurPts(APP_U64 *pu64Pts);

/**
 * @brief  Allocate physically contiguous memory for frames that hardware reads or writes.
 *
 * @param[out] pu64PhyAddr  Output physical address.
 * @param[out] ppVirAddr    Output virtual address.
 * @param[in]  u32Size      Byte count.
 * @param[in]  u32Align     Alignment in bytes.
 * @param[in]  pszName      Allocation tag used in SDK logs.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_MALLOC_FAILED   SDK allocation failed
 *
 * @note   Used by L2 for the stereo visualization frames; the caller owns the buffer and must free it with
 *         sdk_hal_base_memFree(). Only plane 0 is allocated: plane 1 is derived from its base address.
 */
APP_S32 sdk_hal_base_memAlloc(APP_U64 *pu64PhyAddr, APP_VOID **ppVirAddr, APP_U32 u32Size,
                              APP_U32 u32Align, const APP_CHAR *pszName);

/**
 * @brief  Release memory allocated by sdk_hal_base_memAlloc().
 *
 * @param[in] u64PhyAddr  Physical address.
 * @param[in] pVirAddr    Virtual address.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Address is 0 or the virtual pointer is NULL
 * @return APP_ERR_INIT_FAILED     SDK free failed
 */
APP_S32 sdk_hal_base_memFree(APP_U64 u64PhyAddr, APP_VOID *pVirAddr);

/**
 * @brief  Flush the CPU cache of a shared buffer so hardware reads the data just written by software.
 *
 * @param[in] u64PhyAddr  Buffer physical address.
 * @param[in] pVirAddr    Buffer virtual address.
 * @param[in] u32Size     Byte count to flush.
 */
APP_VOID sdk_hal_base_flushCache(APP_U64 u64PhyAddr, APP_VOID *pVirAddr, APP_U32 u32Size);

/**
 * @brief  Invalidate the CPU cache of a shared buffer so L2 reads coherent data written by hardware.
 *
 * @param[in] u64PhyAddr  Buffer physical address.
 * @param[in] pVirAddr    Buffer virtual address.
 * @param[in] u32Size     Byte count to invalidate.
 *
 * @note   L2 must not call AX_SYS_MinvalidateCache() directly.
 */
APP_VOID sdk_hal_base_invalidateCache(APP_U64 u64PhyAddr, APP_VOID *pVirAddr, APP_U32 u32Size);

#ifdef __cplusplus
}
#endif

#endif /* _SDK_HAL_BASE_H_ */
