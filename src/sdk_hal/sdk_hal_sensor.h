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
 * @file    sdk_hal_sensor.h
 * @brief   L3 SDK adaptation layer - data structures and interface declarations for Sensor/VIN streaming.
 *
 * Responsibilities:
 * - Describe the configuration of one Sensor (corresponding to the sensor / mipi / Dev / pipe / chnN sections of the ini),
 *   which sdk_hal_sensor.c translates into the AX_CAMERA_T required by common_cam;
 * - Provide Sensor initialization, deinitialization, runtime attribute changes (SDR/HDR switching), VIN rotation setup,
 *   and user-space frame fetch / return interfaces;
 * - Wrap availability probing and start/stop of the multi-camera shared PWM sync (/dev/ax_vsync_ctrl).
 *
 * Key design points:
 * - pipe / chn layout is always described by u32PipeNum + au32ChnNum[] + astChnAttr[][];
 *   single pipe single channel is just a special case, and no separate scalar channel config is kept;
 * - The VIN pipe ID is a global resource: a multi-pipe camera occupies a contiguous range, and ranges of different cameras must not overlap;
 * - Hardware differences (HDR, multi-camera sync) appear only in config values, keeping an identical interface shape for the L2 layer.
 */
#ifndef _SDK_HAL_SENSOR_H_
#define _SDK_HAL_SENSOR_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_define.h"
#include "sdk_hal_base.h"

/*==============================================================================
 * Multi-camera hardware sync (1 sync source -> N slave sensors)
 *
 * Two sync sources are supported, selected by ini [sensor_top] sync_mode:
 *   sync_mode=2 (PWM): ax_vsync_ctrl.ko outputs PWM35, period = 1/fps, duty cycle 30% (com_hw_adapt)
 *   sync_mode=3 (GPIO): ax_ftc.ko emulates the sync pulse from CPU/TCM (AX_TCM_SetSyncPowerAttr)
 *
 * Both modes require all sensors to run the SYNC_SLAVE register table (ini eMasterSlaveSel=3).
 * com_hw_adapt applies the pinmux and loads the modules automatically. The manual sequence below is a
 * reference only; the 30% duty cycle is required by the BMI088 FIFO tag (a 1% pulse is narrower than
 * one IMU ODR sample, so the FIFO cannot be split into video frames):
 *   PWM :
 *     ax_lookat 0x425023c -s 0x10003
 *     ax_lookat 0x4250248 -s 0x10003
 *     insmod /soc/ko/ax_vsync_ctrl.ko duty_percent=30
 *   GPIO:
 *     ax_lookat 0x425023c -s 0x10003
 *     ax_lookat 0x4250248 -s 0x10003
 *     ax_lookat 0x425083c -s 0x60003
 *     insmod /soc/ko/ax_ftc.ko
 *
 * The application no longer probes device nodes: when sync_mode is non-zero it initializes by mode directly, and a failure fails setup.
 *============================================================================*/
#define SDK_HAL_SENSOR_SYNC_DEFAULT_FPS 30

/* Default GPIO/TCM sync pulse parameters (matching the sample_vin eight-camera case):
 * output GPIO30, follow cycle 3, left/right frequency tolerance 2, no extra delay, no strobe pins. */
#define SDK_HAL_SENSOR_SYNC_GPIO_OUT_PIN   30
#define SDK_HAL_SENSOR_SYNC_FOLLOW_CYCLE   3
#define SDK_HAL_SENSOR_SYNC_FREQ_TOL       2
#define SDK_HAL_SENSOR_SYNC_DELAY_US       0

#define SDK_HAL_VIN_CHN_ARRAY_MAX   3   /* upper bound; the per-chip limit is checked in sdk_hal_sensor.c */
#define SDK_HAL_SENSOR_MAX_PIPE   2   /* Max VIN pipe count for one sensor (front_ppl uses 1 pipe and 3 channels) */
/* The VIN pipe ID is a global resource: a multi-pipe camera occupies SDK_HAL_SENSOR_MAX_PIPE contiguous pipes,
 * camera N starts at N * stride, so ranges of different cameras do not overlap. With 2 pipes per camera and
 * AX_VIN_MAX_PIPE_NUM == 16, stride 2 is the only layout that fits 8 sensors
 * (cam0 -> 0/1 ... cam7 -> 14/15). */
#define SDK_HAL_SENSOR_PIPE_STRIDE SDK_HAL_SENSOR_MAX_PIPE

/*==============================================================================
 * SDK-neutral mirror types (mapped onto the AX VIN/ISP enums inside sdk_hal_sensor.c)
 *============================================================================*/

/* Sensor HDR mode, mirror of AX_SNS_HDR_MODE_E */
typedef enum {
    SDK_HAL_SNS_MODE_NONE    = 0,
    SDK_HAL_SNS_LINEAR_MODE  = 1,
    SDK_HAL_SNS_HDR_2X_MODE  = 2,
    SDK_HAL_SNS_HDR_3X_MODE  = 3,
    SDK_HAL_SNS_HDR_4X_MODE  = 4,
    SDK_HAL_SNS_HDR_MODE_MAX
} SDK_HAL_SNS_HDR_MODE_E;

/* RAW bit depth, mirror of AX_RAW_TYPE_E (the enum value is the bit depth) */
typedef enum {
    SDK_HAL_RAW_TYPE_RAW8  = 8,
    SDK_HAL_RAW_TYPE_RAW10 = 10,
    SDK_HAL_RAW_TYPE_RAW12 = 12,
    SDK_HAL_RAW_TYPE_RAW14 = 14,
    SDK_HAL_RAW_TYPE_RAW16 = 16,
} SDK_HAL_RAW_TYPE_E;

/* Bayer pattern, mirror of AX_BAYER_PATTERN_E */
typedef enum {
    SDK_HAL_BAYER_RGGB = 0,
    SDK_HAL_BAYER_GRBG = 1,
    SDK_HAL_BAYER_GBRG = 2,
    SDK_HAL_BAYER_BGGR = 3,
} SDK_HAL_BAYER_PATTERN_E;

/* VIN dev mode, mirror of AX_VIN_DEV_MODE_E */
typedef enum {
    SDK_HAL_VIN_DEV_ONLINE  = 0,
    SDK_HAL_VIN_DEV_OFFLINE = 1,
} SDK_HAL_VIN_DEV_MODE_E;

/* VIN pipe work mode, mirror of AX_VIN_PIPE_WORK_MODE_E */
typedef enum {
    SDK_HAL_VIN_PIPE_NORMAL_MODE0 = 0,
    SDK_HAL_VIN_PIPE_NORMAL_MODE1 = 1,
    SDK_HAL_VIN_PIPE_NORMAL_MODE2 = 2,
    SDK_HAL_VIN_PIPE_NORMAL_MODE3 = 3,
} SDK_HAL_VIN_PIPE_WORK_MODE_E;

/* VIN frame source, mirror of AX_VIN_FRAME_SOURCE_TYPE_E */
typedef enum {
    SDK_HAL_VIN_FRAME_SOURCE_DEV  = 0,
    SDK_HAL_VIN_FRAME_SOURCE_USER = 1,
} SDK_HAL_VIN_FRAME_SOURCE_TYPE_E;

/* Sensor input interface, mirror of AX_SNS_INTF_TYPE_E */
typedef enum {
    SDK_HAL_SNS_INTF_TYPE_MIPI_RAW = 0,
} SDK_HAL_SNS_INTF_TYPE_E;

/* MIPI RX lane combo, mirror of AX_LANE_COMBO_MODE_E (only the two modes front_ppl uses) */
typedef enum {
    SDK_HAL_LANE_COMBO_MODE_0 = 0,
    SDK_HAL_LANE_COMBO_MODE_1 = 1,
} SDK_HAL_LANE_COMBO_MODE_E;

/* MIPI CSI-2 data types, mirror of AX_MIPI_CSI_DT_RAWxxx. The type must match the sensor's raw depth. */
#define SDK_HAL_MIPI_CSI_DT_RAW8       0x2A
#define SDK_HAL_MIPI_CSI_DT_RAW10      0x2B
#define SDK_HAL_MIPI_CSI_DT_RAW12      0x2C
#define SDK_HAL_MIPI_CSI_DT_RAW14      0x2D

/*==============================================================================
 * Constant definitions
 *============================================================================*/

/*==============================================================================
 * L3 internal data structures -- correspond to the sensor/mipi/Dev/pipe/chnN sections in sc438hai_sdr_2lane.ini,
 *                each section expands to a sub-structure and is ultimately configured explicitly by code.
 *============================================================================*/

/**
 * @brief Sensor identity and imaging attributes, corresponding to the ini [sensor] section.
 */
typedef struct {
    APP_CHAR strSensorObj[APP_NAME_LEN];       /* nSensorObjName: sensor object name (used to match the driver) */
    APP_CHAR strSensorLib[APP_NAME_LEN];       /* nSensorLibName: sensor library name */
    APP_CHAR strSdrTuningBin[APP_PATH_LEN];    /* Full SDR tuning bin path composed from sdrSensorTuningBinName */
    APP_CHAR strHdrTuningBin[APP_PATH_LEN];    /* Full HDR tuning bin path composed from hdrSensorTuningBinName */
    APP_U32  u32Width;                         /* nWidth: sensor output width */
    APP_U32  u32Height;                        /* nHeight: sensor output height */
    APP_F32  fFrameRate;                       /* fFrameRate: sensor frame rate */
    SDK_HAL_SNS_HDR_MODE_E eSnsMode;           /* eSnsMode: linear=1, hdr_2x=2, hdr_3x=3 */
    SDK_HAL_RAW_TYPE_E eRawType;               /* eRawType: raw10=10 */
    SDK_HAL_BAYER_PATTERN_E eBayerPattern;     /* eBayerPattern: RGGB=0, GRBG=1, GBRG=2, BGGR=3 */
    APP_BOOL bTestPattern;                     /* bTestPatternEnable: whether to output a test pattern */
    APP_U32  u32SdrSettingIndex;               /* sdrSettingIndex: register table index for SDR mode */
    APP_U32  u32HdrSettingIndex;               /* hdrSettingIndex: register table index for HDR mode */
    APP_S32  eMasterSlaveSel;                  /* eMasterSlaveSel: 0=master, 1=slave (used for multi-camera sync) */
    /* ---- I2C / MCLK / VIN mapping ---- */
    APP_U32  u32BusType;                       /* Bus type: 0=I2C, 1=SPI */
    APP_U32  u32DevNode;                       /* I2C device node: -1=AX demo/evb default, 0=i2c-0, 1=i2c-1 */
    APP_BOOL bDevNodeSet;                      /* 1 = u32DevNode came from the ini and overrides the board table */
    APP_S32  s32ResetGpio;                     /* nResetGpio: sensor reset GPIO; -1 = use the board table */
    APP_U32  u32SnsClkIdx;                     /* MCLK clock index */
    APP_U32  u32SnsClkRate;                    /* MCLK frequency in Hz */
    APP_U32  u32RxDev;                         /* MIPI RX device ID */
    APP_U32  u32DevId;                         /* VIN Dev ID */
    APP_U32  u32PipeId;                        /* VIN Pipe ID */
    APP_U32  u32DependPipeId;                  /* Master ISP pipe for AE IQ synchronization; 0 when unused */
    APP_S32  eDependMode;                      /* AX_ISP_DEPEND_PIPE_MODE_E: 0=none, 1=MODE0, 2=MODE1 */
    APP_U32  u32I2cAddr;                       /* I2C slave address of the sensor; 0 means use the driver default */
} SDK_HAL_SENSOR_INFO_S;

/**
 * @brief MIPI RX PHY attributes, corresponding to the ini [mipi] section.
 */
typedef struct {
    SDK_HAL_LANE_COMBO_MODE_E eLaneComboMode;  /* eLaneComboMode: 0=[mipi 4lane], 1=[mipi 2lane] */
    APP_S32 eInputMode;                        /* eInputMode: MIPI=0, SUBLVDS=1, LVDS=2, HISPI=3, SLVS=4 */
    APP_S32 ePhyMode;                          /* ePhyMode: DPHY=0, CPHY=1 */
    APP_S32 eLaneNum;                          /* eLaneNum: lane count, 2 or 4 */
    APP_U32 u32SdrDataRate;                    /* sdrDataRate: MIPI lane rate in SDR mode */
    APP_U32 u32HdrDataRate;                    /* hdrDataRate: MIPI lane rate in HDR 2x/3x/4x mode */
    APP_U32 nDataLaneMap[8];                   /* nDataLaneMap0-7: lane mapping table; unused lanes are set to -1.
                                               * MIPI uses the first 4 entries (AX_MIPI_LANE_NUM_MAX is 4 on
                                               * AX615/AX637), sub-LVDS 8-lane parts use all 8. */
    APP_U32 nClkLane[2];                       /* nClkLane0-1: clock lane mapping */
} SDK_HAL_MIPI_ATTR_S;

/**
 * @brief VIN Dev attributes, corresponding to the ini [Dev] section.
 */
typedef struct {
    SDK_HAL_VIN_DEV_MODE_E eDevMode;           /* eDevMode: online=0, offline=1 */
    SDK_HAL_SNS_INTF_TYPE_E eSnsIntfType;      /* eSnsIntfType: MIPI_raw=0 */
    APP_U32 u32StartX;                         /* tDevImgRgn.nStartX: crop start X */
    APP_U32 u32StartY;                         /* tDevImgRgn.nStartY: crop start Y */
    APP_U32 u32Width;                          /* tDevImgRgn.nWidth: Dev output width */
    APP_U32 u32Height;                         /* tDevImgRgn.nHeight: Dev output height */
    SDK_HAL_PIXEL_FORMAT_E ePixelFmt;          /* ePixelFmt: RAW10_PACKED */
    SDK_HAL_COMPRESS_MODE_E enCompressMode;    /* enCompressMode: Dev output compression mode, LOSSY=2 */
    APP_U32 u32ImgVc;                          /* tMipiIntfAttr.szImgVc: image data virtual channel VC */
    APP_U32 u32ImgDt;                          /* tMipiIntfAttr.szImgDt: image data type DT, 0x2b=43 */
    APP_U32 u32InfoVc;                         /* tMipiIntfAttr.szInfoVc: info data virtual channel VC */
    APP_U32 u32InfoDt;                         /* tMipiIntfAttr.szInfoDt: info data type DT */
    APP_S32 bSkipDevBindMipi;                  /* 1 = skip AX_VIN_SetDevBindMipi (adaptation switch for the eight-camera scheme) */
    APP_U32 u32LineNum;                        /* tLvdsIntfAttr.nLineNum: LVDS line count; 0 = keep the sensor template value */
} SDK_HAL_VIN_DEV_ATTR_S;

/**
 * @brief VIN Pipe attributes, corresponding to the ini [pipe] section.
 */
typedef struct {
    SDK_HAL_VIN_PIPE_WORK_MODE_E ePipeWorkMode;      /* eWorkMode: pipe work mode */
    SDK_HAL_VIN_FRAME_SOURCE_TYPE_E eFrameSrcType;   /* Frame source: 0=DEV (hardware passthrough), 1=USER (software frame send) */
    APP_BOOL bAiIspEnable;                     /* bAiIspEnable: whether to enable AI-ISP */
    APP_U32  u32Width;                         /* nWidth: pipe output width */
    APP_U32  u32Height;                        /* nHeight: pipe output height */
    SDK_HAL_PIXEL_FORMAT_E ePixelFmt;                /* ePixelFmt: pipe output pixel format */
    SDK_HAL_BAYER_PATTERN_E eBayerPattern;           /* eBayerPattern: Bayer pattern */
    SDK_HAL_COMPRESS_MODE_E enCompressMode;          /* enCompressMode: pipe output compression mode, LOSSY=2 */
    SDK_HAL_COMPRESS_MODE_E en3dnrCompressMode;      /* 3dnrCompressMode: compression mode of the 3D denoise path */
    SDK_HAL_COMPRESS_MODE_E enAinrCompressMode;      /* AinrCompressMode: compression mode of the AI denoise path */
} SDK_HAL_VIN_PIPE_ATTR_S;

/**
 * @brief Sensor-side mirror/flip, mapped 1:1 onto AX_SNS_MIRRORFLIP_TYPE_E.
 *
 * Applied inside the sensor, so no VIN/IVPS resource is used; the driver keeps the RAW
 * at RGGB by shifting the Bayer offset in the same step.
 */
typedef enum {
    SDK_HAL_SNS_MF_NORMAL      = 0,
    SDK_HAL_SNS_MF_MIRROR      = 1,
    SDK_HAL_SNS_MF_FLIP        = 2,
    SDK_HAL_SNS_MF_MIRROR_FLIP = 3,
    SDK_HAL_SNS_MF_BUTT
} SDK_HAL_SNS_MIRRORFLIP_E;

/**
 * @brief VIN channel attributes, corresponding to the ini [chnN] section.
 */
typedef struct {
    APP_BOOL bEnable;                          /* bEnable: whether the channel is enabled */
    APP_U32  u32Width;                         /* nWidth: channel output width */
    APP_U32  u32Height;                        /* nHeight: channel output height */
    SDK_HAL_PIXEL_FORMAT_E ePixelFmt;                /* ePixelFmt: YUV420_SEMIPLANAR */
    SDK_HAL_COMPRESS_MODE_E enCompressMode;          /* enCompressMode: compression mode, LOSSY=1 */
    APP_U32  u32CompressLevel;                 /* u32CompressLevel: compression level, directly affects the VB block size from vin to ivps */
    APP_U32  u32Depth;                         /* nDepth: channel buffer depth (frame queue length) */
} SDK_HAL_VIN_CHN_ATTR_S;

/**
 * @brief Sensor management handle; actually points to SDK_HAL_SENSOR_HANDLE_S.
 */
typedef APP_VOID *SENSOR_HANDLE;

/**
 * @brief Complete initialization config for one Sensor (config source fixed in code, no longer depending directly on ini parse results).
 */
typedef struct {
    SDK_HAL_SENSOR_INFO_S  stSensorAttr;                          /* Sensor identity and imaging attributes */
    SDK_HAL_MIPI_ATTR_S    stMipiAttr;                            /* MIPI RX PHY attributes */
    SDK_HAL_VIN_DEV_ATTR_S stDevAttr;                             /* VIN Dev attributes */
    SDK_HAL_VIN_PIPE_ATTR_S stPipeAttr;                           /* VIN Pipe attributes */

    SDK_HAL_SNS_MIRRORFLIP_E eMirrorFlip;

    /* === pipe / channel layout ==============================================
     * One Dev can drive multiple VIN pipes, and one pipe can output multiple channels; single pipe single channel is just
     * the special case u32PipeNum == 1 && au32ChnNum[0] == 1, all described by this table.
     *   cam0 -> pipe0 [chn0, chn1, chn2]
     *   cam1 -> pipe3 [chn0, chn1, chn2]
     * (single pipe layout of front_ppl; the pipe ID comes from the u32PipeId field in the ini.)
     * ======================================================================== */
    APP_U32                  u32PipeNum;                           /* VIN pipe count, range [1, SDK_HAL_SENSOR_MAX_PIPE] */
    APP_U32                  au32ChnNum[SDK_HAL_SENSOR_MAX_PIPE];  /* Channel count per pipe, [1, SDK_HAL_VIN_CHN_ARRAY_MAX] */
    SDK_HAL_VIN_CHN_ATTR_S  astChnAttr[SDK_HAL_SENSOR_MAX_PIPE][SDK_HAL_VIN_CHN_ARRAY_MAX]; /* Indexed by pipe/channel */
} SDK_HAL_SENSOR_CFG_S;

/* Multi-camera sync note: AX650 supports two paths--
 *   1) real PWM: vsync_ctrl (ax_vsync_ctrl.ko outputs PWM35), sync_mode=2;
 *   2) GPIO/TCM: common_tcm (ax_ftc.ko emulates the pulse with the CPU), sync_mode=3.
 * Both paths are dispatched by sdk_hal_sensor_sync_init(); see the sync interfaces at the end of the file. */

/**
 * @brief Sensor initialization parameters.
 */
typedef struct {
    APP_U8                      u8CamNum                 ;  /* Sensor count */
    APP_U32                     s32LoadRawMode            ;  /* LoadRaw mode; 0 means normal streaming */
    const SDK_HAL_SENSOR_CFG_S *pstSensorCfg             ;  /* Multi-camera Sensor config table, indexed by camera index */
    APP_S32                    s32SyncMode              ;  /* ini sync_mode: 0=off, 2=PWM, 3=GPIO; the sync source is started after the cameras are open */
    APP_U32                    u32SyncFps               ;  /* ini sync_fps: 0=default 30fps */
    APP_BOOL                   bSerdesEnable            ;  /* APP_TRUE: all cameras arrive through one SerDes on u8SerdesBus */
    APP_U8                     u8SerdesBus              ;  /* SoC I2C bus of the deserializer, from AX_SERDES_INFO_T.nI2cBus */
    APP_BOOL                   bExtFrameTrigger         ;  /* [wireless_sync] enable: the frame trigger comes from /dev/ax_frame_pulse */
} SDK_HAL_SENSOR_INIT_ARGS_S;

/* The Sensor runtime handle (stores the common_cam camera list) is private to
 * sdk_hal_sensor.c so no AX type reaches this header. */
/*==============================================================================
 * Data structures visible to the L2 layer
 *============================================================================*/

/**
 * @brief Dynamically modifiable attributes of one Sensor.
 *
 * @note  Only SDR/HDR mode switching is supported for now; extending the modifiable items requires extending sdk_hal_sensor_setattr as well.
 */
/* sensor config */
typedef struct {
    APP_U8 u8SensorMode                       ;  /* Sensor Sdr/Hdr mode: 1=Sdr, 2=Hdr */
} SDK_HAL_SENSOR_ATTR_S;

/**
 * @brief VIN rotation angle; HAL's own enum isolates the SDK enum so the L2 layer does not depend on SDK headers directly.
 */
typedef enum {
    SDK_HAL_VIN_ROTATION_0 = 0,
    SDK_HAL_VIN_ROTATION_90,
    SDK_HAL_VIN_ROTATION_180,
    SDK_HAL_VIN_ROTATION_270,
    SDK_HAL_VIN_ROTATION_BUTT
} SDK_HAL_VIN_ROTATION_E;
/*==============================================================================
 * Interfaces called by the L2 layer
 *============================================================================*/

/**
 * @brief  Initialize the given number of Sensors and start streaming.
 *
 * @param[in]  pstInitArgs         Sensor initialization parameters (count, LoadRaw mode, config table).
 * @param[in]  pstPrivatePoolArgs  Private VB pool parameters, may be NULL; if non-NULL, passed to COMMON_CAM_PrivPoolInit.
 * @param[out] sensor_handle       Output Sensor management handle; valid only after success.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Invalid count / LoadRaw mode
 * @return APP_ERR_MALLOC_FAILED   Memory allocation failed
 * @return APP_ERR_INIT_FAILED     Config conversion or COMMON_CAM_Open failed
 *
 * @note   The private pool is used only during initialization; the temporary config array can be freed afterwards, and the pool itself is held by the common layer.
 */
APP_S32 sdk_hal_sensor_init(const SDK_HAL_SENSOR_INIT_ARGS_S *pstInitArgs,
                           SDK_HAL_VB_POOL_ARGS_S *pstPrivatePoolArgs,
                           SENSOR_HANDLE *sensor_handle);
/**
 * @brief  Deinitialize Sensors, stop streaming and release the management handle.
 *
 * @param[in] sensor_handle  Sensor management handle returned by sdk_hal_sensor_init.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Invalid camera count inside the handle (handle corrupted)
 * @return APP_ERR_INIT_FAILED     COMMON_CAM_Close failed
 *
 * @note   The handle memory is freed whether or not closing succeeds; the handle must not be used after the call.
 */
APP_S32 sdk_hal_sensor_deinit(SENSOR_HANDLE sensor_handle);

/**
 * @brief  Modify Sensor attributes at runtime (currently used for SDR/HDR mode switching).
 *
 *         Internally performs the full flow "close camera -> update config -> reconvert -> reopen",
 *         so the caller does not need to know internal state such as bSensorInited.
 *
 * @param[in] sensor_handle  Sensor management handle.
 * @param[in] u8CamIdx       Camera index.
 * @param[in] pstSensorAttr  Target attributes; currently only u8SensorMode is used: 1=SDR, 2=HDR.
 *
 * @return APP_SUCCESS             Success; also returns success when the mode is unchanged
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Invalid mode value or camera index
 * @return APP_ERR_INIT_FAILED     Failed to close / open the camera
 *
 * @note   This interface interrupts streaming on that camera. If reopening the requested mode
 *         fails, the previous mode is restored and reopened so the stream keeps running.
 * @note   Updates eSnsMode inside the handle so later config conversions read the new value; the
 *         lane rate is not cached, sdk_hal_sensor_cfg_to_ax_camera() derives it per mode.
 */
APP_S32 sdk_hal_sensor_setattr(SENSOR_HANDLE sensor_handle, APP_U8 u8CamIdx, const SDK_HAL_SENSOR_ATTR_S *pstSensorAttr);

/**
 * @brief  Copy the entire camera config from the handle back to the caller.
 *
 *         After a mode switch the config inside the handle (sensor/mipi/dev/pipe/tuning bin) has been updated,
 *         and the caller uses it to sync its own camera context (e.g. pMediaCtx->stCamera in the media layer).
 *
 * @param[in]  sensor_handle  Sensor management handle.
 * @param[in]  u8CamIdx       Camera index.
 * @param[out] pDstCamera     Destination buffer that receives the whole config copy.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Invalid camera count inside the handle or invalid camera index
 *
 * @note   Whole-structure memcpy semantics; the caller buffer must be allocated with the size of SDK_HAL_SENSOR_CFG_S.
 */
APP_S32 sdk_hal_sensor_get_camera_cfg(SENSOR_HANDLE sensor_handle, APP_U8 u8CamIdx, SDK_HAL_SENSOR_CFG_S *pDstCamera);

/**
 * @brief  Set the VIN channel rotation angle of the specified camera.
 *
 * @param[in] sensor_handle  Sensor management handle.
 * @param[in] u8CamIdx       Camera index.
 * @param[in] eRotation      HAL rotation angle enum.
 *
 * @return APP_SUCCESS             Success; also returns success when no change is needed
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Invalid angle or camera index
 * @return APP_ERR_INIT_FAILED     AX_VIN query / set failed
 *
 * @note   Applies only to chn0 of the camera's first pipe; reads back the current value with Get first and skips if equal.
 */
APP_S32 sdk_hal_sensor_vin_rotation(SENSOR_HANDLE sensor_handle, APP_U8 u8CamIdx, SDK_HAL_VIN_ROTATION_E eRotation);

/**
 * @brief  Apply sensor-side mirror/flip to one camera through the driver callback.
 *
 * @param[in] sensor_handle Handle from sdk_hal_sensor_init.
 * @param[in] u8CamIdx      Camera index in the init table.
 * @param[in] eMode         Desired orientation.
 *
 * @return APP_SUCCESS, or APP_ERR_POINTER_INVALID / APP_ERR_INVALID_PARAM / APP_ERR_INIT_FAILED.
 *
 * @note   Must run after sensor init and before streaming. A driver without
 *         pfn_sensor_mirror_flip is not an error: the camera keeps its orientation.
 */
APP_S32 sdk_hal_sensor_mirror_flip(SENSOR_HANDLE sensor_handle, APP_U8 u8CamIdx,
                                   SDK_HAL_SNS_MIRRORFLIP_E eMode);
/**
 * @brief VIN channel ID, in SDK-neutral terms (one per physical output path of a pipe).
 */
typedef enum {
    SDK_HAL_VIN_CHN_ID_MAIN = 0        ,  /* Main path. */
    SDK_HAL_VIN_CHN_ID_SUB1            ,  /* Sub path from downscaler 0. */
    SDK_HAL_VIN_CHN_ID_SUB2            ,  /* Sub path from downscaler 1. */
    SDK_HAL_VIN_CHN_ID_MAX
    }       SDK_HAL_VIN_CHN_ID_E;


/**
 * @brief  Fetch one YUV frame from a VIN channel (user-space frame fetch).
 *
 * Wraps AX_VIN_GetYuvFrame so upper-layer business code (e.g. stereo depth) can fetch raw frames without referencing the SDK directly.
 * Each fetched frame must be returned with sdk_hal_sensor_release_yuv_frame(), otherwise that VIN channel's
 * buffers fill up, slowing the whole camera pipeline.
 *
 * @param[in]  sensor_handle  Sensor management handle; input, used only for validation.
 * @param[in]  u8PipeId       VIN Pipe ID; input.
 * @param[in]  eChnId         VIN channel ID; input.
 * @param[out] pFrame         Output frame information; output.
 * @param[in]  s32TimeoutMs   Timeout in milliseconds.
 *
 * @return APP_SUCCESS Success; APP_ERR_* on failure (returns the SDK error code when the queue is empty).
 */
APP_S32 sdk_hal_sensor_get_yuv_frame(SENSOR_HANDLE sensor_handle, APP_U8 u8PipeId,
                                    SDK_HAL_VIN_CHN_ID_E eChnId, SDK_HAL_VIDEO_FRAME_INFO_S *pFrame,
                                    APP_S32 s32TimeoutMs);

/**
 * @brief  Return a VIN frame fetched by sdk_hal_sensor_get_yuv_frame().
 *
 * @param[in] sensor_handle  Sensor management handle; input.
 * @param[in] u8PipeId       VIN Pipe ID; input.
 * @param[in] eChnId         VIN channel ID; input.
 * @param[in] pFrame         Frame to return; input.
 *
 * @return APP_SUCCESS Success; APP_ERR_* on failure.
 */
APP_S32 sdk_hal_sensor_release_yuv_frame(SENSOR_HANDLE sensor_handle, APP_U8 u8PipeId,
                                        SDK_HAL_VIN_CHN_ID_E eChnId, const SDK_HAL_VIDEO_FRAME_INFO_S *pFrame);

/*==============================================================================
 * Multi-camera sync interfaces
 *============================================================================*/

/**
 * @brief Initialize the multi-camera sync source using the sync mode configured in the ini.
 *
 * @param[in] s32SyncMode Sync mode, values see COM_CFG_SYNC_MODE_E:
 *                        0=NONE (returns success directly), 2=PWM, 3=GPIO/TCM
 * @param[in] u32Fps      Trigger frame rate; when 0, SDK_HAL_SENSOR_SYNC_DEFAULT_FPS (30fps) is used
 *
 * @return APP_SUCCESS         Success (also returns success when the mode is 0)
 * @return APP_ERR_INIT_FAILED Illegal mode, missing device node or failed driver call
 *
 * @note  PWM mode: first ax_vsync_ctrl_init(fps) sets the period, then ax_vsync_ctrl_start();
 *        GPIO mode: AX_TCM_SetSyncPowerAttr(0, &tPowerAttr) emulates the pulse from CPU/TCM,
 *        and tPowerAttr uses the default parameters of the sample_vin eight-camera case (GPIO30 / follow 3 cycles, etc.).
 * @note  Must be called after sensor initialization completes (ax_vsync_ctrl_init registers a VIN dev0 callback),
 *        and all sensors must already be configured as AX_SNS_SYNC_SLAVE per the ini.
 */
APP_S32 sdk_hal_sensor_sync_init(APP_S32 s32SyncMode, APP_U32 u32Fps);

/**
 * @brief Stop the multi-camera sync source (symmetric with sdk_hal_sensor_sync_init).
 *
 * @param[in] s32SyncMode Sync mode; returns success directly when 0.
 *
 * @return APP_SUCCESS Always returns success.
 *
 * @note  PWM mode calls ax_vsync_ctrl_stop(); GPIO mode pulses stop with VIN through TCM,
 *        so no extra action is needed here. Idempotent, can be called on any teardown path.
 */
APP_S32 sdk_hal_sensor_sync_deinit(APP_S32 s32SyncMode);


#ifdef __cplusplus
}
#endif

#endif /* _SDK_HAL_SENSOR_H_ */
