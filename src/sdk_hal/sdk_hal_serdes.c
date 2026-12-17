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
 * @file    sdk_hal_serdes.c
 * @brief   L3 SDK adaptation layer - SerDes lifecycle wrapper implementation.
 *
 * PLAT_HAS_SERDES and the ax_serdes types are confined to this file. Platforms without the
 * component compile the stubs at the bottom, so L2 can call the API unconditionally.
 */
#include <string.h>
#include "platform.h"
#include "sdk_hal_serdes.h"

#if PLAT_HAS_SERDES

#include "ax_serdes.h"

static APP_S32 sdk_hal_serdes_check_ret(APP_S32 s32Ret)
{
    return (0 == s32Ret) ? APP_SUCCESS : APP_ERR_INIT_FAILED;
}

static APP_VOID sdk_hal_serdes_info_from_ax(const AX_SERDES_INFO_T *pstAx,
                                            SDK_HAL_SERDES_INFO_S *pstInfo)
{
    APP_U32 i;

    memset(pstInfo, 0, sizeof(*pstInfo));
    pstInfo->u32ApiVersion    = pstAx->nApiVersion;
    pstInfo->u8Count          = pstAx->nCount;
    pstInfo->u8I2cBus         = pstAx->nI2cBus;
    pstInfo->u8RxDev          = pstAx->nRxDev;
    pstInfo->u8OutputLanes    = pstAx->nOutputLanes;
    pstInfo->u32OutputMbps    = pstAx->nOutputMbps;
    for (i = 0; i < 8; i++) {
        pstInfo->as8DataLaneMap[i] = pstAx->nDataLaneMap[i];
    }
    for (i = 0; i < 2; i++) {
        pstInfo->as8ClockLaneMap[i] = pstAx->nClockLaneMap[i];
    }
    pstInfo->u8DataType       = pstAx->nDataType;
    pstInfo->u8LockedMask     = pstAx->nLockedMask;
    pstInfo->u8ConfiguredMask = pstAx->nConfiguredMask;
    switch (pstAx->eLinkState) {
    case AX_SERDES_LINK_STATE_PARTIAL:
        pstInfo->eLinkState = SDK_HAL_SERDES_LINK_STATE_PARTIAL;
        break;
    case AX_SERDES_LINK_STATE_ALL:
        pstInfo->eLinkState = SDK_HAL_SERDES_LINK_STATE_ALL;
        break;
    default:
        pstInfo->eLinkState = SDK_HAL_SERDES_LINK_STATE_NONE;
        break;
    }
    for (i = 0; i < sizeof(pstInfo->au8Reserved); i++) {
        pstInfo->au8Reserved[i] = pstAx->reserved[i];
    }
}

static APP_VOID sdk_hal_serdes_link_from_ax(const AX_SERDES_LINK_INFO_T *pstAx,
                                            SDK_HAL_SERDES_LINK_INFO_S *pstInfo)
{
    pstInfo->u32LinkId    = pstAx->nLinkId;
    pstInfo->u8I2cBus     = pstAx->nI2cBus;
    pstInfo->u8SensorAddr = pstAx->nSensorAddr;
    pstInfo->u8Vc         = pstAx->nVc;
    pstInfo->u8DataType   = pstAx->nDataType;
}

APP_S32 sdk_hal_serdes_open(APP_U32 u32BoardId, SDK_HAL_SERDES_HANDLE *pHandle)
{
    AX_SERDES_HANDLE *pstAx = NULL;
    APP_S32 s32Ret;

    SAMPLE_CHECK((!pHandle), APP_ERR_POINTER_INVALID);
    *pHandle = NULL;

    s32Ret = AX_SERDES_Open(u32BoardId, &pstAx);
    if (0 != s32Ret) {
        return APP_ERR_INIT_FAILED;
    }
    *pHandle = (SDK_HAL_SERDES_HANDLE)pstAx;
    return APP_SUCCESS;
}

APP_S32 sdk_hal_serdes_get_info(SDK_HAL_SERDES_HANDLE hHandle, SDK_HAL_SERDES_INFO_S *pInfo)
{
    AX_SERDES_INFO_T stAx;
    APP_S32 s32Ret;

    SAMPLE_CHECK((!hHandle || !pInfo), APP_ERR_POINTER_INVALID);

    memset(&stAx, 0, sizeof(stAx));
    s32Ret = sdk_hal_serdes_check_ret(AX_SERDES_GetInfo((AX_SERDES_HANDLE *)hHandle, &stAx));
    if (APP_SUCCESS != s32Ret) {
        return s32Ret;
    }
    sdk_hal_serdes_info_from_ax(&stAx, pInfo);
    return APP_SUCCESS;
}

APP_S32 sdk_hal_serdes_get_link_info(SDK_HAL_SERDES_HANDLE hHandle, APP_U32 u32Index,
                                    SDK_HAL_SERDES_LINK_INFO_S *pInfo)
{
    AX_SERDES_LINK_INFO_T stAx;
    APP_S32 s32Ret;

    SAMPLE_CHECK((!hHandle || !pInfo), APP_ERR_POINTER_INVALID);

    memset(&stAx, 0, sizeof(stAx));
    s32Ret = sdk_hal_serdes_check_ret(AX_SERDES_GetLinkInfo((AX_SERDES_HANDLE *)hHandle, u32Index, &stAx));
    if (APP_SUCCESS != s32Ret) {
        return s32Ret;
    }
    sdk_hal_serdes_link_from_ax(&stAx, pInfo);
    return APP_SUCCESS;
}

APP_S32 sdk_hal_serdes_start(SDK_HAL_SERDES_HANDLE hHandle)
{
    SAMPLE_CHECK((!hHandle), APP_ERR_POINTER_INVALID);
    return sdk_hal_serdes_check_ret(AX_SERDES_Start((AX_SERDES_HANDLE *)hHandle));
}

APP_S32 sdk_hal_serdes_stop(SDK_HAL_SERDES_HANDLE hHandle)
{
    SAMPLE_CHECK((!hHandle), APP_ERR_POINTER_INVALID);
    return sdk_hal_serdes_check_ret(AX_SERDES_Stop((AX_SERDES_HANDLE *)hHandle));
}

APP_S32 sdk_hal_serdes_close(SDK_HAL_SERDES_HANDLE *pHandle)
{
    AX_SERDES_HANDLE *pstAx = NULL;
    APP_S32 s32Ret;

    SAMPLE_CHECK((!pHandle), APP_ERR_POINTER_INVALID);
    if (!*pHandle) {
        return APP_SUCCESS;
    }

    pstAx = (AX_SERDES_HANDLE *)(*pHandle);
    s32Ret = sdk_hal_serdes_check_ret(AX_SERDES_Close(&pstAx));
    *pHandle = NULL;
    return s32Ret;
}

#else /* !PLAT_HAS_SERDES */

APP_S32 sdk_hal_serdes_open(APP_U32 u32BoardId, SDK_HAL_SERDES_HANDLE *pHandle)
{
    (void)u32BoardId;
    SAMPLE_CHECK((!pHandle), APP_ERR_POINTER_INVALID);
    *pHandle = NULL;
    return APP_ERR_NOT_SUPPORT;
}

APP_S32 sdk_hal_serdes_get_info(SDK_HAL_SERDES_HANDLE hHandle, SDK_HAL_SERDES_INFO_S *pInfo)
{
    (void)hHandle;
    (void)pInfo;
    return APP_ERR_NOT_SUPPORT;
}

APP_S32 sdk_hal_serdes_get_link_info(SDK_HAL_SERDES_HANDLE hHandle, APP_U32 u32Index,
                                    SDK_HAL_SERDES_LINK_INFO_S *pInfo)
{
    (void)hHandle;
    (void)u32Index;
    (void)pInfo;
    return APP_ERR_NOT_SUPPORT;
}

APP_S32 sdk_hal_serdes_start(SDK_HAL_SERDES_HANDLE hHandle)
{
    (void)hHandle;
    return APP_SUCCESS;
}

APP_S32 sdk_hal_serdes_stop(SDK_HAL_SERDES_HANDLE hHandle)
{
    (void)hHandle;
    return APP_SUCCESS;
}

APP_S32 sdk_hal_serdes_close(SDK_HAL_SERDES_HANDLE *pHandle)
{
    SAMPLE_CHECK((!pHandle), APP_ERR_POINTER_INVALID);
    *pHandle = NULL;
    return APP_SUCCESS;
}

#endif /* PLAT_HAS_SERDES */
