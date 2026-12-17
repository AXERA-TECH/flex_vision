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
 * @file    common_vin.h
 * @brief   AX650 sample common layer (local copy in this project): wrapper interfaces for MIPI Rx / VIN Dev / Pipe / Chn.
 *
 * @details
 * This file combines the AX_MIPI_RX_* and AX_VIN_* interfaces into the atomic operations needed to "start one video path",
 * plus helper functions that return default configurations per sensor model. sdk_hal uses these interfaces to start VIN from the ini configuration;
 * upper-layer business code depends only on sdk_hal and never references this file directly.
 *
 * Key design points:
 *  - Each function does one thing and returns on failure; the caller combines them in a fixed order (StartMipi -> CreateDev ->
 *    SetPipeAttr -> StartChn -> StartDev -> StreamOn);
 *  - Default configuration tables live in common_config.h; this layer only does memcpy, which keeps per-model maintenance easy;
 *  - In OFFLINE mode the Dev must enable the dump queue, otherwise raw frames cannot be fetched.
 */

#ifndef __COMMON_VIN_H__
#define __COMMON_VIN_H__

#include "ax_vin_api.h"
#include "ax_base_type.h"
#include "ax_mipi_rx_api.h"
#include "ax_isp_3a_plus.h"
#include "common_tcm.h"

/**
 * @brief Sensor clock attribute.
 */
typedef struct _AX_SNS_CLK_ATTR_T_ {
    AX_U8               nSnsClkIdx;     /* Clock source index, fixed per board */
    AX_SNS_CLK_RATE_E   eSnsClkRate;    /* Clock frequency; must match the sensor spec */
} AX_SNS_CLK_ATTR_T;

/**
 * @brief Built-in supported sensor model enum.
 * @note  The values are hard-coded conventions: 0-5 are OV series, 10-12 are SMARTSENS, 100 is dummy;
 *        do not reuse existing values when adding models, otherwise the model mapping in the ini is shifted.
 */
typedef enum {
    SAMPLE_SNS_TYPE_NONE = -1,
    /* OV (OmniVision) series */
    OMNIVISION_OS08A20 = 0,
    OMNIVISION_OS04A10_2LANE = 1,
    OMNIVISION_OS04A10_DCG = 2,
    OMNIVISION_OS04A10_DCG_VS = 3,
    OMNIVISION_OV48C40 = 4,
    OMNIVISION_OG02C10 = 5,

    /* SONY series */
    SONY_IMX678 = 20,

    SMARTSENS_SC910GS = 10,
    SMARTSENS_SC410GS = 11,
    SMARTSENS_SC450AI = 12,

    /* Virtual sensor for path self-test without hardware */
    SAMPLE_SNS_DUMMY = 100,
    SAMPLE_SNS_TYPE_BUTT,
} SAMPLE_SNS_TYPE_E;

/**
 * @brief VIN system work mode.
 */
typedef enum {
    COMMON_VIN_NONE = -1,
    COMMON_VIN_LOADRAW = 0,     /* Feed raw from file/memory, no real sensor */
    COMMON_VIN_SENSOR = 1,      /* Normal sensor input */
    COMMON_VIN_TPG = 2,         /* Internal test pattern generator */
    COMMON_VIN_BUTT
} COMMON_VIN_MODE_E;

#ifndef COMM_VIN_PRT
/* VIN-layer debug print macro with function name and line number */
#define COMM_VIN_PRT(fmt...)   \
do {\
    printf("[COMM_VIN][%s][%5d] ", __FUNCTION__, __LINE__);\
    printf(fmt);\
}while(0)
#endif


#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief  Configure and start MIPI Rx.
 * @param[in] devId     MIPI Rx device ID.
 * @param[in] ptMipiRx  MIPI attributes (lane count, rate, data format, etc.).
 * @return 0 on success; -1 if any of SetAttr/Reset/Start fails.
 * @note   The lane combo is fixed to 4lane mode, matching the current board wiring;
 *         changing attributes after start requires a Stop first, otherwise the setting has no effect.
 */
AX_S32 COMMON_VIN_StartMipi(AX_U8 devId, AX_MIPI_RX_DEV_T *ptMipiRx);

/**
 * @brief  Stop MIPI Rx.
 * @param[in] devId MIPI Rx device ID.
 * @return 0 on success (internal failures are only printed, not propagated).
 * @note   Must be called after the Dev has stopped, otherwise VIN may still reference the MIPI channel.
 */
AX_S32 COMMON_VIN_StopMipi(AX_U8 devId);

/**
 * @brief  Create a Dev and bind its MIPI, Pipe and frame interrupt attributes.
 * @param[in] devId             VIN Dev ID.
 * @param[in] nRxDev            MIPI Rx device ID to bind.
 * @param[in] pDevAttr          Dev attributes (online/offline mode, work mode, etc.).
 * @param[in] ptDevBindPipe     List of Pipes bound to the Dev.
 * @param[in] ptDevFrmIntAttr   Early frame interrupt report attributes, needed only in multiplex mode.
 * @return 0 on success; -1 if any SDK call fails.
 * @note   Order is fixed: CreateDev -> SetDevAttr -> SetDevBindPipe -> SetDevBindMipi,
 *         and the early interrupt attributes are applied only when eDevWorkMode > 1MULTIPLEX.
 */
AX_S32 COMMON_VIN_CreateDev(AX_U8 devId, AX_U32 nRxDev, AX_VIN_DEV_ATTR_T *pDevAttr,
                            AX_VIN_DEV_BIND_PIPE_T *ptDevBindPipe, AX_FRAME_INTERRUPT_ATTR_T *ptDevFrmIntAttr);

/**
 * @brief  Create a Dev without binding MIPI (for externally injected frames).
 * @param[in] devId             VIN Dev ID.
 * @param[in] pDevAttr          Dev attributes.
 * @param[in] ptDevBindPipe     List of Pipes bound to the Dev.
 * @param[in] ptDevFrmIntAttr   Frame interrupt attributes.
 * @return 0 on success; -1 if any SDK call fails.
 * @note   The only difference from COMMON_VIN_CreateDev is that AX_VIN_SetDevBindMipi is skipped.
 */
AX_S32 COMMON_VIN_CreateDevWithoutBindMipi(AX_U8 devId, AX_VIN_DEV_ATTR_T *pDevAttr,
                                           AX_VIN_DEV_BIND_PIPE_T *ptDevBindPipe, AX_FRAME_INTERRUPT_ATTR_T *ptDevFrmIntAttr);

/**
 * @brief  Destroy the Dev.
 * @param[in] devId VIN Dev ID.
 * @return 0 always; failures are only logged.
 * @note   The Dev must already be stopped and all Pipes unbound before calling.
 */
AX_S32 COMMON_VIN_DestroyDev(AX_U8 devId);

/**
 * @brief  Enable the Dev; in OFFLINE mode also enable the Dev dump queue.
 * @param[in] devId      VIN Dev ID.
 * @param[in] bEnableDev Whether to actually enable the Dev (pass AX_FALSE for loadraw).
 * @param[in] pDevAttr   Dev attributes, used to check for offline mode.
 * @return 0 on success; -1 if setting the dump attribute or enabling fails.
 * @note   OFFLINE mode must enable dump (depth 1), otherwise software cannot fetch frames from the Dev;
 *         in ONLINE mode hardware delivers frames directly and dump is not needed.
 */
AX_S32 COMMON_VIN_StartDev(AX_U8 devId, AX_BOOL bEnableDev, AX_VIN_DEV_ATTR_T *pDevAttr);

/**
 * @brief  Disable the Dev and turn off dump.
 * @param[in] devId      VIN Dev ID.
 * @param[in] bEnableDev Must match the value used in StartDev.
 * @return 0 always; failures are only logged.
 * @note   Reads back the Dev attributes to check for OFFLINE, so the caller does not pass extra parameters.
 */
AX_S32 COMMON_VIN_StopDev(AX_U8 devId, AX_BOOL bEnableDev);


/**
 * @brief  Create a Pipe and set its attributes and frame source type.
 * @param[in] eSysMode      VIN system mode; the frame source is forced to USER for LOADRAW.
 * @param[in] nPipeId       Pipe ID.
 * @param[in] pPipeAttr     Pipe attributes (work mode, resolution, frame rate, etc.).
 * @param[in] eFrameSrcType Frame source type (DEV/USER, etc.).
 * @return 0 on success; -1 if CreatePipe or SetPipeAttr fails.
 * @note   The frame source is applied per work mode: MODE0 maps to IFE, MODE1 to ITP, MODE2 sets all three;
 *         a frame source failure is only logged and not returned, which is the lenient sample behavior.
 */
AX_S32 COMMON_VIN_SetPipeAttr(COMMON_VIN_MODE_E eSysMode, AX_U8 nPipeId, AX_VIN_PIPE_ATTR_T *pPipeAttr, AX_VIN_FRAME_SOURCE_TYPE_E eFrameSrcType);

/**
 * @brief  Configure and enable each channel under a Pipe according to the enable flags.
 * @param[in] pipe       Pipe ID.
 * @param[in] ptChnAttr  Channel attribute array indexed by channel ID.
 * @param[in] pbChnEnable Channel enable flag array indexed by channel ID.
 * @return 0 on success; -1 if setting or enabling an enabled channel fails.
 * @note   Only channels with pbChnEnable true are handled; each channel needs its own SetAttr + EnableChn.
 */
AX_S32 COMMON_VIN_StartChn(AX_U8 pipe, AX_VIN_CHN_ATTR_T *ptChnAttr, AX_BOOL *pbChnEnable);

/**
 * @brief  Disable all channels under a Pipe.
 * @param[in] pipe Pipe ID.
 * @return 0 on success; -1 if disabling a channel fails.
 * @note   Enable state is not checked, and calling DisableChn on a disabled channel may return an error,
 *         so the current implementation returns at the first error; the caller usually ignores this return value.
 */
AX_S32 COMMON_VIN_StopChn(AX_U8 pipe);

/**
 * @brief  Get default MIPI/sensor/clock/Dev configuration for a sensor model.
 * @param[in]  eSnsType    Sensor model.
 * @param[out] ptMipiRx    MIPI Rx attributes.
 * @param[out] ptSnsAttr   Sensor attributes.
 * @param[out] ptSnsClkAttr Sensor clock attributes; not written for the DUMMY model.
 * @param[out] pDevAttr    Dev attributes.
 * @return 0 on success (always returns 0).
 * @note   Unregistered models fall back to the OS08A20 configuration; note the DUMMY branch does not fill clock attributes,
 *         so the caller must ensure that field is initialized.
 */
AX_S32 COMMON_VIN_GetSnsConfig(SAMPLE_SNS_TYPE_E eSnsType,
                               AX_MIPI_RX_DEV_T *ptMipiRx, AX_SNS_ATTR_T *ptSnsAttr,
                               AX_SNS_CLK_ATTR_T *ptSnsClkAttr, AX_VIN_DEV_ATTR_T *pDevAttr);

/**
 * @brief  Get default Pipe and three-channel configuration for a sensor model.
 * @param[in]  eSnsType  Sensor model.
 * @param[out] pPipeAttr Pipe attributes.
 * @param[out] pChnAttr  Channel attribute array of at least 3 entries.
 * @param[out] pChnEnable Channel enable flag array of at least 3 entries.
 * @return 0 on success (always returns 0).
 * @note   Most models enable 3 channels and OV48C40 enables only channel 0; unregistered models fall back to OS08A20.
 */
AX_S32 COMMON_VIN_GetPipeConfig(SAMPLE_SNS_TYPE_E eSnsType,
                               AX_VIN_PIPE_ATTR_T *pPipeAttr, AX_VIN_CHN_ATTR_T *pChnAttr, AX_BOOL *pChnEnable);

/**
 * @brief  Get default external sync/flash light configuration for a sensor model.
 * @param[in]  eSnsType         Sensor model.
 * @param[out] ptSensorVts      Sensor VTS parameters.
 * @param[out] ptPowerAttr      Power sync attributes.
 * @param[out] ptVsyncAttr      VSync attributes.
 * @param[out] ptHsyncAttr      HSync attributes.
 * @param[out] ptLightSyncInfo  Light source sync info.
 * @param[out] ptSnapStrobeAttr Snapshot strobe timing.
 * @param[out] ptSnapFlashAttr  Snapshot flash timing.
 * @return 0 on success (always returns 0).
 * @note   The DUMMY model fills nothing; OS08A20 and SC910GS share the SC910GS sync parameters,
 *         a sample reuse practice that must be verified against the actual board hardware.
 */
AX_S32 COMMON_VIN_GetOutsideConfig(SAMPLE_SNS_TYPE_E eSnsType, AX_VIN_SENSOR_VTS_T *ptSensorVts, AX_VIN_POWER_SYNC_ATTR_T *ptPowerAttr,
                              AX_VIN_SYNC_SIGNAL_ATTR_T *ptVsyncAttr, AX_VIN_SYNC_SIGNAL_ATTR_T *ptHsyncAttr,
                              AX_VIN_LIGHT_SYNC_INFO_T *ptLightSyncInfo, AX_VIN_STROBE_LIGHT_TIMING_ATTR_T *ptSnapStrobeAttr,
                              AX_VIN_FLASH_LIGHT_TIMING_ATTR_T *ptSnapFlashAttr);

/**
 * @brief  Start external sync and flash light timing for a Dev.
 * @param[in] devId            VIN Dev ID.
 * @param[in] ptSyncPowerAttr  Power sync attributes.
 * @param[in] ptVsyncAttr      VSync attributes.
 * @param[in] ptHsyncAttr      HSync attributes.
 * @param[in] ptLightSyncInfo  Light source sync info.
 * @param[in] ptSnapStrobeAttr Strobe timing.
 * @param[in] ptSnapFlashAttr  Flash timing.
 * @return 0 on success; -1 if any step fails.
 * @note   Order is "set attributes -> enable": power/light source sync first, then VSync/HSync,
 *         and finally strobe/flash timing; this function only sets flash timing and does not call EnableFlash,
 *         so the actual flash enable is done by TCM or the upper layer.
 */
AX_S32 COMMON_VIN_StartOutsideDev(AX_U8 devId, AX_VIN_POWER_SYNC_ATTR_T *ptSyncPowerAttr,
                              AX_VIN_SYNC_SIGNAL_ATTR_T *ptVsyncAttr, AX_VIN_SYNC_SIGNAL_ATTR_T *ptHsyncAttr,
                              AX_VIN_LIGHT_SYNC_INFO_T *ptLightSyncInfo, AX_VIN_STROBE_LIGHT_TIMING_ATTR_T *ptSnapStrobeAttr,
                              AX_VIN_FLASH_LIGHT_TIMING_ATTR_T *ptSnapFlashAttr);

/**
 * @brief  Stop external sync and flash light output for a Dev.
 * @param[in] devId VIN Dev ID.
 * @return 0 on success; -1 if any step fails.
 * @note   Reverse of StartOutsideDev: stop VSync/HSync first, then strobe.
 */
AX_S32 COMMON_VIN_StopOutsideDev(AX_U8 devId);

#ifdef __cplusplus
}
#endif

#endif
