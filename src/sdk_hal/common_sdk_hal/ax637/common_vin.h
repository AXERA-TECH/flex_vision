/**************************************************************************************************
 *
 * Copyright (c) 2019-2024 Axera Semiconductor Co., Ltd. All Rights Reserved.
 *
 * This source file is the property of Axera Semiconductor Co., Ltd. and
 * may not be copied or distributed in any isomorphic form without the prior
 * written consent of Axera Semiconductor Co., Ltd.
 *
 **************************************************************************************************/

#ifndef __COMMON_VIN_H__
#define __COMMON_VIN_H__

#include "ax_vin_api.h"
#include "ax_base_type.h"
#include "ax_mipi_rx_api.h"
#include "ax_isp_3a_plus.h"


typedef struct _AX_SNS_CLK_ATTR_T_ {
    AX_U8               nSnsClkIdx;
    AX_SNS_CLK_RATE_E   eSnsClkRate;
} AX_SNS_CLK_ATTR_T;

typedef struct  {
    AX_U8   nDevId;
    AX_U8   nPipeId;
    AX_U8   nFrmCnt;
    AX_U8   nHdrMode;
    AX_BOOL bEmbValid;
    AX_VIN_PIPE_DUMP_NODE_E eDumpNode;
    AX_IMG_INFO_T *pstImgInfo;
    AX_IMG_INFO_T *pstNonImgInfo;
    AX_SNS_INTF_TYPE_E eSnsIntfType;
}COMMON_VIN_CTX_T;
typedef enum {
    SAMPLE_SNS_TYPE_NONE = -1,
    /* ov sensor */
    OMNIVISION_OX08B40 = 1,
    OMNIVISION_OS04A10 = 2,
    OMNIVISION_RAW_OX08B40_ADV = 2,
    OMNIVISION_OX08B40_UNDECINFO = 3,
    OMNIVISION_OX02D10 = 4,
    OMNIVISION_OX08D10 = 5,
    OMNIVISION_OX08B40_EMB = 6,
    OMNIVISION_OX02D10_ADV = 7,
    OMNIVISION_OX08D10_ADV = 8,
    OMNIVISION_OS04A10_LVDS = 9,
    OMNIVISION_OX08D10_ADV_MIPI = 10,
    OMNIVISION_OX01G10_YUV = 11,
    OMNIVISION_OX01G10_YUV_ADV = 12,
    OMNIVISION_OX08D10_EMB = 13,
    OMNIVISION_OS12D40 = 14,
    OMNIVISION_OX02F10 = 15,
    OMNIVISION_OX02F10_ADV = 16,
    OMNIVISION_OX01N1B_YUV_ADV = 17,
    OMNIVISION_OX01N1B_RAW8_ADV = 18,
    OMNIVISION_OG02C1B = 25,

    /* gpixel sensor */
    GPIXEL_GMAX3405 = 26,

    /* smartsens sensor */
    SMARTSENS_SC450AI = 19,
    SMARTSENS_SC132GS = 24,
    /*samsung sensor*/
    SAMSUNG_S5KJN1SQ03 = 20,

    /* smartsens sensor */
    SMARTSENS_SC220AT_RAW_ADV = 21,
    SMARTSENS_SC220AT_YUV_ADV = 22,
    SMARTSENS_SC360AT_RAW_ADV = 23,

    IMAGEDESIGN_MIS20S1 = 38,

    /* sony sensor */
    SONY_IMX273_LVDS = 40,

    /* chipup sensor */
    CHIPUP_XS9922B = 50,
    CHIPUP_XS9915 = 51,

    /* dummy sensor */
    SAMPLE_SNS_DUMMY = 100,
    SAMPLE_SNS_DUMMY_LVDS = 101,
    SAMPLE_SNS_DUMMY_ADV = 102,
    SAMPLE_CSITX_DUMMY = 110,
    SAMPLE_CSITX_DUMMY_ADV = 111,

    /* ov sensor */
    OMNIVISION_OX03J10_YUV_ADV = 200,
    OMNIVISION_OV2311_ADV = 201,
    OMNIVISION_OX05B1S_ADV = 202,

    SAMPLE_SNS_TYPE_BUTT,
} SAMPLE_SNS_TYPE_E;

typedef enum {
    SAMPLE_DSER_TYPE_NONE = -1,
    SAMPLE_DSER_MAX96712 = 0,
    SAMPLE_DSER_MAX96716A = 1,
    SAMPLE_DSER_MAX96712_3G = 2,
    SAMPLE_DSER_MAX96714_6G = 3,
    SAMPLE_DSER_MAX96724_3G = 4,
    SAMPLE_DES_DUMMY = 5,
    SAMPLE_DSER_MAX96716A_CABIN = 6,
    SAMPLE_DSER_MAX96714_3G = 7,
    SAMPLE_DSER_MAX96724_6G = 8,
    SAMPLE_DSER_TYPE_BUTT,
} SAMPLE_DSER_TYPE_E;

typedef enum {
    COMMON_VIN_NONE = -1,
    COMMON_VIN_LOADRAW = 0,
    COMMON_VIN_SENSOR = 1,
    COMMON_VIN_TPG = 2,
    COMMON_VIN_BUTT
} COMMON_VIN_MODE_E;

typedef enum {
    COMMON_PIPE_MODE_DEFAULT = 0,
    COMMON_SWITCH_PIPE_MODE_TO_IFE_PIPE,
    COMMON_SWITCH_PIPE_MODE_TO_IPC_PIPE_MODE2,
} COMMON_VIN_PIPE_WORK_MODE_E;


typedef enum {
    LOAD_RAW_NONE = -1,
    LOAD_RAW_IFE = 0,
    LOAD_RAW_ITP = 1,
    LOAD_RAW_RGB = 2,
    LOAD_RAW_YUV = 3,
    LOAD_RAW_BUTT
} SAMPLE_LOAD_RAW_NODE_E;

typedef enum {
    DUMP_NODE_INVALID = 0,
    DUMP_NODE_YUV,
    DUMP_NODE_IFE,
    DUMP_NODE_YUV_IFE,   /* yuv sensor: dump from ife wdma */
    DUMP_NODE_WBC,       /* raw sensor: dump from wbc by ife wdma */
    DUMP_NODE_RLTM,      /* raw sensor: dump from rltm by ife wdma */
    DUMP_NODE_WBC_YUV,   /* raw sensor: dump from wbc by yuv wdma */
    DUMP_NODE_RLTM_YUV,  /* raw sensor: dump from rltm by yuv wdma */
    DUMP_NODE_CLC,       /* raw sensor: dump from by yuv wdma */
    DUMP_NODE_DEHAZE,    /* raw sensor: dump from by yuv wdma */
} SAMPLE_DUMP_NODE_E;

typedef enum {
    VIN_RESET_INVALID = -1,
    VIN_RESET_DISABLE = 0,
    VIN_RESET_ENABLE = 1,
    VIN_RESET_BUTT
} VIN_RESET_MODE_E;

#ifndef COMM_VIN_PRT
#define COMM_VIN_PRT(fmt...)   \
do {\
    printf("[COMM_VIN][%s][%5d] ", __FUNCTION__, __LINE__);\
    printf(fmt);\
}while(0)
#endif


#ifdef __cplusplus
extern "C"
{
#endif

AX_S32 COMMON_VIN_StartMipi(AX_U8 nRxDev, AX_INPUT_MODE_E eInputMode, AX_MIPI_RX_ATTR_T *ptMipiAttr);
AX_S32 COMMON_VIN_StartLvds(AX_U8 nRxDev, AX_INPUT_MODE_E eInputMode, AX_LVDS_ATTR_T *ptAttr);
AX_S32 COMMON_VIN_StopMipi(AX_U8 devId);
AX_S32 COMMON_VIN_CreateDev(AX_U8 devId, AX_U32 nRxDev, AX_VIN_DEV_ATTR_T *pDevAttr, AX_VIN_DEV_BIND_PIPE_T *ptDevBindPipe);
AX_S32 COMMON_VIN_CreateDev_Adv(AX_U8 devId, AX_VIN_DEV_ATTR_ADV_T *pDevAttrAdv,
                            AX_VIN_DEV_BIND_PIPE_T *ptDevBindPipe);
AX_S32 COMMON_VIN_DestroyDev(AX_U8 devId);
AX_S32 COMMON_VIN_DestroyDev_Adv(AX_U8 devId);
AX_S32 COMMON_VIN_StartDev(AX_U8 devId, AX_BOOL bEnableDev, AX_VIN_DEV_ATTR_T *pDevAttr);
AX_S32 COMMON_VIN_StopDev(AX_U8 devId, AX_BOOL bEnableDev);

AX_S32 COMMON_VIN_SetPipeAttr(COMMON_VIN_MODE_E eSysMode, SAMPLE_LOAD_RAW_NODE_E eLoadRawNode, AX_U8 nPipeId, AX_VIN_PIPE_ATTR_T *pPipeAttr);
AX_S32 COMMON_VIN_SetDumpAttr(AX_U8 nPipeId, SAMPLE_DUMP_NODE_E eDumpNode);
AX_S32 COMMON_VIN_SetResetAttr(AX_U8 nPipeId, VIN_RESET_MODE_E eVinResetMode);
AX_S32 COMMON_VIN_SetFrmEffectMode(AX_U8 nPipeId, AX_VIN_FRM_EFFECT_MODE_E eFrmEffectMode);

AX_S32 COMMON_VIN_StartChn(AX_U8 pipe, AX_VIN_CHN_ATTR_T *ptChnAttr, AX_BOOL *pChnEn);
AX_S32 COMMON_VIN_StopChn(AX_U8 pipe);


AX_S32 COMMON_VIN_GetSnsConfig(SAMPLE_SNS_TYPE_E eSnsType,
                               AX_MIPI_RX_ATTR_T *ptMipiAttr, AX_SNS_ATTR_T *ptSnsAttr,
                               AX_SNS_CLK_ATTR_T *ptSnsClkAttr, AX_VIN_DEV_ATTR_T *pDevAttr,
                               AX_VIN_PIPE_ATTR_T *pPipeAttr, AX_VIN_CHN_ATTR_T *pChnAttr);
//advance
AX_S32 COMMON_VIN_GetSnsConfig_Adv(SAMPLE_SNS_TYPE_E eSnsType, SAMPLE_DSER_TYPE_E eDserType, AX_SNS_DSER_ATTR_T *tDserAttr,
                               AX_MIPI_RX_ATTR_T *ptMipiRx, AX_SNS_CLK_ATTR_T *ptSnsClkAttr, AX_VIN_DEV_ATTR_ADV_T *ptDevAttrAdv,
                               AX_VIN_PIPE_ATTR_T *pPipeAttr, AX_VIN_CHN_ATTR_T *pChnAttr);

AX_S32 COMMON_VIN_GetRawFrame(COMMON_VIN_CTX_T *pstVinCtx);
AX_S32 COMMON_VIN_GetYuvFrame(COMMON_VIN_CTX_T *pstVinCtx);
#ifdef __cplusplus
}
#endif

#endif
