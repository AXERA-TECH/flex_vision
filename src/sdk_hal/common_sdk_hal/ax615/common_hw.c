#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ax_isp_common.h"
#include "ax_sys_api.h"
#include "common_hw.h"
#include "common_sys.h"
#include "com_hw_map.h"

/*i2c id can assigned by user according to board design*/
__attribute__((weak)) AX_S32 COMMON_ISP_GetAssignedSensorI2cDevId(AX_S32 *pDevId)
{
    return AX_FALSE;
}

/* TODO user need config device node number */
AX_S8 COMMON_ISP_GetI2cDevNode(AX_U8 nDevId)
{
    AX_S32 I2cId;
    AX_S32 s32I2cDev = COM_HW_MAP_AUTO;

    /* The ini [sensorN] nDevNode from the customer board wins over the chip-type defaults below. */
    if (APP_SUCCESS == com_hw_map_get_i2c(nDevId, &s32I2cDev)) {
        return (AX_S8)s32I2cDev;
    }

    if (COMMON_ISP_GetAssignedSensorI2cDevId(&I2cId))
    {
        return I2cId;
    }

    switch (AX_SYS_GetChipType()) {
    case AX615DV200:
            if (nDevId == 0)
            return 1;
        else
            return 0;
    break;
    case AX615QV201:
        if (nDevId == 0)
            return 1;
        else
            return 0;
    break;
    case AX615CV100:
    case AX615CV200:
        return 0;
    break;
    default:
        if (nDevId == 0)
            return 1;
        else
            return 0;
    break;
    }
}

AX_S32 COMMON_VIN_GetSensorResetGpioNum(AX_U8 nDevId)
{
    AX_S32 s32ResetGpio = COM_HW_MAP_AUTO;

    /* The ini [sensorN] nResetGpio from the customer board wins over the board default.
     * AX615 resets by VIN Dev number, so the override is matched against nDevId only. */
    if (APP_SUCCESS == com_hw_map_get_reset_gpio(nDevId, APP_FALSE, &s32ResetGpio)) {
        return s32ResetGpio;
    }

    /* AX615 EVB board: the reset GPIO of cam0/cam1/cam3 is GPIO 70. */
    return 70;
}
