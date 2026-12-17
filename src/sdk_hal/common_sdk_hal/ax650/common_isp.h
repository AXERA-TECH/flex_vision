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
 * @file    common_isp.h
 * @brief   AX650 sample common layer (local copy in this project): ISP and sensor driver registration interfaces.
 *
 * @details
 * This file wraps the sample-level sensor/ISP lifecycle: load the sensor driver so, register the sensor object,
 * set the I2C/SPI bus, reset the sensor, register the AE/AWB/LSC algorithm libraries, and finally create and open the ISP.
 * When starting the video pipeline, sdk_hal calls these interfaces in the order "register -> set attributes -> reset -> open ISP";
 * upper-layer services do not use this file directly and only benefit through the capabilities exposed by sdk_hal_xxx.
 *
 * Key design points:
 *  - Sensor drivers can be statically linked (SAMPLE_BUILD_STATIC) or dlopen-ed at runtime;
 *  - For new sensors not in the table, the ini can supply the so/object name, so adaptation needs configuration only;
 *  - The 3A algorithm libraries support the SDK built-in implementation or user-defined callbacks.
 */

#ifndef __COMMON_ISP_H__
#define __COMMON_ISP_H__
#include <stdio.h>
#include <stdarg.h>

#include "ax_vin_api.h"
#include "ax_base_type.h"
#include "ax_isp_api.h"
#include "common_type.h"
#include "common_vin.h"

#ifndef COMM_ISP_PRT
/* ISP layer debug print macro with function name and line number */
#define COMM_ISP_PRT(fmt...)   \
do {\
    printf("[COMM_ISP][%s][%5d] ", __FUNCTION__, __LINE__);\
    printf(fmt);\
}while(0)
#endif


/* Macros: the following macros return an error code directly when parameter validation fails */
/* Pointer validity check: log and return an error code when null, so callers need no duplicate null check */
#define COMM_VIN_CHECK_PTR_VALID(h)                                                      \
do {                                                                            \
    if (AX_NULL == (h)) {                                                          \
        COMM_ISP_PRT("[CHECK_PTR_VALID] error: pointer is null!\n");              \
        return COMM_ISP_ERR_CODE_PTR_NULL;                                             \
    }                                                                           \
} while(0)

/* Named value range check: out-of-range logs the parameter name string for easier diagnosis */
#define COMM_VIN_CHECK_VALUE_RANGE_STRING(string, val, min, max)                                                      \
do {                                                                                                \
    if ((val) < (min) || (val) > (max)) {                                                           \
        COMM_ISP_PRT("[CHECK_VALUE_RANGE_VALID]:error: [%s]:%d beyond the range:(%d, %u)\n",       \
                    (string), (val), (min), (max));                                                 \
        return COMM_ISP_ERR_CODE_ILLEGAL_PARAMS;                                                            \
    }                                                                                               \
} while(0)

/* Value range check: range only, no parameter name, suitable for simple fields */
#define COMM_VIN_CHECK_VALUE_RANGE_VALID(val, min, max)                                                      \
do {                                                                                                \
    if ((val) < (min) || (val) > (max)) {                                                           \
        COMM_ISP_PRT("[CHECK_VALUE_RANGE_VALID] error: value:%d beyond the range:(%d, %d)\n",         \
                    (val), (min), (max));                                                 \
        return COMM_ISP_ERR_CODE_ILLEGAL_PARAMS;                                                            \
    }                                                                                               \
} while(0)



#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief  Register the sensor driver object with the ISP of the given Pipe and pass I2C/SPI bus information.
 * @param[in] pipe       ISP Pipe number.
 * @param[in] nDevId     Dev number, used to find which I2C/SPI node this sensor is attached to.
 * @param[in] eBusType   Bus type: I2C or SPI.
 * @param[in] ptSnsHdl   Sensor driver registration function table, must not be null.
 * @param[in] bSerdes    AX_TRUE when the sensor is reached through a SerDes.
 * @param[in] nI2cBus    SoC I2C bus of the deserializer; only used when bSerdes is true.
 * @return 0 on success; non-zero is an SDK error code; -1 if a parameter is null or the driver cannot set the bus.
 * @note   Must be called before COMMON_ISP_Init(); no unregister is needed if registration fails.
 */
AX_S32 COMMON_ISP_RegisterSns(AX_U8 pipe, AX_U8 nDevId, AX_SNS_CONNECT_TYPE_E eBusType,
                              AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl, AX_BOOL bSerdes, AX_U8 nI2cBus);

/**
 * @brief  Unregister the sensor from the given Pipe.
 * @param[in] pipe ISP Pipe number.
 * @return 0 on success; non-zero is an SDK error code.
 * @note   Must be paired with COMMON_ISP_RegisterSns() and called after ISP DeInit.
 */
AX_S32 COMMON_ISP_UnRegisterSns(AX_U8 pipe);

/**
 * @brief  Query the control bus type for a sensor type.
 * @param[in] eSnsType Sensor type enum.
 * @return I2C or SPI connection type; unregistered types default to I2C.
 * @note   SC410GS/SC910GS are SPI-controlled; all others (including DUMMY) use I2C.
 */
AX_SNS_CONNECT_TYPE_E COMMON_ISP_GetSnsBusType(SAMPLE_SNS_TYPE_E eSnsType);

/**
 * @brief  Get the sensor driver object: return the global object when statically linked, dlopen the driver so in dynamic builds.
 * @param[in] eSnsType   Sensor type, used to look up the built-in table.
 * @param[in] pSnsObjName Exported object name used when the table misses (from ini, may be null).
 * @param[in] pSnsLibName so file name used when the table misses (from ini, may be null).
 * @return Sensor registration function table pointer; NULL on failure.
 * @note   The dlopen handle is neither saved nor dlclose-d and stays resident for the process lifetime;
 *         if the table misses and the ini gives no object/library name, it fails without guessing.
 */
AX_SENSOR_REGISTER_FUNC_T *COMMON_ISP_GetSnsObj(SAMPLE_SNS_TYPE_E eSnsType,
                                                const AX_CHAR *pSnsObjName,
                                                const AX_CHAR *pSnsLibName);

/**
 * @brief  Set sensor attributes and open the sensor clock.
 * @param[in] nPipeId       ISP Pipe number.
 * @param[in] nDevId        Dev number (unused in the current implementation).
 * @param[in] ptSnsAttr     Sensor attributes such as resolution, frame rate and SDR/HDR mode.
 * @param[in] pstSnsClkAttr Sensor clock attributes, including clock source index and rate.
 * @return 0 on success; -1 if setting attributes or opening the clock failed.
 * @note   The clock must be opened before the sensor is powered/reset, otherwise I2C access fails.
 */
AX_S32 COMMON_ISP_SetSnsAttr(AX_U8 nPipeId, AX_U8 nDevId, AX_SNS_ATTR_T *ptSnsAttr, AX_SNS_CLK_ATTR_T *pstSnsClkAttr);

/**
 * @brief  Hardware-reset the given sensor.
 * @param[in] pipe      ISP Pipe number.
 * @param[in] nRxDev    MIPI Rx Dev number, used to look up the reset GPIO.
 * @param[in] ptSnsHdl  Sensor driver registration function table, must not be null.
 * @return 0 on success; -1 if a parameter is null or the driver has no reset callback; non-zero is a driver error.
 * @note   The reset pulse timing is guaranteed inside the sensor driver; this function only passes the GPIO number down.
 */
AX_S32 COMMON_ISP_ResetSnsObj(AX_U8 pipe, AX_U8 nRxDev, AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl);

/**
 * @brief  Register the AE algorithm library (built-in or user-defined).
 * @param[in] nPipeId  ISP Pipe number.
 * @param[in] ptSnsHdl Sensor driver object, must not be null.
 * @param[in] bUser3a  AX_TRUE uses user callbacks, AX_FALSE uses the SDK built-in AE.
 * @param[in] pAeFuncs User AE callbacks; must not be null when bUser3a is true.
 * @return 0 on success; non-zero is an SDK error code; -1 if a parameter is null.
 * @note   Register the sensor with the AE library first, then the algorithm callbacks; the order cannot be swapped.
 */
AX_S32 COMMON_ISP_RegisterAeAlgLib(AX_U8 pipe, AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl, AX_BOOL bUser3a,
                                   AX_ISP_AE_REGFUNCS_T *pAeFuncs);

/**
 * @brief  Unregister the AE algorithm library.
 * @param[in] pipe ISP Pipe number.
 * @return 0 on success; non-zero is an SDK error code.
 * @note   Reverse of registration: unregister the sensor first, then the callbacks.
 */
AX_S32 COMMON_ISP_UnRegisterAeAlgLib(AX_U8 pipe);

/**
 * @brief  Register the AWB algorithm library (built-in or user-defined).
 * @param[in] pipe      ISP Pipe number.
 * @param[in] ptSnsHdl  Sensor driver object (unused in the current implementation).
 * @param[in] bUser3a   AX_TRUE uses user callbacks, AX_FALSE uses the SDK built-in AWB.
 * @param[in] pAwbFuncs User AWB callbacks; must not be null when bUser3a is true.
 * @return 0 on success; non-zero is an SDK error code.
 * @note   AWB registration does not depend on the sensor object, so ptSnsHdl is kept only for interface compatibility.
 */
AX_S32 COMMON_ISP_RegisterAwbAlgLib(AX_U8 pipe, AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl, AX_BOOL bUser3a,
                                    AX_ISP_AWB_REGFUNCS_T *pAwbFuncs);

/**
 * @brief  Unregister the AWB algorithm library.
 * @param[in] pipe ISP Pipe number.
 * @return 0 on success; non-zero is an SDK error code.
 */
AX_S32 COMMON_ISP_UnRegisterAwbAlgLib(AX_U8 pipe);

/**
 * @brief  Register the LSC (lens shading correction) algorithm library.
 * @param[in] pipe      ISP Pipe number.
 * @param[in] bUser3a   Whether user-defined (unused in the current implementation; the passed callbacks are always used).
 * @param[in] pLscFuncs LSC callback table, must be provided by the caller.
 * @return 0 on success; non-zero is an SDK error code.
 */
AX_S32 COMMON_ISP_RegisterLscAlgLib(AX_U8 pipe, AX_BOOL bUser3a, AX_ISP_LSC_REGFUNCS_T *pLscFuncs);

/**
 * @brief  Unregister the LSC algorithm library.
 * @param[in] pipe ISP Pipe number.
 * @return 0 on success; non-zero is an SDK error code.
 */
AX_S32 COMMON_ISP_UnRegisterLscAlgLib(AX_U8 pipe);

/**
 * @brief  Create the ISP: register 3A, load IQ parameters and initialize AF, without opening the device.
 * @param[in] nPipeId        ISP Pipe number.
 * @param[in] ptSnsHdl       Sensor driver object, must not be null.
 * @param[in] bRegister3A    Whether to register the AE/AWB algorithm libraries.
 * @param[in] bUser3a        Whether 3A uses user callbacks.
 * @param[in] tAeFuncs       User AE callbacks, used when bUser3a is true.
 * @param[in] tAwbFuncs      User AWB callbacks, used when bUser3a is true.
 * @param[in] tAfFuncs       AF callbacks, may be null; when non-null, CAf init runs immediately.
 * @param[in] tLscFuncs      LSC callbacks (unused in the current implementation).
 * @param[in] pIspParamsFile IQ parameter bin path; pass "null.bin" to skip loading.
 * @return 0 on success; -1 if a parameter is null, AX_ISP_Create failed, or 3A registration failed.
 * @note   AX_ISP_Open is deliberately split into COMMON_ISP_Open so multi-pipe depend attributes can be
 *         configured between the two calls.
 */
AX_S32 COMMON_ISP_Create(AX_U8 nPipeId, AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl, AX_BOOL bRegister3A,
                         AX_BOOL bUser3a, AX_ISP_AE_REGFUNCS_T *tAeFuncs, AX_ISP_AWB_REGFUNCS_T *tAwbFuncs,
                         AX_ISP_AF_REGFUNCS_T *tAfFuncs, AX_ISP_LSC_REGFUNCS_T *tLscFuncs, AX_CHAR *pIspParamsFile);

/**
 * @brief  Open a previously created ISP device.
 * @param[in] nPipeId ISP Pipe number.
 * @return 0 on success; -1 if AX_ISP_Open failed.
 */
AX_S32 COMMON_ISP_Open(AX_U8 nPipeId);

/**
 * @brief  Create and open the ISP: register 3A, load IQ parameters, initialize AF and open the ISP device.
 * @param[in] nPipeId        ISP Pipe number.
 * @param[in] ptSnsHdl       Sensor driver object, must not be null.
 * @param[in] bRegister3A    Whether to register the AE/AWB algorithm libraries.
 * @param[in] bUser3a        Whether 3A uses user callbacks.
 * @param[in] tAeFuncs       User AE callbacks, used when bUser3a is true.
 * @param[in] tAwbFuncs      User AWB callbacks, used when bUser3a is true.
 * @param[in] tAfFuncs       AF callbacks, may be null; when non-null, CAf init runs immediately.
 * @param[in] tLscFuncs      LSC callbacks (unused in the current implementation).
 * @param[in] pIspParamsFile IQ parameter bin path; pass "null.bin" to skip loading.
 * @return 0 on success; -1 if a parameter is null, AX_ISP_Create/Open failed, or 3A registration failed.
 * @note   The call order is Create -> register 3A -> LoadBinParams -> CAf_Init -> Open,
 *         where a bin load failure only logs a warning and falls back to the built-in sensor.h parameters without aborting.
 */
AX_S32 COMMON_ISP_Init(AX_U8 nPipeId, AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl, AX_BOOL bRegister3A,
                       AX_BOOL bUser3a, AX_ISP_AE_REGFUNCS_T *tAeFuncs, AX_ISP_AWB_REGFUNCS_T *tAwbFuncs,
                       AX_ISP_AF_REGFUNCS_T *tAfFuncs, AX_ISP_LSC_REGFUNCS_T *tLscFuncs, AX_CHAR *pIspParamsFile);

/**
 * @brief  Close and destroy the ISP and unregister 3A and AF callbacks.
 * @param[in] pipe       ISP Pipe number.
 * @param[in] bRegister3A Must match initialization; AE/AWB are unregistered only when true.
 * @return 0 on success; non-zero is the bitwise OR of the Close/Destroy error codes.
 * @note   Step error codes are accumulated with |= and returned once so all failures are visible at a glance.
 */
AX_S32 COMMON_ISP_DeInit(AX_U8 pipe, AX_BOOL bRegister3A);

/**
 * @brief  Switch AE to manual mode (disable auto exposure).
 * @param[in] pipe ISP Pipe number.
 * @return 0 on success; -1 if reading or writing back AE parameters failed.
 * @note   Read the full parameter set before changing nEnable to avoid overwriting other AE settings with defaults.
 */
AX_S32 COMMON_ISP_SetAeToManual(AX_U8 pipe);

#ifdef __cplusplus
}
#endif

#endif
