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
 * @file    common_hw.h
 * @brief   AX650 sample common layer (local copy in this project): board-level hardware node query interfaces.
 *
 * @details This layer only locates hardware resources: it maps a Dev number to the actual GPIO reset pin and
 *          I2C/SPI device node, as sample-level adaptation code. sdk_hal queries
 *          the underlying node paths through it before starting the sensor; upper-layer services never see these details.
 */

#ifndef __COMMON_HW_H__
#define __COMMON_HW_H__

#ifndef COMM_HW_PRT
/* Hardware layer debug print; note this header does not include stdio.h and relies on the include order of the caller */
#define COMM_HW_PRT(fmt...)   \
do {\
    printf("[COMM_FW][%s][%5d] ", __FUNCTION__, __LINE__);\
    printf(fmt);\
}while(0)
#endif


/**
 * @brief  Get the sensor reset GPIO number for the given Rx Dev.
 * @param[in] nRxDev MIPI Rx Dev number (0-based).
 * @return GPIO number; the exact value depends on the board configuration.
 * @note   Numbers come from the board hardware design and differ between boards; verify against real hardware.
 */
AX_S32 COMMON_VIN_GetSensorResetGpioNum(AX_U8 nRxDev);

/**
 * @brief  Get the I2C device node number for the given Dev.
 * @param[in] nDevId Dev number (0-based).
 * @return I2C bus number, used to form /dev/i2c-N.
 * @note   The mapping depends on the sensor's physical connection; the I2C address is configured separately in the sensor driver.
 */
AX_S8 COMMON_ISP_GetI2cDevNode(AX_U8 nDevId);

/**
 * @brief  Get the SPI device node number for the given Dev.
 * @param[in] nDevId Dev number (0-based).
 * @return SPI bus number, used when some sensors are configured over SPI.
 * @note   Meaningful only for sensors using the SPI interface; ignore it for I2C sensors.
 */
AX_S8 COMMON_ISP_GetSpiDevNode(AX_U8 nDevId);

#endif //__COMMON_HW_H__