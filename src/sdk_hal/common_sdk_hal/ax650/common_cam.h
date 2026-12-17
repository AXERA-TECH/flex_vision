/**************************************************************************************************
 *
 * Copyright (c) 2019-2024 Axera Semiconductor Co., Ltd. All Rights Reserved.
 *
 * This source file is the property of Axera Semiconductor Co., Ltd. and
 * may not be copied or distributed in any isomorphic form without the prior
 * written consent of Axera Semiconductor Co., Ltd.
 *
 **************************************************************************************************/

/**
 * @file    common_cam.h
 * @brief   AX650 sample common layer (local copy in this project): context definitions for opening and closing a camera (Dev/Pipe/ISP).
 *
 * @details
 * This file defines AX_CAMERA_T, the full configuration of one camera from MIPI Rx, Dev and Pipe to ISP/3A,
 * and provides sample-level interfaces such as COMMON_CAM_Open/Close. sdk_hal fills this structure and then calls Open,
 * so the field semantics here directly determine the VIN startup parameters; upper-layer services must not include this header directly,
 * and instead use only the interfaces exposed by sdk_hal_xxx.
 *
 * Key design points:
 *  - All arrays are statically allocated by AX_VIN_MAX_PIPE_NUM / AX_VIN_MAX_CHN_NUM to avoid dynamic memory;
 *  - nNumber is the "camera index" and also the thread array index, and must be within [0, MAX_CAMERAS);
 *  - In USER frame source mode, DispatchThread forwards Dev frames to the Pipe and needs an extra queue.
 */

#ifndef __COMMON_CAM_H__
#define __COMMON_CAM_H__

#include "ax_base_type.h"
#include "common_vin.h"
#include "common_isp.h"
#include "common_sys.h"
#include "common_tcm.h"
#include "ax_engine_api.h"
#include <pthread.h>

#define MAX_FILE_NAME_CHAR_SIZE       (128)

#ifndef COMM_CAM_PRT
/* Camera layer debug print macro with function name and line number */
#define COMM_CAM_PRT(fmt...)   \
do {\
    printf("[COMM_CAM][%s][%5d] ", __FUNCTION__, __LINE__);\
    printf(fmt);\
}while(0)
#endif

/**
 * @brief Complete runtime context of a single camera.
 */
typedef struct {
    /* Common parameters: index, open flag, sensor type and system mode */
    AX_U8                               nNumber;
    AX_BOOL                             bOpen;
    AX_SNS_HDR_MODE_E                   eHdrMode;
    SAMPLE_SNS_TYPE_E                   eSnsType;
    COMMON_VIN_MODE_E                   eSysMode;
    AX_SNS_CONNECT_TYPE_E               eBusType;

    AX_U32                              nRxDev;     /* MIPI Rx device number */
    AX_U8                               nDevId;     /* VIN Dev number */
    AX_U8                               nPipeId;    /* Main Pipe number, used by some "take the first Pipe" scenarios */

    /* Resource control switches: decide which resources this module allocates and releases */
    AX_BOOL                             bRegisterSns;
    AX_BOOL                             bRegister3A[AX_VIN_MAX_PIPE_NUM];
    AX_BOOL                             bEnableDev;     /* Dev need not be enabled in loadraw mode */
    AX_BOOL                             bDevOnly;       /* Create Dev only, do not configure Pipe/ISP */
    AX_BOOL                             bEnableFlash;
    SAMPLE_VSYNC_MODE_E                 eVsyncMode;
    AX_BOOL                             bSkipDevBindMipi;   /* 1: create Dev without binding MIPI */

    /* AX_TRUE: this camera arrives through a SerDes and is not wired to the SoC reset GPIO. */
    AX_BOOL                             bSerdes;
    /* A sensor behind a SerDes is reached on the deserializer's SoC I2C bus rather than on the bus
     * derived from the Dev id.  Only used when bSerdes is true. */
    AX_U8                               nI2cBus;
    /* Runtime flag: this camera owns a reference on the MIPI RX and must release it on close.
     * Several cameras behind one deserializer share the same RX. */
    AX_BOOL                             bMipiStarted;
    /* Runtime flag: this camera opened the sensor clock; the clock index can be shared. */
    AX_BOOL                             bSnsClkOpened;

    /* ISP fetch/dispatch threads: started only for USER frame source + NORMAL_MODE0 */
    pthread_t                           tIspProcThread[AX_VIN_MAX_PIPE_NUM];
    pthread_t                           tIspAFProcThread;

    /* Per-module initialization attributes, filled by sdk_hal from ini and passed to the SDK as a whole */
    AX_MIPI_RX_DEV_T                    tMipiRx;
    AX_SNS_ATTR_T                       tSnsAttr;
    AX_SNS_CLK_ATTR_T                   tSnsClkAttr;
    AX_VIN_DEV_ATTR_T                   tDevAttr;
    AX_VIN_DEV_BIND_PIPE_T              tDevBindPipe;
    AX_FRAME_INTERRUPT_ATTR_T           tDevFrmIntAttr;
    AX_VIN_PIPE_ATTR_T                  tPipeAttr[AX_VIN_MAX_PIPE_NUM];
    SAMPLE_PIPE_INFO_T                  tPipeInfo[AX_VIN_MAX_PIPE_NUM];
    AX_VIN_CHN_ATTR_T                   tChnAttr[AX_VIN_MAX_PIPE_NUM][AX_VIN_MAX_CHN_NUM];
    AX_VIN_EXT_RAW_DUMP_ATTR_T          tExtRawDumpAttr[AX_VIN_MAX_PIPE_NUM];
    AX_ISP_DEPEND_ATTR_T                tIspDependAttr[AX_VIN_MAX_PIPE_NUM];
    AX_BOOL                             bChnEnable[AX_VIN_MAX_PIPE_NUM][AX_VIN_MAX_CHN_NUM];
    AX_BOOL                             bEisEnable[AX_VIN_MAX_PIPE_NUM];
    AX_VIN_SENSOR_VTS_T                 tSensorVts;
    AX_VIN_POWER_SYNC_ATTR_T            tPowerAttr;
    AX_VIN_SYNC_SIGNAL_ATTR_T           tVsyncAttr;
    AX_VIN_SYNC_SIGNAL_ATTR_T           tHsyncAttr;
    AX_VIN_LIGHT_SYNC_INFO_T            tLightSyncInfo;
    AX_VIN_STROBE_LIGHT_TIMING_ATTR_T   tSnapStrobeAttr;
    AX_VIN_FLASH_LIGHT_TIMING_ATTR_T    tSnapFlashAttr;

    /* 3A parameters: user callbacks in tAeFuncs/tAwbFuncs are used when bUser3a is true */
    AX_BOOL                             bUser3a;
    AX_ISP_AE_REGFUNCS_T                tAeFuncs;
    AX_ISP_AWB_REGFUNCS_T               tAwbFuncs;
    AX_ISP_AF_REGFUNCS_T                tAfFuncs;
    AX_ISP_LSC_REGFUNCS_T               tLscFuncs;

    AX_SENSOR_REGISTER_FUNC_T           *ptSnsHdl[AX_VIN_MAX_PIPE_NUM];  /* Sensor driver object per path */
} AX_CAMERA_T;

/**
 * @brief  Initialize the NPU (AX_ENGINE).
 * @param[in] eHardMode NPU hardware working mode.
 * @return 0 on success; -1 means AX_ENGINE_Init failed.
 * @note   Must be released in pairs via AX_ENGINE_Deinit() in COMMON_CAM_Deinit().
 */
AX_S32 COMMON_NPU_Init(AX_ENGINE_NPU_MODE_T eHardMode);

/**
 * @brief  Initialize the VIN and MIPI Rx subsystems.
 * @return 0 on success; -1 means AX_VIN_Init or AX_MIPI_RX_Init failed.
 * @note   Must be called before any Dev/Pipe creation; this function is not thread-safe.
 */
AX_S32 COMMON_CAM_Init(AX_VOID);

/**
 * @brief  Deinitialize: release MIPI Rx, VIN and NPU in order.
 * @return 0 on success; -1 means a step failed (subsequent steps are skipped).
 * @note   All cameras must already be closed before this call, otherwise the resources are still occupied.
 */
AX_S32 COMMON_CAM_Deinit(AX_VOID);

/**
 * @brief  Set attributes of a multi-camera stitch group.
 * @param[in] nGrpId          Stitch group number.
 * @param[in] pStitchGrpAttr  Stitch attributes, must not be null.
 * @return 0 on success; -1 if a parameter is null or the SDK call failed.
 */
AX_S32 COMMON_CAM_StitchAttrInit(AX_U8 nGrpId, AX_VIN_STITCH_GRP_ATTR_T *pStitchGrpAttr);

/**
 * @brief  Initialize the private VB pool (independent of the common pool from COMMON_SYS_Init).
 * @param[in] pPrivPoolArgs Private pool configuration, must not be null.
 * @return 0 on success; -1 if a parameter is null or layout calculation/apply failed.
 * @note   Uses AX_VIN_SetPoolAttr, so it applies only to frames allocated inside VIN;
 *         the common pool is managed by AX_POOL, and the two cannot share the same configuration.
 */
AX_S32 COMMON_CAM_PrivPoolInit(COMMON_SYS_ARGS_T *pPrivPoolArgs);

/**
 * @brief  Open Num cameras in order.
 * @param[in,out] pCamList Camera context array, must not be null.
 * @param[in]     Num      Number of elements.
 * @return 0 if all succeed; -1 if a parameter is null or any path failed.
 * @note   If any path fails, the cameras already opened are rolled back (via __common_cam_close),
 *         so the caller does not need to call Close again after a -1 return.
 */
AX_S32 COMMON_CAM_Open(AX_CAMERA_T *pCamList, AX_U8 Num);

/**
 * @brief  Close Num cameras in order.
 * @param[in,out] pCamList Camera context array, must not be null.
 * @param[in]     Num      Number of elements.
 * @return 0 if all succeed; -1 if a parameter is null or a path failed to close.
 * @note   Only entries with bOpen set are closed; entries closed successfully have bOpen cleared to AX_FALSE.
 */
AX_S32 COMMON_CAM_Close(AX_CAMERA_T *pCamList, AX_U8 Num);

/**
 * @brief  Fetch one raw frame from the queue and run one snapshot through IFE->ITP/AINR->ITP.
 * @param[in] nDevId   Dev number.
 * @param[in] pCam     Camera context.
 * @param[in] eHdrMode HDR mode, which also determines how many frames are processed at once.
 * @return 0 on success; non-zero is an error code from fetch/send/interrupt wait.
 * @note   This is the sample snapshot flow; AE is forced to manual and RLTM is reset once;
 *         the caller must ensure the queue holds a frame, otherwise COMMON_QUEUE_Pop times out after 2 seconds.
 */
AX_S32 COMMON_CAM_CaptureFrameProc(AX_U8 nDevId, AX_CAMERA_T *pCam, AX_SNS_HDR_MODE_E eHdrMode);
#endif //__COMMON_CAM_H__
