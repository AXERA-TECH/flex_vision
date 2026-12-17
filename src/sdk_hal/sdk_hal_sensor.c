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
 * @file    sdk_hal_sensor.c
 * @brief   L3 SDK adaptation layer - Sensor/VIN stream capture implementation.
 *
 * Responsibilities and key design points:
 * - Translate the HAL config SDK_HAL_SENSOR_CFG_S into AX_CAMERA_T for common_cam,
 *   then hand it to COMMON_CAM_Open/Close to open and close VIN/MIPI/ISP uniformly;
 * - pipe / chn layout always goes through astChnAttr[][]; single pipe with a single channel is just a special case, with no separate branch;
 * - tPipeInfo must be filled under both the "loop index" and the "pipe ID" index because the SDK uses it two different ways;
 * - Multi-camera PWM sync (formerly sdk_hal_sync.c) is merged into this file because it belongs to the sensor/VIN startup sequence.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "platform.h"
#if defined(PLATFORM_AX650)
#include "vsync_ctrl.h"
#include "common_tcm.h"
#endif
#include "sdk_hal_sensor.h"
#include "sdk_hal_internal.h"
#include "common_cam.h"
#include "common_isp.h"
#include "common_vin.h"
#include "com_cfg_parse.h"
#include "com_hw_map.h"
#include "common_sys.h"
#include "com_define.h"

/**
 * @brief Sensor internal handle; stores runtime config and the common_cam camera list.
 *
 * @note  Private to the HAL so AX_CAMERA_T does not leak into sdk_hal_sensor.h.
 */
typedef struct {
    APP_U32                   u32CamNum                      ;  /* Sensor count copy */
    APP_U32                   s32LoadRawMode                 ;  /* LoadRaw mode copy */
    APP_BOOL                  bSerdes                       ;  /* APP_TRUE when the cameras are reached through a SerDes */
    APP_U8                    u8SerdesBus                   ;  /* SoC I2C bus of the deserializer */
    SDK_HAL_SENSOR_CFG_S     stSensorCfg[APP_MAX_CAMERA_NUM];  /* Runtime Sensor config copy; it is the single config source when changing attributes */
    AX_CAMERA_T              stCamList[APP_MAX_CAMERA_NUM]  ;  /* Camera structure translated from the HAL config */
    APP_BOOL                  abSensorInited[APP_MAX_CAMERA_NUM]; /* Whether each camera has completed initialization */
    APP_BOOL                  bExtFrameTrigger;                /* [wireless_sync] enable: external /dev/ax_frame_pulse trigger */
#if defined(PLATFORM_AX637)
    APP_BOOL                  bLpwmInited;                       /* AX_LPWM_API_Init succeeded; must be paired with AX_LPWM_API_Deinit */
    APP_U32                   u32ManualLpwmMask;                 /* Per-camera bit: channels enabled here instead of by common_cam */
#endif
} SDK_HAL_SENSOR_HANDLE_S;

/**
 * @brief  Convert a single SDK_HAL_SENSOR_CFG_S into the AX_CAMERA_T required by COMMON_CAM_Open.
 *
 * @note   SDK_HAL_SENSOR_CFG_S is the final configuration source; COMMON_VIN_GetSnsConfig only fills in
 *         the default sensor template needed by common_cam, which is then overridden by explicit fields in pstSensorCfg.
 *         Single pipe single channel and multi pipe multi channel share the same astChnAttr[][] table; there is no separate scalar channel config.
 *
 * @param[in]  pstSensorCfg   Sensor HAL single-camera configuration.
 * @param[in]  u8CamIdx       Camera index; written to AX_CAMERA_T.nNumber and used for log identification.
 * @param[in]  s32LoadRawMode LoadRaw mode; 0 means normal streaming, APP_LOADRAW_MODE_RAW means Raw mode.
 * @param[out] pstCam         Output AX_CAMERA_T used by COMMON_CAM_Open/Close.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Parameter out of range
 * @return APP_ERR_INIT_FAILED     Failed to get the common config template or Sensor object
 *
 * @note   This function only fills structures and does not open any hardware; on failure no resource is held, so it can return directly.
 */
static APP_S32 sdk_hal_sensor_cfg_to_ax_camera(const SDK_HAL_SENSOR_CFG_S *pstSensorCfg,
                                              APP_U8 u8CamIdx,
                                              APP_U32 s32LoadRawMode,
                                              APP_BOOL bExtFrameTrigger,
                                              AX_CAMERA_T *pstCam)
{
    APP_S32 s32Ret = APP_SUCCESS;
    APP_U8  u8PipeId = 0;
    APP_U32 i = 0;
    APP_U32 u32NPipe = 0;
    SAMPLE_SNS_TYPE_E eSnsType = SAMPLE_SNS_TYPE_NONE;

    SAMPLE_CHECK((!pstSensorCfg || !pstCam), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((u8CamIdx >= APP_MAX_CAMERA_NUM), APP_ERR_INVALID_PARAM);
    if (pstSensorCfg->stSensorAttr.u32PipeId >= AX_VIN_MAX_PIPE_NUM) {
        APP_LOG_ERR("cam%u: u32PipeId=%u out of range [0, %u)",
                    u8CamIdx, pstSensorCfg->stSensorAttr.u32PipeId, (APP_U32)AX_VIN_MAX_PIPE_NUM);
        return APP_ERR_INVALID_PARAM;
    }
    SAMPLE_CHECK((pstSensorCfg->stSensorAttr.u32DevId >= AX_VIN_MAX_DEV_NUM), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((pstSensorCfg->stSensorAttr.u32DevNode > 0x7F &&
                 pstSensorCfg->stSensorAttr.u32DevNode != (APP_U32)-1), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((s32LoadRawMode > APP_LOADRAW_MODE_RAW), APP_ERR_INVALID_PARAM);

    u32NPipe = pstSensorCfg->u32PipeNum;

    memset(pstCam, 0, sizeof(*pstCam));
    u8PipeId = (APP_U8)pstSensorCfg->stSensorAttr.u32PipeId;

    /* Basic identity mapping: fill in camera number, HDR mode, sensor type and RX/Dev ID first */
    pstCam->nNumber        = u8CamIdx;
    pstCam->bOpen          = APP_FALSE;
    pstCam->eHdrMode       = (AX_SNS_HDR_MODE_E)pstSensorCfg->stSensorAttr.eSnsMode;
    pstCam->eSnsType       = eSnsType;
    pstCam->eSysMode       = (s32LoadRawMode == APP_LOADRAW_MODE_RAW) ? COMMON_VIN_LOADRAW : COMMON_VIN_SENSOR;
    pstCam->eBusType       = COMMON_ISP_GetSnsBusType(eSnsType);
    pstCam->nRxDev         = pstSensorCfg->stSensorAttr.u32RxDev;
    pstCam->nDevId         = (APP_U8)pstSensorCfg->stSensorAttr.u32DevId;
#if defined(PLATFORM_AX637)
    /* AX637 common_cam takes the input interface and the sensor I2C address as top-level
     * members and has no I2C device node / lane-combo fields (the bus is derived from the
     * board table, and the driver default address is used when nI2cAddr is 0). */
    pstCam->nI2cAddr       = (APP_U8)pstSensorCfg->stSensorAttr.u32I2cAddr;
    pstCam->eInputMode     = (AX_INPUT_MODE_E)pstSensorCfg->stMipiAttr.eInputMode;
    pstCam->eLoadRawNode   = (s32LoadRawMode == APP_LOADRAW_MODE_RAW) ? LOAD_RAW_IFE : LOAD_RAW_NONE;
#elif defined(PLATFORM_AX615)
    /* AX615 common_cam routes the sensor bus and the RAW_DISP node through dedicated fields
     * (AX650's variant derives the I2C node from nDevId and has no such members). */
    pstCam->nI2cDevNode    = (APP_U8)pstSensorCfg->stSensorAttr.u32DevNode;
    pstCam->nI2cAddr       = (APP_U8)pstSensorCfg->stSensorAttr.u32I2cAddr;
    pstCam->eInputMode     = (AX_INPUT_MODE_E)pstSensorCfg->stMipiAttr.eInputMode;
    pstCam->eLaneComboMode = (AX_LANE_COMBO_MODE_E)pstSensorCfg->stMipiAttr.eLaneComboMode;
    pstCam->eLoadRawNode   = (s32LoadRawMode == APP_LOADRAW_MODE_RAW) ? LOAD_RAW_IFE : LOAD_RAW_NONE;
#endif
    /* front_ppl drives exactly one VIN pipe per sensor; the pipe ID comes directly from
     * u32PipeId in the ini (cam0 -> pipe0). The VIN pipe ID is a global resource, so values
     * for different cameras in the ini must not overlap. The Link table reads the same field. */
    pstCam->nPipeId        = u8PipeId;
    pstCam->bRegisterSns   = APP_TRUE;   /* common_cam on AX650 uses it as the 3A registration switch */
    pstCam->bEnableDev     = (s32LoadRawMode == APP_LOADRAW_MODE_RAW) ? APP_FALSE : APP_TRUE;
#if !defined(PLATFORM_AX637)
    /* AX637's AX_CAMERA_T has no bDevOnly / bEnableFlash / eVsyncMode / bSkipDevBindMipi. */
    pstCam->bDevOnly       = APP_FALSE;
    pstCam->bEnableFlash   = APP_FALSE;
    pstCam->eVsyncMode     = SAMPLE_VSYNC_MODE_NONE;
    pstCam->bSkipDevBindMipi = pstSensorCfg->stDevAttr.bSkipDevBindMipi ? APP_TRUE : APP_FALSE;
#endif
    pstCam->bUser3a        = APP_FALSE;

    /* Take the base sensor template from the common SDK adaptation layer; it is then overridden by explicit fields in pstSensorCfg */
    /* The sensor parameters from the default global config are incomplete; fields not overridden must be set explicitly by the media layer */
#if defined(PLATFORM_AX637)
    /* AX637's COMMON_VIN_GetSnsConfig fills MIPI/LVDS, sensor, clock, Dev, Pipe and Chn0 in one call
     * (there is no separate COMMON_VIN_GetPipeConfig).
     * A sensor not adapted by the vendored layer has no enum entry (NONE): use the closest MIPI
     * template (OS04A10) for the base attributes, since every field that matters is overridden
     * from the ini below. COMMON_ISP_GetSnsObj then falls back to the ini-provided object/library
     * names when the type is not in its table. */
    {
        /* Select the base template by interface, not by sensor name: sub-LVDS cameras (IMX273)
         * need the sub-LVDS template, every MIPI camera uses the generic OS04A10 MIPI template.
         * The ini overrides every field that matters. */
        const SAMPLE_SNS_TYPE_E eTemplateType =
            (AX_INPUT_MODE_SUBLVDS == pstCam->eInputMode || AX_INPUT_MODE_LVDS == pstCam->eInputMode)
            ? SONY_IMX273_LVDS : OMNIVISION_OS04A10;

        s32Ret = COMMON_VIN_GetSnsConfig(eTemplateType,
                                         &pstCam->tMipiAttr,
                                         &pstCam->tSnsAttr,
                                         &pstCam->tSnsClkAttr,
                                         &pstCam->tDevAttr,
                                         &pstCam->tPipeAttr[u8PipeId],
                                         pstCam->tChnAttr);
        SAMPLE_CHECK((0 != s32Ret), APP_ERR_INIT_FAILED);

        pstCam->ptSnsHdl[u8PipeId] =
            COMMON_ISP_GetSnsObj(eSnsType,
                                 pstSensorCfg->stSensorAttr.strSensorObj,
                                 pstSensorCfg->stSensorAttr.strSensorLib);
        SAMPLE_CHECK((!pstCam->ptSnsHdl[u8PipeId]), APP_ERR_INIT_FAILED);
    }
#else
    s32Ret = COMMON_VIN_GetSnsConfig(eSnsType,
                                     &pstCam->tMipiRx,
                                     &pstCam->tSnsAttr,
                                     &pstCam->tSnsClkAttr,
                                     &pstCam->tDevAttr);
    SAMPLE_CHECK((0 != s32Ret), APP_ERR_INIT_FAILED);

    {
        for (APP_U32 k = 0; k < u32NPipe; k++) {
            APP_U32 pid = (APP_U32)u8PipeId + k;
            s32Ret = COMMON_VIN_GetPipeConfig(eSnsType,
                                              &pstCam->tPipeAttr[pid],
                                              pstCam->tChnAttr[pid],
                                              pstCam->bChnEnable[pid]);
            SAMPLE_CHECK((0 != s32Ret), APP_ERR_INIT_FAILED);
            pstCam->ptSnsHdl[pid] = COMMON_ISP_GetSnsObj(eSnsType,
                                                         pstSensorCfg->stSensorAttr.strSensorObj,
                                                         pstSensorCfg->stSensorAttr.strSensorLib);
            SAMPLE_CHECK((!pstCam->ptSnsHdl[pid]), APP_ERR_INIT_FAILED);

            /* A non-zero ini nI2cAddr is an explicit slave address, e.g. the host-visible alias of a
             * sensor behind a serializer.  The driver keeps one address per pipe, so set it here,
             * before any I2C access (RegisterSns/SetSnsAttr) happens in COMMON_CAM_Open*. */
            if (0 != pstSensorCfg->stSensorAttr.u32I2cAddr) {
                if (pstCam->ptSnsHdl[pid]->pfn_sensor_set_slaveaddr == NULL ||
                    pstCam->ptSnsHdl[pid]->pfn_sensor_set_slaveaddr((ISP_PIPE_ID)pid,
                        (APP_U8)pstSensorCfg->stSensorAttr.u32I2cAddr) != 0) {
                    APP_LOG_ERR("cam%u pipe%u: failed to set sensor i2c addr 0x%x",
                                u8CamIdx, pid, pstSensorCfg->stSensorAttr.u32I2cAddr);
                    return APP_ERR_INIT_FAILED;
                }
            }
        }
    }
#endif

    /* Dev to Pipe binding: one Dev can feed multiple pipes; the HDR mode determines the HDRSel bit combination */
    {
        APP_U32 u32HdrSel = 0x1;
        if (SDK_HAL_SNS_HDR_2X_MODE == pstSensorCfg->stSensorAttr.eSnsMode) {
            u32HdrSel = 0x1 | 0x2;
        } else if (SDK_HAL_SNS_HDR_3X_MODE == pstSensorCfg->stSensorAttr.eSnsMode) {
            u32HdrSel = 0x1 | 0x2 | 0x4;
        }
        pstCam->tDevBindPipe.nNum = u32NPipe;
        for (APP_U32 k = 0; k < u32NPipe; k++) {
            pstCam->tDevBindPipe.nPipeId[k] = (APP_U8)u8PipeId + (APP_U8)k;
            pstCam->tDevBindPipe.nHDRSel[k] = u32HdrSel;
        }
    }

    /* Override Sensor attributes (width/height, frame rate, mode, Bayer pattern, register table index, etc.) */
    pstCam->tSnsAttr.nWidth              = pstSensorCfg->stSensorAttr.u32Width;
    pstCam->tSnsAttr.nHeight             = pstSensorCfg->stSensorAttr.u32Height;
    pstCam->tSnsAttr.fFrameRate          = pstSensorCfg->stSensorAttr.fFrameRate;
    pstCam->tSnsAttr.eSnsMode            = (AX_SNS_HDR_MODE_E)pstSensorCfg->stSensorAttr.eSnsMode;
    pstCam->tSnsAttr.eRawType            = (AX_RAW_TYPE_E)pstSensorCfg->stSensorAttr.eRawType;
    pstCam->tSnsAttr.eBayerPattern       = (AX_BAYER_PATTERN_E)pstSensorCfg->stSensorAttr.eBayerPattern;
    pstCam->tSnsAttr.bTestPatternEnable  = pstSensorCfg->stSensorAttr.bTestPattern;
    pstCam->tSnsAttr.nSettingIndex       = (SDK_HAL_SNS_LINEAR_MODE == pstSensorCfg->stSensorAttr.eSnsMode)
                                          ? pstSensorCfg->stSensorAttr.u32SdrSettingIndex
                                          : pstSensorCfg->stSensorAttr.u32HdrSettingIndex;
    pstCam->tSnsAttr.eMasterSlaveSel     = pstSensorCfg->stSensorAttr.eMasterSlaveSel;
#if defined(PLATFORM_AX637)
    /* AX637 has no ax_vsync_ctrl / TCM sync source, and common_cam.c rejects a lone
     * SYNC_SLAVE (it requires exactly one in-process SYNC_MASTER). The sensor's slave
     * behaviour is selected by its register table (sdrSettingIndex), not by this VIN-level
     * role, so map SYNC_SLAVE to MASTER here. This lets the ini stay identical to AX650
     * (eMasterSlaveSel=3 + sdrSettingIndex=2) while the AX637 VIN open path accepts a
     * single externally-triggered camera. */
    if (AX_SNS_SYNC_SLAVE == pstCam->tSnsAttr.eMasterSlaveSel) {
        pstCam->tSnsAttr.eMasterSlaveSel = AX_SNS_MASTER;
    }
#endif

    /* Override Sensor clock attributes */
    pstCam->tSnsClkAttr.nSnsClkIdx       = (APP_U8)pstSensorCfg->stSensorAttr.u32SnsClkIdx;
    pstCam->tSnsClkAttr.eSnsClkRate      = (AX_SNS_CLK_RATE_E)pstSensorCfg->stSensorAttr.u32SnsClkRate;

    /* Override PHY attributes */
    {
        /* The receiver rate must match the register table selected by sdr/hdrSettingIndex above
         * (same LINEAR test so 3x/4x HDR also picks hdrDataRate; both default to nDataRate in ini). */
        const APP_U32 u32LaneRate = (SDK_HAL_SNS_LINEAR_MODE == pstSensorCfg->stSensorAttr.eSnsMode)
                                  ? pstSensorCfg->stMipiAttr.u32SdrDataRate
                                  : pstSensorCfg->stMipiAttr.u32HdrDataRate;
#if defined(PLATFORM_AX637)
        /* AX637 keeps MIPI and LVDS attributes in separate members and selects them by the
         * top-level eInputMode; an 8-lane sub-LVDS map does not fit the 4-entry MIPI array. */
        if (AX_INPUT_MODE_SUBLVDS == pstCam->eInputMode || AX_INPUT_MODE_LVDS == pstCam->eInputMode) {
            pstCam->tLvdsAttr.eLaneNum  = (AX_SLVDS_LANE_NUM_E)pstSensorCfg->stMipiAttr.eLaneNum;
            pstCam->tLvdsAttr.nDataRate = u32LaneRate;
            for (i = 0; i < AX_LVDS_LANE_NUM_MAX; i++) {
                pstCam->tLvdsAttr.nDataLaneMap[i] = (APP_S8)pstSensorCfg->stMipiAttr.nDataLaneMap[i];
            }
            for (i = 0; i < AX_MIPI_CLK_LANE_MAX; i++) {
                pstCam->tLvdsAttr.nClkLane[i] = (APP_S8)pstSensorCfg->stMipiAttr.nClkLane[i];
            }
        } else {
            pstCam->tMipiAttr.ePhyMode  = (AX_MIPI_PHY_TYPE_E)pstSensorCfg->stMipiAttr.ePhyMode;
            pstCam->tMipiAttr.eLaneNum  = (AX_MIPI_LANE_NUM_E)pstSensorCfg->stMipiAttr.eLaneNum;
            pstCam->tMipiAttr.nDataRate = u32LaneRate;
            for (i = 0; i < AX_MIPI_LANE_NUM_MAX; i++) {
                pstCam->tMipiAttr.nDataLaneMap[i] = (APP_S8)pstSensorCfg->stMipiAttr.nDataLaneMap[i];
            }
            for (i = 0; i < AX_MIPI_CLK_LANE_MAX; i++) {
                pstCam->tMipiAttr.nClkLane[i] = (APP_S8)pstSensorCfg->stMipiAttr.nClkLane[i];
            }
        }
#else
        pstCam->tMipiRx.eInputMode               = (AX_INPUT_MODE_E)pstSensorCfg->stMipiAttr.eInputMode;
        pstCam->tMipiRx.tMipiAttr.ePhyMode       = (AX_MIPI_PHY_TYPE_E)pstSensorCfg->stMipiAttr.ePhyMode;
        pstCam->tMipiRx.tMipiAttr.eLaneNum       = (AX_MIPI_LANE_NUM_E)pstSensorCfg->stMipiAttr.eLaneNum;
        pstCam->tMipiRx.tMipiAttr.nDataRate      = u32LaneRate;
        for (i = 0; i < AX_MIPI_LANE_NUM_MAX; i++) {
            pstCam->tMipiRx.tMipiAttr.nDataLaneMap[i] = (APP_S8)pstSensorCfg->stMipiAttr.nDataLaneMap[i];
        }
        for (i = 0; i < AX_MIPI_CLK_LANE_MAX; i++) {
            pstCam->tMipiRx.tMipiAttr.nClkLane[i] = (APP_S8)pstSensorCfg->stMipiAttr.nClkLane[i];
        }
#endif
    }

    /* Override VIN Dev attributes */
    pstCam->tDevAttr.eDevMode            = (AX_VIN_DEV_MODE_E)pstSensorCfg->stDevAttr.eDevMode;
    pstCam->tDevAttr.eSnsIntfType        = (AX_SNS_INTF_TYPE_E)pstSensorCfg->stDevAttr.eSnsIntfType;
    pstCam->tDevAttr.ePixelFmt           = sdk_hal_format_toAx(pstSensorCfg->stDevAttr.ePixelFmt);
#if defined(PLATFORM_AX637)
    if (0 != pstSensorCfg->stMipiAttr.eInputMode) {
        /* sub-LVDS capture: the Dev receives packed RAW10; the Pipe unpacks it to RAW16 below. */
        pstCam->tDevAttr.eSnsIntfType = AX_SNS_INTF_TYPE_SUB_LVDS;
        pstCam->tDevAttr.ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP_PACKED;
    }
#endif
    pstCam->tDevAttr.eBayerPattern       = (AX_BAYER_PATTERN_E)pstSensorCfg->stSensorAttr.eBayerPattern;
    pstCam->tDevAttr.eSnsMode            = (AX_SNS_HDR_MODE_E)pstSensorCfg->stSensorAttr.eSnsMode;
    pstCam->tDevAttr.eSnsOutputMode      = (SDK_HAL_SNS_HDR_2X_MODE == pstSensorCfg->stSensorAttr.eSnsMode)
                                          ? AX_SNS_DOL_HDR : AX_SNS_NORMAL;
    pstCam->tDevAttr.tMipiIntfAttr.szImgVc[0]  = pstSensorCfg->stDevAttr.u32ImgVc;
    pstCam->tDevAttr.tMipiIntfAttr.szImgDt[0]  = pstSensorCfg->stDevAttr.u32ImgDt;
    pstCam->tDevAttr.tMipiIntfAttr.szInfoVc[0] = pstSensorCfg->stDevAttr.u32InfoVc;
    pstCam->tDevAttr.tMipiIntfAttr.szInfoDt[0] = pstSensorCfg->stDevAttr.u32InfoDt;
    pstCam->tDevAttr.tMipiIntfAttr.bImgFilterEn = APP_FALSE;
    {
        const SDK_HAL_COMPRESS_MODE_E eMode = sdk_hal_compress_resolve(pstSensorCfg->stDevAttr.enCompressMode);

        pstCam->tDevAttr.tCompressInfo.enCompressMode   = sdk_hal_compress_toAx(eMode);
        pstCam->tDevAttr.tCompressInfo.u32CompressLevel = sdk_hal_compress_level_resolve(eMode, 0);
    }
    pstCam->tDevAttr.tFrameRateCtrl.fSrcFrameRate   = AX_INVALID_FRMRATE;
    pstCam->tDevAttr.tFrameRateCtrl.fDstFrameRate   = AX_INVALID_FRMRATE;
    pstCam->tDevAttr.bImgDataEnable      = APP_TRUE;
    pstCam->tDevAttr.bNonImgDataEnable   = APP_FALSE;
#if defined(PLATFORM_AX637)
    if (AX_INPUT_MODE_SUBLVDS == pstCam->eInputMode || AX_INPUT_MODE_LVDS == pstCam->eInputMode) {
        /* LVDS: the vendor template describes the embedded rows (nRealHeight = H + top rows,
         * tDevImgRgn[0].nStartY = top). Keep that layout and only scale it to the ini resolution;
         * overwriting nRealHeight with H would drop the leading rows and break the frame geometry. */
        const APP_S32 s32Top   = pstCam->tDevAttr.tDevImgRgn[0].nStartY;
        const APP_S32 s32Extra = (APP_S32)pstCam->tDevAttr.nRealHeight - (APP_S32)pstCam->tDevAttr.tDevImgRgn[0].nHeight;

        pstCam->tDevAttr.nRealWidth  = pstSensorCfg->stSensorAttr.u32Width;
        pstCam->tDevAttr.nRealHeight = (APP_U32)((APP_S32)pstSensorCfg->stSensorAttr.u32Height + s32Extra);
        if (pstSensorCfg->stDevAttr.u32LineNum) {
            pstCam->tDevAttr.tLvdsIntfAttr.nLineNum = pstSensorCfg->stDevAttr.u32LineNum;
        }
        for (i = 0; i < AX_HDR_CHN_NUM; i++) {
            pstCam->tDevAttr.tDevImgRgn[i].nStartX = pstSensorCfg->stDevAttr.u32StartX;
            pstCam->tDevAttr.tDevImgRgn[i].nStartY = (APP_U32)s32Top;
            pstCam->tDevAttr.tDevImgRgn[i].nWidth  = pstSensorCfg->stSensorAttr.u32Width;
            pstCam->tDevAttr.tDevImgRgn[i].nHeight = pstSensorCfg->stSensorAttr.u32Height;
            pstCam->tDevAttr.nWidthStride[i]       = pstSensorCfg->stSensorAttr.u32Width;
        }
    } else
#endif
    {
        for (i = 0; i < AX_HDR_CHN_NUM; i++) {
            pstCam->tDevAttr.tDevImgRgn[i].nStartX = pstSensorCfg->stDevAttr.u32StartX;
            pstCam->tDevAttr.tDevImgRgn[i].nStartY = pstSensorCfg->stDevAttr.u32StartY;
            pstCam->tDevAttr.tDevImgRgn[i].nWidth  = pstSensorCfg->stDevAttr.u32Width;
            pstCam->tDevAttr.tDevImgRgn[i].nHeight = pstSensorCfg->stDevAttr.u32Height;
            pstCam->tDevAttr.nWidthStride[i]       = pstSensorCfg->stDevAttr.u32Width;
        }
    }

    /* Override VIN Pipe attributes: applies to every pipe driven by this camera */
    for (APP_U32 k = 0; k < u32NPipe; k++) {
        APP_U32 pid = (APP_U32)u8PipeId + k;

        pstCam->tPipeAttr[pid].eSnsMode      = (AX_SNS_HDR_MODE_E)pstSensorCfg->stSensorAttr.eSnsMode;
        pstCam->tPipeAttr[pid].ePipeWorkMode = (AX_VIN_PIPE_WORK_MODE_E)pstSensorCfg->stPipeAttr.ePipeWorkMode;
        pstCam->tPipeAttr[pid].bAiIspEnable  = pstSensorCfg->stPipeAttr.bAiIspEnable;
        pstCam->tPipeAttr[pid].tPipeImgRgn.nWidth  = pstSensorCfg->stPipeAttr.u32Width ?
                                                          pstSensorCfg->stPipeAttr.u32Width : pstSensorCfg->stSensorAttr.u32Width;
        pstCam->tPipeAttr[pid].tPipeImgRgn.nHeight = pstSensorCfg->stPipeAttr.u32Height ?
                                                          pstSensorCfg->stPipeAttr.u32Height : pstSensorCfg->stSensorAttr.u32Height;
        pstCam->tPipeAttr[pid].nWidthStride   = pstCam->tPipeAttr[pid].tPipeImgRgn.nWidth;
        pstCam->tPipeAttr[pid].ePixelFmt      = sdk_hal_format_toAx(pstSensorCfg->stPipeAttr.ePixelFmt);
#if defined(PLATFORM_AX637)
        if (0 != pstSensorCfg->stMipiAttr.eInputMode) {
            /* sub-LVDS capture: the sensor template unpacks the Dev's packed RAW10 into RAW16. */
            pstCam->tPipeAttr[pid].ePixelFmt = AX_FORMAT_BAYER_RAW_16BPP;
        }
#endif
        pstCam->tPipeAttr[pid].eBayerPattern  = (AX_BAYER_PATTERN_E)pstSensorCfg->stPipeAttr.eBayerPattern;
        {
            const SDK_HAL_COMPRESS_MODE_E eMode = sdk_hal_compress_resolve(pstSensorCfg->stPipeAttr.enCompressMode);
            const SDK_HAL_COMPRESS_MODE_E e3dnr = sdk_hal_compress_resolve(pstSensorCfg->stPipeAttr.en3dnrCompressMode);
            const SDK_HAL_COMPRESS_MODE_E eAinr = sdk_hal_compress_resolve(pstSensorCfg->stPipeAttr.enAinrCompressMode);

            pstCam->tPipeAttr[pid].tCompressInfo.enCompressMode = sdk_hal_compress_toAx(eMode);
            pstCam->tPipeAttr[pid].tCompressInfo.u32CompressLevel = sdk_hal_compress_level_resolve(eMode, 0);
            pstCam->tPipeAttr[pid].tNrAttr.t3DnrAttr.tCompressInfo.enCompressMode = sdk_hal_compress_toAx(e3dnr);
            pstCam->tPipeAttr[pid].tNrAttr.t3DnrAttr.tCompressInfo.u32CompressLevel = sdk_hal_compress_level_resolve(e3dnr, 0);
            pstCam->tPipeAttr[pid].tNrAttr.tAinrAttr.tCompressInfo.enCompressMode = sdk_hal_compress_toAx(eAinr);
            pstCam->tPipeAttr[pid].tNrAttr.tAinrAttr.tCompressInfo.u32CompressLevel = sdk_hal_compress_level_resolve(eAinr, 0);
        }
        pstCam->tPipeAttr[pid].tFrameRateCtrl.fSrcFrameRate = AX_INVALID_FRMRATE;
        pstCam->tPipeAttr[pid].tFrameRateCtrl.fDstFrameRate = AX_INVALID_FRMRATE;
    }

    /* VIN channel attributes: all pipe/chn come from astChnAttr[][]; the single pipe case is just
     * u32PipeNum == 1 && au32ChnNum[0] == 1, and there is no other scalar configuration path.
     * First clear all bChnEnable[] of that pipe, then set them one by one per au32ChnNum. */
    for (APP_U32 k = 0; k < u32NPipe; k++) {
#if defined(PLATFORM_AX637)
        /* AX637 keeps bChnEn[] one-dimensional and indexes tChnAttr[] by the devBindPipe loop
         * index (common_cam.c: tChnAttr[i * AX_VIN_CHN_ID_MAX]), not by the pipe ID. */
        for (APP_U32 c = 0; c < AX_VIN_MAX_CHN_NUM; c++) {
            pstCam->bChnEn[c] = APP_FALSE;
        }
        for (APP_U32 c = 0; c < pstSensorCfg->au32ChnNum[k] && c < AX_VIN_MAX_CHN_NUM; c++) {
            const SDK_HAL_VIN_CHN_ATTR_S *pCfg = &pstSensorCfg->astChnAttr[k][c];
            AX_VIN_CHN_ATTR_T *pChn = &pstCam->tChnAttr[k * AX_VIN_CHN_ID_MAX + c];

            pChn->nWidth        = pCfg->u32Width;
            pChn->nHeight       = pCfg->u32Height;
            pChn->eImgFormat    = sdk_hal_format_toAx(pCfg->ePixelFmt);
            pChn->nDepth        = pCfg->u32Depth;
            {
                const SDK_HAL_COMPRESS_MODE_E eMode = sdk_hal_compress_resolve(pCfg->enCompressMode);

                pChn->nWidthStride  = pCfg->u32Width;
                pChn->tCompressInfo.enCompressMode   = sdk_hal_compress_toAx(eMode);
                pChn->tCompressInfo.u32CompressLevel = sdk_hal_compress_level_resolve(eMode, pCfg->u32CompressLevel);
            }
            pChn->tFrameRateCtrl.fSrcFrameRate = AX_INVALID_FRMRATE;
            pChn->tFrameRateCtrl.fDstFrameRate = AX_INVALID_FRMRATE;
            pstCam->bChnEn[c] = pCfg->bEnable;
        }
#else
        APP_U32 pid = (APP_U32)u8PipeId + k;
        for (APP_U32 c = 0; c < AX_VIN_MAX_CHN_NUM; c++) {
            pstCam->bChnEnable[pid][c] = APP_FALSE;
        }
        for (APP_U32 c = 0; c < pstSensorCfg->au32ChnNum[k] && c < AX_VIN_MAX_CHN_NUM; c++) {
            const SDK_HAL_VIN_CHN_ATTR_S *pCfg = &pstSensorCfg->astChnAttr[k][c];
            AX_VIN_CHN_ATTR_T *pChn = &pstCam->tChnAttr[pid][c];

            pChn->nWidth        = pCfg->u32Width;
            pChn->nHeight       = pCfg->u32Height;
            pChn->eImgFormat    = sdk_hal_format_toAx(pCfg->ePixelFmt);
            pChn->nDepth        = pCfg->u32Depth;
            /* VIN CHN output stride. The DMA and the IVPS input only need 128 (FBC) / 16 (plain),
             * but a compressed frame may be handed straight to the encoder, so the alignment also
             * covers the strictest downstream consumer for this frame's bit depth (AX650's VENC
             * needs 256 for 8-bit and 512 for 10-bit). The IVPS filters and the pool blocks read
             * the same macro, so every stage agrees. */
            {
                const SDK_HAL_COMPRESS_MODE_E eMode = sdk_hal_compress_resolve(pCfg->enCompressMode);
                const APP_U32 u32FbcAlign = SDK_HAL_FBC_STRIDE_ALIGN(sdk_hal_format_bit_depth(pCfg->ePixelFmt));

                pChn->nWidthStride  = (SDK_HAL_COMPRESS_MODE_NONE == eMode)
                                      ? (APP_U32)ALIGN_UP_16(pCfg->u32Width)
                                      : (APP_U32)ALIGN_UP(pCfg->u32Width, u32FbcAlign);
                pChn->tCompressInfo.enCompressMode   = sdk_hal_compress_toAx(eMode);
                pChn->tCompressInfo.u32CompressLevel = sdk_hal_compress_level_resolve(eMode, pCfg->u32CompressLevel);
            }
            pChn->tFrameRateCtrl.fSrcFrameRate = AX_INVALID_FRMRATE;
            pChn->tFrameRateCtrl.fDstFrameRate = AX_INVALID_FRMRATE;
            pstCam->bChnEnable[pid][c] = pCfg->bEnable;
        }
#endif
    }

    /* AI-ISP / tuning-bin path and frame source.
     * SDK common_cam.c reads tPipeInfo with TWO different indexing schemes:
     *   - the per-pipe config loop and the DispatchThread enable check use the "loop index"
     *     (tPipeInfo[0] .. tPipeInfo[nNum-1]), see common_cam.c:215-220 and :309-310;
     *   - pipe start/stop uses the "pipe ID" (tPipeInfo[nPipeId]), see common_cam.c:259/:336.
     * Therefore cameras whose pipe ID does not start at 0 (e.g. cam1 -> pipe3) must fill both indices,
     * otherwise the start/stop phase reads an all-zero tPipeInfo and the pipe fails to start or the bin path is empty. */
    {
        const APP_CHAR *pBin = (SDK_HAL_SNS_LINEAR_MODE == pstSensorCfg->stSensorAttr.eSnsMode)
            ? pstSensorCfg->stSensorAttr.strSdrTuningBin
            : pstSensorCfg->stSensorAttr.strHdrTuningBin;
        for (APP_U32 k = 0; k < u32NPipe; k++) {
            APP_U32 pid = (APP_U32)u8PipeId + k;
            APP_U32 aIdx[2];
            aIdx[0] = k;    /* Loop index semantics: config loop / DispatchThread enable check */
            aIdx[1] = pid;  /* Pipe ID semantics: start/stop phase reads ePipeMode and other fields */
            for (i = 0; i < 2; i++) {
#if !defined(PLATFORM_AX637)
                /* AX637 reads the work mode and frame source from tPipeAttr directly, so its
                 * SAMPLE_PIPE_INFO_T carries no ePipeWorkMode / eFrameSrcType. */
                pstCam->tPipeInfo[aIdx[i]].ePipeWorkMode = (AX_VIN_PIPE_WORK_MODE_E)pstSensorCfg->stPipeAttr.ePipeWorkMode;
#endif
                pstCam->tPipeInfo[aIdx[i]].ePipeMode     = SAMPLE_PIPE_MODE_VIDEO;
                pstCam->tPipeInfo[aIdx[i]].eCombMode     = SAMPLE_PIPE_COMB_MODE_NONE;
#if !defined(PLATFORM_AX637)
                /* Frame source: in ONLINE mode the DEV hardware feeds the pipe directly; USER mode starts
                 * common_cam's DispatchThread for software frame sending, which is how the OFFLINE multi-camera scheme moves dev frames into the pipe. */
                pstCam->tPipeInfo[aIdx[i]].eFrameSrcType =
                    (SDK_HAL_VIN_FRAME_SOURCE_USER == pstSensorCfg->stPipeAttr.eFrameSrcType) ? AX_VIN_FRAME_SOURCE_TYPE_USER
                                                                 : AX_VIN_FRAME_SOURCE_TYPE_DEV;
#endif
                pstCam->tPipeInfo[aIdx[i]].bAiispEnable  = pstSensorCfg->stPipeAttr.bAiIspEnable;
                /* The source path can be up to APP_PATH_LEN while the bin path in tPipeInfo is shorter;
                 * truncate with explicit precision to make the truncation intentional and guarantee NUL termination. */
                (void)snprintf(pstCam->tPipeInfo[aIdx[i]].szBinPath,
                               sizeof(pstCam->tPipeInfo[aIdx[i]].szBinPath), "%.*s",
                               (int)(sizeof(pstCam->tPipeInfo[aIdx[i]].szBinPath) - 1), pBin);
            }
        }
    }

#if defined(PLATFORM_AX650)
    /* ISP depend configuration is one entry per VIN pipe. common_cam applies AX_ISP_SetDependAttr after
     * AX_ISP_Create and before AX_ISP_Open for every pipe whose eDependMode is not AX_ISP_DEPEND_PIPE_NONE.
     * AX_ISP_SetDependAttr and AX_CAMERA_T.tIspDependAttr only exist in the AX650 SDK, so AE sync is
     * AX650-only; the ini keys stay platform-neutral. */
    for (APP_U32 k = 0; k < u32NPipe; k++) {
        APP_U32 pid = (APP_U32)u8PipeId + k;
        pstCam->tIspDependAttr[pid].nDependPipeId = pstSensorCfg->stSensorAttr.u32DependPipeId;
        pstCam->tIspDependAttr[pid].eDependMode =
            (AX_ISP_DEPEND_PIPE_MODE_E)pstSensorCfg->stSensorAttr.eDependMode;
    }
#endif

#if defined(PLATFORM_AX637)
    /* AX637 local LPWM trigger setup. The role check is sensor-agnostic; each sensor family
     * provides its own timing template below. MIPI sensors such as OG05B10 need no local LPWM
     * configuration here: their frame sync comes from /dev/ax_frame_pulse (FV_TSF=1) or they
     * free-run in master mode. */
    {
        const AX_SNS_MASTER_SLAVE_E eSnsRole =
            (AX_SNS_MASTER_SLAVE_E)pstSensorCfg->stSensorAttr.eMasterSlaveSel;

        if (AX_SNS_SLAVE == eSnsRole || AX_SNS_SYNC_SLAVE == eSnsRole) {
            if (AX_INPUT_MODE_SUBLVDS == pstCam->eInputMode || AX_INPUT_MODE_LVDS == pstCam->eInputMode) {
                const APP_U32 u32Fps  = (pstSensorCfg->stSensorAttr.fFrameRate > 0.0f)
                                       ? (APP_U32)(pstSensorCfg->stSensorAttr.fFrameRate + 0.5f) : 60u;
                const APP_U32 u32Duty = 7u + 7u;   /* chn5 first + two level time, us */
                const APP_U32 u32Vts  = (1000000u + u32Fps * u32Duty - 1u) / (u32Fps * u32Duty);
                AX_LPWM_API_CHN_ATTR_T stChn0 = {0};
                AX_LPWM_API_CHN_ATTR_T stChn5 = {0};
                AX_LPWM_API_CHN_ATTR_T stChn8 = {0};

                stChn0.nCHn = 0;
                stChn0.tTriggerConfig.TriggerSource      = AX_LPWM_API_SW_TRIGGER_SOURCE_CHANNEL_0;
                stChn0.tTriggerConfig.TriggerValidPhase  = AX_LPWM_API_TRIGGER_VALID_PHASE_FALLING_EDGE;
                stChn0.nTimeoutThreshold                 = 20000;
                stChn0.eOutputMode                       = AX_LPWM_API_OUTPUT_MODE_CONTINUOUS;
                stChn0.eOutputValidPhase                 = AX_LPWM_API_OUTPUT_VALID_PHASE_LOW;
                stChn0.nOutputValidFristLevelTime        = 7;
                stChn0.nOutputValidTwoLevelTime          = 7;
                stChn0.nOutputRepeatNum                  = 1;

                stChn5.nCHn = 5;
                stChn5.tTriggerConfig.TriggerSource      = AX_LPWM_API_HW_TRIGGER_SOURCE_INNER_CHANNEL_0;
                stChn5.tTriggerConfig.TriggerValidPhase  = AX_LPWM_API_TRIGGER_VALID_PHASE_FALLING_EDGE;
                stChn5.nTimeoutThreshold                 = 20000;
                stChn5.eOutputMode                       = AX_LPWM_API_OUTPUT_MODE_CONTINUOUS;
                stChn5.eOutputValidPhase                 = AX_LPWM_API_OUTPUT_VALID_PHASE_LOW;
                stChn5.nOutputValidFristLevelTime        = 7;
                stChn5.nOutputValidTwoLevelTime          = 7;
                stChn5.nOutputRepeatNum                  = 1;

                stChn8.nCHn = 8;
                stChn8.tTriggerConfig.TriggerSource      = AX_LPWM_API_HW_TRIGGER_SOURCE_INNER_CHANNEL_0;
                stChn8.tTriggerConfig.TriggerValidPhase  = AX_LPWM_API_TRIGGER_VALID_PHASE_FALLING_EDGE;
                stChn8.nTimeoutThreshold                 = 20000;
                stChn8.nOutputOffset                     = stChn5.nOutputValidFristLevelTime +
                                                           stChn5.nOutputValidTwoLevelTime - 1;
                stChn8.eOutputMode                       = AX_LPWM_API_OUTPUT_MODE_NORMAL;
                stChn8.eOutputValidPhase                 = AX_LPWM_API_OUTPUT_VALID_PHASE_LOW;
                /* 1130 is the line-count limit imposed by tTGPD. */
                stChn8.nOutputValidFristLevelTime        = (u32Vts - 1130u) * u32Duty;
                stChn8.nOutputValidTwoLevelTime          = 1130u * u32Duty - stChn8.nOutputOffset;
                stChn8.nOutputRepeatNum                  = 1;

                /* External frame trigger (time-sync session): /dev/ax_frame_pulse owns LPWM
                 * chn8 and programs it with its own SW-trigger source, so leave chn8 out of
                 * the array. chn5 (line trigger) and chn0 (SW start, armed last) remain. */
                if (APP_TRUE == bExtFrameTrigger) {
                    pstCam->nLpwmChnNum = 2;
                    memcpy(&pstCam->tLpwmAttr[0], &stChn5, sizeof(stChn5));
                    memcpy(&pstCam->tLpwmAttr[1], &stChn0, sizeof(stChn0));
                } else {
                    pstCam->nLpwmChnNum = 3;
                    memcpy(&pstCam->tLpwmAttr[0], &stChn8, sizeof(stChn8));
                    memcpy(&pstCam->tLpwmAttr[1], &stChn5, sizeof(stChn5));
                    memcpy(&pstCam->tLpwmAttr[2], &stChn0, sizeof(stChn0));
                }
            } else if (APP_FALSE == bExtFrameTrigger &&
                       (com_cfg_str_contains_ignore_case(pstSensorCfg->stSensorAttr.strSensorLib, "og05b10") ||
                        com_cfg_str_contains_ignore_case(pstSensorCfg->stSensorAttr.strSensorObj, "og05b10"))) {
                /* OG05B10 local trigger (wifi_sync.enable=0): one continuous chn8 pulse at the
                 * sensor frame rate. The sensor runs the SyncSlave register table selected by
                 * the ini and only needs a frame-sync pulse on LPWM0_08 (MIPI has no XHS).
                 * Its VIN role is mapped to MASTER before COMMON_CAM_Open, so common_cam will
                 * not enable this channel; sdk_hal_sensor_init() enables it explicitly. */
                const APP_U32 u32Fps = (pstSensorCfg->stSensorAttr.fFrameRate > 0.0f)
                                     ? (APP_U32)(pstSensorCfg->stSensorAttr.fFrameRate + 0.5f) : 30u;
                const APP_U32 u32Period = 1000000u / ((u32Fps > 0u) ? u32Fps : 30u);
                const APP_U32 u32High   = 1000u;   /* 1 ms high, validated with ax_frame_pulse */
                AX_LPWM_API_CHN_ATTR_T stChn8 = {0};

                stChn8.nCHn = 8;
                stChn8.tTriggerConfig.TriggerSource     = AX_LPWM_API_SW_TRIGGER_SOURCE_CHANNEL_8;
                stChn8.tTriggerConfig.TriggerValidPhase = AX_LPWM_API_TRIGGER_VALID_PHASE_RISING_EDGE;
                stChn8.nTimeoutThreshold                = 1000000;
                stChn8.eOutputMode                      = AX_LPWM_API_OUTPUT_MODE_CONTINUOUS;
                stChn8.eOutputValidPhase                = AX_LPWM_API_OUTPUT_VALID_PHASE_HIGH;
                stChn8.nOutputValidFristLevelTime       = u32High;
                stChn8.nOutputValidTwoLevelTime        = (u32Period > u32High) ? (u32Period - u32High) : u32High;
                stChn8.nOutputRepeatNum                 = 1;

                pstCam->nLpwmChnNum = 1;
                memcpy(&pstCam->tLpwmAttr[0], &stChn8, sizeof(stChn8));
            }
        }
    }
#endif

    return APP_SUCCESS;
}

/**
 * @brief  Initialize the given number of Sensors and start streaming.
 *
 * @param[in]  pstInitArgs         Sensor initialization parameters.
 * @param[in]  pstPrivatePoolArgs  Private VB pool parameters, passed to COMMON_CAM_PrivPoolInit; may be NULL.
 * @param[out] sensor_handle       Output Sensor management handle; released by sdk_hal_sensor_deinit after success.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Invalid camera count or LoadRaw mode
 * @return APP_ERR_MALLOC_FAILED   Memory allocation failed
 * @return APP_ERR_INIT_FAILED     Failed to start streaming
 *
 * @note   On failure this function frees the handle itself; COMMON_CAM_Open rolls back cameras already opened internally,
 *         so the caller does not need to clean up after a failure.
 */
APP_S32 sdk_hal_sensor_init(const SDK_HAL_SENSOR_INIT_ARGS_S *pstInitArgs,
                           SDK_HAL_VB_POOL_ARGS_S *pstPrivatePoolArgs,
                           SENSOR_HANDLE *sensor_handle)
{
    APP_S32 s32Ret = APP_SUCCESS;
    APP_U8  u8CamIdx = 0;
    APP_U32 u32PoolCnt = 0;
    SDK_HAL_SENSOR_HANDLE_S *ptSdkHalSensorHandle = NULL;
    COMMON_SYS_ARGS_T       stCommonSysArgs = {0};
    COMMON_SYS_POOL_CFG_T  *pstCommonPoolCfg = NULL;

    SAMPLE_CHECK(!pstInitArgs, APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK(!pstInitArgs->pstSensorCfg, APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!sensor_handle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((0 == pstInitArgs->u8CamNum || pstInitArgs->u8CamNum > APP_MAX_CAMERA_NUM), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((pstInitArgs->s32LoadRawMode > APP_LOADRAW_MODE_RAW), APP_ERR_INVALID_PARAM);

    *sensor_handle = NULL;

    /* Convert private pool config SDK_HAL_VB_POOL_ARGS_S -> COMMON_SYS_ARGS_T */
    if (pstPrivatePoolArgs && pstPrivatePoolArgs->pPoolCfg && pstPrivatePoolArgs->u8PoolCfgCnt > 0) {
        u32PoolCnt = pstPrivatePoolArgs->u8PoolCfgCnt;
        pstCommonPoolCfg = (COMMON_SYS_POOL_CFG_T *)malloc(u32PoolCnt * sizeof(COMMON_SYS_POOL_CFG_T));
        SAMPLE_CHECK_GOTO((!pstCommonPoolCfg), APP_ERR_MALLOC_FAILED, FAIL);

        for (APP_U32 i = 0; i < u32PoolCnt; i++) {
            pstCommonPoolCfg[i].nWidth          = pstPrivatePoolArgs->pPoolCfg[i].u32Width;
            pstCommonPoolCfg[i].nHeight         = pstPrivatePoolArgs->pPoolCfg[i].u32Height;
            pstCommonPoolCfg[i].nWidthStride    = pstPrivatePoolArgs->pPoolCfg[i].u32WidthStride;
            pstCommonPoolCfg[i].nFmt            = sdk_hal_format_toAx(pstPrivatePoolArgs->pPoolCfg[i].nFmt);
            pstCommonPoolCfg[i].nBlkCnt         = pstPrivatePoolArgs->pPoolCfg[i].u32BlkCnt;
#if defined(PLATFORM_AX615)
            /* AX615's COMMON_SYS_POOL_CFG_T carries the compression/low-memory/name fields (AX650's has only
             * the five fields above). The VIN driver binds a private RAW pool by its "pipe<N>" name, so they
             * must reach COMMON_VIN_SetPoolAttr; without the name the pool is merged into a common pool and
             * AX_VIN_StartPipe returns AX_ERR_CODE_VIN_FAILED. */
            {
                const SDK_HAL_COMPRESS_MODE_E eMode =
                    sdk_hal_compress_resolve(pstPrivatePoolArgs->pPoolCfg[i].enCompressMode);

                pstCommonPoolCfg[i].enCompressMode   = sdk_hal_compress_toAx(eMode);
                pstCommonPoolCfg[i].u32CompressLevel =
                    sdk_hal_compress_level_resolve(eMode, pstPrivatePoolArgs->pPoolCfg[i].u32CompressLevel);
                pstPrivatePoolArgs->pPoolCfg[i].enCompressMode   = eMode;
                pstPrivatePoolArgs->pPoolCfg[i].u32CompressLevel = pstCommonPoolCfg[i].u32CompressLevel;
            }
            pstCommonPoolCfg[i].nVinLowMemMode   = pstPrivatePoolArgs->pPoolCfg[i].u32VinLowMemMode;
            memcpy(pstCommonPoolCfg[i].szPoolName, pstPrivatePoolArgs->pPoolCfg[i].szPoolName,
                   sizeof(pstCommonPoolCfg[i].szPoolName));
#elif defined(PLATFORM_AX637)
            /* sub-LVDS capture: the VIN pipe unpacks the packed RAW10 to RAW16, so its private
             * RAW pool must be RAW16 as well (sample_vin case 28 layout). */
            if (0 != pstInitArgs->pstSensorCfg[i].stMipiAttr.eInputMode) {
                pstCommonPoolCfg[i].nFmt = AX_FORMAT_BAYER_RAW_16BPP;
            }
            /* AX637's COMMON_SYS_POOL_CFG_T carries the compression fields but neither a pool
             * name nor the low-memory layout; AX_VIN_SetPoolAttr works on the anonymous floorplan. */
            pstCommonPoolCfg[i].enCompressMode   = sdk_hal_compress_toAx(pstPrivatePoolArgs->pPoolCfg[i].enCompressMode);
            pstCommonPoolCfg[i].u32CompressLevel = pstPrivatePoolArgs->pPoolCfg[i].u32CompressLevel;
#endif
        }

        stCommonSysArgs.nCamCnt     = (APP_U8)u32PoolCnt;
        stCommonSysArgs.nPoolCfgCnt = u32PoolCnt;
        stCommonSysArgs.pPoolCfg    = pstCommonPoolCfg;

        s32Ret = COMMON_CAM_PrivPoolInit(&stCommonSysArgs);
        free(pstCommonPoolCfg);
        pstCommonPoolCfg = NULL;
        SAMPLE_CHECK_GOTO((0 != s32Ret), APP_ERR_INIT_FAILED, FAIL);
    }

    /* VIN low-memory mode: ax_vin_api.h on AX650 declares AX_VIN_SetLowMemMode,
     * but libax_proton.so does not export that symbol, so keep the SDK default behavior and do not set it. */

    /* Allocate the Sensor management handle; copy the config table with memcpy to avoid storing external pointers in the handle */
    ptSdkHalSensorHandle = (SDK_HAL_SENSOR_HANDLE_S *)malloc(sizeof(SDK_HAL_SENSOR_HANDLE_S));
    SAMPLE_CHECK_GOTO((!ptSdkHalSensorHandle), APP_ERR_MALLOC_FAILED, FAIL);
    memset(ptSdkHalSensorHandle, 0, sizeof(*ptSdkHalSensorHandle));
    ptSdkHalSensorHandle->bExtFrameTrigger = pstInitArgs->bExtFrameTrigger;

    ptSdkHalSensorHandle->u32CamNum = pstInitArgs->u8CamNum;
    ptSdkHalSensorHandle->s32LoadRawMode = pstInitArgs->s32LoadRawMode;
    ptSdkHalSensorHandle->bSerdes = pstInitArgs->bSerdesEnable;
    ptSdkHalSensorHandle->u8SerdesBus = pstInitArgs->u8SerdesBus;
    memcpy(ptSdkHalSensorHandle->stSensorCfg, pstInitArgs->pstSensorCfg, pstInitArgs->u8CamNum * sizeof(SDK_HAL_SENSOR_CFG_S));

    /* Board hardware wiring: the ini [sensorN] nDevNode / nResetGpio values override the compiled
     * adapter-board tables in common_hw.c, so a customer board only needs its own ini. Fields left
     * at COM_CFG_HW_AUTO / bDevNodeSet=0 keep the board default. Must run before COMMON_CAM_Open()
     * because that is where the sensor bus and reset GPIO are first used. */
    com_hw_map_clear();
    for (u8CamIdx = 0; u8CamIdx < pstInitArgs->u8CamNum; u8CamIdx++) {
        const SDK_HAL_SENSOR_INFO_S *pstSnsInfo = &ptSdkHalSensorHandle->stSensorCfg[u8CamIdx].stSensorAttr;
        COM_HW_SNS_MAP_S stHwMap;

        memset(&stHwMap, 0, sizeof(stHwMap));
        stHwMap.u32RxDev     = pstSnsInfo->u32RxDev;
        stHwMap.u32DevId     = pstSnsInfo->u32DevId;
        stHwMap.s32I2cDev    = pstSnsInfo->bDevNodeSet ? (APP_S32)pstSnsInfo->u32DevNode : COM_HW_MAP_AUTO;
        stHwMap.s32SpiDev    = pstSnsInfo->bDevNodeSet ? (APP_S32)pstSnsInfo->u32DevNode : COM_HW_MAP_AUTO;
        stHwMap.s32ResetGpio = pstSnsInfo->s32ResetGpio;
        s32Ret = com_hw_map_add(&stHwMap);
        SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), s32Ret, FAIL);
    }

    /* Convert HAL config to AX_CAMERA_T per camera; the conversion stage does not touch hardware */
    for (u8CamIdx = 0; u8CamIdx < pstInitArgs->u8CamNum; u8CamIdx++) {
        s32Ret = sdk_hal_sensor_cfg_to_ax_camera(&ptSdkHalSensorHandle->stSensorCfg[u8CamIdx],
                                                 u8CamIdx,
                                                 ptSdkHalSensorHandle->s32LoadRawMode,
                                                 ptSdkHalSensorHandle->bExtFrameTrigger,
                                                 &ptSdkHalSensorHandle->stCamList[u8CamIdx]);
        SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), s32Ret, FAIL);
#if defined(PLATFORM_AX650)
        /* Behind a deserializer every camera sits on the deserializer's SoC I2C bus, not on the bus
         * that the Dev id would select. */
        if (ptSdkHalSensorHandle->bSerdes) {
            ptSdkHalSensorHandle->stCamList[u8CamIdx].bSerdes = APP_TRUE;
            ptSdkHalSensorHandle->stCamList[u8CamIdx].nI2cBus = ptSdkHalSensorHandle->u8SerdesBus;
        }
#endif
    }

    /* One path for both topologies: the shared MIPI RX is reference-counted, so cameras behind a
     * deserializer open in sequence exactly like directly attached ones. */
#if defined(PLATFORM_AX637)
    /* AX637's LPWM API talks to the MCU over rpmsg: the endpoint is created only by
     * AX_LPWM_API_Init(). sample_vin calls it before COMMON_CAM_Open; without it
     * AX_LPWM_API_EnableChn() returns -1 (0xffffffff), so a slave sensor never receives
     * its XTRIG/XHS and the pipeline cannot start. */
    for (u8CamIdx = 0; u8CamIdx < pstInitArgs->u8CamNum; u8CamIdx++) {
        APP_S32 eMasterSlave = ptSdkHalSensorHandle->stSensorCfg[u8CamIdx].stSensorAttr.eMasterSlaveSel;

        if ((AX_SNS_SLAVE == (AX_SNS_MASTER_SLAVE_E)eMasterSlave) ||
            (AX_SNS_SYNC_SLAVE == (AX_SNS_MASTER_SLAVE_E)eMasterSlave)) {
            s32Ret = AX_LPWM_API_Init();
            if (0 != s32Ret) {
                APP_LOG_ERR("AX_LPWM_API_Init failed, ret=0x%x", s32Ret);
                s32Ret = APP_ERR_INIT_FAILED;
                goto FAIL;
            }
            ptSdkHalSensorHandle->bLpwmInited = APP_TRUE;
            break;
        }
    }
#endif

    s32Ret = COMMON_CAM_Open(ptSdkHalSensorHandle->stCamList, pstInitArgs->u8CamNum);
    SAMPLE_CHECK_GOTO((0 != s32Ret), APP_ERR_INIT_FAILED, FAIL);

#if defined(PLATFORM_AX637)
    /* Channels whose VIN role was mapped to MASTER (AX637 sync-slave workaround) are skipped by
     * common_cam's LPWM enable loop; enable them here. This is the OG05B10 local-trigger path. */
    for (u8CamIdx = 0; u8CamIdx < pstInitArgs->u8CamNum; u8CamIdx++) {
        AX_CAMERA_T *pstLocalCam = &ptSdkHalSensorHandle->stCamList[u8CamIdx];
        APP_U32      u32Enabled  = 0;

        if (AX_TRUE != pstLocalCam->bOpen || 0 == pstLocalCam->nLpwmChnNum ||
            AX_SNS_MASTER != pstLocalCam->tSnsAttr.eMasterSlaveSel) {
            continue;
        }
        for (u32Enabled = 0; u32Enabled < pstLocalCam->nLpwmChnNum; u32Enabled++) {
            if (0 != AX_LPWM_API_EnableChn(pstLocalCam->tLpwmAttr[u32Enabled].nCHn,
                                           &pstLocalCam->tLpwmAttr[u32Enabled])) {
                APP_LOG_ERR("local LPWM enable failed, cam=%u chn=%u", u8CamIdx,
                            pstLocalCam->tLpwmAttr[u32Enabled].nCHn);
                break;
            }
        }
        if (u32Enabled == pstLocalCam->nLpwmChnNum) {
            ptSdkHalSensorHandle->u32ManualLpwmMask |= (1u << u8CamIdx);
            APP_LOG("local LPWM started: cam=%u channels=%u", u8CamIdx, pstLocalCam->nLpwmChnNum);
        } else {
            while (u32Enabled > 0) {
                u32Enabled--;
                (void)AX_LPWM_API_DisableChn(pstLocalCam->tLpwmAttr[u32Enabled].nCHn);
            }
            (void)COMMON_CAM_Close(ptSdkHalSensorHandle->stCamList, pstInitArgs->u8CamNum);
            s32Ret = APP_ERR_INIT_FAILED;
            goto FAIL;
        }
    }
#endif

    /* Multi-camera external sync source: every sensor is already configured as AX_SNS_SYNC_SLAVE per
     * the ini and waits for the shared pulse. The source is started only after the cameras are open:
     * ax_vsync_ctrl_init registers the VIN dev0 frame callback and fails when the device does not exist yet.
     * A failure aborts the init (slave sensors would otherwise wait forever). */
    if (COM_CFG_SYNC_MODE_NONE != pstInitArgs->s32SyncMode) {
        s32Ret = sdk_hal_sensor_sync_init(pstInitArgs->s32SyncMode, pstInitArgs->u32SyncFps);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("multi-cam sync init failed (mode=%d)", pstInitArgs->s32SyncMode);
            (void)COMMON_CAM_Close(ptSdkHalSensorHandle->stCamList, pstInitArgs->u8CamNum);
            goto FAIL;
        }
    }

    for (u8CamIdx = 0; u8CamIdx < pstInitArgs->u8CamNum; u8CamIdx++) {
        ptSdkHalSensorHandle->abSensorInited[u8CamIdx] = APP_TRUE;
    }

    *sensor_handle = (SENSOR_HANDLE)ptSdkHalSensorHandle;
    return APP_SUCCESS;

FAIL:
    /* A conversion-stage failure has not acquired any low-level resources, so just free the handle;
     * if COMMON_CAM_Open failed, it rolls back the cameras it opened internally, so no duplicate close is needed here. */
    if (ptSdkHalSensorHandle) {
#if defined(PLATFORM_AX637)
        if (APP_TRUE == ptSdkHalSensorHandle->bLpwmInited) {
            (void)AX_LPWM_API_Deinit();
        }
#endif
        free(ptSdkHalSensorHandle);
    }
    return s32Ret;
}

/**
 * @brief  Deinitialize Sensors, stop streaming and release the management handle.
 *
 * @param[in] sensor_handle Sensor management handle returned successfully by sdk_hal_sensor_init.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Invalid camera count inside the handle (handle corrupted)
 * @return APP_ERR_INIT_FAILED     COMMON_CAM_Close failed
 *
 * @note   The handle memory is freed even if closing fails, i.e. best-effort reclamation; the handle must not be used after the call.
 */
APP_S32 sdk_hal_sensor_deinit(SENSOR_HANDLE sensor_handle)
{
    APP_S32 s32Ret = APP_SUCCESS;
    APP_S32 s32CloseRet = APP_SUCCESS;
    SDK_HAL_SENSOR_HANDLE_S *ptSdkHalSensorHandle = (SDK_HAL_SENSOR_HANDLE_S *)sensor_handle;

    SAMPLE_CHECK((!ptSdkHalSensorHandle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((0 == ptSdkHalSensorHandle->u32CamNum || ptSdkHalSensorHandle->u32CamNum > APP_MAX_CAMERA_NUM), APP_ERR_INVALID_PARAM);

#if defined(PLATFORM_AX637)
    /* Stop locally driven LPWM channels before the cameras close (no pulse may outlive them). */
    if (0 != ptSdkHalSensorHandle->u32ManualLpwmMask) {
        APP_U8  u8Cam = 0;
        for (u8Cam = 0; u8Cam < ptSdkHalSensorHandle->u32CamNum; u8Cam++) {
            AX_CAMERA_T *pstLocalCam = &ptSdkHalSensorHandle->stCamList[u8Cam];
            APP_U32      u32Idx = 0;

            if (0 == (ptSdkHalSensorHandle->u32ManualLpwmMask & (1u << u8Cam))) {
                continue;
            }
            for (u32Idx = 0; u32Idx < pstLocalCam->nLpwmChnNum; u32Idx++) {
                (void)AX_LPWM_API_DisableChn(pstLocalCam->tLpwmAttr[u32Idx].nCHn);
            }
            ptSdkHalSensorHandle->u32ManualLpwmMask &= ~(1u << u8Cam);
        }
    }
#endif

    /* Close all cameras in channel order; each camera releases its own VIN/MIPI/ISP resources in
     * reverse order and drops one RX reference, so the shared RX stops only after the last camera. */
    s32CloseRet = COMMON_CAM_Close(ptSdkHalSensorHandle->stCamList, (APP_U8)ptSdkHalSensorHandle->u32CamNum);
    if (0 != s32CloseRet) {
        APP_LOG_ERR("COMMON_CAM_Close failed, ret=0x%x", s32CloseRet);
    }
    if (0 != s32CloseRet) {
        s32Ret = APP_ERR_INIT_FAILED;
    }

#if defined(PLATFORM_AX637)
    /* Release the rpmsg endpoint opened by AX_LPWM_API_Init() after the cameras stop using LPWM. */
    if (APP_TRUE == ptSdkHalSensorHandle->bLpwmInited) {
        (void)AX_LPWM_API_Deinit();
        ptSdkHalSensorHandle->bLpwmInited = APP_FALSE;
    }
#endif

    free(ptSdkHalSensorHandle);

    return s32Ret;
}

/**
 * @brief  Modify Sensor attributes at runtime; currently used for SDR/HDR mode switching.
 *
 * @param[in] sensor_handle Sensor management handle.
 * @param[in] u8CamIdx      Camera index.
 * @param[in] pstSensorAttr Target attributes; currently only u8SensorMode is used: 1=SDR, 2=HDR2X.
 *
 * @return APP_SUCCESS             Success; also returns success when the mode is unchanged
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Invalid mode value or camera index
 * @return APP_ERR_INIT_FAILED     Failed to close / reopen the camera
 *
 * @note   The flow is "close camera -> update config -> reconvert -> reopen camera"; once the close succeeds there is no rollback,
 *         and if the reopen fails that camera stays closed; the upper layer decides whether to retry.
 * @note   This interface interrupts streaming on that camera; pause frame fetching on the business side before calling it.
 */
APP_S32 sdk_hal_sensor_setattr(SENSOR_HANDLE sensor_handle, APP_U8 u8CamIdx, const SDK_HAL_SENSOR_ATTR_S *pstSensorAttr)
{
    APP_S32 s32Ret = APP_SUCCESS;
    APP_S32 eOldMode = 0;
    APP_S32 eTargetMode = 0;
    SDK_HAL_SENSOR_HANDLE_S *ptSdkHalSensorHandle = (SDK_HAL_SENSOR_HANDLE_S *)sensor_handle;
    SDK_HAL_SENSOR_CFG_S    *pstCfg = NULL;

    SAMPLE_CHECK((!ptSdkHalSensorHandle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstSensorAttr), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((pstSensorAttr->u8SensorMode != 1 && pstSensorAttr->u8SensorMode != 2), APP_ERR_INVALID_PARAM);

    SAMPLE_CHECK((0 == ptSdkHalSensorHandle->u32CamNum || ptSdkHalSensorHandle->u32CamNum > APP_MAX_CAMERA_NUM), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((u8CamIdx >= ptSdkHalSensorHandle->u32CamNum), APP_ERR_INVALID_PARAM);

    pstCfg = &ptSdkHalSensorHandle->stSensorCfg[u8CamIdx];
    eTargetMode = (1 == pstSensorAttr->u8SensorMode) ? AX_SNS_LINEAR_MODE : AX_SNS_HDR_2X_MODE;
    eOldMode = pstCfg->stSensorAttr.eSnsMode;
    if (eOldMode == eTargetMode) {
        return APP_SUCCESS;
    }

    /* SDR/HDR switching closes and reopens a single camera.  Behind a deserializer all cameras share the
     * link/CSI configuration and the RX group, so a per-camera reopen would tear down the other links. */
    if (ptSdkHalSensorHandle->bSerdes) {
        APP_LOG_ERR("cam%u: dynamic SDR/HDR switch is not supported in SerDes mode", u8CamIdx);
        return APP_ERR_INVALID_PARAM;
    }

    /* Close the camera first: mode switching involves the register table and MIPI rate, and a live change while streaming fails */
    s32Ret = COMMON_CAM_Close(&ptSdkHalSensorHandle->stCamList[u8CamIdx], 1);
    if (0 != s32Ret) {
        APP_LOG_ERR("COMMON_CAM_Close failed, cam=%u ret=0x%x", u8CamIdx, s32Ret);
        return APP_ERR_INIT_FAILED;
    }


    /* After updating the config, reconvert and open; the config inside the handle is the single source */
    pstCfg->stSensorAttr.eSnsMode = eTargetMode;
    s32Ret = sdk_hal_sensor_cfg_to_ax_camera(pstCfg, u8CamIdx, ptSdkHalSensorHandle->s32LoadRawMode,
                                             ptSdkHalSensorHandle->bExtFrameTrigger,
                                             &ptSdkHalSensorHandle->stCamList[u8CamIdx]);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("sdk_hal_sensor_cfg_to_ax_camera failed, cam=%u ret=0x%x", u8CamIdx, s32Ret);
        return s32Ret;
    }

    s32Ret = COMMON_CAM_Open(&ptSdkHalSensorHandle->stCamList[u8CamIdx], 1);
    if (0 != s32Ret) {
        APP_S32 s32RollbackRet = APP_SUCCESS;
        const AX_SNS_HDR_MODE_E eTargetSettingMode = pstCfg->stSensorAttr.eSnsMode;

        APP_LOG_ERR("COMMON_CAM_Open failed, cam=%u ret=0x%x (mode=%d settingIndex=%d)",
                    u8CamIdx, s32Ret,
                    (APP_S32)ptSdkHalSensorHandle->stCamList[u8CamIdx].tSnsAttr.eSnsMode,
                    ptSdkHalSensorHandle->stCamList[u8CamIdx].tSnsAttr.nSettingIndex);

        /* The camera is already closed at this point, so a plain return would leave the whole
         * pipeline without frames. Restore the previous mode and reopen it: a mode the sensor
         * cannot actually run must fail the command, not the stream. (Measured on AX637 with
         * imx273_8lan_slave: switch_hdr to HDR failed here and the VENC loop froze for good.) */
        pstCfg->stSensorAttr.eSnsMode = eOldMode;
        s32RollbackRet = sdk_hal_sensor_cfg_to_ax_camera(pstCfg, u8CamIdx,
                                                        ptSdkHalSensorHandle->s32LoadRawMode,
                                                        ptSdkHalSensorHandle->bExtFrameTrigger,
                                                        &ptSdkHalSensorHandle->stCamList[u8CamIdx]);
        if (APP_SUCCESS == s32RollbackRet) {
            s32RollbackRet = (0 == COMMON_CAM_Open(&ptSdkHalSensorHandle->stCamList[u8CamIdx], 1))
                             ? APP_SUCCESS : APP_ERR_INIT_FAILED;
        }
        if (APP_SUCCESS != s32RollbackRet) {
            APP_LOG_ERR("cam%u: rollback to mode %d also failed, stream is down until restart",
                        u8CamIdx, (APP_S32)eOldMode);
            ptSdkHalSensorHandle->abSensorInited[u8CamIdx] = APP_FALSE;
        } else {
            APP_LOG_WAR("cam%u: mode %d rejected, rolled back to mode %d; stream continues",
                        u8CamIdx, (APP_S32)eTargetSettingMode, (APP_S32)eOldMode);
            ptSdkHalSensorHandle->abSensorInited[u8CamIdx] = APP_TRUE;
        }
        return APP_ERR_INIT_FAILED;
    }
    ptSdkHalSensorHandle->abSensorInited[u8CamIdx] = APP_TRUE;

    return APP_SUCCESS;
}

/**
 * @brief  Copy the entire single-camera Sensor config from the handle to the caller buffer.
 *
 * @param[in]  sensor_handle Sensor management handle.
 * @param[in]  u8CamIdx      Camera index.
 * @param[out] pDstCamera    Output SDK_HAL_SENSOR_CFG_S config buffer.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Invalid camera count or camera index
 *
 * @note   Whole-structure memcpy; the caller buffer must be allocated with the size of SDK_HAL_SENSOR_CFG_S.
 */
APP_S32 sdk_hal_sensor_get_camera_cfg(SENSOR_HANDLE sensor_handle, APP_U8 u8CamIdx, SDK_HAL_SENSOR_CFG_S *pDstCamera)
{
    SDK_HAL_SENSOR_HANDLE_S *ptSdkHalSensorHandle = (SDK_HAL_SENSOR_HANDLE_S *)sensor_handle;

    SAMPLE_CHECK((!ptSdkHalSensorHandle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pDstCamera), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((0 == ptSdkHalSensorHandle->u32CamNum || ptSdkHalSensorHandle->u32CamNum > APP_MAX_CAMERA_NUM), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((u8CamIdx >= ptSdkHalSensorHandle->u32CamNum), APP_ERR_INVALID_PARAM);

    memcpy(pDstCamera, &ptSdkHalSensorHandle->stSensorCfg[u8CamIdx], sizeof(SDK_HAL_SENSOR_CFG_S));
    return APP_SUCCESS;
}

/*
 * Note: correspondence between the HAL VIN rotation enum and the AX SDK enum.
 * The conversion is done inside sdk_hal_sensor_vin_rotation() with a switch:
 * SDK_HAL_VIN_ROTATION_0/90/180/270 map to AX_VIN_ROTATION_0/90/180/270 respectively,
 * so the L2 layer does not need to include the SDK's ax_vin_api.h;
 * the original function returns APP_ERR_INVALID_PARAM for an illegal enum.
 */
/**
 * @brief  Set the rotation angle of VIN channel chn0 for the specified camera.
 *
 * @param[in] sensor_handle Sensor management handle.
 * @param[in] eRotation     HAL rotation enum.
 * @param[in] eRotation     HAL rotation enum.
 *
 * @return APP_SUCCESS             Success; also returns success when no change is needed
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_INVALID_PARAM   Invalid angle or camera index
 * @return APP_ERR_INIT_FAILED     AX_VIN query / set failed
 *
 * @note   Only handles chn0 of the camera's first pipe; returns success directly when that channel is not enabled.
 * @note   Read back the current angle and compare first, to avoid repeated writes of the same value causing a momentary image flip.
 * @note   The angle is only executed by the hardware when the VIN chn output buffer was
 *         allocated with the rotation-friendly layout, i.e. the pool config carries
 *         SDK_HAL_VIN_YUV_LAYOUT_ROT (AX_VIN_BUF_MODE_ROTATION). With a NORMAL layout the
 *         driver stores the angle and keeps writing untransposed frames, so sdk_hal_base.c
 *         sets ROT on every public YUV pool of a platform that supports rotation.
 * @note   Do not wrap the call in AX_VIN_DisableChn/EnableChn: that sequence resets the board on AX615.
 */
APP_S32 sdk_hal_sensor_vin_rotation(SENSOR_HANDLE sensor_handle, APP_U8 u8CamIdx, SDK_HAL_VIN_ROTATION_E eRotation)
{
    APP_S32 s32Ret = APP_SUCCESS;
    SDK_HAL_SENSOR_HANDLE_S *ptSdkHalSensorHandle = (SDK_HAL_SENSOR_HANDLE_S *)sensor_handle;
    SDK_HAL_SENSOR_CFG_S    *pstCfg = NULL;
    AX_VIN_ROTATION_E        eAxRotation = AX_VIN_ROTATION_0;
    AX_VIN_ROTATION_E        eCurRotation = AX_VIN_ROTATION_0;
    APP_U8                    u8PipeId = 0;

    SAMPLE_CHECK((!ptSdkHalSensorHandle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((eRotation >= SDK_HAL_VIN_ROTATION_BUTT), APP_ERR_INVALID_PARAM);

    SAMPLE_CHECK((0 == ptSdkHalSensorHandle->u32CamNum || ptSdkHalSensorHandle->u32CamNum > APP_MAX_CAMERA_NUM), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((u8CamIdx >= ptSdkHalSensorHandle->u32CamNum), APP_ERR_INVALID_PARAM);

    /* HAL rotation enum -> AX_VIN rotation enum; the default branch is a fallback against illegal values from the upper layer */
    switch (eRotation) {
        case SDK_HAL_VIN_ROTATION_0:
            eAxRotation = AX_VIN_ROTATION_0;
            break;
        case SDK_HAL_VIN_ROTATION_90:
            eAxRotation = AX_VIN_ROTATION_90;
            break;
        case SDK_HAL_VIN_ROTATION_180:
            eAxRotation = AX_VIN_ROTATION_180;
            break;
        case SDK_HAL_VIN_ROTATION_270:
            eAxRotation = AX_VIN_ROTATION_270;
            break;
        default:
            return APP_ERR_INVALID_PARAM;
    }

    pstCfg = &ptSdkHalSensorHandle->stSensorCfg[u8CamIdx];
    SAMPLE_CHECK((pstCfg->u32PipeNum < 1 || pstCfg->u32PipeNum > SDK_HAL_SENSOR_MAX_PIPE),
                 APP_ERR_INVALID_PARAM);

    /* Rotation only applies to chn0 of the camera's first pipe; nothing to do if the channel is not enabled */
    if (pstCfg->au32ChnNum[0] < 1 || !pstCfg->astChnAttr[0][0].bEnable) {
        return APP_SUCCESS;
    }

    /* Read back the current angle and compare with the target; skip if equal to avoid a pointless Set call */
    u8PipeId = (APP_U8)pstCfg->stSensorAttr.u32PipeId;
    s32Ret = AX_VIN_GetChnRotation(u8PipeId, (AX_VIN_CHN_ID_E)0, &eCurRotation);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_VIN_GetChnRotation failed, pipe=%u chn=0 ret=0x%x", u8PipeId, s32Ret);
        return APP_ERR_INIT_FAILED;
    }

    if (eCurRotation == eAxRotation) {
        return APP_SUCCESS;
    }

    s32Ret = AX_VIN_SetChnRotation(u8PipeId, (AX_VIN_CHN_ID_E)0, eAxRotation);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_VIN_SetChnRotation failed, pipe=%u chn=0 rot=%d ret=0x%x", u8PipeId, eRotation, s32Ret);
        return APP_ERR_INIT_FAILED;
    }

    return APP_SUCCESS;
}

/**
 * @brief Apply sensor-side mirror/flip through the driver's own callback.
 *
 * Uses the driver rather than writing I2C here because the driver flips the readout
 * window and shifts VIN_V/H_OFFSET in the same step, which is what keeps the RAW phase
 * at RGGB; writing 0x3820/0x3821 by hand and forgetting the offsets yields GRBG.
 * AX_CAMERA_T.ptSnsHdl[] exposes the callback even though no SDK wrapper exists for it.
 */
APP_S32 sdk_hal_sensor_mirror_flip(SENSOR_HANDLE sensor_handle, APP_U8 u8CamIdx,
                                  SDK_HAL_SNS_MIRRORFLIP_E eMode)
{
    SDK_HAL_SENSOR_HANDLE_S   *ptSdkHalSensorHandle = (SDK_HAL_SENSOR_HANDLE_S *)sensor_handle;
    AX_CAMERA_T               *pstCam    = NULL;
    AX_SENSOR_REGISTER_FUNC_T *pstSnsObj = NULL;
    AX_SNS_MIRRORFLIP_TYPE_E   eAxMode   = AX_SNS_MF_NORMAL;
    APP_U8                      u8PipeId  = 0;
    APP_S32                     s32Ret    = 0;

    SAMPLE_CHECK((!ptSdkHalSensorHandle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((eMode >= SDK_HAL_SNS_MF_BUTT), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((0 == ptSdkHalSensorHandle->u32CamNum ||
                  ptSdkHalSensorHandle->u32CamNum > APP_MAX_CAMERA_NUM), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((u8CamIdx >= ptSdkHalSensorHandle->u32CamNum), APP_ERR_INVALID_PARAM);

    /* NORMAL is the sensor's own default; skip the round trip entirely. */
    if (SDK_HAL_SNS_MF_NORMAL == eMode) {
        return APP_SUCCESS;
    }

    switch (eMode) {
        case SDK_HAL_SNS_MF_MIRROR:
            eAxMode = AX_SNS_MF_MIRROR;
            break;
        case SDK_HAL_SNS_MF_FLIP:
            eAxMode = AX_SNS_MF_FLIP;
            break;
        case SDK_HAL_SNS_MF_MIRROR_FLIP:
            eAxMode = AX_SNS_MF_MIRROR_FLIP;
            break;
        default:
            return APP_ERR_INVALID_PARAM;
    }

    pstCam    = &ptSdkHalSensorHandle->stCamList[u8CamIdx];
    u8PipeId  = (APP_U8)ptSdkHalSensorHandle->stSensorCfg[u8CamIdx].stSensorAttr.u32PipeId;
    pstSnsObj = pstCam->ptSnsHdl[u8PipeId];

    if (!pstSnsObj || !pstSnsObj->pfn_sensor_mirror_flip) {
        APP_LOG_WAR("sensor[%u] pipe=%u has no mirror_flip callback, orientation left as is",
                    u8CamIdx, u8PipeId);
        return APP_SUCCESS;
    }

    s32Ret = pstSnsObj->pfn_sensor_mirror_flip((ISP_PIPE_ID)u8PipeId, eAxMode);
    if (0 != s32Ret) {
        APP_LOG_ERR("sensor[%u] pfn_sensor_mirror_flip(mode=%d) failed, ret=%d",
                    u8CamIdx, (APP_S32)eAxMode, s32Ret);
        return APP_ERR_INIT_FAILED;
    }

    APP_LOG("sensor[%u] pipe=%u mirror_flip=%d applied in-sensor",
            u8CamIdx, u8PipeId, (APP_S32)eAxMode);
    return APP_SUCCESS;
}


/**
 * @brief  Fetch one YUV frame from a VIN channel (wraps AX_VIN_GetYuvFrame).
 *
 * Upper-layer business code depends only on this interface and does not reference the SDK VIN API directly; on failure the SDK error code
 * is returned as is, so the caller can distinguish "queue temporarily empty" from a real error.
 *
 * @param[in]  sensor_handle Sensor management handle; used only for validation.
 * @param[in]  u8PipeId      VIN Pipe ID.
 * @param[in]  eChnId        VIN channel ID.
 * @param[out] pFrame        Output frame information.
 * @param[in]  s32TimeoutMs  Timeout in milliseconds.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return SDK error code          Frame fetch failed (an empty queue is normal)
 *
 * @note   Each fetched frame must be returned with a paired call to sdk_hal_sensor_release_yuv_frame(),
 *         otherwise that channel's buffers fill up and the whole camera pipeline slows down.
 */
APP_S32 sdk_hal_sensor_get_yuv_frame(SENSOR_HANDLE sensor_handle, APP_U8 u8PipeId,
                                    SDK_HAL_VIN_CHN_ID_E eChnId, SDK_HAL_VIDEO_FRAME_INFO_S *pFrame,
                                    APP_S32 s32TimeoutMs)
{
    APP_S32         s32Ret;
    AX_IMG_INFO_T   stAxFrame;

    SAMPLE_CHECK((!sensor_handle || !pFrame), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((eChnId < SDK_HAL_VIN_CHN_ID_MAIN || eChnId >= SDK_HAL_VIN_CHN_ID_MAX),
                 APP_ERR_INVALID_PARAM);

    memset(&stAxFrame, 0, sizeof(stAxFrame));
    s32Ret = AX_VIN_GetYuvFrame(u8PipeId, (AX_VIN_CHN_ID_E)eChnId, &stAxFrame, s32TimeoutMs);
    if (APP_SUCCESS != s32Ret) {
        /* An empty queue is normal; do not log in the HAL layer, let the caller count it. */
        return s32Ret;
    }

    memset(pFrame, 0, sizeof(*pFrame));
    sdk_hal_frame_fromAx(&stAxFrame.tFrameInfo.stVFrame, &pFrame->stVFrame);
    pFrame->bEndOfStream = stAxFrame.tFrameInfo.bEndOfStream;
    return APP_SUCCESS;
}

/**
 * @brief  Return a VIN frame fetched by sdk_hal_sensor_get_yuv_frame().
 *
 * Must be called in pairs with frame fetch; the frame must not be used again before it is returned.
 *
 * @param[in] sensor_handle Sensor management handle; used only for validation.
 * @param[in] u8PipeId      VIN Pipe ID.
 * @param[in] eChnId        VIN channel ID.
 * @param[in] pFrame        Frame to return.
 *
 * @return APP_SUCCESS             Success
 * @return APP_ERR_POINTER_INVALID Input pointer is NULL
 * @return APP_ERR_INIT_FAILED     AX_VIN_ReleaseYuvFrame failed
 *
 * @note   Do not read or write the frame data after returning it; the physical block may be reused by hardware immediately.
 */
APP_S32 sdk_hal_sensor_release_yuv_frame(SENSOR_HANDLE sensor_handle, APP_U8 u8PipeId,
                                        SDK_HAL_VIN_CHN_ID_E eChnId, const SDK_HAL_VIDEO_FRAME_INFO_S *pFrame)
{
    APP_S32         s32Ret;
    AX_IMG_INFO_T   stAxFrame;

    SAMPLE_CHECK((!sensor_handle || !pFrame), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((eChnId < SDK_HAL_VIN_CHN_ID_MAIN || eChnId >= SDK_HAL_VIN_CHN_ID_MAX),
                 APP_ERR_INVALID_PARAM);

    memset(&stAxFrame, 0, sizeof(stAxFrame));
    sdk_hal_frame_toAx(&pFrame->stVFrame, &stAxFrame.tFrameInfo.stVFrame);
    stAxFrame.tFrameInfo.bEndOfStream = pFrame->bEndOfStream;

    s32Ret = AX_VIN_ReleaseYuvFrame(u8PipeId, (AX_VIN_CHN_ID_E)eChnId, &stAxFrame);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), APP_ERR_INIT_FAILED);

    return APP_SUCCESS;
}

/*==============================================================================
 * Multi-camera sync source (PWM / GPIO-TCM)
 *
 * 1 sync source -> N slave sensors: all sensors are configured as SYNC_SLAVE and trigger
 * exposure from the external pulse. The sync module itself does not belong to any single sensor, but it is part of the sensor/VIN startup sequence,
 * so it is merged into this file. Two modes:
 *   sync_mode=2: real PWM, ax_vsync_ctrl.ko outputs PWM35 (vsync_ctrl.h)
 *   sync_mode=3: GPIO/TCM, ax_ftc.ko emulates the pulse from the CPU (common_tcm.h)
 * The application does not probe device nodes; the mode comes from the ini. Initialization failure returns an error directly and the flow layer exits.
 *============================================================================*/

/**
 * @brief Initialize the multi-camera sync source according to the sync mode.
 *
 * @param[in] s32SyncMode Sync mode, see COM_CFG_SYNC_MODE_E; returns success directly when 0=NONE.
 * @param[in] u32Fps      Trigger frame rate; when 0, SDK_HAL_SENSOR_SYNC_DEFAULT_FPS (30fps) is used.
 *
 * @return APP_SUCCESS Success; APP_ERR_INIT_FAILED means an illegal mode or a failed driver call.
 *
 * @note  PWM mode call order is fixed: first ax_vsync_ctrl_init sets the period, then ax_vsync_ctrl_start;
 *        reversing the order makes the first period run at the old frame rate.
 * @note  GPIO/TCM mode uses AX_TCM_SetSyncPowerAttr; tPowerAttr matches the
 *        sample_vin eight-camera case (GPIO30, follow 3 cycles, frequency tolerance +/-2, no delay).
 * @note  Must be called after sensor initialization completes: ax_vsync_ctrl_init registers a frame interrupt
 *        callback for VIN dev0 and fails with 0x80110115 when the VIN device does not exist yet.
 */
APP_S32 sdk_hal_sensor_sync_init(APP_S32 s32SyncMode, APP_U32 u32Fps)
{
#if defined(PLATFORM_AX650)
    APP_S32 s32Ret = 0;
#endif

    if (COM_CFG_SYNC_MODE_NONE == s32SyncMode) {
        return APP_SUCCESS;
    }
    if (0 == u32Fps) {
        u32Fps = SDK_HAL_SENSOR_SYNC_DEFAULT_FPS;
    }

    if (COM_CFG_SYNC_MODE_PWM == s32SyncMode) {
#if defined(PLATFORM_AX650)
        /* Real PWM: set the period (fps) first, then start PWM output. */
        s32Ret = ax_vsync_ctrl_init((int)u32Fps);
        if (0 != s32Ret) {
            APP_LOG_ERR("ax_vsync_ctrl_init(%u) failed, ret=%d (load ax_vsync_ctrl.ko)",
                        u32Fps, s32Ret);
            return APP_ERR_INIT_FAILED;
        }
        s32Ret = ax_vsync_ctrl_start();
        if (0 != s32Ret) {
            APP_LOG_ERR("ax_vsync_ctrl_start failed, ret=%d", s32Ret);
            return APP_ERR_INIT_FAILED;
        }
        APP_LOG("multi-cam sync: PWM trigger started at %ufps", u32Fps);
        return APP_SUCCESS;
#else
        APP_LOG_ERR("PWM sync is not supported on %s", SDK_HAL_PLAT_NAME);
        return APP_ERR_INIT_FAILED;
#endif
    }

    if (COM_CFG_SYNC_MODE_GPIO == s32SyncMode) {
#if defined(PLATFORM_AX650)
        AX_VIN_POWER_SYNC_ATTR_T stPowerAttr;
        APP_U32 i;

        memset(&stPowerAttr, 0, sizeof(stPowerAttr));
        stPowerAttr.ePowerTriggerMode = AX_VIN_SYNC_OUTSIDE_ELEC_ADAPTIVE_TRIGGER;
        stPowerAttr.nGpioElecInPin    = 0xff;
        stPowerAttr.nGpioSyncOutPin   = SDK_HAL_SENSOR_SYNC_GPIO_OUT_PIN;
        stPowerAttr.nFollowCycle      = SDK_HAL_SENSOR_SYNC_FOLLOW_CYCLE;
        stPowerAttr.nFreqTolLeft      = SDK_HAL_SENSOR_SYNC_FREQ_TOL;
        stPowerAttr.nFreqTolRight     = SDK_HAL_SENSOR_SYNC_FREQ_TOL;
        stPowerAttr.nElecFreq         = (APP_U16)u32Fps;
        stPowerAttr.nSyncTriggerFreq  = (APP_U16)u32Fps;
        stPowerAttr.nSyncDelayElcUs   = SDK_HAL_SENSOR_SYNC_DELAY_US;
        for (i = 0; i < (APP_U32)(sizeof(stPowerAttr.nStrobeGpioNum) /
                                 sizeof(stPowerAttr.nStrobeGpioNum[0])); i++) {
            stPowerAttr.nStrobeGpioNum[i] = 0xff;
        }

        s32Ret = AX_TCM_SetSyncPowerAttr(0, &stPowerAttr);
        if (0 != s32Ret) {
            APP_LOG_ERR("AX_TCM_SetSyncPowerAttr failed, ret=%d (load ax_ftc.ko)", s32Ret);
            return APP_ERR_INIT_FAILED;
        }
        APP_LOG("multi-cam sync: GPIO/TCM trigger started at %ufps (gpio out=%d)",
                u32Fps, SDK_HAL_SENSOR_SYNC_GPIO_OUT_PIN);
        return APP_SUCCESS;
#else
        APP_LOG_ERR("GPIO/TCM sync is not supported on %s", SDK_HAL_PLAT_NAME);
        return APP_ERR_INIT_FAILED;
#endif
    }

    APP_LOG_ERR("invalid sync mode %d (expect 0=NONE, 2=PWM, 3=GPIO)", s32SyncMode);
    return APP_ERR_INIT_FAILED;
}

/**
 * @brief Stop the multi-camera sync source (symmetric with sdk_hal_sensor_sync_init, idempotent).
 *
 * @param[in] s32SyncMode Sync mode; returns success directly when 0.
 *
 * @return APP_SUCCESS Always returns success.
 *
 * @note  PWM mode calls ax_vsync_ctrl_stop(); the driver return code is ignored so the teardown flow is not interrupted;
 *        GPIO/TCM pulses stop with VIN, so no extra action is needed.
 */
APP_S32 sdk_hal_sensor_sync_deinit(APP_S32 s32SyncMode)
{
    if (COM_CFG_SYNC_MODE_PWM == s32SyncMode) {
#if defined(PLATFORM_AX650)
        (void)ax_vsync_ctrl_stop();
#endif
        APP_LOG("multi-cam sync: PWM trigger stopped");
    } else if (COM_CFG_SYNC_MODE_GPIO == s32SyncMode) {
        APP_LOG("multi-cam sync: GPIO/TCM trigger stopped");
    }
    return APP_SUCCESS;
}
