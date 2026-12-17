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
 * @file    com_hw_map.h
 * @brief   Board hardware wiring override table driven by the ini [sensorN] sections.
 *
 * The SDK sample common layer locates a sensor by its board wiring: MIPI Rx / VIN Dev number
 * -> I2C or SPI bus node and sensor reset GPIO. Those numbers differ between vendor adapter
 * boards and customer boards, so they must not be hard-coded in common_hw.c only.
 *
 * sdk_hal_sensor_init() builds this table from the ini before COMMON_CAM_Open(); the per-chip
 * common_hw.c queries it first and falls back to its compiled board defaults when an entry or
 * a field is absent (-1). Only one writer (setup, before any camera thread starts) is expected.
 */
#ifndef _COM_HW_MAP_H_
#define _COM_HW_MAP_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_define.h"

/* Maximum number of override entries; one per sensor. */
#define COM_HW_MAP_MAX_SNS              APP_MAX_CAMERA_NUM
/* -1 in the ini or in a map field means "use the compiled board default". */
#define COM_HW_MAP_AUTO                 (-1)

/**
 * @brief Wiring override for one sensor.
 *
 * @note u32RxDev and u32DevId come straight from the same [sensorN] section and may be equal;
 *       the reset GPIO lookup matches either one, the I2C/SPI lookup matches u32DevId.
 */
typedef struct {
    APP_U32 u32RxDev;                    /**< MIPI Rx device number (ini nRxDev) */
    APP_U32 u32DevId;                    /**< VIN Dev number (ini nDevId) */
    APP_S32 s32I2cDev;                   /**< I2C bus number, -1 = board default */
    APP_S32 s32SpiDev;                   /**< SPI bus number, -1 = board default */
    APP_S32 s32ResetGpio;                /**< Sensor reset GPIO number, -1 = board default */
} COM_HW_SNS_MAP_S;

/**
 * @brief Remove all override entries (called before rebuilding the table at sensor setup).
 */
APP_VOID com_hw_map_clear(APP_VOID);

/**
 * @brief Append one sensor override entry.
 * @return APP_SUCCESS; APP_ERR_POINTER_INVALID for a NULL entry; APP_ERR_INVALID_PARAM when the table is full.
 */
APP_S32 com_hw_map_add(const COM_HW_SNS_MAP_S *pstEntry);

/**
 * @brief Look up the I2C bus override for a Dev number.
 * @param[out] ps32I2cDev Override value; untouched when not found.
 * @return APP_SUCCESS when an entry with a non-negative value exists, otherwise APP_ERR_INVALID_PARAM.
 */
APP_S32 com_hw_map_get_i2c(APP_U32 u32DevId, APP_S32 *ps32I2cDev);

/**
 * @brief Look up the SPI bus override for a Dev number.
 * @return APP_SUCCESS when found, otherwise APP_ERR_INVALID_PARAM.
 */
APP_S32 com_hw_map_get_spi(APP_U32 u32DevId, APP_S32 *ps32SpiDev);

/**
 * @brief Look up the reset GPIO override for an Rx Dev or a VIN Dev number.
 * @param[in]  u32DevIdx    Rx Dev number (AX650) or VIN Dev number (AX615).
 * @param[in]  bMatchRxDev  APP_TRUE: match u32RxDev; APP_FALSE: match u32DevId.
 * @param[out] ps32ResetGpio Override value; untouched when not found.
 * @note  The caller picks the numbering: AX650 resets by Rx Dev, AX615 by VIN Dev. There is no
 *        cross-numbering fallback, so a swapped pair can never return the other sensor's GPIO.
 * @return APP_SUCCESS when found, otherwise APP_ERR_INVALID_PARAM.
 */
APP_S32 com_hw_map_get_reset_gpio(APP_U32 u32DevIdx, APP_BOOL bMatchRxDev, APP_S32 *ps32ResetGpio);

#ifdef __cplusplus
}
#endif

#endif /* _COM_HW_MAP_H_ */
