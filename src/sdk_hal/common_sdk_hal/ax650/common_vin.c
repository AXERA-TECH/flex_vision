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
 * @file    common_vin.c
 * @brief   AX650 sample common layer (local copy in this project): wrapper implementation for MIPI Rx / VIN Dev / Pipe / Chn.
 * @details Most functions are ordered composition of SDK calls plus error logging; the real default values are given
 *          as gXxx global constants in common_config.h. See each function's @note for call order constraints.
 *          This layer does not validate parameters (except a few pointers); sdk_hal ensures the inputs are valid.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <errno.h>
#include <unistd.h>
#include <dlfcn.h>

#include "ax_buffer_tool.h"
#include "common_vin.h"
#include "common_type.h"
#include "common_config.h"
#include "common_tcm.h"

/* Cameras that share one MIPI RX (for example all sensors behind one deserializer) reference-count
 * the RX: only the first user programs and starts it, and only the last user stops it. */
#define COMMON_VIN_MAX_RX_DEV (8)
static AX_U8 gRxRefCnt[COMMON_VIN_MAX_RX_DEV];

/**
 * @brief  Get default MIPI/sensor/clock/Dev configuration for a sensor model.
 * @param[in]  eSnsType     Sensor model.
 * @param[out] ptMipiRx     MIPI Rx attributes.
 * @param[out] ptSnsAttr    Sensor attributes.
 * @param[out] ptSnsClkAttr Sensor clock attributes.
 * @param[out] pDevAttr     Dev attributes.
 * @return 0 on success (always returns 0).
 * @note   The DUMMY branch does not fill clock attributes; the default branch falls back to OS08A20 so any unknown model still gets a usable configuration.
 */
AX_S32 COMMON_VIN_GetSnsConfig(SAMPLE_SNS_TYPE_E eSnsType,
                               AX_MIPI_RX_DEV_T *ptMipiRx, AX_SNS_ATTR_T *ptSnsAttr,
                               AX_SNS_CLK_ATTR_T *ptSnsClkAttr, AX_VIN_DEV_ATTR_T *pDevAttr)
{
    switch (eSnsType) {
    case SAMPLE_SNS_DUMMY:
        /* DUMMY fills only MIPI/sensor/Dev; clock attributes keep the caller's initial values */
        memcpy(ptMipiRx, &gDummyMipiRx, sizeof(AX_MIPI_RX_DEV_T));
        memcpy(ptSnsAttr, &gDummySnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(pDevAttr, &gDummyDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        break;
    case OMNIVISION_OS08A20:
    case SONY_IMX678:   /* 4-lane 4K, same default template as OS08A20; actual parameters are overridden by the ini */
        memcpy(ptMipiRx, &gOs08a20MipiRx, sizeof(AX_MIPI_RX_DEV_T));
        memcpy(ptSnsAttr, &gOs08a20SnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gOs08a20SnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gOs08a20DevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        break;
    case SMARTSENS_SC910GS:
        memcpy(ptMipiRx, &gSc910gsMipiRx, sizeof(AX_MIPI_RX_DEV_T));
        memcpy(ptSnsAttr, &gSc910gsSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gSc910gsSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gSc910gsDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        break;
    case SMARTSENS_SC410GS:
        memcpy(ptMipiRx, &gSc410gsMipiRx, sizeof(AX_MIPI_RX_DEV_T));
        memcpy(ptSnsAttr, &gSc410gsSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gSc410gsSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gSc410gsDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        break;
    case OMNIVISION_OS04A10_2LANE:
        memcpy(ptMipiRx, &gOs04a10Lane2MipiRx, sizeof(AX_MIPI_RX_DEV_T));
        memcpy(ptSnsAttr, &gOs04a10Lane2SnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gOs04a10SnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gOs04a10DevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        break;
    case OMNIVISION_OS04A10_DCG:
    case OMNIVISION_OS04A10_DCG_VS:
        memcpy(ptMipiRx, &gOs04a10MipiRx, sizeof(AX_MIPI_RX_DEV_T));
        memcpy(ptSnsAttr, &gOs04a10SnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gOs04a10SnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gOs04a10DevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        break;
    case OMNIVISION_OV48C40:
        memcpy(ptMipiRx, &gOv48c40MipiRx, sizeof(AX_MIPI_RX_DEV_T));
        memcpy(ptSnsAttr, &gOv48c40SnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gOv48c40SnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gOv48c40DevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        break;
    case SMARTSENS_SC450AI:
        memcpy(ptMipiRx, &gSc450aiMipiRx, sizeof(AX_MIPI_RX_DEV_T));
        memcpy(ptSnsAttr, &gSc450aiSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gSc450aiSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gSc450aiDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        break;
    case OMNIVISION_OG02C10:
        memcpy(ptMipiRx, &gOg02c10MipiRx, sizeof(AX_MIPI_RX_DEV_T));
        memcpy(ptSnsAttr, &gOg02c10SnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gOg02c10SnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gOg02c10DevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        break;
    default:
        /* Treat unregistered models as OS08A20 to avoid NULL pointers/zero resolution from missing configuration */
        memcpy(ptMipiRx, &gOs08a20MipiRx, sizeof(AX_MIPI_RX_DEV_T));
        memcpy(ptSnsAttr, &gOs08a20SnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gOs08a20SnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gOs08a20DevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        break;
    }

    return 0;
}


/**
 * @brief  Get default Pipe and channel configuration for a sensor model.
 * @param[in]  eSnsType   Sensor model.
 * @param[out] pPipeAttr  Pipe attributes.
 * @param[out] pChnAttr   Channel attribute array of at least 3 entries.
 * @param[out] pChnEnable Channel enable array of at least 3 entries.
 * @return 0 on success (always returns 0).
 * @note   Most models enable all 3 channels and OV48C40 enables only channel 0;
 *         the default branch falls back to the OS08A20 configuration.
 */
AX_S32 COMMON_VIN_GetPipeConfig(SAMPLE_SNS_TYPE_E eSnsType,
                               AX_VIN_PIPE_ATTR_T *pPipeAttr, AX_VIN_CHN_ATTR_T *pChnAttr, AX_BOOL *pChnEnable)
{
    switch (eSnsType) {
    case SAMPLE_SNS_DUMMY:
        memcpy(pPipeAttr, &gDummyPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gDummyChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(&pChnAttr[1], &gDummyChn1Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(&pChnAttr[2], &gDummyChn2Attr, sizeof(AX_VIN_CHN_ATTR_T));
        pChnEnable[0] = AX_TRUE;
        pChnEnable[1] = AX_TRUE;
        pChnEnable[2] = AX_TRUE;
        break;
    case OMNIVISION_OS08A20:
    case SONY_IMX678:   /* Single-pipe multi-channel default template; actual geometry is overridden by the ini */
        memcpy(pPipeAttr, &gOs08a20PipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOs08a20Chn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(&pChnAttr[1], &gOs08a20Chn1Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(&pChnAttr[2], &gOs08a20Chn2Attr, sizeof(AX_VIN_CHN_ATTR_T));
        pChnEnable[0] = AX_TRUE;
        pChnEnable[1] = AX_TRUE;
        pChnEnable[2] = AX_TRUE;
        break;
    case SMARTSENS_SC910GS:
        memcpy(pPipeAttr, &gSc910gsPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gSc910gsChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(&pChnAttr[1], &gSc910gsChn1Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(&pChnAttr[2], &gSc910gsChn2Attr, sizeof(AX_VIN_CHN_ATTR_T));
        pChnEnable[0] = AX_TRUE;
        pChnEnable[1] = AX_TRUE;
        pChnEnable[2] = AX_TRUE;

        break;
    case SMARTSENS_SC410GS:
        memcpy(pPipeAttr, &gSc410gsPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gSc410gsChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(&pChnAttr[1], &gSc410gsChn1Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(&pChnAttr[2], &gSc410gsChn2Attr, sizeof(AX_VIN_CHN_ATTR_T));
        pChnEnable[0] = AX_TRUE;
        pChnEnable[1] = AX_TRUE;
        pChnEnable[2] = AX_TRUE;

        break;
    case OMNIVISION_OS04A10_2LANE:
    case OMNIVISION_OS04A10_DCG:
    case OMNIVISION_OS04A10_DCG_VS:
        memcpy(pPipeAttr, &gOs04a10PipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOs04a10Chn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(&pChnAttr[1], &gOs04a10Chn1Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(&pChnAttr[2], &gOs04a10Chn2Attr, sizeof(AX_VIN_CHN_ATTR_T));
        pChnEnable[0] = AX_TRUE;
        pChnEnable[1] = AX_TRUE;
        pChnEnable[2] = AX_TRUE;
        break;
    case OMNIVISION_OV48C40:
        /* OV48C40 uses only channel 0; the other channels stay disabled */
        memcpy(pPipeAttr, &gOv48c40PipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOv48c40Chn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(&pChnAttr[1], &gOv48c40Chn1Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(&pChnAttr[2], &gOv48c40Chn2Attr, sizeof(AX_VIN_CHN_ATTR_T));
        pChnEnable[0] = AX_TRUE;
        pChnEnable[1] = AX_FALSE;
        pChnEnable[2] = AX_FALSE;
        break;
    case SMARTSENS_SC450AI:
        memcpy(pPipeAttr, &gSc450aiPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gSc450aiChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(&pChnAttr[1], &gSc450aiChn1Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(&pChnAttr[2], &gSc450aiChn2Attr, sizeof(AX_VIN_CHN_ATTR_T));
        pChnEnable[0] = AX_TRUE;
        pChnEnable[1] = AX_TRUE;
        pChnEnable[2] = AX_TRUE;
        break;
    case OMNIVISION_OG02C10:
        memcpy(pPipeAttr, &gOg02c10PipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOg02c10Chn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(&pChnAttr[1], &gOg02c10Chn1Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(&pChnAttr[2], &gOg02c10Chn2Attr, sizeof(AX_VIN_CHN_ATTR_T));
        pChnEnable[0] = AX_TRUE;
        pChnEnable[1] = AX_TRUE;
        pChnEnable[2] = AX_TRUE;
        break;
    default:
        memcpy(pPipeAttr, &gOs08a20PipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOs08a20Chn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(&pChnAttr[1], &gOs08a20Chn1Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(&pChnAttr[2], &gOs08a20Chn2Attr, sizeof(AX_VIN_CHN_ATTR_T));
        pChnEnable[0] = AX_TRUE;
        pChnEnable[1] = AX_TRUE;
        pChnEnable[2] = AX_TRUE;

        break;
    }

    return 0;
}

/**
 * @brief  Configure and start MIPI Rx: SetAttr -> Reset -> Start.
 * @param[in] nRxDev   MIPI Rx device ID.
 * @param[in] ptMipiRx MIPI attributes.
 * @return 0 on success; -1 if any step fails.
 * @note   The lane combo is hard-coded to AX_LANE_COMBO_MODE_4, tied to the current 4lane board wiring;
 *         changing the board or lane count requires updating this too, otherwise MIPI does not start.
 */
AX_S32 COMMON_VIN_StartMipi(AX_U8 nRxDev, AX_MIPI_RX_DEV_T *ptMipiRx)
{
    AX_S32 nRet = 0;
    AX_MIPI_RX_DEV_T  tMipiRx = {0};

    if (nRxDev >= COMMON_VIN_MAX_RX_DEV) {
        COMM_VIN_PRT("invalid rx dev %u.\n", nRxDev);
        return -1;
    }
    /* The RX is already configured by an earlier camera: SetAttr/Reset would interrupt its stream. */
    if (0 != gRxRefCnt[nRxDev]) {
        gRxRefCnt[nRxDev]++;
        return 0;
    }

    /* Copy first so the caller's structure is not passed to the driver directly (input stays read-only) */
    memcpy(&tMipiRx, ptMipiRx, sizeof(AX_MIPI_RX_DEV_T));
    AX_MIPI_RX_SetLaneCombo(AX_LANE_COMBO_MODE_4);

    nRet = AX_MIPI_RX_SetAttr(nRxDev, &tMipiRx);
    if (0 != nRet) {
        COMM_VIN_PRT("AX_MIPI_RX_SetAttr failed, ret=0x%x.\n", nRet);
        return -1;
    }

    nRet = AX_MIPI_RX_Reset(nRxDev);
    if (0 != nRet) {
        COMM_VIN_PRT("AX_MIPI_RX_Reset, ret=0x%x.\n", nRet);
        return -1;
    }

    nRet = AX_MIPI_RX_Start(nRxDev);
    if (0 != nRet) {
        COMM_VIN_PRT("AX_MIPI_RX_Start failed, ret=0x%x.\n", nRet);
        return -1;
    }

    gRxRefCnt[nRxDev] = 1;
    return 0;
}

/**
 * @brief  Stop MIPI Rx.
 * @param[in] nRxDev MIPI Rx device ID.
 * @return 0 always; Stop failures are only logged.
 * @note   Returning 0 lets the teardown flow finish so one MIPI failure does not block later resource release.
 */
AX_S32 COMMON_VIN_StopMipi(AX_U8 nRxDev)
{
    AX_S32 axRet;

    if (nRxDev >= COMMON_VIN_MAX_RX_DEV || 0 == gRxRefCnt[nRxDev]) {
        return 0;
    }
    if (--gRxRefCnt[nRxDev] > 0) {
        return 0;
    }

    axRet = AX_MIPI_RX_Stop(nRxDev);
    if (0 != axRet) {
        COMM_VIN_PRT("AX_MIPI_RX_Stop failed, ret=0x%x.\n", axRet);
    }

    return 0;
}

/**
 * @brief  Get default external sync/flash light configuration for a sensor model.
 * @param[in]  eSnsType         Sensor model.
 * @param[out] ptSensorVts      Sensor VTS.
 * @param[out] ptPowerAttr      Power sync attributes.
 * @param[out] ptVsyncAttr      VSync attributes.
 * @param[out] ptHsyncAttr      HSync attributes.
 * @param[out] ptLightSyncInfo  Light source sync info.
 * @param[out] ptSnapStrobeAttr Strobe timing.
 * @param[out] ptSnapFlashAttr  Flash timing.
 * @return 0 on success (always returns 0).
 * @note   DUMMY fills nothing; OS08A20 reuses the SC910GS sync parameters, a sample simplification;
 *         SC410GS VTS is cleared, meaning VTS sync is not used.
 */
AX_S32 COMMON_VIN_GetOutsideConfig(SAMPLE_SNS_TYPE_E eSnsType, AX_VIN_SENSOR_VTS_T *ptSensorVts, AX_VIN_POWER_SYNC_ATTR_T *ptPowerAttr,
                                   AX_VIN_SYNC_SIGNAL_ATTR_T *ptVsyncAttr, AX_VIN_SYNC_SIGNAL_ATTR_T *ptHsyncAttr,
                                   AX_VIN_LIGHT_SYNC_INFO_T *ptLightSyncInfo, AX_VIN_STROBE_LIGHT_TIMING_ATTR_T *ptSnapStrobeAttr,
                                   AX_VIN_FLASH_LIGHT_TIMING_ATTR_T *ptSnapFlashAttr)
{
    switch (eSnsType) {
    case SAMPLE_SNS_DUMMY:
        /* The virtual sensor needs no external sync; outputs keep the caller's initial values */
        break;
    case OMNIVISION_OS08A20:
    case SONY_IMX678:   /* External sync parameters also reuse the SC910GS template */
        /* Reuse SC910GS sync parameters (existing sample practice; verify against the actual hardware) */
        memcpy(ptPowerAttr, &gSc910gsPowerAttr, sizeof(AX_VIN_POWER_SYNC_ATTR_T));
        memcpy(ptSensorVts, &gSc910gsSensorVts, sizeof(AX_VIN_SENSOR_VTS_T));
        memcpy(ptVsyncAttr, &gSc910gsVsyncAttr, sizeof(AX_VIN_SYNC_SIGNAL_ATTR_T));
        memcpy(ptHsyncAttr, &gSc910gsHsyncAttr, sizeof(AX_VIN_SYNC_SIGNAL_ATTR_T));
        memcpy(ptLightSyncInfo, &gSc910gsLightSyncInfo, sizeof(AX_VIN_LIGHT_SYNC_INFO_T));
        memcpy(ptSnapStrobeAttr, &gSc910gsSnapStrobeAttr, sizeof(AX_VIN_STROBE_LIGHT_TIMING_ATTR_T));
        memcpy(ptSnapFlashAttr, &gSc910gsSnapFlashAttr, sizeof(AX_VIN_FLASH_LIGHT_TIMING_ATTR_T));
        break;
    case SMARTSENS_SC910GS:
        memcpy(ptPowerAttr, &gSc910gsPowerAttr, sizeof(AX_VIN_POWER_SYNC_ATTR_T));
        memcpy(ptSensorVts, &gSc910gsSensorVts, sizeof(AX_VIN_SENSOR_VTS_T));
        memcpy(ptVsyncAttr, &gSc910gsVsyncAttr, sizeof(AX_VIN_SYNC_SIGNAL_ATTR_T));
        memcpy(ptHsyncAttr, &gSc910gsHsyncAttr, sizeof(AX_VIN_SYNC_SIGNAL_ATTR_T));
        memcpy(ptLightSyncInfo, &gSc910gsLightSyncInfo, sizeof(AX_VIN_LIGHT_SYNC_INFO_T));
        memcpy(ptSnapStrobeAttr, &gSc910gsSnapStrobeAttr, sizeof(AX_VIN_STROBE_LIGHT_TIMING_ATTR_T));
        memcpy(ptSnapFlashAttr, &gSc910gsSnapFlashAttr, sizeof(AX_VIN_FLASH_LIGHT_TIMING_ATTR_T));
        break;
    case SMARTSENS_SC410GS:
        memcpy(ptPowerAttr, &gSc410gsPowerAttr, sizeof(AX_VIN_POWER_SYNC_ATTR_T));
        /* SC410GS does not use VTS sync; VTS is cleared */
        memset(ptSensorVts, 0, sizeof(AX_VIN_SENSOR_VTS_T));
        memcpy(ptVsyncAttr, &gSc410gsVsyncAttr, sizeof(AX_VIN_SYNC_SIGNAL_ATTR_T));
        memcpy(ptHsyncAttr, &gSc410gsHsyncAttr, sizeof(AX_VIN_SYNC_SIGNAL_ATTR_T));
        memcpy(ptLightSyncInfo, &gSc410gsLightSyncInfo, sizeof(AX_VIN_LIGHT_SYNC_INFO_T));
        memcpy(ptSnapStrobeAttr, &gSc410gsSnapStrobeAttr, sizeof(AX_VIN_STROBE_LIGHT_TIMING_ATTR_T));
        memcpy(ptSnapFlashAttr, &gSc410gsSnapFlashAttr, sizeof(AX_VIN_FLASH_LIGHT_TIMING_ATTR_T));
        break;
    default:
        memcpy(ptPowerAttr, &gSc910gsPowerAttr, sizeof(AX_VIN_POWER_SYNC_ATTR_T));
        memcpy(ptSensorVts, &gSc910gsSensorVts, sizeof(AX_VIN_SENSOR_VTS_T));
        memcpy(ptVsyncAttr, &gSc910gsVsyncAttr, sizeof(AX_VIN_SYNC_SIGNAL_ATTR_T));
        memcpy(ptHsyncAttr, &gSc910gsHsyncAttr, sizeof(AX_VIN_SYNC_SIGNAL_ATTR_T));
        memcpy(ptLightSyncInfo, &gSc910gsLightSyncInfo, sizeof(AX_VIN_LIGHT_SYNC_INFO_T));
        memcpy(ptSnapStrobeAttr, &gSc910gsSnapStrobeAttr, sizeof(AX_VIN_STROBE_LIGHT_TIMING_ATTR_T));
        memcpy(ptSnapFlashAttr, &gSc910gsSnapFlashAttr, sizeof(AX_VIN_FLASH_LIGHT_TIMING_ATTR_T));
        break;
    }

    return 0;
}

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
 * @note   Order: power sync -> light source sync -> VSync -> HSync -> strobe -> flash,
 *         each step depends on the previous one; returns on failure and already-configured parts are not rolled back.
 */
AX_S32 COMMON_VIN_StartOutsideDev(AX_U8 devId, AX_VIN_POWER_SYNC_ATTR_T *ptSyncPowerAttr,
                                  AX_VIN_SYNC_SIGNAL_ATTR_T *ptVsyncAttr, AX_VIN_SYNC_SIGNAL_ATTR_T *ptHsyncAttr,
                                  AX_VIN_LIGHT_SYNC_INFO_T *ptLightSyncInfo, AX_VIN_STROBE_LIGHT_TIMING_ATTR_T *ptSnapStrobeAttr,
                                  AX_VIN_FLASH_LIGHT_TIMING_ATTR_T *ptSnapFlashAttr)
{
    AX_S32 axRet;

    axRet = AX_VIN_SetSyncPowerAttr(devId, ptSyncPowerAttr);
    if (0 != axRet) {
        COMM_VIN_PRT("AX_VIN_SetSyncTriggerMode failed, nRet=0x%x.\n", axRet);
        return -1;
    }

    axRet = AX_VIN_SetLightSyncInfo(devId, ptLightSyncInfo);
    if (0 != axRet) {
        COMM_VIN_PRT("AX_VIN_SetLightSyncInfo failed, nRet=0x%x.\n", axRet);
        return -1;
    }

    axRet = AX_VIN_SetVSyncAttr(devId, ptVsyncAttr);
    if (0 != axRet) {
        COMM_VIN_PRT("AX_VIN_SetVSyncAttr failed, nRet=0x%x.\n", axRet);
        return -1;
    }

    axRet = AX_VIN_EnableVSync(devId);
    if (0 != axRet) {
        COMM_VIN_PRT("AX_VIN_EnableVSync failed, nRet=0x%x.\n", axRet);
        return -1;
    }

    axRet = AX_VIN_SetHSyncAttr(devId, ptHsyncAttr);
    if (0 != axRet) {
        COMM_VIN_PRT("AX_VIN_SetHSyncAttr failed, nRet=0x%x.\n", axRet);
        return -1;
    }

    axRet = AX_VIN_EnableHSync(devId);
    if (0 != axRet) {
        COMM_VIN_PRT("AX_VIN_EnableHSync failed, nRet=0x%x.\n", axRet);
        return -1;
    }

    axRet = AX_VIN_SetStrobeTimingAttr(devId, LIGHT_STROBE, ptSnapStrobeAttr);
    if (0 != axRet) {
        COMM_VIN_PRT("AX_VIN_SetStrobeTimingAttr failed, nRet=0x%x.\n", axRet);
        return -1;
    }

    axRet = AX_VIN_EnableStrobe(devId, LIGHT_STROBE);
    if (0 != axRet) {
        COMM_VIN_PRT("AX_VIN_EnableStrobe failed, nRet=0x%x.\n", axRet);
        return -1;
    }

    axRet = AX_VIN_SetFlashTimingAttr(devId, LIGHT_FLASH, ptSnapFlashAttr);
    if (0 != axRet) {
        COMM_VIN_PRT("AX_VIN_SetFlashTimingAttr failed, nRet=0x%x.\n", axRet);
        return -1;
    }

    return 0;
}

/**
 * @brief  Stop external sync and flash light output for a Dev.
 * @param[in] devId VIN Dev ID.
 * @return 0 on success; -1 if any step fails.
 * @note   Teardown order is VSync -> HSync -> strobe; flash timing has no corresponding Disable interface,
 *         and becomes invalid when the Dev is destroyed.
 */
AX_S32 COMMON_VIN_StopOutsideDev(AX_U8 devId)
{
    AX_S32 axRet;

    axRet = AX_VIN_DisableVSync(devId);
    if (0 != axRet) {
        COMM_VIN_PRT("AX_VIN_EnableVSync failed, nRet=0x%x.\n", axRet);
        return -1;
    }

    axRet = AX_VIN_DisableHSync(devId);
    if (0 != axRet) {
        COMM_VIN_PRT("AX_VIN_EnableHSync failed, nRet=0x%x.\n", axRet);
        return -1;
    }

    axRet = AX_VIN_DisableStrobe(devId, LIGHT_STROBE);
    if (0 != axRet) {
        COMM_VIN_PRT("AX_VIN_EnableStrobe failed, nRet=0x%x.\n", axRet);
        return -1;
    }

    return 0;
}

/**
 * @brief  Enable the Dev; in OFFLINE mode first enable the Dev dump queue.
 * @param[in] devId      VIN Dev ID.
 * @param[in] bEnableDev Whether to enable the Dev.
 * @param[in] pDevAttr   Dev attributes, used only to check for OFFLINE.
 * @return 0 on success; -1 if setting the dump attribute or enabling fails.
 * @note   In OFFLINE mode software must fetch frames itself; dump depth 1 caches only the latest frame;
 *         when bEnableDev is false the whole function returns success immediately, for the loadraw external injection case.
 */
AX_S32 COMMON_VIN_StartDev(AX_U8 devId, AX_BOOL bEnableDev, AX_VIN_DEV_ATTR_T *pDevAttr)
{
    AX_S32 nRet = 0;
    AX_VIN_DUMP_ATTR_T  tDumpAttr = {0};

    if (bEnableDev) {
        /* Offline mode has no hardware passthrough, so dump must be enabled for GetDevFrame to fetch frames */
        if (AX_VIN_DEV_OFFLINE == pDevAttr->eDevMode) {
            tDumpAttr.bEnable = AX_TRUE;
            tDumpAttr.nDepth = 1;
            nRet = AX_VIN_SetDevDumpAttr(devId, AX_VIN_DUMP_QUEUE_TYPE_DEV, &tDumpAttr);
            if (0 != nRet) {
                COMM_VIN_PRT(" AX_VIN_SetDevDumpAttr failed, ret=0x%x.\n", nRet);
                return -1;
            }
        }

        nRet = AX_VIN_EnableDev(devId);
        if (0 != nRet) {
            COMM_VIN_PRT("AX_VIN_EnableDev failed, ret=0x%x.\n", nRet);
            return -1;
        }
    }

    return 0;
}

/**
 * @brief  Disable the Dev and turn off dump.
 * @param[in] devId      VIN Dev ID.
 * @param[in] bEnableDev Must match the value used in StartDev.
 * @return 0 always; internal failures are only logged.
 * @note   Calls GetDevAttr first and then checks the mode: the caller does not pass Dev attributes again,
 *         but the Dev must still exist (not yet destroyed).
 */
AX_S32 COMMON_VIN_StopDev(AX_U8 devId, AX_BOOL bEnableDev)
{
    AX_S32 axRet;
    AX_VIN_DEV_ATTR_T tDevAttr = {0};
    AX_VIN_DUMP_ATTR_T tDumpAttr = {0};

    /* Fetch the attributes first; they are needed later to check for OFFLINE */
    AX_VIN_GetDevAttr(devId, &tDevAttr);

    if (bEnableDev) {
        /* Disable the Dev before the dump so no frames are written to the queue during teardown */
        axRet = AX_VIN_DisableDev(devId);
        if (0 != axRet) {
            COMM_VIN_PRT("AX_VIN_DisableDev failed, devId=%d, ret=0x%x.\n", devId, axRet);
        }

        if (AX_VIN_DEV_OFFLINE == tDevAttr.eDevMode) {
            tDumpAttr.bEnable = AX_FALSE;
            axRet = AX_VIN_SetDevDumpAttr(devId, AX_VIN_DUMP_QUEUE_TYPE_DEV, &tDumpAttr);
            if (0 != axRet) {
                COMM_VIN_PRT(" AX_VIN_SetSnsDumpAttr failed, ret=0x%x.\n", axRet);
            }
        }

    }

    return 0;
}

/**
 * @brief  Create a Dev, then set attributes, bind Pipes and bind MIPI in order.
 * @param[in] devId           VIN Dev ID.
 * @param[in] nRxDev          MIPI Rx ID to bind.
 * @param[in] pDevAttr        Dev attributes.
 * @param[in] ptDevBindPipe   Binding relationship between Dev and Pipes.
 * @param[in] ptDevFrmIntAttr Early frame interrupt report attributes.
 * @return 0 on success; -1 if any step fails.
 * @note   Early frame interrupt reporting is applied only when eDevWorkMode > 1MULTIPLEX,
 *         because the feature is meaningless in single-stream multiplex mode.
 */
AX_S32 COMMON_VIN_CreateDev(AX_U8 devId, AX_U32 nRxDev, AX_VIN_DEV_ATTR_T *pDevAttr,
                            AX_VIN_DEV_BIND_PIPE_T *ptDevBindPipe, AX_FRAME_INTERRUPT_ATTR_T *ptDevFrmIntAttr)
{
    AX_S32 nRet = 0;

    nRet = AX_VIN_CreateDev(devId, pDevAttr);
    if (0 != nRet) {
        COMM_VIN_PRT("AX_VIN_CreateDev failed, ret=0x%x.\n", nRet);
        return -1;
    }

    nRet = AX_VIN_SetDevAttr(devId, pDevAttr);
    if (0 != nRet) {
        COMM_VIN_PRT("AX_VIN_CreateDev failed, ret=0x%x.\n", nRet);
        return -1;
    }

    nRet = AX_VIN_SetDevBindPipe(devId, ptDevBindPipe);
    if (0 != nRet) {
        COMM_VIN_PRT("AX_VIN_SetDevBindPipe failed, ret=0x%x\n", nRet);
        return -1;
    }

    nRet = AX_VIN_SetDevBindMipi(devId, nRxDev);
    if (0 != nRet) {
        COMM_VIN_PRT("AX_VIN_SetDevBindMipi failed, ret=0x%x\n", nRet);
        return -1;
    }

    /* Early frame interrupt reporting is needed only in multiplex mode */
    if (AX_VIN_DEV_WORK_MODE_1MULTIPLEX < pDevAttr->eDevWorkMode) {
        nRet = AX_VIN_SetDevFrameInterruptAttr(devId, ptDevFrmIntAttr);
        if (0 != nRet) {
            COMM_VIN_PRT("AX_VIN_SetDevFrameInterruptAttr failed, ret=0x%x\n", nRet);
            return -1;
        }
    }

    return 0;
}

/**
 * @brief  Create a Dev without binding MIPI (for externally injected frames).
 * @param[in] devId           VIN Dev ID.
 * @param[in] pDevAttr        Dev attributes.
 * @param[in] ptDevBindPipe   Binding relationship between Dev and Pipes.
 * @param[in] ptDevFrmIntAttr Early frame interrupt report attributes.
 * @return 0 on success; -1 if any step fails.
 * @note   Compared with COMMON_VIN_CreateDev, AX_VIN_SetDevBindMipi is omitted,
 *         so the Dev takes no data from any MIPI channel and frames must be fed by software.
 */
AX_S32 COMMON_VIN_CreateDevWithoutBindMipi(AX_U8 devId, AX_VIN_DEV_ATTR_T *pDevAttr,
                                           AX_VIN_DEV_BIND_PIPE_T *ptDevBindPipe, AX_FRAME_INTERRUPT_ATTR_T *ptDevFrmIntAttr)
{
    AX_S32 nRet = 0;

    nRet = AX_VIN_CreateDev(devId, pDevAttr);
    if (0 != nRet) {
        COMM_VIN_PRT("AX_VIN_CreateDev failed, ret=0x%x.\n", nRet);
        return -1;
    }

    nRet = AX_VIN_SetDevAttr(devId, pDevAttr);
    if (0 != nRet) {
        COMM_VIN_PRT("AX_VIN_CreateDev failed, ret=0x%x.\n", nRet);
        return -1;
    }

    nRet = AX_VIN_SetDevBindPipe(devId, ptDevBindPipe);
    if (0 != nRet) {
        COMM_VIN_PRT("AX_VIN_SetDevBindPipe failed, ret=0x%x\n", nRet);
        return -1;
    }

    /* Same as CreateDev: early frame interrupt reporting is needed only in multiplex mode */
    if (AX_VIN_DEV_WORK_MODE_1MULTIPLEX < pDevAttr->eDevWorkMode) {
        nRet = AX_VIN_SetDevFrameInterruptAttr(devId, ptDevFrmIntAttr);
        if (0 != nRet) {
            COMM_VIN_PRT("AX_VIN_SetDevFrameInterruptAttr failed, ret=0x%x\n", nRet);
            return -1;
        }
    }

    return 0;
}

/**
 * @brief  Destroy the Dev.
 * @param[in] devId VIN Dev ID.
 * @return 0 always; Destroy failures are only logged.
 * @note   Returning 0 keeps a single Dev failure from interrupting the teardown flow.
 */
AX_S32 COMMON_VIN_DestroyDev(AX_U8 devId)
{
    AX_S32 axRet;

    axRet = AX_VIN_DestroyDev(devId);
    if (0 != axRet) {
        COMM_VIN_PRT("AX_VIN_DestroyDev failed, devId=%d, ret=0x%x.\n", devId, axRet);
    }

    return 0;
}

/**
 * @brief  Create a Pipe, set its attributes and configure the frame source per work mode.
 * @param[in] eSysMode      VIN system mode.
 * @param[in] nPipeId       Pipe ID.
 * @param[in] pPipeAttr     Pipe attributes.
 * @param[in] eFrameSrcType Frame source type.
 * @return 0 on success; -1 if CreatePipe or SetPipeAttr fails.
 * @note   - In LOADRAW mode the frame source is forced to USER and eFrameSrcType is ignored;
 *         - MODE0 maps to the IFE node, MODE1 to the ITP node, and MODE2 configures all three nodes;
 *         - A SetPipeFrameSource failure is only printed and does not affect the return value, a lenient sample policy.
 */
AX_S32 COMMON_VIN_SetPipeAttr(COMMON_VIN_MODE_E eSysMode, AX_U8 nPipeId, AX_VIN_PIPE_ATTR_T *pPipeAttr,
                              AX_VIN_FRAME_SOURCE_TYPE_E eFrameSrcType)
{
    AX_S32 axRet;

    axRet = AX_VIN_CreatePipe(nPipeId, pPipeAttr);
    if (0 != axRet) {
        COMM_VIN_PRT("AX_VIN_CreatePipe failed, ret=0x%x.\n", axRet);
        return -1;
    }

    axRet = AX_VIN_SetPipeAttr(nPipeId, pPipeAttr);
    if (0 != axRet) {
        COMM_VIN_PRT("AX_VI_SetPipeAttr failed, nRet = 0x%x.\n", axRet);
        return -1;
    }

    if (COMMON_VIN_LOADRAW == eSysMode) {
        /* In raw feed mode frames come from user space, so the frame source must be USER */
        if (pPipeAttr->ePipeWorkMode == AX_VIN_PIPE_NORMAL_MODE0) {
            axRet = AX_VIN_SetPipeFrameSource(nPipeId, AX_VIN_FRAME_SOURCE_ID_IFE, AX_VIN_FRAME_SOURCE_TYPE_USER);
            if (axRet)
                COMM_VIN_PRT("pipe frame source set failed....\n");
        } else if (pPipeAttr->ePipeWorkMode == AX_VIN_PIPE_NORMAL_MODE1) {
            axRet = AX_VIN_SetPipeFrameSource(nPipeId, AX_VIN_FRAME_SOURCE_ID_ITP, AX_VIN_FRAME_SOURCE_TYPE_USER);
            if (axRet)
                COMM_VIN_PRT("pipe frame source set failed....\n");
        }
    } else {
        /* In normal mode configure the frame source as requested; MODE2 requires setting the IFE/ITP/AINR nodes */
        if (pPipeAttr->ePipeWorkMode == AX_VIN_PIPE_NORMAL_MODE0) {
            axRet = AX_VIN_SetPipeFrameSource(nPipeId, AX_VIN_FRAME_SOURCE_ID_IFE, eFrameSrcType);
            if (axRet)
                COMM_VIN_PRT("pipe frame source set failed....\n");
        } else if (pPipeAttr->ePipeWorkMode == AX_VIN_PIPE_NORMAL_MODE1) {
            axRet = AX_VIN_SetPipeFrameSource(nPipeId, AX_VIN_FRAME_SOURCE_ID_ITP, eFrameSrcType);
            if (axRet)
                COMM_VIN_PRT("pipe frame source set failed....\n");
        } else if (pPipeAttr->ePipeWorkMode == AX_VIN_PIPE_NORMAL_MODE2) {
            axRet = AX_VIN_SetPipeFrameSource(nPipeId, AX_VIN_FRAME_SOURCE_ID_IFE, eFrameSrcType);
            if (axRet)
                COMM_VIN_PRT("pipe frame source set failed....\n");

            axRet = AX_VIN_SetPipeFrameSource(nPipeId, AX_VIN_FRAME_SOURCE_ID_ITP, eFrameSrcType);
            if (axRet)
                COMM_VIN_PRT("pipe frame source set failed....\n");

            axRet = AX_VIN_SetPipeFrameSource(nPipeId, AX_VIN_FRAME_SOURCE_ID_AINR, eFrameSrcType);
            if (axRet)
                COMM_VIN_PRT("pipe frame source set failed....\n");
        }
    }
    return 0;
}

/**
 * @brief  Configure and enable each channel under a Pipe according to the enable array.
 * @param[in] pipe       Pipe ID.
 * @param[in] ptChnAttr  Channel attribute array.
 * @param[in] pbChnEnable Channel enable array.
 * @return 0 on success; -1 if setting or enabling an enabled channel fails.
 * @note   Only channels with a true enable flag are handled; SetChnAttr and EnableChn must be paired and in this order.
 */
AX_S32 COMMON_VIN_StartChn(AX_U8 pipe, AX_VIN_CHN_ATTR_T *ptChnAttr, AX_BOOL *pbChnEnable)
{
    AX_S32 nRet = 0;
    AX_S32 chn = 0;

    for (chn = 0; chn < AX_VIN_CHN_ID_MAX; chn++) {
        if (pbChnEnable[chn]) {
            nRet = AX_VIN_SetChnAttr(pipe, chn, &ptChnAttr[chn]);
            if (0 != nRet) {
                COMM_VIN_PRT("AX_VIN_SetChnAttr failed, nRet=0x%x.\n", nRet);
                return -1;
            }

            nRet = AX_VIN_EnableChn(pipe, chn);
            if (0 != nRet) {
                COMM_VIN_PRT("AX_VIN_EnableChn failed, nRet=0x%x.\n", nRet);
                return -1;
            }
        }
    }

    return 0;
}

/**
 * @brief  Disable all channels under a Pipe.
 * @param[in] pipe Pipe ID.
 * @return 0 on success; -1 if disabling a channel fails.
 * @note   Channel enable state is not distinguished, and disabled channels may return an error;
 *         the current implementation returns at the first error, and the caller usually ignores the return value and continues releasing.
 */
AX_S32 COMMON_VIN_StopChn(AX_U8 pipe)
{
    AX_S32 nRet = 0;
    AX_S32 chn = 0;

    for (chn = 0; chn < AX_VIN_CHN_ID_MAX; chn++) {
        nRet = AX_VIN_DisableChn(pipe, chn);
        if (0 != nRet) {
            COMM_VIN_PRT("AX_VIN_DisableChn failed, nRet=0x%x.\n", nRet);
            return -1;
        }
    }

    return 0;
}
