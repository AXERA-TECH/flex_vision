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
 * @file    com_hw_map.c
 * @brief   Implementation of the ini-driven board hardware wiring override table (see com_hw_map.h).
 */
#include <string.h>
#include "com_hw_map.h"

static COM_HW_SNS_MAP_S s_astHwMap[COM_HW_MAP_MAX_SNS];
static APP_U32           s_u32HwMapCnt = 0;

APP_VOID com_hw_map_clear(APP_VOID)
{
    memset(s_astHwMap, 0, sizeof(s_astHwMap));
    s_u32HwMapCnt = 0;
}

APP_S32 com_hw_map_add(const COM_HW_SNS_MAP_S *pstEntry)
{
    SAMPLE_CHECK(!pstEntry, APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((s_u32HwMapCnt >= COM_HW_MAP_MAX_SNS), APP_ERR_INVALID_PARAM);

    s_astHwMap[s_u32HwMapCnt] = *pstEntry;
    s_u32HwMapCnt++;
    return APP_SUCCESS;
}

APP_S32 com_hw_map_get_i2c(APP_U32 u32DevId, APP_S32 *ps32I2cDev)
{
    APP_U32 i = 0;

    SAMPLE_CHECK(!ps32I2cDev, APP_ERR_POINTER_INVALID);

    for (i = 0; i < s_u32HwMapCnt; i++) {
        if (s_astHwMap[i].u32DevId == u32DevId && s_astHwMap[i].s32I2cDev >= 0) {
            *ps32I2cDev = s_astHwMap[i].s32I2cDev;
            return APP_SUCCESS;
        }
    }
    return APP_ERR_INVALID_PARAM;
}

APP_S32 com_hw_map_get_spi(APP_U32 u32DevId, APP_S32 *ps32SpiDev)
{
    APP_U32 i = 0;

    SAMPLE_CHECK(!ps32SpiDev, APP_ERR_POINTER_INVALID);

    for (i = 0; i < s_u32HwMapCnt; i++) {
        if (s_astHwMap[i].u32DevId == u32DevId && s_astHwMap[i].s32SpiDev >= 0) {
            *ps32SpiDev = s_astHwMap[i].s32SpiDev;
            return APP_SUCCESS;
        }
    }
    return APP_ERR_INVALID_PARAM;
}

APP_S32 com_hw_map_get_reset_gpio(APP_U32 u32DevIdx, APP_BOOL bMatchRxDev, APP_S32 *ps32ResetGpio)
{
    APP_U32 i = 0;

    SAMPLE_CHECK(!ps32ResetGpio, APP_ERR_POINTER_INVALID);

    /* Match only the caller's numbering: AX650 resets by Rx Dev, AX615 by VIN Dev. Crossing over
     * would return the other sensor's GPIO when the two numbers happen to swap. */
    for (i = 0; i < s_u32HwMapCnt; i++) {
        APP_U32 u32Idx = bMatchRxDev ? s_astHwMap[i].u32RxDev : s_astHwMap[i].u32DevId;

        if (u32Idx == u32DevIdx && s_astHwMap[i].s32ResetGpio >= 0) {
            *ps32ResetGpio = s_astHwMap[i].s32ResetGpio;
            return APP_SUCCESS;
        }
    }
    return APP_ERR_INVALID_PARAM;
}
