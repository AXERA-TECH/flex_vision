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
 * @file    common_isp.c
 * @brief   AX650 sample common layer (local copy in this project): sensor driver loading and ISP/3A register/unregister implementation.
 * @details Two sensor driver loading paths: static linking references the global object directly, dynamic builds look up the table by type
 *          to get the so name and exported symbol, then dlopen/dlsym. On a table miss, the library/object names from the ini act as fallback,
 *          which is the key fallback that lets this project change sensors through configuration only.
 *          ISP lifecycle order: RegisterSns -> SetSnsAttr -> ResetSnsObj -> Init -> ... -> DeInit -> UnRegisterSns.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <errno.h>
#include <unistd.h>
#include <dlfcn.h>
#include <pthread.h>
#include <sys/prctl.h>

#include "ax_isp_api.h"
#include "ax_isp_3a_api.h"
#include "common_isp.h"
#include "common_sys.h"
#include "common_hw.h"

/* AF callbacks are kept in a file-level static: recorded at ISP init and used for unregistration at DeInit.
 * This means multiple Pipes in one process share a single AF callback set, so in multi-camera cases a later registration overwrites the earlier one. */
static AX_ISP_AF_REGFUNCS_T s_tAfFuncs = {0};

#define AX_LIB_SENSOR_PATH  "/soc/lib/"

/* Mapping table entry: sensor type -> driver so and exported object name */
typedef struct _AX_SENSOR_LIB_TAB_ {
    SAMPLE_SNS_TYPE_E eSnsType;
    AX_CHAR libSnsName[32];
    AX_CHAR pSnsObjName[32];
} AX_SENSOR_LIB_TAB;

#ifdef SAMPLE_BUILD_STATIC
/* Static build: sensor drivers are linked into the executable; their global objects are declared here */
/* Declare the registration object of each sensor driver */
extern AX_SENSOR_REGISTER_FUNC_T gSnsdummyObj;
extern AX_SENSOR_REGISTER_FUNC_T gSnsos08a20Obj;
extern AX_SENSOR_REGISTER_FUNC_T gSnssc910gsObj;
#else
/* Dynamic build: load the matching so from /soc/lib at runtime; one so can export several objects (e.g. OS04A10 linear/DCG variants) */
const static AX_SENSOR_LIB_TAB s_libSensorTab[] = {
    {SAMPLE_SNS_DUMMY,               "libsns_dummy.so",          "gSnsdummyObj"},
    {OMNIVISION_OS08A20,             "libsns_os08a20.so",        "gSnsos08a20Obj"},
    {SMARTSENS_SC910GS,              "libsns_sc910gs.so",        "gSnssc910gsObj"},
    {SMARTSENS_SC410GS,              "libsns_sc410gs.so",        "gSnssc410gsObj"},
    {OMNIVISION_OS04A10_2LANE,       "libsns_os04a10.so",        "gSnsos04a10Obj"},
    {OMNIVISION_OS04A10_DCG,         "libsns_os04a10.so",        "gSnsos04a10ObjDcg"},
    {OMNIVISION_OS04A10_DCG_VS,      "libsns_os04a10.so",        "gSnsos04a10ObjVs"},
    {OMNIVISION_OV48C40,             "libsns_ov48c40.so",        "gSnsov48c40Obj"},
    {OMNIVISION_OG02C10,             "libsns_og02c10.so",        "gSnsog02c10Obj"},
    {SONY_IMX678,                    "libsns_imx678.so",         "gSnsimx678Obj"},
    {SMARTSENS_SC450AI,              "libsns_sc450ai.so",        "gSnssc450aiObj"},
    {SAMPLE_SNS_TYPE_BUTT,           "NULL",                     "NULL"},
};
#endif

#ifdef SAMPLE_BUILD_STATIC
/**
 * @brief  Sensor object lookup in static link mode: return the global object linked into this process.
 * @param[in] eSnsType    Sensor type.
 * @param[in] pSnsObjName Unused (no dlopen in static mode; kept for a uniform interface).
 * @param[in] pSnsLibName Unused.
 * @return The matching sensor registration object; unknown types fall back to OS08A20 so the flow continues.
 * @note   Static builds support only the three drivers declared here; new sensors need an extern and a case added here.
 */
AX_SENSOR_REGISTER_FUNC_T *COMMON_ISP_GetSnsObj(SAMPLE_SNS_TYPE_E eSnsType,
                                                const AX_CHAR *pSnsObjName,
                                                const AX_CHAR *pSnsLibName)
{
    AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl = NULL;

    switch (eSnsType) {
    case SAMPLE_SNS_DUMMY:
        ptSnsHdl = &gSnsdummyObj;
        break;
    case OMNIVISION_OS08A20:
        ptSnsHdl = &gSnsos08a20Obj;
        break;
    default:
        /* Undeclared types fall back to OS08A20 so streaming does not fail outright in static builds */
        ptSnsHdl = &gSnsos08a20Obj;
        break;
    }

    return ptSnsHdl;
}
#else
/**
 * @brief  Sensor object lookup in dynamic link mode: look up the so name, then dlopen + dlsym.
 * @param[in] eSnsType    Sensor type, used to look up the built-in mapping table.
 * @param[in] pSnsObjName Exported object name from the ini; fallback when the table misses.
 * @param[in] pSnsLibName so file name from the ini; fallback when the table misses.
 * @return Sensor registration object; NULL if the so cannot be opened or the symbol lookup failed.
 * @note   - The dlopen handle is not saved; the module stays resident for the process lifetime and cannot be hot-updated;
 *         - If the table misses and the ini provides no library/object name, it fails and logs the type;
 *         - The path is fixed to AX_LIB_SENSOR_PATH and concatenation is truncated to the remaining space to avoid overflow.
 */
AX_SENSOR_REGISTER_FUNC_T *COMMON_ISP_GetSnsObj(SAMPLE_SNS_TYPE_E eSnsType,
                                                const AX_CHAR *pSnsObjName,
                                                const AX_CHAR *pSnsLibName)
{
    AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl = NULL;
    void *handler = NULL;
    AX_CHAR *err = NULL;
    AX_U16 i = 0;
    AX_CHAR *pSnsPath = NULL;
    AX_CHAR *pObjName = NULL;
    AX_CHAR path[128] = AX_LIB_SENSOR_PATH;
    AX_BOOL bTableHit = AX_FALSE;

    for (i = 0; i < sizeof(s_libSensorTab) / sizeof(s_libSensorTab[0]); i++) {
        if (eSnsType == s_libSensorTab[i].eSnsType) {
            strncat(path, s_libSensorTab[i].libSnsName, sizeof(path) - strlen(AX_LIB_SENSOR_PATH) - 1);
            pSnsPath = (AX_CHAR *)path;
            pObjName = (AX_CHAR *)s_libSensorTab[i].pSnsObjName;
            bTableHit = AX_TRUE;
            break;
        }
    }

    /* A table miss means this sensor is not yet adapted in the common layer. flex_vision is designed to support a
     * new sensor through INI alone, so fall back to the object and library names configured in [sensorN] instead of failing. */
    if (!bTableHit && pSnsObjName && pSnsLibName &&
        '\0' != pSnsObjName[0] && '\0' != pSnsLibName[0]) {
        /* Build /soc/lib/<libName>; strncat bounds the length to prevent path overflow */
        strncat(path, pSnsLibName, sizeof(path) - strlen(AX_LIB_SENSOR_PATH) - 1);
        pSnsPath = (AX_CHAR *)path;
        pObjName = (AX_CHAR *)pSnsObjName;
        COMM_ISP_PRT("eSnsType=%d not in table, use ini obj=%s lib=%s\n",
                     eSnsType, pSnsObjName, pSnsLibName);
    }

    if ((NULL != pSnsPath) && (NULL != pObjName)) {
        /* Use RTLD_LAZY to resolve symbols lazily and shorten startup; the sensor is only really called when streaming */
        handler = dlopen((void *)pSnsPath, RTLD_LAZY);
        if (NULL == handler) {
            COMM_ISP_PRT("open %s fail!---%s\n", pSnsPath, dlerror());
            return NULL;
        }
        ptSnsHdl = (AX_SENSOR_REGISTER_FUNC_T *)dlsym(handler, pObjName);
        err = dlerror();
        if (NULL != err) {
            /* A missing symbol must be checked explicitly: dlsym returns NULL on failure, but NULL can also be valid */
            ptSnsHdl = NULL;
            COMM_ISP_PRT("dlsym %s fail!\n", pObjName);
        }
    } else {
        ptSnsHdl = NULL;
        COMM_ISP_PRT("not find eSnsType = %d\n", eSnsType);
    }

    return ptSnsHdl;
}
#endif

/**
 * @brief  Query the control bus type of a sensor.
 * @param[in] eSnsType Sensor type.
 * @return ISP_SNS_CONNECT_I2C_TYPE or ISP_SNS_CONNECT_SPI_TYPE.
 * @note   Unknown types are treated as I2C, the default control method for the vast majority of sensors.
 */
AX_SNS_CONNECT_TYPE_E COMMON_ISP_GetSnsBusType(SAMPLE_SNS_TYPE_E eSnsType)
{
    AX_SNS_CONNECT_TYPE_E enBusType;

    switch (eSnsType) {
    case SAMPLE_SNS_DUMMY:
    case OMNIVISION_OS08A20:
    case OMNIVISION_OV48C40:
    case SAMPLE_SNS_TYPE_BUTT:
        enBusType = ISP_SNS_CONNECT_I2C_TYPE;
        break;
    case SMARTSENS_SC410GS:
    case SMARTSENS_SC910GS:
        enBusType = ISP_SNS_CONNECT_SPI_TYPE;
        break;
    default:
        enBusType = ISP_SNS_CONNECT_I2C_TYPE;
        break;
    }

    return enBusType;
}

/**
 * @brief  Register the sensor with the ISP of the given Pipe and pass the I2C/SPI bus number.
 * @param[in] nPipeId    ISP Pipe number.
 * @param[in] nDevId     Dev number, used to look up this path's I2C/SPI node.
 * @param[in] eBusType   Bus type.
 * @param[in] ptSnsHdl   Sensor driver object, must not be null.
 * @return 0 on success; -1 if a parameter is null or the driver cannot configure the bus; otherwise SDK/driver error codes.
 * @note   If the bus configuration fails after AX_ISP_RegisterSensor succeeds, this function does not roll back the registration,
 *         so the caller must clean up with COMMON_ISP_UnRegisterSns().
 */
AX_S32 COMMON_ISP_RegisterSns(AX_U8 nPipeId, AX_U8 nDevId, AX_SNS_CONNECT_TYPE_E eBusType,
                              AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl, AX_BOOL bSerdes, AX_U8 nI2cBus)
{
    AX_S32 axRet = 0;
    AX_SNS_COMMBUS_T tSnsBusInfo = {0};

    if (AX_NULL == ptSnsHdl) {
        COMM_ISP_PRT("AX_ISP Sensor Object NULL!\n");
        return -1;
    }

    /* Attach the driver object to the Pipe first; only then can sensor registers be accessed over the bus */
    axRet = AX_ISP_RegisterSensor(nPipeId, ptSnsHdl);
    if (axRet) {
        COMM_ISP_PRT("AX_ISP Register Sensor Failed, ret=0x%x.\n", axRet);
        return axRet;
    }

    /* Fill the mapping by bus type: I2C needs only the device number; SPI also needs chip select, currently fixed to 0 */
    if (ISP_SNS_CONNECT_I2C_TYPE == eBusType) {
        /* A sensor behind a deserializer is not on the Dev's own bus. */
        tSnsBusInfo.I2cDev = bSerdes ? (AX_S8)nI2cBus : COMMON_ISP_GetI2cDevNode(nDevId);
        tSnsBusInfo.busType = ISP_SNS_CONNECT_I2C_TYPE;
    } else {
        tSnsBusInfo.SpiDev.bit4SpiDev = COMMON_ISP_GetSpiDevNode(nDevId);
        tSnsBusInfo.SpiDev.bit4SpiCs  = 0;
        tSnsBusInfo.busType = ISP_SNS_CONNECT_SPI_TYPE;
    }

    if (NULL != ptSnsHdl->pfn_sensor_set_bus_info) {
        axRet = ptSnsHdl->pfn_sensor_set_bus_info(nPipeId, tSnsBusInfo);
        if (0 != axRet) {
            COMM_ISP_PRT("set sensor bus info failed with %#x!\n", axRet);
            return axRet;
        }
        COMM_ISP_PRT("set sensor bus idx %d\n", tSnsBusInfo.I2cDev);
    } else {
        /* Older drivers may lack this callback; without it the bus cannot be configured, so report an error */
        COMM_ISP_PRT("not support set sensor bus info!\n");
        return -1;
    }

    return 0;
}

/**
 * @brief  Unregister the sensor from the given Pipe.
 * @param[in] nPipeId ISP Pipe number.
 * @return 0 on success; non-zero is an SDK error code.
 * @note   Call after the ISP is closed so the ISP no longer holds sensor callback pointers.
 */
AX_S32 COMMON_ISP_UnRegisterSns(AX_U8 nPipeId)
{
    AX_S32 axRet = 0;

    axRet = AX_ISP_UnRegisterSensor(nPipeId);
    if (axRet) {
        COMM_ISP_PRT("AX_ISP Unregister Sensor Failed, ret=0x%x.\n", axRet);
        return axRet;
    }

    return axRet;
}

/**
 * @brief  Hardware-reset the sensor through GPIO.
 * @param[in] nPipeId  ISP Pipe number.
 * @param[in] nRxDev   MIPI Rx Dev number, used to look up the reset GPIO.
 * @param[in] ptSnsHdl Sensor driver object, must not be null.
 * @return 0 on success; -1 if a parameter is null or the driver has no reset callback; non-zero is a driver error code.
 * @note   The sensor clock must already be open (COMMON_ISP_SetSnsAttr) before reset, otherwise the reset has no effect.
 */
AX_S32 COMMON_ISP_ResetSnsObj(AX_U8 nPipeId, AX_U8 nRxDev, AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl)
{
    AX_S32 axRet = 0;
    AX_U32 nResetGpio;

    if (AX_NULL == ptSnsHdl) {
        COMM_ISP_PRT("AX_ISP Sensor Object NULL!\n");
        return -1;
    }

    /* Reset the sensor: the GPIO number comes from the board mapping table and the timing is guaranteed by the driver */
    nResetGpio = COMMON_VIN_GetSensorResetGpioNum(nRxDev);
    if (NULL != ptSnsHdl->pfn_sensor_reset) {
        axRet = ptSnsHdl->pfn_sensor_reset(nPipeId, nResetGpio);
        if (0 != axRet) {
            COMM_ISP_PRT("sensor reset failed with %#x!\n", axRet);
            return axRet;
        }
    } else {
        COMM_ISP_PRT("not support sensor reset!\n");
        return -1;
    }

    return 0;
}

/**
 * @brief  Set sensor attributes and open the sensor clock.
 * @param[in] nPipeId       ISP Pipe number.
 * @param[in] nDevId        Dev number (unused in the current implementation).
 * @param[in] ptSnsAttr     Sensor attributes (resolution, frame rate, SDR/HDR, etc.).
 * @param[in] pstSnsClkAttr Clock attributes (clock source index and rate).
 * @return 0 on success; -1 if setting attributes or opening the clock failed.
 * @note   The clock is not opened if attribute setup fails, so the sensor is never driven with a wrong configuration.
 */
AX_S32 COMMON_ISP_SetSnsAttr(AX_U8 nPipeId, AX_U8 nDevId, AX_SNS_ATTR_T *ptSnsAttr, AX_SNS_CLK_ATTR_T *pstSnsClkAttr)
{
    AX_S32 axRet = 0;

    /* Configure runtime parameters such as resolution and frame rate first, then power up and open the clock */
    axRet = AX_ISP_SetSnsAttr(nPipeId, ptSnsAttr);
    if (0 != axRet) {
        COMM_ISP_PRT("AX_ISP_SetSnsAttr failed, nRet=0x%x.\n", axRet);
        return -1;
    }

    /* Configure and open the sensor clock; only opened after attributes are applied successfully */
    axRet = AX_ISP_OpenSnsClk(pstSnsClkAttr->nSnsClkIdx, pstSnsClkAttr->eSnsClkRate);
    if (0 != axRet) {
        COMM_ISP_PRT("AX_ISP_OpenSnsClk failed, nRet=0x%x.\n", axRet);
        return -1;
    }

    return axRet;
}

/**
 * @brief  Register the AE algorithm library.
 * @param[in] nPipeId  ISP Pipe number.
 * @param[in] ptSnsHdl Sensor driver object, must not be null.
 * @param[in] bUser3a  AX_TRUE uses user callbacks; AX_FALSE uses the SDK built-in AE.
 * @param[in] pAeFuncs User AE callbacks, must be valid when bUser3a is true.
 * @return 0 on success; -1 if a parameter is null; otherwise SDK error codes.
 * @note   The order is fixed as "register sensor with the AE library -> register AE callbacks" because the AE library must bind the sensor interface first.
 */
AX_S32 COMMON_ISP_RegisterAeAlgLib(AX_U8 nPipeId, AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl, AX_BOOL bUser3a,
                                   AX_ISP_AE_REGFUNCS_T *pAeFuncs)
{
    AX_S32 axRet = 0;
    AX_ISP_AE_REGFUNCS_T tAeFuncs = {0};

    if (AX_NULL == ptSnsHdl) {
        COMM_ISP_PRT("AX_ISP Sensor Object NULL!\n");
        return -1;
    }

    /* Use the SDK built-in implementation when user 3A is disabled, so callers need not implement AE themselves */
    if (!bUser3a) {
        tAeFuncs.pfnAe_Init = AX_ISP_ALG_AeInit;
        tAeFuncs.pfnAe_Exit = AX_ISP_ALG_AeDeInit;
        tAeFuncs.pfnAe_Run  = AX_ISP_ALG_AeRun;
        tAeFuncs.pfnAe_Ctrl  = AX_ISP_ALG_AeCtrl;
    } else {
        tAeFuncs.pfnAe_Init = pAeFuncs->pfnAe_Init;
        tAeFuncs.pfnAe_Exit = pAeFuncs->pfnAe_Exit;
        tAeFuncs.pfnAe_Run  = pAeFuncs->pfnAe_Run;
        tAeFuncs.pfnAe_Ctrl  = pAeFuncs->pfnAe_Ctrl;
    }

    /* Register the sensor exposure/gain accessors with the AE library */
    axRet = AX_ISP_ALG_AeRegisterSensor(nPipeId, ptSnsHdl);
    if (axRet) {
        COMM_ISP_PRT("AX_ISP Register Sensor Failed, ret=0x%x.\n", axRet);
        return axRet;
    }

    /* Register AE algorithm callbacks */
    axRet = AX_ISP_RegisterAeLibCallback(nPipeId, &tAeFuncs);
    if (axRet) {
        COMM_ISP_PRT("AX_ISP Register ae callback Failed, ret=0x%x.\n", axRet);
        return axRet;

    }

    return axRet;
}

/**
 * @brief  Unregister the AE algorithm library.
 * @param[in] nPipeId ISP Pipe number.
 * @return 0 on success; non-zero is an SDK error code.
 * @note   Reverse of registration: unbind the sensor first, then the callbacks.
 */
AX_S32 COMMON_ISP_UnRegisterAeAlgLib(AX_U8 nPipeId)
{
    AX_S32 axRet = 0;

    axRet = AX_ISP_ALG_AeUnRegisterSensor(nPipeId);
    if (axRet) {
        COMM_ISP_PRT("AX_ISP ae un register sensor Failed, ret=0x%x.\n", axRet);
        return axRet;
    }

    axRet = AX_ISP_UnRegisterAeLibCallback(nPipeId);
    if (axRet) {
        COMM_ISP_PRT("AX_ISP Unregister Sensor Failed, ret=0x%x.\n", axRet);
        return axRet;
    }

    return axRet;
}

/**
 * @brief  Register the AWB algorithm library.
 * @param[in] nPipeId   ISP Pipe number.
 * @param[in] ptSnsHdl  Sensor driver object (unused here, kept for interface uniformity).
 * @param[in] bUser3a   AX_TRUE uses user callbacks; AX_FALSE uses the SDK built-in AWB.
 * @param[in] pAwbFuncs User AWB callbacks, must be valid when bUser3a is true.
 * @return 0 on success; non-zero is an SDK error code.
 * @note   Unlike AE, AWB does not need the sensor bound first; registering the callbacks is enough.
 */
AX_S32 COMMON_ISP_RegisterAwbAlgLib(AX_U8 nPipeId, AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl, AX_BOOL bUser3a,
                                    AX_ISP_AWB_REGFUNCS_T *pAwbFuncs)
{
    AX_S32 axRet = 0;
    AX_ISP_AWB_REGFUNCS_T tAwbFuncs = {0};

    /* Apply the SDK built-in AWB implementation when user 3A is disabled */
    if (!bUser3a) {
        tAwbFuncs.pfnAwb_Init = AX_ISP_ALG_AwbInit;
        tAwbFuncs.pfnAwb_Exit = AX_ISP_ALG_AwbDeInit;
        tAwbFuncs.pfnAwb_Run  = AX_ISP_ALG_AwbRun;
    } else {
        tAwbFuncs.pfnAwb_Init = pAwbFuncs->pfnAwb_Init;
        tAwbFuncs.pfnAwb_Exit = pAwbFuncs->pfnAwb_Exit;
        tAwbFuncs.pfnAwb_Run  = pAwbFuncs->pfnAwb_Run;
    }
    /* Register AWB algorithm callbacks */
    axRet = AX_ISP_RegisterAwbLibCallback(nPipeId, &tAwbFuncs);
    if (axRet) {
        COMM_ISP_PRT("AX_ISP Register awb callback Failed, ret=0x%x.\n", axRet);
        return axRet;
    }

    return axRet;
}

/**
 * @brief  Unregister the AWB algorithm library.
 * @param[in] nPipeId ISP Pipe number.
 * @return 0 on success; non-zero is an SDK error code.
 */
AX_S32 COMMON_ISP_UnRegisterAwbAlgLib(AX_U8 nPipeId)
{
    AX_S32 axRet = 0;

    axRet = AX_ISP_UnRegisterAwbLibCallback(nPipeId);
    if (axRet) {
        COMM_ISP_PRT("AX_ISP Unregister Sensor Failed, ret=0x%x.\n", axRet);
        return axRet;
    }

    return axRet;
}


/**
 * @brief  Register the LSC (lens shading correction) algorithm library.
 * @param[in] nPipeId   ISP Pipe number.
 * @param[in] bUser3a   Whether user-defined (ignored by the current implementation).
 * @param[in] pLscFuncs LSC callback table, passed straight through to the SDK.
 * @return 0 on success; non-zero is an SDK error code.
 * @note   Unlike AE/AWB, there is no built-in vs user selection here; the caller must ensure pLscFuncs is valid.
 */
AX_S32 COMMON_ISP_RegisterLscAlgLib(AX_U8 nPipeId, AX_BOOL bUser3a, AX_ISP_LSC_REGFUNCS_T *pLscFuncs)
{
    AX_S32 axRet = 0;

    /* Register LSC algorithm callbacks */
    axRet = AX_ISP_RegisterLscLibCallback(nPipeId, pLscFuncs);
    if (axRet) {
        COMM_ISP_PRT("AX_ISP Register Lsc callback Failed, ret=0x%x.\n", axRet);
        return axRet;
    }

    return axRet;
}

/**
 * @brief  Unregister the LSC algorithm library.
 * @param[in] nPipeId ISP Pipe number.
 * @return 0 on success; non-zero is an SDK error code.
 */
AX_S32 COMMON_ISP_UnRegisterLscAlgLib(AX_U8 nPipeId)
{
    AX_S32 axRet = 0;

    axRet = AX_ISP_UnRegisterLscLibCallback(nPipeId);
    if (axRet) {
        COMM_ISP_PRT("AX_ISP Unregister Sensor Failed, ret=0x%x.\n", axRet);
        return axRet;
    }

    return axRet;
}


/**
 * @brief  Create the ISP: register 3A, load IQ parameters, initialize AF, but do not open the device.
 * @param[in] nPipeId        ISP Pipe number.
 * @param[in] ptSnsHdl       Sensor driver object, must not be null.
 * @param[in] bRegister3A    Whether to register AE/AWB.
 * @param[in] bUser3a        Whether 3A uses user callbacks.
 * @param[in] tAeFuncs       User AE callbacks.
 * @param[in] tAwbFuncs      User AWB callbacks.
 * @param[in] tAfFuncs       AF callbacks, may be null.
 * @param[in] tLscFuncs      LSC callbacks (not registered here; kept as a parameter).
 * @param[in] pIspParamsFile IQ parameter bin path; "null.bin" means skip loading.
 * @return 0 on success; -1 if a parameter is null, Create failed, or 3A registration failed.
 * @note   - An IQ bin load failure only warns and falls back to the built-in sensor.h parameters; no error is returned;
 *         - AF callbacks are stored in a file-level static, so multiple Pipes overwrite each other;
 *         - AX_ISP_Open is split into COMMON_ISP_Open so depend attributes can be set in between.
 */
AX_S32 COMMON_ISP_Create(AX_U8 nPipeId, AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl, AX_BOOL bRegister3A,
                         AX_BOOL bUser3a, AX_ISP_AE_REGFUNCS_T *tAeFuncs, AX_ISP_AWB_REGFUNCS_T *tAwbFuncs,
                         AX_ISP_AF_REGFUNCS_T *tAfFuncs, AX_ISP_LSC_REGFUNCS_T *tLscFuncs, AX_CHAR *pIspParamsFile)
{
    AX_S32 axRet = 0;

    if (AX_NULL == ptSnsHdl) {
        COMM_ISP_PRT("AX_ISP Sensor Object NULL!\n");
        return -1;
    }

    /* Create the ISP context first; later registration and parameter loading depend on it */
    axRet = AX_ISP_Create(nPipeId);
    if (0 != axRet) {
        COMM_ISP_PRT("AX_ISP_Create failed, ret=0x%x\n", axRet);
        return -1;
    }

    if (bRegister3A) {
        /* Register the AE algorithm library */
        axRet = COMMON_ISP_RegisterAeAlgLib(nPipeId, ptSnsHdl, bUser3a, tAeFuncs);
        if (0 != axRet) {
            COMM_ISP_PRT("[%u]:RegisterAeAlgLib failed, ret=0x%x.\n", nPipeId, axRet);
            return -1;
        }

        /* Register the AWB algorithm library */
        axRet = COMMON_ISP_RegisterAwbAlgLib(nPipeId, ptSnsHdl, bUser3a, tAwbFuncs);
        if (0 != axRet) {
            COMM_ISP_PRT("[%u]:RegisterAwbAlgLib failed, ret=0x%x.\n", nPipeId, axRet);
            return -1;
        }
    }

    /* "null.bin" is the agreed sentinel for "do not load IQ parameters", avoiding errors on sensors without tuning */
    if (strcmp(pIspParamsFile, "null.bin")) {
        axRet = AX_ISP_LoadBinParams(nPipeId, pIspParamsFile);
        if (0 != axRet) {
            /* A load failure is not fatal: fall back to the sensor driver built-in parameters and continue */
            COMM_ISP_PRT("[%u]:AX_ISP_LoadBinParams ret=0x%x %s. The parameters in sensor.h will be used\n",
                         nPipeId, axRet, pIspParamsFile);
        }
    }

    /* Save AF callbacks before Init; DeInit relies on this static for unregistration */
    if(AX_NULL != tAfFuncs) {
        s_tAfFuncs = *tAfFuncs;
        if (AX_NULL != s_tAfFuncs.pfnCAf_Init) {
            s_tAfFuncs.pfnCAf_Init(nPipeId);
        }
    }

    return 0;
}

/**
 * @brief  Open a previously created ISP device.
 * @param[in] nPipeId ISP Pipe number.
 * @return 0 on success; -1 if AX_ISP_Open failed.
 */
AX_S32 COMMON_ISP_Open(AX_U8 nPipeId)
{
    AX_S32 axRet = AX_ISP_Open(nPipeId);

    if (0 != axRet) {
        COMM_ISP_PRT("AX_ISP_Open failed, ret=0x%x\n", axRet);
        return -1;
    }

    return axRet;
}

/**
 * @brief  Create and open the ISP: register 3A, load IQ parameters, initialize AF and open the device.
 * @param[in] nPipeId        ISP Pipe number.
 * @param[in] ptSnsHdl       Sensor driver object, must not be null.
 * @param[in] bRegister3A    Whether to register AE/AWB.
 * @param[in] bUser3a        Whether 3A uses user callbacks.
 * @param[in] tAeFuncs       User AE callbacks.
 * @param[in] tAwbFuncs      User AWB callbacks.
 * @param[in] tAfFuncs       AF callbacks, may be null.
 * @param[in] tLscFuncs      LSC callbacks (not registered here; kept as a parameter).
 * @param[in] pIspParamsFile IQ parameter bin path; "null.bin" means skip loading.
 * @return 0 on success; -1 if a parameter is null, Create/Open failed, or 3A registration failed.
 * @note   Convenience wrapper for single-pipe callers that do not use an ISP depend group.
 */
AX_S32 COMMON_ISP_Init(AX_U8 nPipeId, AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl, AX_BOOL bRegister3A,
                       AX_BOOL bUser3a, AX_ISP_AE_REGFUNCS_T *tAeFuncs, AX_ISP_AWB_REGFUNCS_T *tAwbFuncs,
                       AX_ISP_AF_REGFUNCS_T *tAfFuncs, AX_ISP_LSC_REGFUNCS_T *tLscFuncs, AX_CHAR *pIspParamsFile)
{
    AX_S32 axRet = COMMON_ISP_Create(nPipeId, ptSnsHdl, bRegister3A, bUser3a, tAeFuncs, tAwbFuncs,
                                     tAfFuncs, tLscFuncs, pIspParamsFile);
    if (0 != axRet) {
        return axRet;
    }

    return COMMON_ISP_Open(nPipeId);
}

/**
 * @brief  Close and destroy the ISP and unregister 3A/AF.
 * @param[in] nPipeId     ISP Pipe number.
 * @param[in] bRegister3A Must match Init; AE/AWB are unregistered only when true.
 * @return 0 on success; non-zero is the bitwise OR of Close/Destroy error codes.
 * @note   Error codes are accumulated with |= so Destroy still runs when Close fails;
 *         VIN frame output should be stopped first to avoid callbacks touching freed resources.
 */
static AX_S32 __common_isp_deinit(AX_U8 nPipeId, AX_BOOL bRegister3A)
{
    AX_S32 axRet = 0;

    /* Close the ISP device before removing callbacks; the reverse order lets callbacks touch a closed ISP */
    axRet |= AX_ISP_Close(nPipeId);
    if (0 != axRet) {
        COMM_ISP_PRT("[%u]:AX_ISP_Close failed, ret=0x%x.\n", nPipeId, axRet);
    }

    if (bRegister3A) {
        COMMON_ISP_UnRegisterAeAlgLib(nPipeId);
        COMMON_ISP_UnRegisterAwbAlgLib(nPipeId);
    }

    /* Only call the AF exit callback if it was registered; clear it afterwards to prevent double unregistration */
    if (AX_NULL != s_tAfFuncs.pfnCAf_Exit) {
        s_tAfFuncs.pfnCAf_Exit(nPipeId);
        memset(&s_tAfFuncs, 0, sizeof(AX_ISP_AF_REGFUNCS_T));
    }

    axRet |= AX_ISP_Destroy(nPipeId);
    if (0 != axRet) {
        COMM_ISP_PRT("AX_ISP_Exit failed, ret=0x%x.\n", axRet);
    }

    return axRet;
}

AX_S32 COMMON_ISP_DeInit(AX_U8 nPipeId, AX_BOOL bRegister3A)
{
    return __common_isp_deinit(nPipeId, bRegister3A);
}

/**
 * @brief  Disable AE auto mode and switch to manual exposure.
 * @param[in] nPipeId ISP Pipe number.
 * @return 0 on success; -1 if reading or writing back AE parameters failed.
 * @note   Uses read-modify-write so that setting only nEnable does not reset other AE parameters to defaults.
 */
AX_S32 COMMON_ISP_SetAeToManual(AX_U8 nPipeId)
{
    AX_S32 axRet = 0;
    AX_ISP_IQ_AE_PARAM_T tIspAeParam = {0};

    /* Get the full parameter set first, otherwise Set clears unfilled fields */
    axRet = AX_ISP_IQ_GetAeParam(nPipeId, &tIspAeParam);
    if (0 != axRet) {
        COMM_ISP_PRT("AX_ISP_IQ_GetAeParam failed, ret=0x%x.\n", axRet);
        return -1;
    }

    tIspAeParam.nEnable = AX_FALSE;

    axRet = AX_ISP_IQ_SetAeParam(nPipeId, &tIspAeParam);
    if (0 != axRet) {
        COMM_ISP_PRT("AX_ISP_IQ_SetAeParam failed, nRet = 0x%x.\n", axRet);
        return -1;
    }

    return 0;
}
