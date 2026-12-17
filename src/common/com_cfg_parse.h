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
 * @file    com_cfg_parse.h
 * @brief   L4 common support layer - interface declarations for INI file parsing and business configuration loading.
 *
 * This file provides two levels of capability:
 *   1) Generic INI read/write: com_cfg_ini_open() parses the whole ini into a flat section/key/value array in one go,
 *      after which queries such as getStr/getInt/hasSection only read the in-memory table and produce no file IO.
 *   2) Business configuration model: COM_CFG_INI_S and its sub-structures correspond one-to-one with ini sections, filled
 *      once by com_cfg_loadIni(); the upper media_front_ppl layer only reads it, avoiding scattered global configuration variables.
 * Design points: the parsing layer does not perform business semantic validation; defaults are given next to the usage site; optional sections ([IMU]/[StereoDepth])
 * are treated as 'function disabled' when missing, while missing required sections return APP_ERR_*.
 */
#ifndef _COM_CFG_PARSE_H_
#define _COM_CFG_PARSE_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stdio.h>
#include "com_define.h"

#define COM_INI_MAX_LINE_LEN                512
#define COM_INI_MAX_SECTION_NUM             64
#define COM_INI_MAX_KEY_NUM                 128
#define COM_INI_SECTION_LEN                 64
#define COM_INI_KEY_LEN                     64
#define COM_INI_VALUE_LEN                   256

/**
 * @brief A single INI key-value entry (the smallest storage unit of the parse result).
 */
typedef struct {
    APP_CHAR section[COM_INI_SECTION_LEN];   /**< Owning section name (without brackets); keys before any section are recorded as "" */
    APP_CHAR key[COM_INI_KEY_LEN]        ;   /**< Key name with leading and trailing whitespace removed */
    APP_CHAR value[COM_INI_VALUE_LEN]    ;   /**< Key value string with the trailing ';' comment and surrounding paired quotes removed */
    }       COM_INI_ITEM_S              ;

/**
 * @brief INI parse handle.
 *
 * @note com_cfg_ini_open() reads the whole file once and stores it in items[]; later queries are all in-memory operations;
 *       the handle must be returned through com_cfg_ini_close() (fclose + free internally), otherwise the fd and memory leak.
 */
typedef struct {
    FILE                                         *fp                   ;    /**< ini file handle, kept open after a successful open until close */
    APP_CHAR        filename[APP_PATH_LEN]                              ;  /**< ini file path, used only for log location */
    COM_INI_ITEM_S items[COM_INI_MAX_SECTION_NUM * COM_INI_MAX_KEY_NUM];  /**< Flat key-value table, at most 64*128 entries */
    APP_S32         itemCount                                           ;  /**< Number of entries actually parsed, i.e. the valid length of items[] */
    }              COM_INI_HANDLE_S                                    ;

/*==============================================================================
 * Configuration data structure definitions (decoupled from the upper app context, independently reusable)
 *============================================================================*/

/**
 * @brief Multi-camera sync mode, corresponding to sync_mode in ini [sensor_top].
 *
 * When sync_mode is non-zero, every sensor must be triggered for exposure by an external sync signal,
 * i.e. eMasterSlaveSel of each [sensorN] must be configured as AX_SNS_SYNC_SLAVE(3),
 * otherwise com_cfg_loadIni() reports an error and returns after parsing completes.
 *
 * Power-on preconditions for the two modes (must be re-executed on every power-up):
 *
 *   PWM mode (sync_mode = 2, real PWM, ax_vsync_ctrl.ko):
 *     ax_lookat 0x425023c -s 0x10003
 *     ax_lookat 0x4250248 -s 0x10003
 *     insmod /soc/ko/ax_vsync_ctrl.ko
 *
 *   GPIO mode (sync_mode = 3, TCM simulated pulse, ax_ftc.ko):
 *     ax_lookat 0x425023c -s 0x10003
 *     ax_lookat 0x4250248 -s 0x10003
 *     ax_lookat 0x425083c -s 0x60003
 *     insmod /soc/ko/ax_ftc.ko
 *
 * @note Some boards also need to mux 0x425083c to
 *       PWM35 (0x20003) when using real PWM; this is a board BSP power-on default difference and is not application configuration.
 */
typedef enum {
    COM_CFG_SYNC_MODE_NONE = 0,      /**< Not synchronized; each sensor runs freely as master (default) */
    /* 1 is reserved for the deprecated dual-camera PWM topology, currently unsupported; configuring 1 reports an error */
    COM_CFG_SYNC_MODE_PWM  = 2,      /**< Real PWM: ax_vsync_ctrl.ko outputs PWM35 to drive all slave sensors */
    COM_CFG_SYNC_MODE_GPIO = 3,      /**< GPIO/TCM: ax_ftc.ko uses the CPU to simulate the sync pulse (AX_TCM_SetSyncPowerAttr) */
} COM_CFG_SYNC_MODE_E;

/*
 * eMasterSlaveSel values, corresponding one-to-one with the SDK AX_SNS_MASTER_SLAVE_E.
 * The common layer does not depend on SDK headers in reverse; a numeric alias is kept here for parse validation.
 */
#define COM_CFG_SNS_MASTER        0   /* AX_SNS_MASTER      free running */
#define COM_CFG_SNS_SLAVE         1   /* AX_SNS_SLAVE       slave mode (compatible with the old interface) */
#define COM_CFG_SNS_SYNC_MASTER   2   /* AX_SNS_SYNC_MASTER sync master */
#define COM_CFG_SNS_SYNC_SLAVE    3   /* AX_SNS_SYNC_SLAVE  sync slave */

/* Value meaning "not configured in the ini": use the compiled board default (common_hw.c). */
#define COM_CFG_HW_AUTO           (-1)

/**
 * @brief PPL (business pipeline) type, taken from ini [ppl_des] ppl_type.
 *
 *   0 = video pipeline (VIN -> IVPS -> VENC/JENC); IMU is optional and controlled by [IMU] enable.
 *   1 = backend (decode -> display / record), reserved, not implemented currently.
 */
typedef enum {
    COM_CFG_PPL_TYPE_FRONTEND = 0,     /**< Frontend: multi-sensor capture -> encode -> stream out */
    COM_CFG_PPL_TYPE_BACKEND  = 1,     /**< Backend: decode -> display / record (reserved) */
    COM_CFG_PPL_TYPE_BUTT     = 2      /**< Enum upper bound, not a valid value */
    }   COM_CFG_PPL_TYPE_E;

/**
 * @brief Encoded stream output method, taken from ini [Encode] stream_out_mode.
 */
typedef enum {
    COM_CFG_STREAM_OUT_RTSP = 0,       /**< Publish the encoded stream over RTSP (default) */
    COM_CFG_STREAM_OUT_UVC  = 1,       /**< Output the encoded stream over USB (UVC gadget) */
    COM_CFG_STREAM_OUT_BUTT            /**< Enum upper bound, not a valid value */
    }   COM_CFG_STREAM_OUT_MODE_E;

/**
 * @brief Single camera configuration; fields correspond one-to-one with the [sensorN] section of flex_vision.ini.
 *
 * @note This only carries the raw ini values and performs no cross-field coupling; the downstream media_cfg assembles
 *       AX_VIN / ISP / IVPS parameters from it. Each field comment gives the parse default for that key.
 */
typedef struct {
    APP_BOOL bEnable;                          /**< ini: enable, 1=enable this sensor (default 1); 0=skip this channel,
                                               *   and later valid camera indices shift forward (convenient for temporarily disabling some channels during cross testing) */
    /* ---- Sensor identity and tuning resources ---- */
    APP_CHAR strSdrTuningBin[APP_PATH_LEN];    /**< ini: sdrSensorTuningBinName; full SDR tuning bin path (default "").
                                               *   When non-empty and not "null.bin", it is joined with [path] tuning_bin_path and the file existence is checked */
    APP_CHAR strHdrTuningBin[APP_PATH_LEN];    /**< ini: hdrSensorTuningBinName; full HDR tuning bin path (default ""), same rules as above */
    APP_CHAR strSensorObj[APP_NAME_LEN];       /**< ini: nSensorObjName, sensor object name (default "") */
    APP_CHAR strSensorLib[APP_NAME_LEN];       /**< ini: nSensorLibName, sensor driver library name; when non-empty, checks that the .so exists under sns_drv_path */
    APP_U32  u32SdrSettingIndex;               /**< ini: sdrSettingIndex, SDR mode register set index (default 0) */
    APP_U32  u32HdrSettingIndex;               /**< ini: hdrSettingIndex, HDR mode register set index (default 0) */
    APP_U32  u32SdrDataRate;                   /**< ini: sdrDataRate, SDR mode MIPI rate, in Mbps/lane (falls back to nDataRate when absent) */
    APP_U32  u32HdrDataRate;                   /**< ini: hdrDataRate, HDR 2x mode MIPI rate, in Mbps/lane (falls back to nDataRate when absent) */
    APP_S32  eMasterSlaveSel;                  /**< ini: eMasterSlaveSel, values see AX_SNS_MASTER_SLAVE_E:
                                                  0=AX_SNS_MASTER       free running, uses its own timing (default)
                                                  1=AX_SNS_SLAVE        slave mode (compatible with the old interface)
                                                  2=AX_SNS_SYNC_MASTER  sync master: outputs a sync signal to other sensors
                                                  3=AX_SNS_SYNC_SLAVE   sync slave: exposure triggered by an external sync signal
                                                  when [sensor_top] sync_mode=2/3, this field must be 3, otherwise parsing reports an error */
    APP_S32  eMirrorFlip;
    /* ---- I2C bus wiring ---- */
    APP_U32  u32BusType;                       /**< ini: nBusType, 0=I2C, 1=SPI (default 0) */
    APP_U32  u32DevNode;                       /**< ini: nDevNode, -1=AX demo/evb, 0=i2c-0, 1=i2c-1 (default: 1 for sensor0, 0 for the rest) */
    APP_BOOL bDevNodeSet;                      /**< not an ini key: 1 when nDevNode was present in the section, so it overrides
                                               *   the compiled board table in common_hw.c; 0 keeps the board default */
    APP_S32  s32ResetGpio;                     /**< ini: nResetGpio, sensor reset GPIO number (default COM_CFG_HW_AUTO,
                                               *   i.e. use the compiled board table in common_hw.c) */
    /* ---- MCLK clock ---- */
    APP_U32  u32SnsClkIdx;                     /**< ini: nSnsClkIdx, MCLK clock source index 0~3 (hardware wiring dependent).
                                               *   On the 8-camera adapter board, two sensors share one MCLK: sensor0/1=0, 2/3=1,
                                               *   4/5=2, 6/7=3; must match the MCLK2/MCLK3 DIP switches on the board.
                                               *   A wrong setting leaves the sensor without a clock, and neither I2C nor MIPI responds. */
    APP_U32  u32SnsClkRate;                    /**< ini: eSnsClkRate, MCLK frequency in Hz (default 27000000; 0 is invalid) */
    /* ---- VIN device mapping ---- */
    APP_U32  u32RxDev;                         /**< ini: nRxDev, MIPI RX device number (default equals the sensor index i; hardware wiring dependent) */
    APP_U32  u32DevId;                         /**< ini: nDevId, VIN Dev number (default equals the sensor index i) */
    APP_U32  u32PipeId;                        /**< ini: nPipeId, VIN Pipe number (default equals the sensor index i) */
    APP_U32  u32DependPipeId;                  /**< ini: nDependPipeId, master ISP pipe for AE IQ synchronization (default 0) */
    APP_S32  eDependMode;                      /**< ini: eDependMode, values see AX_ISP_DEPEND_PIPE_MODE_E:
                                               *   0=AX_ISP_DEPEND_PIPE_NONE (default)
                                               *   1=AX_ISP_DEPEND_PIPE_MODE0 (master pipe has sensor, slave pipe none)
                                               *   2=AX_ISP_DEPEND_PIPE_MODE1 (master/slave all have sensor and frame-sync) */
    /* ---- The VIN working path is decided uniformly by media_cfg.c according to the profile policy and is no longer exposed in the ini ---- */
    APP_U32  u32I2cAddr;                       /**< ini: nI2cAddr, 0=use the sensor driver default address */
    APP_U32  u32ImgVc;                         /**< ini: nImgVc, MIPI image VC number (default 0) */
    /* ---- MIPI physical layer (hardware wiring dependent) ---- */
    APP_S32  eInputMode;                       /**< ini: eInputMode, input interface type (default 0=MIPI):
                                               *   0=MIPI, 1=SubLVDS, 2=LVDS, 3=HiSPi, 4=SLVS,
                                               *   5=BT601, 6=BT656, 7=BT1120, 8=DVP.
                                               *   The current 8-camera board uses MIPI CSI, fixed at 0. */
    APP_S32  ePhyMode;                         /**< ini: ePhyMode, MIPI PHY type (default 0=DPHY):
                                               *   0=DPHY, 1=CPHY. The current adapter board is D-PHY, fixed at 0. */
    APP_S32  eLaneNum;                         /**< ini: eLaneNum, number of data lanes (default 4; 0 is invalid) */
    APP_U32  u32DataRate;                      /**< ini: nDataRate, rate fallback value compatible with old ini, in Mbps/lane (default 720) */
    /* Lane map is always stored with 8 entries: MIPI uses at most 4 (AX_MIPI_LANE_NUM_MAX is 4 on
     * AX615/AX637), sub-LVDS 8-lane parts (IMX273) use all 8. Entries not present in the ini are -1. */
    APP_U32  nDataLaneMap[8];                  /**< ini: nDataLaneMap0-7, data lane physical mapping (0-3 default 0/1/3/4; 4-7 default -1) */
    APP_U32  nClkLane[2];                      /**< ini: nClkLane0-1, clock lane physical mapping (default 2/5; the two values must differ) */
    APP_U32  u32LineNum;                       /**< ini: nLineNum, LVDS line count (0=use the sensor template default) */
    /* ---- Sensor output resolution and mode ---- */
    APP_U32  u32Width;                         /**< ini: nWidth, output width in pixels (default 2688; 0 is invalid) */
    APP_U32  u32Height;                        /**< ini: nHeight, output height in pixels (default 1520; 0 is invalid) */
    APP_S32  eSnsMode;                         /**< ini: eSnsMode, SDR/HDR mode (default 1):
                                               *   0=NONE, 1=SDR/LINEAR, 2=HDR 2x/3x/4x are 2/3/4 respectively.
                                               *   Must match the register set selected by sdrSettingIndex/hdrSettingIndex
                                               *   and the corresponding tuning bin. */
    APP_S32  eRawType;                         /**< ini: eRawType, sensor output RAW bit depth (default 10):
                                               *   8/10/12/14/16, corresponding to AX_RT_RAW8/10/12/14/16,
                                               *   determines the VIN pixel format (BAYER_RAW_xBPP) and the ISP unpacking method.
                                               *   Must be consistent with the register set selected by sdr/hdrSettingIndex and the
                                               *   bit depth of the tuning bin; the private RAW pool is always stored in a RAW16 container and is unrelated to this field.
                                               *   The MIPI CSI DT of the current media_cfg is fixed at RAW10; when connecting a RAW12/14/16
                                               *   sensor, this DT must be changed accordingly. */
    APP_BOOL bAiIspEnable;                     /**< ini: bAiIspEnable, AI-ISP (AINR) master switch (default 0) */
    APP_BOOL bLdcEnable;                       /**< ini: bLdcEnable, enable IVPS GDC LDC for all groups of this camera (default 0) */
    }       COM_CFG_SENSOR_SINGLE_S;

/**
 * @brief Key encode channel configuration (from the [Encode] section of the main ini).
 *
 * @note The actual number of VENC channels is derived from the sensor topology; the ini only needs to provide one profile,
 *       and the remaining slots are copied by template in com_cfg_loadIni().
 */
typedef struct {
    APP_S32  s32EncoderType    ;          /**< Encoder type: 0=H264, 1=H265, 2=JPEG (default 0) */
    APP_S32  enRcMode          ;          /**< Rate control mode: 1=CBR, 2=VBR, 3=AVBR, 5=CVBR, 6=FIXQP (default 1) */
    APP_U32  u32Bitrate        ;          /**< Target bitrate (default 4096; units follow the SDK VENC channel configuration convention) */
    APP_S32  eStreamOutMode    ;          /**< DEPRECATED: [Encode] output backend. Single-camera streams always use
                                              RTSP now (COM_CFG_STREAM_OUT_RTSP); grid/depth choose their own backend
                                              via [multiGrideDisplay]/[StereoDepth] stream_out_mode. Kept for
                                              source compatibility and always parsed as RTSP. */
    }       COM_CFG_VENC_CHN_S;

/**
 * @brief IMU configuration (corresponding to the [IMU] section of the ini).
 *
 * Default enable=0. With ppl_type=0, enable decides whether the video pipeline also captures IMU.
 */
typedef struct {
    APP_BOOL  bEnable;                       /**< ini: enable, 1=enable IMU capture (default 0) */
    APP_S32   s32Type;                       /**< ini: chip_type, 1=SCS3302 2=BMI088 3=ICM45686 (default 0, must be configured explicitly) */
    APP_S32   s32Mode;                       /**< ini: mode, 0=chip default 1=bmi-irq (DRDY interrupt) 2=bmi-fifo (FIFO timestamp pairing, default 0) */
    APP_CHAR  szDevPath[COM_INI_SECTION_LEN];/**< ini: dev_path, an empty string means use the chip default node (default "") */
    APP_S32   s32AccOdr;                     /**< ini: acc_odr, -1=keep the driver default (default -1) */
    APP_S32   s32GyrOdr;                     /**< ini: gyr_odr, -1=keep the driver default (default -1) */
    APP_U32   u32TsTickHz;                   /**< ini: ts_tick_hz, 0=the driver already reports microseconds; 24000000=raw ticks; default COM_IMU_DEFAULT_TICK_HZ */
} COM_CFG_IMU_S;

/**
 * @brief Stereo depth configuration, corresponding to the ini [StereoDepth] section.
 *
 * The left and right eyes are specified by sensor indices in [StereoDepth]; cameras selected as stereo eyes do not join the
 * multimedia pipeline (IVPS/VENC/SKEL/IVES) and supply frames only to the depth thread.
 */
typedef struct {
    APP_BOOL bEnable;                        /**< ini: enable, 1=enable stereo depth (default 0) */
    APP_S32  s32LeftSensor;                  /**< ini: stereo_left, left eye sensor index (-1=unspecified, default -1) */
    APP_S32  s32RightSensor;                 /**< ini: stereo_right, right eye sensor index (-1=unspecified, default -1); left and right must differ */
    APP_CHAR szModelPath[APP_PATH_LEN];      /**< ini: model_path, NPU model file path */
    APP_CHAR szLeftMesh[APP_PATH_LEN];       /**< ini: left_mesh, left eye calibration mesh file path */
    APP_CHAR szRightMesh[APP_PATH_LEN];      /**< ini: right_mesh, right eye calibration mesh file path */
    APP_U32  u32CalibWidth;                  /**< ini: calib_width, mesh calibration input width in pixels (default 1280) */
    APP_U32  u32CalibHeight;                 /**< ini: calib_height, mesh calibration input height in pixels (default 720) */
    APP_U32  u32OutWidth;                    /**< ini: out_width, model input width (default 640; 0 is invalid when enabled) */
    APP_U32  u32OutHeight;                   /**< ini: out_height, model input height (default 384; 0 is invalid when enabled) */
    APP_U32  u32Fps;                         /**< ini: fps, inference frame rate limit in fps (default 10; 0 is invalid when enabled) */
    APP_U32  u32PtsTolMs;                    /**< ini: pts_tol_ms, maximum left/right PTS deviation in ms (default 5) */
    APP_BOOL bEnableGdc;                     /**< ini: enable_gdc, 1=apply mesh distortion correction before inference (default 1) */
    APP_BOOL bDisplay;                       /**< ini: display, 1=place the depth visualization result into the stitched canvas (default 0) */
    APP_U32  u32PtsSyncEnable;               /**< ini: pts_sync_enable, 1 = match each tap by PTS to the stereo tile, 0 = stitch the newest frames as fetched */
    APP_S32  eStreamOutMode;                 /**< ini: stream_out_mode, 0=RTSP (pseudo-color visualization encoded on its
                                                 own VENC channel), 1=UVC (640x384 YUY2 RVL carrier) (default 1) */
    }       COM_CFG_STEREO_S;

/*==============================================================================
 * Flexible data-driven pipeline descriptors ([pathN] / [uvcN] / [stitchN])
 *
 * These sections express the business topology only: which sensor feeds which
 * IVPS output channel, and what each channel does downstream. They carry no
 * sensor hardware identity (model/driver/lane/RxDev/GPIO) — those stay in
 * [sensorN]. Per-chip IVPS group/channel limits and link capability come from
 * sdk_hal/platform/<chip>/platform_caps.h, so the same INI is reusable across platforms.
 *============================================================================*/

/**
 * @brief IVPS path function. One [pathN] maps to exactly one IVPS output channel.
 */
typedef enum {
    COM_CFG_PATH_FUNC_VENC = 0,     /**< Encode: H.264/H.265/JPEG selected by nCodec. */
    COM_CFG_PATH_FUNC_SKEL,         /**< NPU inference tap (skeleton). */
    COM_CFG_PATH_FUNC_IVES,         /**< Motion detection tap. */
    COM_CFG_PATH_FUNC_USER,         /**< User algorithm tap (weak hook, frames not consumed by the SDK). */
    COM_CFG_PATH_FUNC_STITCH_SRC,   /**< Source tile for the software stitch canvas. */
    COM_CFG_PATH_FUNC_BUTT
    }       COM_CFG_PATH_FUNC_E;

/**
 * @brief IVPS -> VENC data-flow link mode.
 */
typedef enum {
    COM_CFG_LINK_MODE_LOWMEM = 0,   /**< Line-based low-memory hardware link. */
    COM_CFG_LINK_MODE_OFFLINE       /**< Frame-based software offline link. */
    }       COM_CFG_LINK_MODE_E;

/**
 * @brief One IVPS path descriptor.
 *
 * Hardware constraints enforced by com_cfg_paths_finalize():
 *  - s32IvpsChn range is 0..PLAT_IVPS_MAX_CHN_PER_GRP-1 and must be contiguous per group from 0;
 *  - only CH0 may upscale (width/height larger than the group input);
 *  - CH0 supports crop; CH1..CH4 do not (the SDK scaler restriction).
 */
typedef struct {
    APP_BOOL            bEnable      ;   /**< ini: enable. */
    APP_S32             s32Sensor    ;   /**< ini: sensor, source sensor index / VIN pipe. */
    APP_S32             s32IvpsGrp   ;   /**< ini: ivpsGrp. */
    APP_S32             s32IvpsChn   ;   /**< ini: ivpsChn, 0..PLAT_IVPS_MAX_CHN_PER_GRP-1. */
    COM_CFG_PATH_FUNC_E eFunc        ;   /**< ini: func, see COM_CFG_PATH_FUNC_E. */
    APP_U32             u32Width     ;   /**< ini: width. */
    APP_U32             u32Height    ;   /**< ini: height. */
    APP_U32             u32Fps       ;   /**< ini: fps. */
    APP_BOOL            bLink        ;   /**< ini: link, 1 = hardware link to VENC. */
    COM_CFG_LINK_MODE_E eLinkMode    ;   /**< ini: linkMode, lowmem/offline. */
    APP_BOOL            bCrop        ;   /**< ini: crop, only valid on CH0. */
    APP_U32             u32CropX     ;   /**< ini: cropX. */
    APP_U32             u32CropY     ;   /**< ini: cropY. */
    APP_U32             u32CropW     ;   /**< ini: cropW. */
    APP_U32             u32CropH     ;   /**< ini: cropH. */
    APP_BOOL            bVgp         ;   /**< ini: vgp, run the path on the VGP engine. */
    APP_BOOL            bInplace     ;   /**< ini: inplace, VGP draws directly on the input frame. */
    APP_BOOL            bCascade     ;   /**< ini: cascade, chain this channel on the previous one. */
    APP_S32             nSclType     ;   /**< ini: sclType, 1=bilinear (default) 2=phase (only on channels whose scaler supports it). */
    APP_BOOL            bOsd         ;   /**< ini: osd, add the overlay filter (VGP filter1) used by region drawing. */
    APP_BOOL            bFbc         ;   /**< ini: fbc, frame buffer compression. */
    APP_S32             s32VencChn   ;   /**< ini: vencChn, required for VENC paths. */
    APP_S32             nCodec       ;   /**< ini: codec, 0=H264 1=H265 2=JPEG (VENC paths). */
    APP_S32             nRcMode      ;   /**< ini: rc. */
    APP_U32             u32Bitrate   ;   /**< ini: bitrate (Kbps). */
    APP_U32             u32Gop       ;   /**< ini: gop. */
    APP_U32             u32Qfactor   ;   /**< ini: qfactor, JPEG quality 1..99 (JPEG paths only). */
    APP_BOOL            bRtsp        ;   /**< ini: rtsp, publish this VENC channel over RTSP. */
    APP_BOOL            bRecord      ;   /**< ini: record, write this VENC channel to a file. */
    }       COM_CFG_PATH_S;

/**
 * @brief UVC output consumer, attached to one H.264/H.265 VENC channel.
 */
typedef struct {
    APP_BOOL bEnable      ;   /**< ini: enable. */
    APP_S32  s32VencChn   ;   /**< ini: vencChn. */
    APP_CHAR szDevName[APP_NAME_LEN]; /**< ini: dev, /dev/videoX. */
    APP_S32  eFormat      ;   /**< ini: format, 0=MJPEG 1=H264 2=H265. */
    APP_U32  u32Width     ;   /**< ini: width. */
    APP_U32  u32Height    ;   /**< ini: height. */
    APP_U32  u32Fps       ;   /**< ini: fps. */
    APP_U32  u32BufCnt    ;   /**< ini: bufCnt. */
    APP_BOOL bBulk        ;   /**< ini: bulk. */
    }       COM_CFG_UVC_S;

/**
 * @brief Software stitch canvas (tile sources -> one UNLINK VENC channel).
 */
typedef struct {
    APP_BOOL bEnable          ;   /**< ini: enable. */
    APP_S32  s32VencChn       ;   /**< ini: vencChn, output channel. */
    APP_U32  u32OutWidth      ;   /**< ini: outWidth. */
    APP_U32  u32OutHeight     ;   /**< ini: outHeight. */
    APP_U32  u32Fps           ;   /**< ini: fps. */
    APP_S32  s32Layout        ;   /**< ini: layout, 0=auto 1=2x1 2=1x2 3=2x2. */
    APP_S32  nCodec           ;   /**< ini: codec, 0=H264 1=H265 2=JPEG. */
    APP_S32  nRcMode          ;   /**< ini: rc. */
    APP_U32  u32Bitrate       ;   /**< ini: bitrate (Kbps). */
    APP_U32  u32Gop           ;   /**< ini: gop. */
    APP_BOOL bRtsp            ;   /**< ini: rtsp. */
    APP_BOOL bRecord          ;   /**< ini: record. */
    APP_BOOL bOsd             ;   /**< ini: osd, software canvas OSD (timestamp + logo + algorithm boxes); pipeline-neutral. */
    APP_S32  s32SrcCnt        ;   /**< Number of valid sources. */
    APP_S32  as32SrcGrp[APP_STITCH_MAX_SRC_NUM]; /**< ini: sources = grp:chn,... */
    APP_S32  as32SrcChn[APP_STITCH_MAX_SRC_NUM];
    }       COM_CFG_STITCH_S;

/**
 * @brief Multi-grid canvas configuration ([multiGrideDisplay]).
 *
 * The stitched grid is an independent output stream: it chooses RTSP or UVC and carries its own
 * encoder/rate-control settings. The per-camera [Encode] profile is no longer shared with it and
 * always feeds RTSP.
 */
typedef struct {
    APP_BOOL bEnable;                        /**< ini: enable, 1=build the grid canvas and its VENC channel (default 1) */
    APP_S32  eStreamOutMode;                 /**< ini: stream_out_mode, 0=RTSP, 1=UVC (default 0) */
    APP_S32  s32EncoderType;                   /**< ini: nEncoderType, 0=H264, 1=H265, 2=MJPEG (default 0).
                                                 MJPEG is only valid with stream_out_mode=1 (UVC). */
    APP_S32  enRcMode;                       /**< ini: enRcMode, 1=CBR, 2=VBR (default 1); ignored for MJPEG */
    APP_U32  u32Bitrate;                     /**< ini: u32Bitrate in kbps (default 4096); ignored for MJPEG */
    APP_U32  u32GridLine;                    /**< ini: grideLine, grid columns; 0 = auto from source count */
    APP_U32  u32GridRow;                     /**< ini: grideRow, grid rows; 0 = auto from source count */
    APP_S32  s32GridSource;                  /**< ini: grideSource, -1 = stitch all enabled sensors, N>0 = first N, 0 = invalid */
    APP_S32  s32FixedQp;                     /**< ini: s32FixedQp, MJPEG fixed QP 1..51 (default 24, lower = better quality).
                                                 MJPEG always uses MJPEGFIXQP: CBR bitrate control cannot keep up with
                                                 a 3840x1440 grid at low bitrates and just pushes QP high. */
    }       COM_CFG_GRID_S;

/**
 * @brief Cross-board wireless time-sync / frame-trigger session, ini [wireless_sync].
 *
 * enable=1: media_tsync opens the AX TSF session and drives the camera frame trigger through
 * /dev/ax_frame_pulse (the sensor HAL leaves LPWM chn8 to that device).
 * enable=0: no TSF session; a sensor that needs a local frame trigger (OG05B10 sync-slave table)
 * falls back to the SoC LPWM autonomous trigger in sdk_hal_sensor.c.
 */
typedef struct {
    APP_BOOL bEnable;                        /**< ini: enable, 1=start the TSF session (default 0) */
    APP_CHAR szRef[APP_NAME_LEN];            /**< ini: ref, ptp|mcu|aic (default ptp) */
    APP_CHAR szRole[APP_NAME_LEN];           /**< ini: role, standalone|controller|follower (default standalone) */
    APP_CHAR szPhc[APP_PATH_LEN];            /**< ini: phc, PTP reference device (default /dev/ptp0) */
    APP_CHAR szUart[APP_PATH_LEN];           /**< ini: uart, MCU TSF UART (default /dev/ttyS3) */
    APP_U32  u32Baud;                        /**< ini: baud (default 921600) */
    APP_U32  u32LockChn;                     /**< ini: lock_chn, reference latch channel (default 0) */
    APP_CHAR szPeer[COM_INI_VALUE_LEN];      /**< ini: peer, controller only, "ip:port" (default "") */
    APP_U32  u32ListenPort;                  /**< ini: listen_port, follower only (default 47654) */
    APP_U32  u32PpsPeriodUs;                 /**< ini: pps_period_us, AIC follower reference period (default 0) */
    APP_U32  u32Fps;                         /**< ini: fps, must match the peer (default 30) */
    APP_U32  u32WidthUs;                     /**< ini: width_us, pulse width (default 1000) */
    APP_U32  u32Cpu;                         /**< ini: cpu, timing thread affinity (default 2) */
    APP_S32  s32RtPrio;                      /**< ini: rt_priority, SCHED_FIFO 1..99 (default 90) */
    APP_BOOL bAutoStart;                     /**< ini: auto_start, controller/standalone start immediately (default 1) */
    APP_CHAR szPulseDev[APP_PATH_LEN];       /**< ini: pulse_dev (default /dev/ax_frame_pulse) */
} COM_CFG_WIRELESS_SYNC_S;

/**
 * @brief Complete configuration context, filled once by com_cfg_loadIni() and read-only for the upper layer afterwards.
 *
 * @note szPlatForm comes from the optional [platform] section. The parser only reads it; the start-up code
 *       compares it with the running binary's platform name and rejects a mismatch when it is not empty.
 */
typedef struct {
    APP_CHAR                  szPlatForm[COM_INI_VALUE_LEN]; /**< ini: [platform] PLAT_FORM, "" = the file predates the tag and is not checked */
    COM_CFG_SENSOR_SINGLE_S stCamera[APP_MAX_CAMERA_NUM];  /**< Camera configuration array; see u8CamCnt for the valid length */
    COM_CFG_VENC_CHN_S   stVencChn[APP_VENC_CHN_NUM]; /**< VENC channel configuration; slots without a dedicated configuration inherit the first profile */
    COM_CFG_PATH_S       stPath[APP_MAX_PATH_NUM];  /**< Flexible IVPS paths, [pathN]; see u32PathCnt for the valid length */
    APP_U32                  u32PathCnt             ;  /**< Number of valid stPath entries */
    COM_CFG_UVC_S        stUvc[APP_MAX_UVC_NUM];      /**< UVC output consumers, [uvcN]; see u32UvcCnt for the valid length */
    APP_U32                  u32UvcCnt              ;  /**< Number of valid stUvc entries */
    COM_CFG_STITCH_S     stStitch[APP_MAX_STITCH_NUM]; /**< Software stitch canvases, [stitchN]; see u32StitchCnt for the valid length */
    APP_U32                  u32StitchCnt           ;  /**< Number of valid stStitch entries */
    APP_CHAR                 szRecordDir[APP_PATH_LEN]; /**< ini: [path] record_dir, directory for record=1 output files */
    COM_CFG_IMU_S            stImu                  ;  /**< [IMU] section configuration */
    COM_CFG_STEREO_S         stStereo               ;  /**< [StereoDepth] section configuration */
    COM_CFG_GRID_S           stGrid                 ;  /**< [multiGrideDisplay] section configuration */
    COM_CFG_WIRELESS_SYNC_S      stWirelessSync             ;  /**< [wireless_sync] section configuration */
    APP_U8                    u8CamCnt               ;  /**< Camera entries in stCamera[]: the sensor_num value in SerDes mode
                                                          *   (physical link indexing), otherwise the number of enabled cameras */
    APP_S32                   s32SyncMode                   ;  /**< ini: [sensor_top] sync_mode, see COM_CFG_SYNC_MODE_E */
    APP_U32                   u32SyncFps                    ;  /**< ini: [sensor_top] sync_fps, 0=use the sensor default frame rate */
    APP_S32                   ePplType                     ;  /**< ini: [ppl_des] ppl_type, values see COM_CFG_PPL_TYPE_E */
    APP_BOOL                  bMultiGrideDisplay           ;  /**< ini: [multiGrideDisplay] enable, 1=build the multi-grid canvas and stream it (default 1) */
    APP_BOOL                  bSkelEnable                  ;  /**< ini: [Skel] enable, 1=build the SKEL IVPS tap and NPU channel (default 1) */
    APP_BOOL                  bIvesEnable                  ;  /**< ini: [Ives] enable, 1=build the IVES IVPS tap and MD channel (default 1) */
    APP_BOOL                  bSerdesEnable                ;  /**< ini: [serdes] enable, 1=open the cameras through the SerDes component (default 0) */
    APP_U32                   u32SerdesBoardId             ;  /**< ini: [serdes] board_id, selects the board profile inside libax_serdes (default 0) */
    APP_BOOL                  bLegacyEncodeChn             ;  /**< 1 when the INI uses the legacy per-channel [EncodeChn0..N] layout (AX615);
                                                                 *   0 when it uses the shared [Encode] or data-driven [pathN] layout. */
    }                        COM_CFG_INI_S      ;

/*==============================================================================
 * Configuration query utilities
 *============================================================================*/

/**
 * @brief Determine whether a camera is designated as a stereo camera by [StereoDepth].
 *
 * Pure parse-result check: stereo enable=1 and the camera equals one of stereo_left / stereo_right.
 * A selected camera only participates in VIN capture and depth inference and does not build the IVPS/VENC/SKEL/IVES multimedia pipeline.
 *
 * @param[in] pstComCfgIni INI configuration context.
 * @param[in] u32CamIdx    Camera index (sensor number).
 *
 * @return APP_TRUE if the camera is one of the stereo eyes; APP_FALSE otherwise (including stereo disabled or a NULL input).
 */
APP_BOOL com_cfg_is_stereo_cam(const COM_CFG_INI_S *pstComCfgIni, APP_U32 u32CamIdx);

/**
 * @brief Number of sensors used as multi-grid sources.
 *
 * [multiGrideDisplay] grideSource: -1 = every enabled sensor, 0 = none, N > 0 = first N sensors
 * (clamped to the enabled camera count).
 *
 * @param[in] pstComCfgIni INI configuration context.
 *
 * @return Source count in [0, u8CamCnt]; 0 when the input is NULL.
 *
 * @note Pure parse-result query; it does not check whether the grid itself is enabled.
 */
APP_U32 com_cfg_query_gride_src(const COM_CFG_INI_S *pstComCfgIni);

/**
 * @brief Source width/height used as the aspect-ratio baseline for one grid tile.
 *
 * Prefers the first non-stereo camera (its IVPS tap fills a normal tile). When every camera
 * is a stereo eye, uses [StereoDepth] calib_width/calib_height, falling back to camera 0.
 * Stereo eyes are skipped because their tiles are filled by the depth visualization frames,
 * whose aspect follows the calibration size rather than the raw sensor size.
 *
 * @param[in]  pstComCfgIni INI configuration context.
 * @param[out] pU32W        Source width; set to 0 when the input is invalid.
 * @param[out] pU32H        Source height; set to 0 when the input is invalid.
 *
 * @note Pure parse-result query; the caller derives tileH = tileW * H / W from it.
 */
APP_VOID com_cfg_query_gride_src_size(const COM_CFG_INI_S *pstComCfgIni,
                                     APP_U32 *pU32W, APP_U32 *pU32H);

/*==============================================================================
 * Generic string utilities
 *============================================================================*/

/**
 * @brief Safely copy the source string into the target buffer.
 *
 * @param[out] pDst    Target buffer.
 * @param[in]  nDstLen Target buffer length in bytes; returns directly when <=0.
 * @param[in]  pSrc    Source string; when NULL, the target is set to an empty string.
 *
 * @note Uses snprintf internally to guarantee '\0' termination and safe truncation; pDst and pSrc must not overlap.
 */
APP_VOID com_cfg_strncpy(APP_CHAR *pDst, APP_S32 nDstLen, const APP_CHAR *pSrc);

/**
 * @brief Determine whether a string contains the specified substring, ignoring ASCII case only.
 *
 * @param[in] pStr Source string.
 * @param[in] pSub Substring to match.
 *
 * @return APP_TRUE if contained; APP_FALSE if not contained, an input is NULL, or the substring is empty.
 *
 * @note Used for fuzzy matching of sensor library/obj names etc.; performs no locale-dependent case folding.
 */
APP_BOOL com_cfg_str_contains_ignore_case(const APP_CHAR *pStr, const APP_CHAR *pSub);

/*==============================================================================
 * INI file operation interfaces
 *============================================================================*/

/**
 * @brief Open and parse the whole INI file in one go.
 *
 * @param[in] pFileName INI file path.
 *
 * @return A heap-allocated handle on success; NULL when an argument is NULL, memory is insufficient, or fopen fails.
 *
 * @note The return value must be released by com_cfg_ini_close(); invalid lines encountered during parsing are skipped (no error),
 *       and when the entry count exceeds the items[] capacity, a log is recorded and parsing stops.
 */
COM_INI_HANDLE_S *com_cfg_ini_open(const APP_CHAR *pFileName);

/**
 * @brief Close the INI file and release the handle.
 *
 * @param[in] pHandle INI file handle, may be NULL (returns directly in that case).
 *
 * @note Performs fclose then free internally; the handle must not be used after the call.
 */
APP_VOID com_cfg_ini_close(COM_INI_HANDLE_S *pHandle);

/**
 * @brief Get a string value from the INI.
 *
 * @param[in]  pHandle     INI file handle.
 * @param[in]  pSection    Section name, may be NULL (meaning keys before any section).
 * @param[in]  pKey        Key name.
 * @param[in]  pDefaultVal Default value written when not found, may be NULL (treated as an empty string).
 * @param[out] pOut        Output buffer, always '\0'-terminated.
 * @param[in]  nOutLen     Output buffer length.
 *
 * @return APP_SUCCESS when found; APP_ERR_INVALID_PARAM when not found, but pOut has been filled with the default value;
 *         invalid arguments are returned directly as APP_ERR_POINTER_INVALID by SAMPLE_CHECK.
 */
APP_S32 com_cfg_ini_getStr(COM_INI_HANDLE_S *pHandle, const APP_CHAR *pSection, const APP_CHAR *pKey,
                          const APP_CHAR *pDefaultVal, APP_CHAR *pOut, APP_S32 nOutLen);

/**
 * @brief Get an integer from the INI (supports the 0x hexadecimal prefix).
 *
 * @param[in] pHandle     INI file handle.
 * @param[in] pSection    Section name.
 * @param[in] pKey        Key name.
 * @param[in] nDefaultVal Default value when not found.
 *
 * @return The parsed integer; returns nDefaultVal when the key does not exist.
 *
 * @note When parsing fails (the value is not a number), strtol returns 0; no error is reported here, and the caller checks the value range.
 */
APP_S32 com_cfg_ini_getInt(COM_INI_HANDLE_S *pHandle, const APP_CHAR *pSection, const APP_CHAR *pKey, APP_S32 nDefaultVal);

/**
 * @brief Get a floating-point value from the INI.
 *
 * @param[in] pHandle     INI file handle.
 * @param[in] pSection    Section name.
 * @param[in] pKey        Key name.
 * @param[in] dDefaultVal Default value when not found.
 *
 * @return The parsed double; returns dDefaultVal when the key does not exist.
 */
double com_cfg_ini_getDouble(COM_INI_HANDLE_S *pHandle, const APP_CHAR *pSection, const APP_CHAR *pKey, double dDefaultVal);

/**
 * @brief Determine whether the specified section exists in the INI.
 *
 * @param[in] pHandle  INI file handle.
 * @param[in] pSection Section name.
 *
 * @return APP_TRUE if it exists, otherwise APP_FALSE (including NULL inputs).
 */
APP_BOOL com_cfg_ini_hasSection(COM_INI_HANDLE_S *pHandle, const APP_CHAR *pSection);

/**
 * @brief Determine whether a key exists under the specified section in the INI.
 *
 * @param[in] pHandle  INI file handle.
 * @param[in] pSection Section name, may be NULL (meaning keys before any section).
 * @param[in] pKey     Key name.
 *
 * @return APP_TRUE if it exists, otherwise APP_FALSE (including NULL inputs).
 */
APP_BOOL com_cfg_ini_hasKey(COM_INI_HANDLE_S *pHandle, const APP_CHAR *pSection, const APP_CHAR *pKey);

/*==============================================================================
 * Configuration loading interfaces
 *============================================================================*/

/* Upper bound of the validation arrays; the real per-platform limit is passed in by L2
 * by the caller (main.c) so this L4 layer stays independent of platform caps. */
#define COM_CFG_MAX_GRP_NUM         16
#define COM_CFG_MAX_CHN_PER_GRP     6

/**
 * @brief Per-platform limits supplied by the L2 layer at load time.
 */
typedef struct {
    APP_U32 u32IvpsMaxGrpNum;
    APP_U32 u32IvpsMaxChnPerGrp;
    APP_U32 au32IvpsChnMaxW[COM_CFG_MAX_CHN_PER_GRP];
    APP_U32 u32IvpsMaxGrpHeight;
    APP_U32 u32IvpsPhaseChnMask;
    APP_U32 u32MaxSkelPath;
    APP_U32 u32MaxIvesPath;
} COM_CFG_LIMITS_S;

/**
 * @brief Load the entire flex_vision.ini configuration into COM_CFG_INI_S.
 *
 * @param[out] pstComCfgIni   Configuration structure pointer; should be zeroed before the call.
 * @param[in]  pEntryIniPath  ini file path.
 *
 * @return APP_SUCCESS on success; APP_ERR_POINTER_INVALID for invalid arguments; APP_ERR_INIT_FAILED when the ini cannot be opened;
 *         APP_ERR_INVALID_PARAM for invalid section/key values; APP_ERR_FATAL when a dependent file (.so / tuning bin) does not exist.
 *
 * @note This function is the only loading entry: fills in the order [path] -> [ppl_des] -> [sensor_top] -> [sensorN] ->
 *       [Encode] -> [IMU] -> [StereoDepth].
 *       Any error branch closes the ini handle first, so there is no leak; on success it is also closed and the handle is not exposed.
 */
APP_S32 com_cfg_loadIni(COM_CFG_INI_S *pstComCfgIni, const APP_CHAR *pEntryIniPath,
                        const COM_CFG_LIMITS_S *pstLimits);

#ifdef __cplusplus
}
#endif

#endif /* _COM_CFG_PARSE_H_ */
