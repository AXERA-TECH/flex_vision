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
 * @file    common_hw.c
 * @brief   AX650 sample common layer (local copy in this project): map sensor reset GPIO and I2C/SPI nodes per board type.
 * @details The mapping selects a branch from apd_plate_id and board_id under /proc/ax_proc, then returns the resource
 *          number for the Dev. The numbers are fixed by the hardware design and must be checked when changing boards; unknown Dev numbers
 *          fall through to the default branch that returns a default value, so callers never abort initialization on -1.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ax_isp_common.h"
#include "common_hw.h"
#include "common_sys.h"
#include "com_hw_map.h"

/**
 * @brief  Read the board ID (duplicates COMMON_SYS_GetApdPlateId, kept for internal hw-layer use).
 * @param[out] apd_plate_id Output buffer, at least BOARD_ID_LEN bytes.
 * @return 0 on success; -1 if the node cannot be opened.
 * @note   Returns -1 on failure, but callers in this file ignore it; the buffer stays all zero and takes the default branch.
 */
AX_S32 COMMON_VIN_GetApdPlateId(AX_CHAR *apd_plate_id)
{
    FILE *pFile = NULL;
    AX_CHAR temp[BOARD_ID_LEN] = {0};

    pFile = fopen("/proc/ax_proc/apd_plate_id", "r");
    if (pFile) {
        fread(temp, BOARD_ID_LEN, 1, pFile);
        fclose(pFile);
    } else {
        COMM_HW_PRT("fopen /proc/ax_proc/apd_plate_id failed!!!\n");
        return -1;
    }

    strncpy(apd_plate_id, temp, BOARD_ID_LEN * sizeof(AX_CHAR));
    return 0;
}

/**
 * @brief  Query the sensor reset GPIO number by board type and Rx Dev number.
 * @param[in] nRxDev MIPI Rx Dev number (0-based).
 * @return GPIO number; unrecognized board types or Dev numbers return 64 (default reset pin).
 * @note   The Dev-to-GPIO mapping comes from the specific adapter board schematic;
 *         ADP_RX_DPHY_2X4LANE_N has only Dev0/Dev2, and the regular 2X4LANE has only Dev0/Dev4.
 */
AX_S32 COMMON_VIN_GetSensorResetGpioNum(AX_U8 nRxDev)
{
    AX_CHAR apd_plate_id[BOARD_ID_LEN] = {0};
    AX_S32  s32ResetGpio = COM_HW_MAP_AUTO;

    /* The ini [sensorN] nResetGpio from the customer board wins over the adapter-board tables below. */
    if (APP_SUCCESS == com_hw_map_get_reset_gpio(nRxDev, APP_TRUE, &s32ResetGpio)) {
        return s32ResetGpio;
    }

    COMMON_VIN_GetApdPlateId(apd_plate_id);

    if (!strncmp(apd_plate_id, "ADP_RX_DPHY_2X4LANE", sizeof("ADP_RX_DPHY_2X4LANE") - 1)
        || !strncmp(apd_plate_id, "ADP_RX_DPHY_2X4LANE_N", sizeof("ADP_RX_DPHY_2X4LANE_N") - 1)) {
        /* 2x4 lane adapter: the _N variant is dual-path (Dev0/Dev2), the regular version is quad-path (Dev0/Dev4) */
        if (!strncmp(apd_plate_id, "ADP_RX_DPHY_2X4LANE_N", sizeof("ADP_RX_DPHY_2X4LANE_N") - 1)) {
            switch (nRxDev) {
            case 0:
                return 64;
            case 2:
                return 65;
            default:
                return 64;
            }
        } else {
            switch (nRxDev) {
            case 0:
                return 64;
            case 4:
                return 65;
            default:
                return 64;
            }
        }
    } else if (!strncmp(apd_plate_id, "ADP_RX_DPHY_8X2LANE", sizeof("ADP_RX_DPHY_8X2LANE") - 1)
               || !strncmp(apd_plate_id, "ADP_RX_CPHY_8X2TRIO", sizeof("ADP_RX_CPHY_8X2TRIO") - 1)) {
        /* 8-path 2lane board: each path has its own reset pin */
        switch (nRxDev) {
        case 0:
            return 64;
        case 1:
            return 65;
        case 2:
            return 22;
        case 3:
            return 135;
        case 4:
            return 130;
        case 5:
            return 131;
        case 6:
            return 132;
        case 7:
            return 133;
        default:
            return 64;
        }
    } else if (!strncmp(apd_plate_id, "ADP_RX_DPHY_4X4LANE", sizeof("ADP_RX_DPHY_4X4LANE") - 1)
               || !strncmp(apd_plate_id, "ADP_RX_CPHY_4X3TRIO", sizeof("ADP_RX_CPHY_4X3TRIO") - 1)) {
        /* 4-path 4lane board: only even Dev numbers are valid */
        switch (nRxDev) {
        case 0:
            return 64;
        case 2:
            return 65;
        case 4:
            return 22;
        case 6:
            return 135;
        default:
            return 64;
        }
    } else if (!strncmp(apd_plate_id, "ADP_RX_DPHY_2X8_LVDS_1X16LANE", sizeof("ADP_RX_DPHY_2X8_LVDS_1X16LANE") - 1)) {
        /* LVDS board: the second path is wired to Dev2 */
        switch (nRxDev) {
        case 2:
            return 65;
        default:
            return 64;
        }
    } else if (!strncmp(apd_plate_id, "ADP_RX_DVP_1X10BIT_DPHY_1X2LANE_BT601_656_1120", sizeof("ADP_RX_DVP_1X10BIT_DPHY_1X2LANE_BT601_656_1120") - 1)) {
        /* DVP/BT601 board: single path only, uses the default reset pin */
        switch (nRxDev) {
        default:
            return 64;
        }
    } else if (!strncmp(apd_plate_id, "ADP_RX_BT1120_2X10BIT", sizeof("ADP_RX_BT1120_2X10BIT") - 1)) {
        /* BT1120 board: also uses the default reset pin */
        switch (nRxDev) {
        default:
            return 64;
        }
    } else if (!strncmp(apd_plate_id, "ADP_RX_BT1120_2X8BIT_DPHY_2X2LANE", sizeof("ADP_RX_BT1120_2X8BIT_DPHY_2X2LANE") - 1)) {
        switch (nRxDev) {
        case 3:
            return 135;
        case 7:
            return 133;
        default:
            return 64;
        }
    } else if (!strncmp(apd_plate_id, "ADP_RX_BT601_656_2X10BIT_DPHY_2X2LANE", sizeof("ADP_RX_BT601_656_2X10BIT_DPHY_2X2LANE") - 1)) {
        switch (nRxDev) {
        case 2:
            return 22;
        case 6:
            return 132;
        default:
            return 64;
        }
    } else if (!strncmp(apd_plate_id, "ADP_RX_BT601_656_2X8BIT_DPHY_4X2LANE", sizeof("ADP_RX_BT601_656_2X8BIT_DPHY_4X2LANE") - 1)) {
        switch (nRxDev) {
        case 2:
            return 22;
        case 3:
            return 135;
        case 6:
            return 132;
        case 7:
            return 133;
        default:
            return 64;
        }
    } else if (!strncmp(apd_plate_id, "ADP_RX_DVP_16bit_HDMI_TO_DPHY_2X4LANE", sizeof("ADP_RX_DVP_16bit_HDMI_TO_DPHY_2X4LANE") - 1)) {
        switch (nRxDev) {
        default:
            return 64;
        }
    }

    /* Fallback for unrecognized boards so callers always get a usable GPIO number */
    return 64;
}

/**
 * @brief  Read the board ID (board_id).
 * @param[out] board_id Output buffer, at least BOARD_ID_LEN bytes.
 * @return 0 on success; -1 if the node cannot be opened.
 * @note   Unlike apd_plate_id, board_id describes the whole board model (for example AX650A_EVB)
 *         and is used to distinguish I2C/SPI bus numbers.
 */
AX_S8 COMMON_ISP_GetBoardId(AX_CHAR *board_id)
{
    FILE *pFile = NULL;
    AX_CHAR temp[BOARD_ID_LEN] = {0};

    pFile = fopen("/proc/ax_proc/board_id", "r");
    if (pFile) {
        fread(temp, BOARD_ID_LEN, 1, pFile);
        fclose(pFile);
    } else {
        COMM_HW_PRT("fopen /proc/ax_proc/board_id failed!!!\n");
        return -1;
    }

    strncpy(board_id, temp, BOARD_ID_LEN * sizeof(AX_CHAR));
    return 0;
}
/* TODO: users must configure device node numbers according to the actual hardware */
/**
 * @brief  Query the I2C bus number by adapter board model and Dev number.
 * @param[in] nDevId Dev number (0-based).
 * @return I2C bus number (0/1/2/3/9 etc.); unrecognized boards return 1.
 * @note   The outer check tests "ADP_RX_DPHY_2X4LANE" and the inner check tests the "_N" variant:
 *         since "_N" also matches the regular prefix, the inner check is what takes effect and the outer one is always true;
 *         this is left as in the original sample to avoid changing existing board mappings.
 */
AX_S8 COMMON_ISP_GetI2cDevNode(AX_U8 nDevId)
{
    AX_CHAR apd_plate_id[BOARD_ID_LEN] = {0};
    AX_S32  s32I2cDev = COM_HW_MAP_AUTO;

    /* The ini [sensorN] nDevNode from the customer board wins over the adapter-board tables below. */
    if (APP_SUCCESS == com_hw_map_get_i2c(nDevId, &s32I2cDev)) {
        return (AX_S8)s32I2cDev;
    }

    COMMON_SYS_GetApdPlateId(apd_plate_id);

    /* 2x4 lane adapter: Dev2 on the _N variant uses the second I2C bus, Dev4 on the regular version does the same */
    if (!strncmp(apd_plate_id, "ADP_RX_DPHY_2X4LANE", sizeof("ADP_RX_DPHY_2X4LANE") - 1)) {
        if (!strncmp(apd_plate_id, "ADP_RX_DPHY_2X4LANE_N", sizeof("ADP_RX_DPHY_2X4LANE_N") - 1)) {
            switch (nDevId) {
            case 0:
                return 1;
            case 2:
                return 2;
            default:
                return 1;
            }
        } else {
            switch (nDevId) {
            case 0:
                return 1;
            case 4:
                return 2;
            default:
                return 1;
            }
        }
    } else if (!strncmp(apd_plate_id, "ADP_RX_DPHY_8X2LANE", sizeof("ADP_RX_DPHY_8X2LANE") - 1)
               || !strncmp(apd_plate_id, "ADP_RX_CPHY_8X2TRIO", sizeof("ADP_RX_CPHY_8X2TRIO") - 1)) {
        switch (nDevId) {
        case 0:
            return 1;
        case 1:
            return 1;
        case 2:
            return 2;
        case 3:
            return 2;
        case 4:
            return 3;
        case 5:
            return 3;
        case 6:
            return 9;
        case 7:
            return 9;
        default:
            return 1;
        }
    } else if (!strncmp(apd_plate_id, "ADP_RX_DPHY_4X4LANE", sizeof("ADP_RX_DPHY_4X4LANE") - 1)
               || !strncmp(apd_plate_id, "ADP_RX_CPHY_4X3TRIO", sizeof("ADP_RX_CPHY_4X3TRIO") - 1)) {
        switch (nDevId) {
        case 0:
            return 1;
        case 2:
            return 2;
        case 4:
            return 3;
        case 6:
            return 9;
        default:
            return 1;
        }
    } else if (!strncmp(apd_plate_id, "ADP_RX_DPHY_2X8_LVDS_1X16LANE", sizeof("ADP_RX_DPHY_2X8_LVDS_1X16LANE") - 1)) {
        switch (nDevId) {
        case 0:
            return 1;
        case 2:
            return 2;
        default:
            return 1;
        }
    } else if (!strncmp(apd_plate_id, "ADP_RX_DVP_1X10BIT_DPHY_1X2LANE_BT601_656_1120", sizeof("ADP_RX_DVP_1X10BIT_DPHY_1X2LANE_BT601_656_1120") - 1)) {
        switch (nDevId) {
        default:
            return 1;
        }
    } else if (!strncmp(apd_plate_id, "ADP_RX_BT1120_2X10BIT", sizeof("ADP_RX_BT1120_2X10BIT") - 1)) {
        switch (nDevId) {
        case 4:
            return 1;
        case 5:
            return 0;
        default:
            return 1;
        }
    } else if (!strncmp(apd_plate_id, "ADP_RX_BT1120_2X8BIT_DPHY_2X2LANE", sizeof("ADP_RX_BT1120_2X8BIT_DPHY_2X2LANE") - 1)) {
        switch (nDevId) {
        case 3:
            return 2;
        case 4:
            return 1;
        case 5:
            return 0;
        case 7:
            return 9;
        default:
            return 1;
        }
    } else if (!strncmp(apd_plate_id, "ADP_RX_BT601_656_2X10BIT_DPHY_2X2LANE", sizeof("ADP_RX_BT601_656_2X10BIT_DPHY_2X2LANE") - 1)) {
        switch (nDevId) {
        case 2:
            return 2;
        case 4:
            return 1;
        case 5:
            return 0;
        case 6:
            return 9;
        default:
            return 1;
        }
    } else if (!strncmp(apd_plate_id, "ADP_RX_BT601_656_2X8BIT_DPHY_4X2LANE", sizeof("ADP_RX_BT601_656_2X8BIT_DPHY_4X2LANE") - 1)) {
        switch (nDevId) {
        case 2:
            return 2;
        case 3:
            return 2;
        case 4:
            return 1;
        case 5:
            return 0;
        case 6:
            return 9;
        case 7:
            return 9;
        default:
            return 1;
        }
    } else if (!strncmp(apd_plate_id, "ADP_RX_DVP_16bit_HDMI_TO_DPHY_2X4LANE", sizeof("ADP_RX_DVP_16bit_HDMI_TO_DPHY_2X4LANE") - 1)) {
        switch (nDevId) {
        case 0:
            return 1;
        default:
            return 1;
        }
    }

    /* Unrecognized board: default to I2C1, matching the sample default hardware wiring */
    return 1;
}

/**
 * @brief  Query the SPI bus number by board model and Dev number.
 * @param[in] nDevId Dev number (0-based).
 * @return SPI bus number; all currently supported boards return 0.
 * @note   The branches here only keep a board whitelist; the actual return value is always 0;
 *         if a later board attaches the sensor to a different SPI controller, add the mapping here.
 */
AX_S8 COMMON_ISP_GetSpiDevNode(AX_U8 nDevId)
{
    AX_CHAR board_id[BOARD_ID_LEN] = {0};
    AX_S32  s32SpiDev = COM_HW_MAP_AUTO;

    /* The ini [sensorN] nDevNode (nBusType=1) from the customer board wins over the board tables below. */
    if (APP_SUCCESS == com_hw_map_get_spi(nDevId, &s32SpiDev)) {
        return (AX_S8)s32SpiDev;
    }

    COMMON_ISP_GetBoardId(board_id);

    if (!strncmp(board_id, "AX650A_Demo", sizeof("AX650A_Demo") - 1)
        || !strncmp(board_id, "AX650A_EVB", sizeof("AX650A_EVB") - 1)) {
        if (nDevId == 0) {
            return 0;
        } else if (nDevId == 4) {
            return 0;
        }
    } else if (!strncmp(board_id, "AX650N_Demo", sizeof("AX650N_Demo") - 1)
        || !strncmp(board_id, "AX650N_EVB", sizeof("AX650N_EVB") - 1)) {
        if (nDevId == 0) {
            return 0;
        } else if (nDevId == 2) {
            return 0;
        }
    }
    return 0;
}