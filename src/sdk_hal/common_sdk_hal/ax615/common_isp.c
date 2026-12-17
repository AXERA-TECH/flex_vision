/**************************************************************************************************
 *
 * Copyright (c) 2019-2025 Axera Semiconductor Co., Ltd. All Rights Reserved.
 *
 * This source file is the property of Axera Semiconductor Co., Ltd. and
 * may not be copied or distributed in any isomorphic form without the prior
 * written consent of Axera Semiconductor Co., Ltd.
 *
 **************************************************************************************************/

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
#include "ax_sys_api.h"
#include "common_isp.h"
#include "common_sys.h"
#include "common_hw.h"

#include "ax_isp_api_ext.h"
#include "ax_autokit_api.h"

#define AX_LIB_SENSOR_PATH  "/opt/lib/"
static AX_ISP_AF_REGFUNCS_T s_tAfFuncs = {0};

typedef struct _AX_SENSOR_LIB_TAB_ {
    SAMPLE_SNS_TYPE_E eSnsType;
    AX_CHAR libSnsName[32];
    AX_CHAR pSnsObjName[32];
} AX_SENSOR_LIB_TAB;

#ifdef SAMPLE_BUILD_STATIC
/* Function declaration for sensor handle */
#ifndef SAMPLE_SNS_DUMMY_NO_SUPPORT
extern AX_SENSOR_REGISTER_FUNC_T gSnsdummyObj;
#endif // SAMPLE_SNS_DUMMY_NO_SUPPORT
extern AX_SENSOR_REGISTER_FUNC_T gSnssc438haiObj;
#else
const static AX_SENSOR_LIB_TAB s_libSensorTab[] = {
#ifndef SAMPLE_SNS_DUMMY_NO_SUPPORT
    {SAMPLE_SNS_DUMMY,               "libsns_dummy.so",         "gSnsdummyObj"},
#endif // SAMPLE_SNS_DUMMY_NO_SUPPORT
    {SMARTSENS_SC438HAI,            "libsns_sc438hai.so",       "gSnssc438haiObj"},
    {SAMPLE_SNS_BT601,              "libsns_dummy.so",          "gSnsdummyObj"},
    {SAMPLE_SNS_BT656,              "libsns_dummy.so",          "gSnsdummyObj"},
    {SAMPLE_SNS_BT1120,             "libsns_dummy.so",          "gSnsdummyObj"},
    {SAMPLE_SNS_DVP,                "libsns_sc4210.so",         "gSnssc4210Obj"},
    {SMARTSENS_SC223AP,             "libsns_sc223ap.so",        "gSnssc223apObj"},
    {SMARTSENS_SC835HAI,            "libsns_sc835hai.so",       "gSnssc835haiObj"},
    {SMARTSENS_SC5338,              "libsns_sc5338.so",         "gSnssc5338Obj"},
    {IMAGEDESIGN_MIS20S1,             "libsns_mis20s1.so",        "gSnsmis20s1Obj"},
    {SMARTSENS_SC533HAI,            "libsns_sc533hai.so",       "gSnssc533haiObj"},
    {SAMPLE_SNS_TYPE_BUTT,          "NULL",                     "NULL"},
};
#endif


#ifdef SAMPLE_BUILD_STATIC
AX_SENSOR_REGISTER_FUNC_T *COMMON_ISP_GetSnsObj(SAMPLE_SNS_TYPE_E eSnsType, const AX_CHAR *pSnsObjName, const AX_CHAR *pSnsLibName)
{
    AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl = NULL;

    switch (eSnsType) {
#ifndef SAMPLE_SNS_DUMMY_NO_SUPPORT
    case SAMPLE_SNS_DUMMY:
        ptSnsHdl = &gSnsdummyObj;
        break;
#endif // SAMPLE_SNS_DUMMY_NO_SUPPORT
    case SMARTSENS_SC438HAI:
        ptSnsHdl = &gSnssc438haiObj;
        break;
    default:
        /* Static build: unimplemented types default to sc438hai */
        ptSnsHdl = &gSnssc438haiObj;
        break;
    }

    return ptSnsHdl;
}
#else
AX_SENSOR_REGISTER_FUNC_T *COMMON_ISP_GetSnsObj(SAMPLE_SNS_TYPE_E eSnsType, const AX_CHAR *pSnsObjName, const AX_CHAR *pSnsLibName)
{
    AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl = NULL;
    void *handler = NULL;
    AX_CHAR *err = NULL;
    AX_U16 i = 0;
    AX_CHAR *pSnsPath = NULL;
    AX_CHAR *pObjName = NULL;
    AX_CHAR path[128] = AX_LIB_SENSOR_PATH;

    for (i = 0; i < sizeof(s_libSensorTab) / sizeof(s_libSensorTab[0]); i++) {
        if (eSnsType == s_libSensorTab[i].eSnsType) {
            strncat(path, s_libSensorTab[i].libSnsName, sizeof(path) - strlen(AX_LIB_SENSOR_PATH));
            pSnsPath = (AX_CHAR *)path;
            pObjName = (AX_CHAR *)s_libSensorTab[i].pSnsObjName;
            break;
        }
    }

    /* Table lookup miss: directly use the sensor object name and library name specified externally by INI */
    if ((NULL == pSnsPath) && (NULL != pSnsObjName) && (NULL != pSnsLibName) &&
        ('\0' != pSnsObjName[0]) && ('\0' != pSnsLibName[0])) {
        strncat(path, pSnsLibName, sizeof(path) - strlen(AX_LIB_SENSOR_PATH));
        pSnsPath = (AX_CHAR *)path;
        pObjName = (AX_CHAR *)pSnsObjName;
        COMM_ISP_PRT("eSnsType=%d not in table, fallback to external obj=%s lib=%s\n",
                     eSnsType, pSnsObjName, pSnsLibName);
    }

    if ((NULL != pSnsPath) && (NULL != pObjName)) {
        handler = dlopen((void *)pSnsPath, RTLD_LAZY);
        if (NULL == handler) {
            COMM_ISP_PRT("open %s fail!---%s\n", pSnsPath, dlerror());
            return NULL;
        }
        ptSnsHdl = (AX_SENSOR_REGISTER_FUNC_T *)dlsym(handler, pObjName);
        err = dlerror();
        if (NULL != err) {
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

AX_SNS_CONNECT_TYPE_E COMMON_ISP_GetSnsBusType(SAMPLE_SNS_TYPE_E eSnsType)
{
    AX_SNS_CONNECT_TYPE_E enBusType;

    switch (eSnsType) {
    case SAMPLE_SNS_DUMMY:
    case SMARTSENS_SC438HAI:
    case SMARTSENS_SC223AP:
    case SAMPLE_SNS_TYPE_BUTT:
        enBusType = ISP_SNS_CONNECT_I2C_TYPE;
        break;
    default:
        enBusType = ISP_SNS_CONNECT_I2C_TYPE;
        break;
    }

    return enBusType;
}

/*
 * The deployed AX615 image was built against an older sensor driver ABI.  The SDK
 * headers this app compiles against have 37 entries in AX_SENSOR_REGISTER_FUNC_T,
 * with pfn_sensor_set_fps_thresh / pfn_sensor_set_vc in slots 15/16, so
 * pfn_sensor_set_bus_info sits in slot 17.  Board images older than V3.15 keep the
 * 35-entry layout (15: set_bus_info, 16: write_register, 17: read_register, ...).
 * The ISP/AE/AWB libraries shipped with such an image match the drivers, so the
 * callback table is still handed to them unchanged; only the app's own call through
 * the struct field is wrong: slot 17 is read_register on those drivers, which either
 * fails with AX_SNS_ERR_NULL_PTR (sc438hai) or stores through a garbage pointer and
 * crashes (mis20s1).  Probe the runtime SDK version and pick the slot accordingly, so
 * one binary works with both the old board image and the current SDK.
 */
#define AX615_SNS_ABI_MINOR_BUS_INFO_GAP    15
#define AX615_SNS_TBL_SLOT_BUS_INFO         17
#define AX615_SNS_LEGACY_TBL_SLOT_BUS_INFO  15
#define AX615_SNS_ERR_NULL_PTR              0x8022010B /* AX_DEF_ERR(AX_ID_SENSOR, AX_ID_SNS_NULL, AX_ERR_NULL_PTR) */

static AX_BOOL s_bLegacyAbiChecked = AX_FALSE;
static AX_BOOL s_bLegacyAbi = AX_FALSE;

static AX_BOOL ax615_sns_is_legacy_abi(void)
{
    AX_CHAR szVersion[64] = {0};
    AX_S32 nMajor = 0;
    AX_S32 nMinor = 0;

    if (s_bLegacyAbiChecked) {
        return s_bLegacyAbi;
    }
    s_bLegacyAbiChecked = AX_TRUE;

    if ((0 == AX_SYS_GetSdkVersion(szVersion, sizeof(szVersion))) &&
        (2 == sscanf(szVersion, "V%d.%d", &nMajor, &nMinor))) {
        s_bLegacyAbi = ((nMajor < 3) ||
                        ((3 == nMajor) && (nMinor < AX615_SNS_ABI_MINOR_BUS_INFO_GAP))) ? AX_TRUE : AX_FALSE;
        COMM_ISP_PRT("sdk version %s, %s sensor driver abi\n", szVersion,
                     s_bLegacyAbi ? "legacy" : "current");
    } else {
        COMM_ISP_PRT("sdk version unknown, assume current sensor driver abi\n");
    }

    return s_bLegacyAbi;
}

static AX_S32 ax615_sensor_set_bus_info(AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl, AX_U8 nPipeId,
                                        AX_SNS_COMMBUS_T tSnsBusInfo)
{
    AX_S32 (*pfnSetBusInfo)(ISP_PIPE_ID, AX_SNS_COMMBUS_T) = NULL;
    AX_VOID **pfnTbl = (AX_VOID **)ptSnsHdl;
    AX_U32 nSlot;

    if (NULL == ptSnsHdl) {
        return AX615_SNS_ERR_NULL_PTR;
    }

    nSlot = ax615_sns_is_legacy_abi() ? AX615_SNS_LEGACY_TBL_SLOT_BUS_INFO : AX615_SNS_TBL_SLOT_BUS_INFO;
    pfnSetBusInfo = (AX_S32 (*)(ISP_PIPE_ID, AX_SNS_COMMBUS_T))pfnTbl[nSlot];
    if (NULL == pfnSetBusInfo) {
        COMM_ISP_PRT("sensor driver has no set_bus_info callback\n");
        return AX615_SNS_ERR_NULL_PTR;
    }

    if (ax615_sns_is_legacy_abi()) {
        COMM_ISP_PRT("sensor driver uses the legacy abi, set bus info through slot %d\n", nSlot);
    }
    return pfnSetBusInfo(nPipeId, tSnsBusInfo);
}

AX_S32 COMMON_ISP_RegisterSns(AX_U8 nPipeId, AX_U8 nI2cDevNode, AX_SNS_CONNECT_TYPE_E eBusType,
                            AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl, AX_U8 nI2cAddr)
{
    AX_S32 axRet = 0;
    AX_SNS_COMMBUS_T tSnsBusInfo = {0};

    if (AX_NULL == ptSnsHdl) {
        COMM_ISP_PRT("AX_ISP Sensor Object NULL!\n");
        return -1;
    }

    /* ISP Register Sensor */
    axRet = AX_ISP_RegisterSensor(nPipeId, ptSnsHdl);
    if (axRet) {
        COMM_ISP_PRT("AX_ISP Register Sensor Failed, ret=0x%x.\n", axRet);
        return axRet;
    }

    /* confige i2c/spi dev node */
    if (ISP_SNS_CONNECT_I2C_TYPE == eBusType) {
        tSnsBusInfo.I2cDev = (AX_S8)nI2cDevNode;
        tSnsBusInfo.busType = ISP_SNS_CONNECT_I2C_TYPE;
    } else {
        tSnsBusInfo.SpiDev.bit4SpiDev = (AX_S8)nI2cDevNode;
        tSnsBusInfo.SpiDev.bit4SpiCs  = 0;
        tSnsBusInfo.busType = ISP_SNS_CONNECT_SPI_TYPE;
    }

    axRet = ax615_sensor_set_bus_info(ptSnsHdl, nPipeId, tSnsBusInfo);
    if (0 != axRet) {
        COMM_ISP_PRT("set sensor bus info failed with %#x!\n", axRet);
        return axRet;
    }
    COMM_ISP_PRT("set sensor bus idx %d\n", tSnsBusInfo.I2cDev);

    if (NULL != ptSnsHdl->pfn_sensor_set_slaveaddr) {
        axRet = ptSnsHdl->pfn_sensor_set_slaveaddr(nPipeId, nI2cAddr);
        if (0 != axRet) {
            COMM_ISP_PRT("set sensor slave addr failed with %#x!\n", axRet);
            return axRet;
        }
        COMM_ISP_PRT("set sensor slave addr %d\n", nI2cAddr);
    }

    return 0;
}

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

AX_S32 COMMON_ISP_ResetSnsObj(AX_U8 nPipeId, AX_U8 nDevId, AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl)
{
    AX_S32 axRet = 0;
    AX_U32 nResetGpio;

    if (AX_NULL == ptSnsHdl) {
        COMM_ISP_PRT("AX_ISP Sensor Object NULL!\n");
        return -1;
    }

    /* reset sensor */
    // if (nDevId == 2)
    //     nResetGpio = 68;
    // else if (nDevId == 1)
    //     nResetGpio = 67;
    // else
    //     nResetGpio = 70;

    //  On the AX615 EVB board, the reset gpio for cam0, cam1 and cam3 are all 70;
    //  a customer board overrides it with [sensorN] nResetGpio in the ini.
    nResetGpio = (AX_U32)COMMON_VIN_GetSensorResetGpioNum(nDevId);
    if (NULL != ptSnsHdl->pfn_sensor_reset) {
        axRet = ptSnsHdl->pfn_sensor_reset(nPipeId, nResetGpio);
        if (0 != axRet) {
            COMM_ISP_PRT("sensor reset failed with %#x!\n", axRet);
            return axRet;
        }
    } else {
        COMM_ISP_PRT("pfn_sensor_reset null!\n");
    }

    return 0;
}

AX_S32 COMMON_ISP_SetSnsAttr(AX_U8 nPipeId, AX_SNS_ATTR_T *ptSnsAttr, AX_SNS_CLK_ATTR_T *pstSnsClkAttr)
{
    AX_S32 axRet = 0;

    /* confige sensor attr */
    axRet = AX_ISP_SetSnsAttr(nPipeId, ptSnsAttr);
    if (0 != axRet) {
        COMM_ISP_PRT("AX_ISP_SetSnsAttr failed, nRet=0x%x.\n", axRet);
        return -1;
    }

    return axRet;
}

AX_S32 COMMON_ISP_RegisterAeAlgLib(AX_U8 nPipeId, AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl, AX_BOOL bUser3a,
                                   AX_ISP_AE_REGFUNCS_T *pAeFuncs)
{
    AX_S32 axRet = 0;
    AX_ISP_AE_REGFUNCS_T tAeFuncs = {0};

    if (AX_NULL == ptSnsHdl) {
        COMM_ISP_PRT("AX_ISP Sensor Object NULL!\n");
        return -1;
    }

    /* 3a get sensor config */
    COMM_ISP_PRT("bUser3a %d\n", bUser3a);
    if (!bUser3a) {
        tAeFuncs.pfnAe_Create = AX_ISP_ALG_AeCreate;
        tAeFuncs.pfnAe_Destroy = AX_ISP_ALG_AeDestroy;
        tAeFuncs.pfnAe_Init = AX_ISP_ALG_AeInit;
        tAeFuncs.pfnAe_Exit = AX_ISP_ALG_AeDeInit;
        tAeFuncs.pfnAe_Run  = AX_ISP_ALG_AeRun;
        tAeFuncs.pfnAe_Ctrl  = AX_ISP_ALG_AeCtrl;
    } else {
        tAeFuncs.pfnAe_Create = pAeFuncs->pfnAe_Create;
        tAeFuncs.pfnAe_Destroy = pAeFuncs->pfnAe_Destroy;
        tAeFuncs.pfnAe_Init = pAeFuncs->pfnAe_Init;
        tAeFuncs.pfnAe_Exit = pAeFuncs->pfnAe_Exit;
        tAeFuncs.pfnAe_Run  = pAeFuncs->pfnAe_Run;
        tAeFuncs.pfnAe_Ctrl  = pAeFuncs->pfnAe_Ctrl;
    }

    /* Register the sensor driver interface TO the AE library */
    axRet = AX_ISP_ALG_AeRegisterSensor(nPipeId, ptSnsHdl);
    if (axRet) {
        COMM_ISP_PRT("AX_ISP Register Sensor Failed, ret=0x%x.\n", axRet);
        return axRet;
    }

    /* Register ae alg */
    axRet = AX_ISP_RegisterAeLibCallback(nPipeId, &tAeFuncs);
    if (axRet) {
        COMM_ISP_PRT("AX_ISP Register ae callback Failed, ret=0x%x.\n", axRet);
        return axRet;

    }

    return axRet;
}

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


AX_S32 COMMON_ISP_RegisterAwbAlgLib(AX_U8 nPipeId, AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl, AX_BOOL bUser3a,
                                    AX_ISP_AWB_REGFUNCS_T *pAwbFuncs)
{
    AX_S32 axRet = 0;
    AX_ISP_AWB_REGFUNCS_T tAwbFuncs = {0};

    if (AX_NULL == ptSnsHdl) {
        COMM_ISP_PRT("AX_ISP Sensor Object NULL!\n");
        return -1;
    }

    /* 3a get sensor config */
    if (!bUser3a) {
        tAwbFuncs.pfnAwb_Create = AX_ISP_ALG_AwbCreate;
        tAwbFuncs.pfnAwb_Destroy = AX_ISP_ALG_AwbDestroy;
        tAwbFuncs.pfnAwb_Init = AX_ISP_ALG_AwbInit;
        tAwbFuncs.pfnAwb_Exit = AX_ISP_ALG_AwbDeInit;
        tAwbFuncs.pfnAwb_Run  = AX_ISP_ALG_AwbRun;
        tAwbFuncs.pfnAwb_Ctrl  = AX_ISP_ALG_AwbCtrl;
    } else {
        tAwbFuncs.pfnAwb_Create = pAwbFuncs->pfnAwb_Create;
        tAwbFuncs.pfnAwb_Destroy = pAwbFuncs->pfnAwb_Destroy;
        tAwbFuncs.pfnAwb_Init = pAwbFuncs->pfnAwb_Init;
        tAwbFuncs.pfnAwb_Exit = pAwbFuncs->pfnAwb_Exit;
        tAwbFuncs.pfnAwb_Run  = pAwbFuncs->pfnAwb_Run;
        tAwbFuncs.pfnAwb_Ctrl  = pAwbFuncs->pfnAwb_Ctrl;
    }

    /* Register the sensor driver interface TO the AWB library */
    axRet = AX_ISP_ALG_AwbRegisterSensor(nPipeId, ptSnsHdl);
    if (axRet) {
        COMM_ISP_PRT("AX_ISP Register Sensor Failed, ret=0x%x.\n", axRet);
        return axRet;
    }

    /* Register awb alg */
    axRet = AX_ISP_RegisterAwbLibCallback(nPipeId, &tAwbFuncs);
    if (axRet) {
        COMM_ISP_PRT("AX_ISP Register awb callback Failed, ret=0x%x.\n", axRet);
        return axRet;
    }

    return axRet;
}

AX_S32 COMMON_ISP_UnRegisterAwbAlgLib(AX_U8 nPipeId)
{
    AX_S32 axRet = 0;

    axRet = AX_ISP_ALG_AwbUnRegisterSensor(nPipeId);
    if (axRet) {
        COMM_ISP_PRT("AX_ISP awb unregister sensor Failed, ret=0x%x.\n", axRet);
        return axRet;
    }

    axRet = AX_ISP_UnRegisterAwbLibCallback(nPipeId);
    if (axRet) {
        COMM_ISP_PRT("AX_ISP Unregister Sensor Failed, ret=0x%x.\n", axRet);
        return axRet;
    }

    return axRet;
}


AX_S32 COMMON_ISP_RegisterLscAlgLib(AX_U8 nPipeId, AX_BOOL bUser3a, AX_ISP_LSC_REGFUNCS_T *pLscFuncs)
{
    AX_S32 axRet = 0;

    /* Register Lsc alg */
    axRet = AX_ISP_RegisterLscLibCallback(nPipeId, pLscFuncs);
    if (axRet) {
        COMM_ISP_PRT("AX_ISP Register Lsc callback Failed, ret=0x%x.\n", axRet);
        return axRet;
    }

    return axRet;
}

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


AX_S32 COMMON_ISP_RegisterAutokitLib(AX_U8 nPipeId)
{
    AX_ISP_AUTOKIT_FUNC_T tAutoLibFunc = {0};
    AX_ISP_AUTOKIT_LIB_T tAutoLib = {0};

    tAutoLib.nLibId = 1;
    snprintf(tAutoLib.szLibName, sizeof(tAutoLib.szLibName), "libax_autokit.so");

    tAutoLibFunc.pfnAutoKit_Init = AX_ISP_AUTOKIT_Init;
    tAutoLibFunc.pfnAutoKit_Deinit = AX_ISP_AUTOKIT_Deinit;
    tAutoLibFunc.pfnAutoKit_Ctrl = AX_ISP_AUTOKIT_Ctrl;
    tAutoLibFunc.pfnAutoKit_Process = AX_ISP_AUTOKIT_Process;

    AX_S32 ret = AX_ISP_RegisterAutoKitLib(nPipeId, &tAutoLib, &tAutoLibFunc);
    if (ret != 0) {
        COMM_ISP_PRT("Failed to register AutoKit library, ret=0x%x\n", ret);
        return ret;
    }

    return 0;
}


AX_S32 COMMON_ISP_UnRegisterAutokitLib(AX_U8 nPipeId)
{
    return AX_ISP_UnRegisterAutoKitLib(nPipeId);
}


AX_S32 COMMON_ISP_Init(AX_U8 nPipeId, AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl, AX_BOOL bRegisterSns,
                       AX_BOOL bUser3a, AX_ISP_AE_REGFUNCS_T *tAeFuncs, AX_ISP_AWB_REGFUNCS_T *tAwbFuncs,
                       AX_ISP_AF_REGFUNCS_T *tAfFuncs, AX_ISP_LSC_REGFUNCS_T *tLscFuncs, AX_CHAR *pIspParamsFile)
{
    AX_S32 axRet = 0;

    if (AX_NULL == ptSnsHdl) {
        COMM_ISP_PRT("AX_ISP Sensor Object NULL!\n");
        return -1;
    }

    axRet = AX_ISP_Create(nPipeId);
    if (0 != axRet) {
        COMM_ISP_PRT("[%u]:AX_ISP_Create failed, ret=0x%x\n", nPipeId, axRet);
        return -1;
    }

    axRet = COMMON_ISP_RegisterAutokitLib(nPipeId);
    if (0 != axRet) {
        COMM_ISP_PRT("[%u]:AX_ISP_RegisterAutoKitLib failed, ret=0x%x\n", nPipeId, axRet);
        return -1;
    }

    if (bRegisterSns) {
        /* ae alg register*/
        axRet = COMMON_ISP_RegisterAeAlgLib(nPipeId, ptSnsHdl, bUser3a, tAeFuncs);
        if (0 != axRet) {
            COMM_ISP_PRT("[%u]:RegisterAeAlgLib failed, ret=0x%x.\n", nPipeId, axRet);
            return -1;
        }

        /* awb alg register*/
        axRet = COMMON_ISP_RegisterAwbAlgLib(nPipeId, ptSnsHdl, bUser3a, tAwbFuncs);
        if (0 != axRet) {
            COMM_ISP_PRT("[%u]:RegisterAwbAlgLib failed, ret=0x%x.\n", nPipeId, axRet);
            return -1;
        }
    }

    if (strcmp(pIspParamsFile, "null.bin")) {
        axRet = AX_ISP_LoadBinParams(nPipeId, pIspParamsFile);
        if (0 != axRet) {
            COMM_ISP_PRT("AX_ISP_LoadBinParams ret=0x%x %s. The parameters in sensor.h will be used\n", axRet, pIspParamsFile);
        }
    }

    if(AX_NULL != tAfFuncs) {
        s_tAfFuncs = *tAfFuncs;
        if (AX_NULL != s_tAfFuncs.pfnCAf_Init) {
            s_tAfFuncs.pfnCAf_Init(nPipeId);
        }
    }

    axRet = AX_ISP_Open(nPipeId);
    if (0 != axRet) {
        COMM_ISP_PRT("AX_ISP_Open failed, ret=0x%x\n", axRet);
        return -1;
    }

    return axRet;
}

AX_S32 COMMON_ISP_DeInit(AX_U8 nPipeId, AX_BOOL bRegisterSns)
{
    AX_S32 axRet = 0;

    axRet |= AX_ISP_Close(nPipeId);
    if (0 != axRet) {
        COMM_ISP_PRT("[%u]:AX_ISP_Close failed, ret=0x%x.\n", nPipeId, axRet);
    }

    COMMON_ISP_UnRegisterAutokitLib(nPipeId);

    if (bRegisterSns) {
        COMMON_ISP_UnRegisterAeAlgLib(nPipeId);
        COMMON_ISP_UnRegisterAwbAlgLib(nPipeId);
    }

    if (AX_NULL != s_tAfFuncs.pfnCAf_Exit) {
        s_tAfFuncs.pfnCAf_Exit(nPipeId);
        memset(&s_tAfFuncs, 0, sizeof(AX_ISP_AF_REGFUNCS_T));
    }

    axRet |= AX_ISP_Destroy(nPipeId);
    if (0 != axRet) {
        COMM_ISP_PRT("[%u]:AX_ISP_Exit failed, ret=0x%x.\n", nPipeId, axRet);
    }

    return axRet;
}

AX_S32 COMMON_ISP_SetAeToManual(AX_U8 nPipeId)
{
    AX_S32 axRet = 0;
    AX_ISP_IQ_AE_PARAM_T tIspAeParam = {0};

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
