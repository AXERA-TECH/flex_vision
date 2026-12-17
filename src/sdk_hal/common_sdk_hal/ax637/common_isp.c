/**************************************************************************************************
 *
 * Copyright (c) 2019-2024 Axera Semiconductor Co., Ltd. All Rights Reserved.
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
#include "common_isp.h"
#include "common_sys.h"
#include "common_hw.h"

#define AX_LIB_SENSOR_PATH  "/opt/lib/"
static AX_ISP_AF_REGFUNCS_T s_tAfFuncs = {0};

/* i2c map cache; relayed via AX_SNS_ATTR_T at SetSnsAttr (replaces AX_ISP_SetSnsI2cMap). */
typedef struct _COMM_SNS_I2C_MAP_T_ {
    AX_S8   nI2cDev;
    AX_U8   nDevAddr;
    AX_BOOL bValid;
} COMM_SNS_I2C_MAP_T;
static COMM_SNS_I2C_MAP_T g_commSnsI2cMap[AX_VIN_MAX_PIPE_NUM] = {0};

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
extern AX_SENSOR_REGISTER_FUNC_T gSnsox08d10Obj;
extern AX_SENSOR_REGISTER_FUNC_T gSnsox02d10Obj;
extern AX_SENSOR_REGISTER_FUNC_T gSnssc132gsRawObj;
extern AX_SENSOR_REGISTER_FUNC_T gSnsgmax3405Obj;
#else
const static AX_SENSOR_LIB_TAB s_libSensorTab[] = {
#ifndef SAMPLE_SNS_DUMMY_NO_SUPPORT
    {SAMPLE_SNS_DUMMY,               "libsns_dummy.so",         "gSnsdummyObj"},
    {SAMPLE_SNS_DUMMY_ADV,              "libsns_dummy_adv.so",          "gSnsdummyAdvObj"},
    {SAMPLE_SNS_DUMMY_LVDS,          "libsns_dummy.so",         "gSnsdummyObj"},
#endif // SAMPLE_SNS_DUMMY_NO_SUPPORT
    {OMNIVISION_OX08B40,              "libsns_ox08b40.so",          "gSnsox08b40Obj"},
    {OMNIVISION_OS04A10,            "libsns_os04a10.so",        "gSnsos04a10Obj"},
    {OMNIVISION_OS04A10_LVDS,            "libsns_os04a10.so",        "gSnsos04a10Obj"},
    {OMNIVISION_RAW_OX08B40_ADV,      "libsns_ox08b40_adv.so",           "gSnsox08b40AdvObj"},
    {OMNIVISION_OX08B40_UNDECINFO,              "libsns_ox08b40.so",          "gSnsox08b40Obj"},
    {OMNIVISION_OX02D10,              "libsns_ox02d10.so",          "gSnsox02d10Obj"},
    {OMNIVISION_OX08D10,              "libsns_ox08d10.so",          "gSnsox08d10Obj"},
    {OMNIVISION_OX08B40_EMB,              "libsns_ox08b40.so",          "gSnsox08b40Obj"},
    {OMNIVISION_OX02D10_ADV,              "libsns_ox02d10_adv.so",          "gSnsox02d10AdvObj"},
    {OMNIVISION_OX08D10_ADV,              "libsns_ox08d10_adv.so",          "gSnsox08d10AdvObj"},
    {OMNIVISION_OV2311_ADV,              "libsns_ov2311_adv.so",          "gSnsov2311AdvObj"},
    {OMNIVISION_OX08D10_ADV_MIPI,      "libsns_ox08d10_adv.so",          "gSnsox08d10AdvObj"},
    {SMARTSENS_SC220AT_RAW_ADV,          "libsns_sc220at_raw_adv.so",          "gSnssc220atRawAdvObj"},
    {SMARTSENS_SC220AT_YUV_ADV,          "libsns_sc220at_yuv_adv.so",          "gSnssc220atYuvAdvObj"},
    {SMARTSENS_SC360AT_RAW_ADV,          "libsns_sc360at_raw_adv.so",          "gSnssc360atRawAdvObj"},
    {SMARTSENS_SC132GS,              "libsns_sc132gs_raw.so",         "gSnssc132gsRawObj"},
    {SONY_IMX273_LVDS,                "libsns_imx273.so",                "gSnsimx273Obj"},
    {OMNIVISION_OX01G10_YUV,            "libsns_ox01g10_yuv.so",          "gSnsox01g10Obj"},
    {OMNIVISION_OX01G10_YUV_ADV,        "libsns_ox01g10_yuv_adv.so",      "gSnsox01g10AdvObj"},
    {SAMPLE_CSITX_DUMMY,             "libsns_csitx_sensor.so",       "gSnsCsitxSensorObj"},
    {SAMPLE_CSITX_DUMMY_ADV,         "libsns_csitx_sensor_adv.so",   "gSnsCsitxSensorAdvObj"},
    {OMNIVISION_OX08D10_EMB,              "libsns_ox08d10.so",          "gSnsox08d10Obj"},
    {OMNIVISION_OX02F10,            "libsns_ox02f10.so",            "gSnsox02f10Obj"},
    {OMNIVISION_OG02C1B,            "libsns_og02c1b.so",            "gSnsog02c1bObj"},
    {GPIXEL_GMAX3405,               "libsns_gmax3405.so",           "gSnsgmax3405Obj"},
    {OMNIVISION_OS12D40,              "libsns_os12d40.so",          "gSnsos12d40Obj"},
    {OMNIVISION_OX02F10_ADV,              "libsns_ox02f10_adv.so",          "gSnsox02f10AdvObj"},
    {CHIPUP_XS9922B,              "libsns_xs9922b_adv.so",          "gSnsxs9922bAdvObj"},
    {CHIPUP_XS9915,              "libsns_xs9915_adv.so",          "gSnsxs9915AdvObj"},
    {OMNIVISION_OX01N1B_YUV_ADV,            "libsns_ox01n1b_adv.so",            "gSnsox01n1bAdvObj"},
    {OMNIVISION_OX01N1B_RAW8_ADV,            "libsns_ox01n1b_adv.so",            "gSnsox01n1bAdvObj"},
    {OMNIVISION_OX03J10_YUV_ADV,            "libsns_ox03j10_adv.so",            "gSnsox03j10AdvObj"},
    {IMAGEDESIGN_MIS20S1,                   "libsns_mis20s1.so",                "gSnsmis20s1Obj"},
    {OMNIVISION_OX05B1S_ADV,            "libsns_ox05b1s_adv.so",            "gSnsox05b1sAdvObj"},
    {SAMPLE_SNS_TYPE_BUTT,          "NULL",                     "NULL"},
};
#endif


#ifdef SAMPLE_BUILD_STATIC
AX_SENSOR_REGISTER_FUNC_T *COMMON_ISP_GetSnsObj(SAMPLE_SNS_TYPE_E eSnsType,
                                                const AX_CHAR *pSnsObjName,
                                                const AX_CHAR *pSnsLibName)
{
    AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl = NULL;

    (void)pSnsObjName;
    (void)pSnsLibName;

    switch (eSnsType) {
#ifndef SAMPLE_SNS_DUMMY_NO_SUPPORT
    case SAMPLE_SNS_DUMMY:
    case SAMPLE_SNS_DUMMY_LVDS:
        ptSnsHdl = &gSnsdummyObj;
        break;
    case OMNIVISION_OX02D10:
        ptSnsHdl = &gSnsox02d10Obj;
        break;
    case OMNIVISION_OX08D10:
        ptSnsHdl = &gSnsox08d10Obj;
        break;
#endif // SAMPLE_SNS_DUMMY_NO_SUPPORT
    case GPIXEL_GMAX3405:
        ptSnsHdl = &gSnsgmax3405Obj;
        break;
    default:
        ptSnsHdl = &gSnsdummyObj;
        break;
    }

    return ptSnsHdl;
}
#else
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
    AX_CHAR path[128] = {0};
    const AX_CHAR *sensor_lib_path_env = getenv("ENV_AX_SENSOR_LIB_PATH");
    const AX_CHAR *base_path = sensor_lib_path_env;

    if (NULL == base_path || '\0' == base_path[0]) {
        base_path = AX_LIB_SENSOR_PATH;
    }

    for (i = 0; i < sizeof(s_libSensorTab) / sizeof(s_libSensorTab[0]); i++) {
        if (eSnsType == s_libSensorTab[i].eSnsType) {
            int nPathLen = snprintf(path, sizeof(path), "%s%s%s", base_path,
                                    ('/' == base_path[strlen(base_path) - 1]) ? "" : "/",
                                    s_libSensorTab[i].libSnsName);
            if (nPathLen < 0 || (size_t)nPathLen >= sizeof(path)) {
                COMM_ISP_PRT("sensor lib path too long!\n");
                return NULL;
            }
            pSnsPath = (AX_CHAR *)path;
            pObjName = (AX_CHAR *)s_libSensorTab[i].pSnsObjName;
            break;
        }
    }

    /* Table lookup miss: use the sensor object/library names supplied by the ini.
     * This is how a sensor not adapted by this vendored layer (e.g. OG05B10) is loaded. */
    if ((NULL == pSnsPath) && (NULL != pSnsObjName) && (NULL != pSnsLibName) &&
        ('\0' != pSnsObjName[0]) && ('\0' != pSnsLibName[0])) {
        int nPathLen = snprintf(path, sizeof(path), "%s%s%s", base_path,
                                ('/' == base_path[strlen(base_path) - 1]) ? "" : "/",
                                pSnsLibName);
        if (nPathLen < 0 || (size_t)nPathLen >= sizeof(path)) {
            COMM_ISP_PRT("sensor lib path too long!\n");
            return NULL;
        }
        pSnsPath = (AX_CHAR *)path;
        pObjName = (AX_CHAR *)pSnsObjName;
        COMM_ISP_PRT("eSnsType=%d not in table, fallback to external obj=%s lib=%s\n",
                     eSnsType, pSnsObjName, pSnsLibName);
    }
    COMM_ISP_PRT("sensor lib path: %s\n", path);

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
    case SAMPLE_SNS_DUMMY_LVDS:
    case SAMPLE_SNS_TYPE_BUTT:
    case OMNIVISION_OS04A10:
    case OMNIVISION_OX02D10:
    case OMNIVISION_OX08D10:
    case OMNIVISION_OX05B1S_ADV:
    case OMNIVISION_OX08B40:
    case IMAGEDESIGN_MIS20S1:
        enBusType = ISP_SNS_CONNECT_I2C_TYPE;
        break;
    default:
        enBusType = ISP_SNS_CONNECT_I2C_TYPE;
        break;
    }

    return enBusType;
}

AX_S32 COMMON_ISP_RegisterSns(AX_U8 nPipeId, AX_U8 nDevId, AX_SNS_CONNECT_TYPE_E eBusType,
                            AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl, AX_U8 nI2cAddr, AX_S8 nI2cId)
{
    AX_S32 axRet = 0;
    AX_SNS_COMMBUS_T tSnsBusInfo = {0};

    if (AX_NULL == ptSnsHdl) {
        COMM_ISP_PRT("AX_ISP Sensor Object NULL!\n");
        return -1;
    }

    if (nPipeId >= AX_VIN_MAX_PIPE_NUM) {
        COMM_ISP_PRT("Invalid nPipeId %u!\n", (AX_U32)nPipeId);
        return -1;
    }

    /* ISP Register Sensor */
    axRet = AX_ISP_RegisterSensor(nPipeId, ptSnsHdl);
    if (axRet) {
        COMM_ISP_PRT("AX_ISP Register Sensor Failed, ret=0x%x.\n", axRet);
        return axRet;
    }

    /* confige i2c/spi dev id */
    if (ISP_SNS_CONNECT_I2C_TYPE == eBusType) {
        if (nI2cId >= 0) {
            tSnsBusInfo.I2cDev = nI2cId;
        } else {
            tSnsBusInfo.I2cDev = COMMON_ISP_GetI2cDevNode(nDevId);
        }
        tSnsBusInfo.busType = ISP_SNS_CONNECT_I2C_TYPE;
    } else {
        tSnsBusInfo.SpiDev.bit4SpiDev = COMMON_ISP_GetI2cDevNode(nDevId);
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
        COMM_ISP_PRT("not support set sensor bus info!\n");
        return -1;
    }

    if (NULL != ptSnsHdl->pfn_sensor_set_slaveaddr) {
        axRet = ptSnsHdl->pfn_sensor_set_slaveaddr(nPipeId, nI2cAddr);
        if (0 != axRet) {
            COMM_ISP_PRT("set sensor slave addr failed with %#x!\n", axRet);
            return axRet;
        }
        COMM_ISP_PRT("set sensor slave addr %d\n", nI2cAddr);
    }

    if (ISP_SNS_CONNECT_I2C_TYPE == eBusType) {
        /* cache i2c map; relayed via attr in COMMON_ISP_SetSnsAttr. */
        g_commSnsI2cMap[nPipeId].nI2cDev = tSnsBusInfo.I2cDev;
        g_commSnsI2cMap[nPipeId].nDevAddr = nI2cAddr;
        g_commSnsI2cMap[nPipeId].bValid = AX_TRUE;
    } else {
        /* non-I2C: invalidate cache to avoid relaying stale i2c map on this pipe. */
        g_commSnsI2cMap[nPipeId].bValid = AX_FALSE;
    }

    return 0;
}

AX_S32 COMMON_ISP_UnRegisterSns(AX_U8 nPipeId)
{
    AX_S32 axRet = 0;

    if (nPipeId >= AX_VIN_MAX_PIPE_NUM) {
        COMM_ISP_PRT("Invalid nPipeId %u!\n", (AX_U32)nPipeId);
        return -1;
    }

    axRet = AX_ISP_UnRegisterSensor(nPipeId);
    if (axRet) {
        COMM_ISP_PRT("AX_ISP Unregister Sensor Failed, ret=0x%x.\n", axRet);
        return axRet;
    }

    /* invalidate cached i2c map only after unregister succeeds. */
    g_commSnsI2cMap[nPipeId].bValid = AX_FALSE;

    return axRet;
}

AX_S32 COMMON_ISP_ResetSnsObj(AX_U8 nPipeId, AX_U8 nRxId, AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl)
{
    AX_S32 axRet = 0;
    AX_U32 nResetGpio;

    if (AX_NULL == ptSnsHdl) {
        COMM_ISP_PRT("AX_ISP Sensor Object NULL!\n");
        return -1;
    }

    /* reset sensor */
    if (nRxId == 0)
        nResetGpio = 9;
    else
        nResetGpio = 10;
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

    if (AX_NULL == ptSnsAttr) {
        COMM_ISP_PRT("AX_ISP Sensor Attr NULL!\n");
        return -1;
    }

    /* relay cached i2c map via attr. */
    if ((nPipeId < AX_VIN_MAX_PIPE_NUM) && g_commSnsI2cMap[nPipeId].bValid) {
        ptSnsAttr->nI2cDev = g_commSnsI2cMap[nPipeId].nI2cDev;
        ptSnsAttr->nDevAddr = g_commSnsI2cMap[nPipeId].nDevAddr;
    }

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
        COMM_ISP_PRT("AX_ISP Unregister ae callback Failed, ret=0x%x.\n", axRet);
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
        tAwbFuncs.pfnAwb_Init = AX_ISP_ALG_AwbInit;
        tAwbFuncs.pfnAwb_Exit = AX_ISP_ALG_AwbDeInit;
        tAwbFuncs.pfnAwb_Run  = AX_ISP_ALG_AwbRun;
        tAwbFuncs.pfnAwb_Ctrl  = AX_ISP_ALG_AwbCtrl;
    } else {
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
        COMM_ISP_PRT("AX_ISP Unregister awb callback Failed, ret=0x%x.\n", axRet);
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


AX_S32 COMMON_ISP_Init(AX_U8 nPipeId, AX_SENSOR_REGISTER_FUNC_T *ptSnsHdl, AX_BOOL bRegister3a,
                       AX_BOOL bUser3a, AX_ISP_AE_REGFUNCS_T *tAeFuncs, AX_ISP_AWB_REGFUNCS_T *tAwbFuncs,
                       AX_ISP_AF_REGFUNCS_T *tAfFuncs, AX_ISP_LSC_REGFUNCS_T *tLscFuncs, AX_CHAR *pIspParamsFile,
                       AX_RAW_TYPE_E nRawType)
{
    AX_S32 axRet = 0;
    AX_SNS_ATTR_T tSnsAttr = {0};

    if (AX_NULL == ptSnsHdl) {
        COMM_ISP_PRT("AX_ISP Sensor Object NULL!\n");
        return -1;
    }

    axRet = AX_ISP_Create(nPipeId);
    if (0 != axRet) {
        COMM_ISP_PRT("[%u]:AX_ISP_Create failed, ret=0x%x\n", nPipeId, axRet);
        return -1;
    }

    axRet = AX_ISP_GetSnsAttr(nPipeId, &tSnsAttr);
    if (0 != axRet) {
        COMM_ISP_PRT("[%u]:AX_ISP_GetSnsAttr failed, ret=0x%x\n", nPipeId, axRet);
        return -1;
    }

    if (bRegister3a && AX_SNS_SYNC_SLAVE != tSnsAttr.eMasterSlaveSel) {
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

    if (AX_SNS_SYNC_SLAVE != tSnsAttr.eMasterSlaveSel && strcmp(pIspParamsFile, "null.bin")) {
        axRet = AX_ISP_LoadBinParams(nPipeId, pIspParamsFile);
        if (0 != axRet) {
            COMM_ISP_PRT("AX_ISP_LoadBinParams ret=0x%x %s. The parameters in sensor.h will be used\n", axRet, pIspParamsFile);
        }
    }

    if (AX_SNS_SYNC_SLAVE != tSnsAttr.eMasterSlaveSel && AX_NULL != tAfFuncs) {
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

AX_S32 COMMON_ISP_DeInit(AX_U8 nPipeId, AX_BOOL bRegister3a, AX_RAW_TYPE_E nRawType)
{
    AX_S32 axRet = 0;
    AX_S32 attrRet = 0;
    AX_SNS_ATTR_T tSnsAttr = {0};

    attrRet = AX_ISP_GetSnsAttr(nPipeId, &tSnsAttr);
    if (0 != attrRet) {
        COMM_ISP_PRT("[%u]:AX_ISP_GetSnsAttr failed, ret=0x%x\n", nPipeId, attrRet);
    }

    axRet |= AX_ISP_Close(nPipeId);
    if (0 != axRet) {
        COMM_ISP_PRT("[%u]:AX_ISP_Close failed, ret=0x%x.\n", nPipeId, axRet);
    }

    if (AX_SNS_SYNC_SLAVE != tSnsAttr.eMasterSlaveSel && bRegister3a &&
        (nRawType != AX_RT_YUV422) && (nRawType != AX_RT_YUV420)) {
        COMMON_ISP_UnRegisterAeAlgLib(nPipeId);
        COMMON_ISP_UnRegisterAwbAlgLib(nPipeId);
    }

    if (AX_SNS_SYNC_SLAVE != tSnsAttr.eMasterSlaveSel && AX_NULL != s_tAfFuncs.pfnCAf_Exit) {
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

#ifdef SAMPLE_BUILD_STATIC
AX_SERDES_REGISTER_FUNC_T *COMMON_ISP_GetSerdesObj(AX_CHAR *pSerdesFullName)
{
    COMM_ISP_PRT("COMMON_ISP_GetSerdesObj do not support!\n");
    return AX_NULL;
}
#else
AX_SERDES_REGISTER_FUNC_T *COMMON_ISP_GetSerdesObj(AX_CHAR *pSerdesFullName)
{
    AX_SERDES_REGISTER_FUNC_T* (*get_register_func)(void) = AX_NULL;
    void *handler = NULL;
    AX_SERDES_REGISTER_FUNC_T *ptSnsHdl = NULL;

    handler = dlopen((void *)pSerdesFullName, RTLD_LAZY);
    if (NULL == handler) {
        COMM_ISP_PRT("open %s fail,msg:%s!\n", pSerdesFullName, dlerror());
        return NULL;
    }
    *(void **)(&get_register_func) = (void *)dlsym(handler, "get_register_func");
    if (!get_register_func) {
        ptSnsHdl = NULL;
        COMM_ISP_PRT("dlsym get_register_func fail!\n");
    } else {
        ptSnsHdl = get_register_func();
    }

    return ptSnsHdl;
}
#endif
