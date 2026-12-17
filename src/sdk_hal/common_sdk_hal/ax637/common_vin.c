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

#include "ax_sensor_struct.h"
#include "ax_buffer_tool.h"
// #include "common_sys.h"
#include "ax_vin_api.h"
#include "common_vin.h"
#include "common_type.h"
#include "common_config.h"
#include "ax_sys_api.h"

// not necessary, and it should be used according to actual needs.
static AX_VOID __VIN_Reset_NotifyCallback(const AX_VOID *ptData) {
    COMM_VIN_PRT("vin_reset occurred.\n");
    return;
}

AX_S32 COMMON_VIN_GetSnsConfig(SAMPLE_SNS_TYPE_E eSnsType,
                               AX_MIPI_RX_ATTR_T *ptMipiAttr, AX_SNS_ATTR_T *ptSnsAttr,
                               AX_SNS_CLK_ATTR_T *ptSnsClkAttr, AX_VIN_DEV_ATTR_T *pDevAttr,
                               AX_VIN_PIPE_ATTR_T *pPipeAttr, AX_VIN_CHN_ATTR_T *pChnAttr)
{
    switch (eSnsType) {
    case SAMPLE_SNS_DUMMY:
        memcpy(ptMipiAttr, &gDummyMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gDummySnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gDummySnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gDummyDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        memcpy(pPipeAttr, &gDummyPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gDummyChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case SAMPLE_CSITX_DUMMY:
        memcpy(ptMipiAttr, &gCsitxDummyMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gCsitxDummySnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gCsitxDummySnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gCsitxDummyDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        memcpy(pPipeAttr, &gCsitxDummyPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gCsitxDummyChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case OMNIVISION_OX08B40:
        memcpy(ptMipiAttr, &gOx08b40RawMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gOx08b40RawSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gOx08b40RawSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gOx08b40RawDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        memcpy(pPipeAttr, &gOx08b40RawPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOx08b40RawChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case OMNIVISION_OS04A10:
        memcpy(ptMipiAttr, &gOs04a10MipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gOs04a10SnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gOs04a10SnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gOs04a10DevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        memcpy(pPipeAttr, &gOs04a10PipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOs04a10Chn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case SMARTSENS_SC450AI:
        memcpy(ptMipiAttr, &gSc450aiMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gSc450aiSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gSc450aiSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gSc450aiDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        memcpy(pPipeAttr, &gSc450aiPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gSc450aiChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case SMARTSENS_SC132GS:
        memcpy(ptMipiAttr, &gSc132gsMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gSc132gsSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gSc132gsSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gSc132gsDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        memcpy(pPipeAttr, &gSc132gsPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gSc132gsChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case SAMSUNG_S5KJN1SQ03:
        memcpy(ptMipiAttr, &gs5kjn1sq03MipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gs5kjn1sq03SnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gs5kjn1sq03SnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gs5kjn1sq03DevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        memcpy(pPipeAttr, &gs5kjn1sq03PipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gs5kjn1sq03Chn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case OMNIVISION_OX08B40_UNDECINFO:
        memcpy(ptMipiAttr, &gOx08b40RawMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gOx08b40RawSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gOx08b40RawSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gOx08b40UndecDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        memcpy(pPipeAttr, &gOx08b40RawPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOx08b40RawChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case OMNIVISION_OX02D10:
        memcpy(ptMipiAttr, &gOx02d10RawMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gOx02d10RawSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gOx02d10RawSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gOx02d10RawDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        memcpy(pPipeAttr, &gOx02d10RawPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOx02d10RawChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case OMNIVISION_OX08D10:
        memcpy(ptMipiAttr, &gOx08d10RawMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gOx08d10RawSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gOx08d10RawSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gOx08d10RawDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        memcpy(pPipeAttr, &gOx08d10RawPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOx08d10RawChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case OMNIVISION_OX01G10_YUV:
        memcpy(ptMipiAttr, &gOx01g10YuvMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gOx01g10YuvSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gOx01g10YuvSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gOx01g10YuvDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        memcpy(pPipeAttr, &gOx01g10YuvPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOx01g10YuvChnAttr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case SAMPLE_SNS_DUMMY_LVDS:
        memcpy(ptSnsAttr, &gLvdsSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gLvdsSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gLvdsDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        memcpy(pPipeAttr, &gLvdsPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gLvdsChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case OMNIVISION_OX08B40_EMB:
        memcpy(ptMipiAttr, &gOx08b40RawMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gOx08b40RawEmbSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gOx08b40RawSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gOx08b40RawEmbDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        memcpy(pPipeAttr, &gOx08b40RawPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOx08b40RawChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case OMNIVISION_OS04A10_LVDS:
        memcpy(ptMipiAttr, &gOs04a10LvdsMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gOs04a10LvdsSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gOs04a10LvdsSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gOs04a10LvdsDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        memcpy(pPipeAttr, &gOs04a10LvdsPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOs04a10LvdsChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case SONY_IMX273_LVDS:
        memcpy(ptMipiAttr, &gImx273LvdsMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gImx273LvdsSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gImx273LvdsSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gImx273LvdsDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        memcpy(pPipeAttr, &gImx273LvdsPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gImx273LvdsChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case OMNIVISION_OX08D10_EMB:
        memcpy(ptMipiAttr, &gOx08d10RawMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gOx08d10RawSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gOx08d10RawSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gOx08d10RawEmbDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        memcpy(pPipeAttr, &gOx08d10RawPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOx08d10RawChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case OMNIVISION_OX02F10:
        memcpy(ptMipiAttr, &gOx02f10RawMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gOx02f10RawSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gOx02f10RawSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gOx02f10RawDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        memcpy(pPipeAttr, &gOx02f10RawPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOx02f10RawChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case OMNIVISION_OG02C1B:
        memcpy(ptMipiAttr, &gOg02c1bRawMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gOg02c1bRawSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gOg02c1bRawSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gOg02c1bRawDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        memcpy(pPipeAttr, &gOg02c1bRawPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOg02c1bRawChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case GPIXEL_GMAX3405:
        memcpy(ptMipiAttr, &gGmax3405RawMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gGmax3405RawSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gGmax3405RawSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gGmax3405RawDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        memcpy(pPipeAttr, &gGmax3405RawPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gGmax3405RawChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case OMNIVISION_OS12D40:
        memcpy(ptMipiAttr, &gOs12d40RawMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gOs12d40RawSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gOs12d40RawSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gOs12d40RawDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        memcpy(pPipeAttr, &gOs12d40RawPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOs12d40RawChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case IMAGEDESIGN_MIS20S1:
        memcpy(ptMipiAttr, &gMis20s1RawMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gMis20s1RawSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gMis20s1RawSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gMis20s1RawDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        memcpy(pPipeAttr, &gMis20s1RawPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gMis20s1RawChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    default:
        COMM_VIN_PRT("Not support eSnsType %d\n", eSnsType);
        return -1;
    }

    return 0;
}

AX_S32 COMMON_VIN_StartMipi(AX_U8 nRxDev, AX_INPUT_MODE_E eInputMode, AX_MIPI_RX_ATTR_T *ptMipiAttr)
{
    AX_S32 nRet = 0;
    AX_MIPI_RX_DEV_T  tMipiDev = {0};

    tMipiDev.eInputMode = eInputMode;
    memcpy(&tMipiDev.tMipiAttr, ptMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
    if (tMipiDev.tMipiAttr.eLaneNum == AX_MIPI_DATA_LANE_4)
        AX_MIPI_RX_SetLaneCombo(AX_LANE_COMBO_MODE_0);
    else
        AX_MIPI_RX_SetLaneCombo(AX_LANE_COMBO_MODE_1);

    nRet = AX_MIPI_RX_SetAttr(nRxDev, &tMipiDev);
    if (0 != nRet) {
        COMM_VIN_PRT("AX_MIPI_RX_SetAttr failed, ret=0x%x.\n", nRet);
        return -1;
    }

    nRet = AX_MIPI_RX_Reset(nRxDev);
    if (0 != nRet) {
        COMM_VIN_PRT("AX_MIPI_RX_Reset, ret=0x%x.\n", nRet);
        return -1;
    }

    nRet = AX_MIPI_RX_Start(nRxDev);
    if (0 != nRet) {
        COMM_VIN_PRT("AX_MIPI_RX_Start failed, ret=0x%x.\n", nRet);
        return -1;
    }

    return 0;
}

AX_S32 COMMON_VIN_StartLvds(AX_U8 nRxDev, AX_INPUT_MODE_E eInputMode, AX_LVDS_ATTR_T *ptAttr)
{
    AX_S32 nRet = 0;
    AX_MIPI_RX_DEV_T  tMipiDev = {0};

    tMipiDev.eInputMode = eInputMode;
    memcpy(&tMipiDev.tLvdsAttr, ptAttr, sizeof(AX_LVDS_ATTR_T));
    COMM_VIN_PRT("\n COMMON_VIN_StartLvds eInputMode=%d clk[0]=%d \n",tMipiDev.eInputMode,tMipiDev.tLvdsAttr.nClkLane[0]);
    nRet = AX_MIPI_RX_SetAttr(nRxDev, &tMipiDev);
    if (0 != nRet) {
        COMM_VIN_PRT("AX_MIPI_RX_SetAttr failed, ret=0x%x.\n", nRet);
        return -1;
    }

    nRet = AX_MIPI_RX_Reset(nRxDev);
    if (0 != nRet) {
        COMM_VIN_PRT("AX_MIPI_RX_Reset, ret=0x%x.\n", nRet);
        return -1;
    }

    nRet = AX_MIPI_RX_Start(nRxDev);
    if (0 != nRet) {
        COMM_VIN_PRT("AX_MIPI_RX_Start failed, ret=0x%x.\n", nRet);
        return -1;
    }

    return 0;
}

AX_S32 COMMON_VIN_StopMipi(AX_U8 nRxDev)
{
    AX_S32 axRet;

    axRet = AX_MIPI_RX_Stop(nRxDev);
    if (0 != axRet) {
        COMM_VIN_PRT("AX_MIPI_RX_Stop failed, ret=0x%x.\n", axRet);
    }

    return 0;
}


AX_S32 COMMON_VIN_StartDev(AX_U8 devId, AX_BOOL bEnableDev, AX_VIN_DEV_ATTR_T *pDevAttr)
{
    AX_S32 nRet = 0;
    AX_VIN_DUMP_ATTR_T  tDumpAttr = {0};

    if (bEnableDev) {
        if (AX_VIN_DEV_OFFLINE == pDevAttr->eDevMode) {
            tDumpAttr.bEnable = AX_TRUE;
            tDumpAttr.nDepth = 3;
            nRet = AX_VIN_SetDevDumpAttr(devId, AX_VIN_DUMP_QUEUE_TYPE_DEV, &tDumpAttr);
            if (0 != nRet) {
                COMM_VIN_PRT(" AX_VIN_SetDevDumpAttr failed, ret=0x%x.\n", nRet);
                return -1;
            }
        }

        nRet = AX_VIN_EnableDev(devId);
        if (0 != nRet) {
            COMM_VIN_PRT("AX_VIN_EnableDev failed, ret=0x%x.\n", nRet);
            return -1;
        }
    }

    return 0;
}

AX_S32 COMMON_VIN_StopDev(AX_U8 devId, AX_BOOL bEnableDev)
{
    AX_S32 axRet;
    AX_VIN_DEV_ATTR_T tDevAttr = {0};
    AX_VIN_DUMP_ATTR_T tDumpAttr = {0};

    AX_VIN_GetDevAttr(devId, &tDevAttr);

    if (bEnableDev) {
        axRet = AX_VIN_DisableDev(devId);
        if (0 != axRet) {
            COMM_VIN_PRT("AX_VIN_DisableDev failed, devId=%d, ret=0x%x.\n", devId, axRet);
        }

        if (AX_VIN_DEV_OFFLINE == tDevAttr.eDevMode) {
            tDumpAttr.bEnable = AX_FALSE;
            axRet = AX_VIN_SetDevDumpAttr(devId, AX_VIN_DUMP_QUEUE_TYPE_DEV, &tDumpAttr);
            if (0 != axRet) {
                COMM_VIN_PRT(" AX_VIN_SetSnsDumpAttr failed, ret=0x%x.\n", axRet);
            }
        }

    }

    return 0;
}

AX_S32 COMMON_VIN_CreateDev(AX_U8 devId, AX_U32 nRxDev, AX_VIN_DEV_ATTR_T *pDevAttr,
                            AX_VIN_DEV_BIND_PIPE_T *ptDevBindPipe)
{
    AX_S32 nRet = 0;
    nRet = AX_VIN_CreateDev(devId, pDevAttr);
    if (0 != nRet) {
        COMM_VIN_PRT("AX_VIN_CreateDev failed, ret=0x%x.\n", nRet);
        return -1;
    }

    nRet = AX_VIN_SetDevAttr(devId, pDevAttr);
    if (0 != nRet) {
        COMM_VIN_PRT("AX_VIN_CreateDev failed, ret=0x%x.\n", nRet);
        return -1;
    }

    nRet = AX_VIN_SetDevBindPipe(devId, ptDevBindPipe);
    if (0 != nRet) {
        COMM_VIN_PRT("AX_VIN_SetDevBindPipe failed, ret=0x%x\n", nRet);
        return -1;
    }

    nRet = AX_VIN_SetDevBindMipi(devId, nRxDev);
    if (0 != nRet) {
        COMM_VIN_PRT("AX_VIN_SetDevBindMipi failed, ret=0x%x\n", nRet);
        return -1;
    }

    return 0;
}

AX_S32 COMMON_VIN_CreateDev_Adv(AX_U8 devId, AX_VIN_DEV_ATTR_ADV_T *pDevAttrAdv,
                            AX_VIN_DEV_BIND_PIPE_T *ptDevBindPipe)
{
    AX_S32 nRet = 0;
    nRet = AX_VIN_CreateDev_Adv(devId, pDevAttrAdv);
    if (0 != nRet) {
        COMM_VIN_PRT("AX_VIN_CreateDev_Adv failed, ret=0x%x.\n", nRet);
        return -1;
    }

    nRet = AX_VIN_SetDevBindPipe(devId, ptDevBindPipe);
    if (0 != nRet) {
        COMM_VIN_PRT("AX_VIN_SetDevBindPipe failed, ret=0x%x\n", nRet);
        return -1;
    }

    return 0;
}

AX_S32 COMMON_VIN_DestroyDev(AX_U8 devId)
{
    AX_S32 axRet;

    axRet = AX_VIN_DestroyDev(devId);
    if (0 != axRet) {
        COMM_VIN_PRT("AX_VIN_DestroyDev failed, devId=%d, ret=0x%x.\n", devId, axRet);
    }

    return 0;
}

AX_S32 COMMON_VIN_DestroyDev_Adv(AX_U8 devId)
{
    AX_S32 axRet;

    axRet = AX_VIN_DestroyDev_Adv(devId);
    if (0 != axRet) {
        COMM_VIN_PRT("AX_VIN_DestroyDev_Adv failed, devId=%d, ret=0x%x.\n", devId, axRet);
    }

    return 0;
}

AX_S32 COMMON_VIN_SetPipeAttr(COMMON_VIN_MODE_E eSysMode, SAMPLE_LOAD_RAW_NODE_E eLoadRawNode, AX_U8 nPipeId,
                              AX_VIN_PIPE_ATTR_T *pPipeAttr)
{
    AX_S32 axRet;
    //AX_VIN_DUMP_ATTR_T sPipeDumpAttr = {0};
    //AX_VIN_DUMP_ATTR_T *pPipeDump = &sPipeDumpAttr;
    AX_U8 nPipeWorkMode = 0;

    axRet = AX_VIN_CreatePipe(nPipeId, pPipeAttr);
    if (0 != axRet) {
        COMM_VIN_PRT("AX_VIN_CreatePipe failed, ret=0x%x.\n", axRet);
        return -1;
    }
    axRet = AX_VIN_SetPipeAttr(nPipeId, pPipeAttr);
    if (0 != axRet) {
        COMM_VIN_PRT("AX_VI_SetPipeAttr failed, nRet = 0x%x.\n", axRet);
        return -1;
    }

    nPipeWorkMode = (AX_U8)pPipeAttr->ePipeWorkMode;
    switch (nPipeWorkMode) {
    case AX_VIN_PIPE_NORMAL_MODE1:
        if (COMMON_VIN_LOADRAW == eSysMode && LOAD_RAW_ITP == eLoadRawNode) {
            axRet = AX_VIN_SetPipeFrameSource(nPipeId, AX_VIN_FRAME_SOURCE_ID_ITP,
                                              AX_VIN_FRAME_SOURCE_TYPE_USER);  // IFE + ITP RAW+RGB+YUV DOMAIN
            if (axRet) {
                COMM_PRT("pipe %d src %d  frame source set failed....\n", nPipeId, AX_VIN_FRAME_SOURCE_ID_ITP);
            }
            break;
        } else if (COMMON_VIN_LOADRAW == eSysMode) {
            axRet = AX_VIN_SetPipeFrameSource(nPipeId, AX_VIN_FRAME_SOURCE_ID_IFE, AX_VIN_FRAME_SOURCE_TYPE_USER);
            if (axRet)
                COMM_PRT("pipe %d src %d frame source set failed....\n", nPipeId, AX_VIN_FRAME_SOURCE_ID_IFE);
        } else if (LOAD_RAW_ITP == eLoadRawNode) {
            axRet = AX_VIN_SetPipeFrameSource(nPipeId, AX_VIN_FRAME_SOURCE_ID_ITP, AX_VIN_FRAME_SOURCE_TYPE_USER);
            if (axRet)
                COMM_PRT("pipe %d src %d frame source set failed....\n", nPipeId, AX_VIN_FRAME_SOURCE_ID_ITP);
            axRet = AX_VIN_SetPipeFrameSource(nPipeId, AX_VIN_FRAME_SOURCE_ID_IFE, AX_VIN_FRAME_SOURCE_TYPE_DEV);
            if (axRet)
                COMM_PRT("pipe %d src %d frame source set failed....\n", nPipeId, AX_VIN_FRAME_SOURCE_ID_IFE);
        } else {
            axRet = AX_VIN_SetPipeFrameSource(nPipeId, AX_VIN_FRAME_SOURCE_ID_IFE, AX_VIN_FRAME_SOURCE_TYPE_DEV);
            if (axRet)
                COMM_PRT("pipe %d src %d frame source set failed....\n", nPipeId, AX_VIN_FRAME_SOURCE_ID_IFE);
        }
        break;
    case AX_VIN_PIPE_SUB_YUV_MODE:
        if (COMMON_VIN_LOADRAW == eSysMode) {
            axRet = AX_VIN_SetPipeFrameSource(nPipeId, AX_VIN_FRAME_SOURCE_ID_IFE, AX_VIN_FRAME_SOURCE_TYPE_USER);
            if (axRet)
                COMM_PRT("pipe %d src %d frame source set failed....\n", nPipeId, AX_VIN_FRAME_SOURCE_ID_IFE);
            axRet = AX_VIN_SetPipeFrameSource(nPipeId, AX_VIN_FRAME_SOURCE_ID_YUV, AX_VIN_FRAME_SOURCE_TYPE_USER);
            if (axRet)
                COMM_PRT("pipe %d src %d frame source set failed....\n", nPipeId, AX_VIN_FRAME_SOURCE_ID_YUV);
        } else {
            axRet = AX_VIN_SetPipeFrameSource(nPipeId, AX_VIN_FRAME_SOURCE_ID_IFE, AX_VIN_FRAME_SOURCE_TYPE_DEV);
            if (axRet)
                COMM_PRT("pipe %d src %d frame source set failed....\n", nPipeId, AX_VIN_FRAME_SOURCE_ID_IFE);
            axRet = AX_VIN_SetPipeFrameSource(nPipeId, AX_VIN_FRAME_SOURCE_ID_YUV, AX_VIN_FRAME_SOURCE_TYPE_DEV);
            if (axRet)
                COMM_PRT("pipe %d src %d frame source set failed....\n", nPipeId, AX_VIN_FRAME_SOURCE_ID_YUV);
        }
        break;
    case AX_VIN_PIPE_SUB_IFE_MODE://ife pipe
    case AX_VIN_PIPE_SUB_IFE_MODE1:
        if (COMMON_VIN_LOADRAW == eSysMode) {
            axRet = AX_VIN_SetPipeFrameSource(nPipeId, AX_VIN_FRAME_SOURCE_ID_IFE, AX_VIN_FRAME_SOURCE_TYPE_USER);
            if (axRet)
                COMM_PRT("pipe %d src %d frame source set failed....\n", nPipeId, AX_VIN_FRAME_SOURCE_ID_IFE);
        } else {
            axRet = AX_VIN_SetPipeFrameSource(nPipeId, AX_VIN_FRAME_SOURCE_ID_IFE, AX_VIN_FRAME_SOURCE_TYPE_DEV);
            if (axRet)
                COMM_PRT("pipe %d src %d frame source set failed....\n", nPipeId, AX_VIN_FRAME_SOURCE_ID_IFE);
        }
        break;
    default:
        COMM_PRT("pipe work mode %d.\n", pPipeAttr->ePipeWorkMode);
        break;
    }

    return 0;
}

AX_S32 COMMON_VIN_StartChn(AX_U8 pipe, AX_VIN_CHN_ATTR_T *ptChnAttr, AX_BOOL *pChnEn)
{
    AX_S32 nRet = 0;
    AX_S32 chn = 0;

    if (ptChnAttr == AX_NULL || ptChnAttr->nWidth == 0 || ptChnAttr->nHeight == 0) {
        COMM_VIN_PRT("Invalid param\n");
        return -1;
    }
    for (chn = 0; chn < AX_VIN_CHN_ID_MAX; chn++) {
        nRet = AX_VIN_SetChnAttr(pipe, chn, &ptChnAttr[chn]);
        if (0 != nRet) {
            COMM_VIN_PRT("AX_VIN_SetChnAttr failed, nRet=0x%x.\n", nRet);
            return -1;
        }
        if(pChnEn[chn] == AX_TRUE) {
            nRet = AX_VIN_EnableChn(pipe, chn);
            if (0 != nRet) {
                COMM_VIN_PRT("AX_VIN_EnableChn failed, nRet=0x%x.\n", nRet);
                return -1;
            }
        }
    }

    return 0;
}

AX_S32 COMMON_VIN_StopChn(AX_U8 pipe)
{
    AX_S32 nRet = 0;
    AX_S32 chn = 0;

    for (chn = 0; chn < AX_VIN_CHN_ID_MAX; chn++) {
        nRet = AX_VIN_DisableChn(pipe, chn);
        if (0 != nRet) {
            COMM_VIN_PRT("AX_VIN_DisableChn failed, nRet=0x%x.\n", nRet);
            return -1;
        }
    }

    return 0;
}

AX_S32 COMMON_VIN_GetSnsConfig_Adv(SAMPLE_SNS_TYPE_E eSnsType, SAMPLE_DSER_TYPE_E eDserType, AX_SNS_DSER_ATTR_T *tDserAttr,
                               AX_MIPI_RX_ATTR_T *ptMipiRx, AX_SNS_CLK_ATTR_T *ptSnsClkAttr, AX_VIN_DEV_ATTR_ADV_T *ptDevAttrAdv,
                               AX_VIN_PIPE_ATTR_T *pPipeAttr, AX_VIN_CHN_ATTR_T *pChnAttr)
{
    switch (eSnsType) {
    case OMNIVISION_RAW_OX08B40_ADV:
        memcpy(ptMipiRx, &gOx08b40RawMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptDevAttrAdv, &gOx08b40RawDevAdvAttr, sizeof(AX_VIN_DEV_ATTR_ADV_T));
        memcpy(pPipeAttr, &gOx08b40RawPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOx08b40RawChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(ptSnsClkAttr, &gOx08b40RawSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        break;
    case OMNIVISION_OX02D10_ADV:
        memcpy(ptMipiRx, &gOx02d10RawMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptDevAttrAdv, &gOx02d10RawDevAdvAttr, sizeof(AX_VIN_DEV_ATTR_ADV_T));
        memcpy(pPipeAttr, &gOx02d10RawPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOx02d10RawChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(ptSnsClkAttr, &gOx02d10RawSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        break;
    case OMNIVISION_OV2311_ADV:
        memcpy(ptMipiRx, &gOv2311RawMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptDevAttrAdv, &gOv2311RawDevAdvAttr, sizeof(AX_VIN_DEV_ATTR_ADV_T));
        memcpy(pPipeAttr, &gOv2311RawPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOv2311RawChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(ptSnsClkAttr, &gOv2311RawSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        break;
    case OMNIVISION_OX08D10_ADV:
        memcpy(ptMipiRx, &gOx08d10RawMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptDevAttrAdv, &gOx08d10RawDevAdvAttr, sizeof(AX_VIN_DEV_ATTR_ADV_T));
        memcpy(pPipeAttr, &gOx08d10RawPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOx08d10RawChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(ptSnsClkAttr, &gOx08d10RawSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        break;
    case OMNIVISION_OX08D10_ADV_MIPI:
        memcpy(ptMipiRx, &gOx08d10RawMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptDevAttrAdv, &gOx08d10RawDevAdvMipiAttr, sizeof(AX_VIN_DEV_ATTR_ADV_T));
        memcpy(pPipeAttr, &gOx08d10RawPipeMipiAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOx08d10RawChn0MipiAttr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(ptSnsClkAttr, &gOx08d10RawSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        break;
    case SMARTSENS_SC360AT_RAW_ADV:
        memcpy(ptMipiRx, &gSc360atRawMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptDevAttrAdv, &gSc360atRawDevAdvAttr, sizeof(AX_VIN_DEV_ATTR_ADV_T));
        memcpy(pPipeAttr, &gSc360atRawPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gSc360atRawChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(ptSnsClkAttr, &gSc360atRawSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        break;
    case SMARTSENS_SC220AT_RAW_ADV:
        memcpy(ptMipiRx, &gSc220atRawMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptDevAttrAdv, &gSc220atRawDevAdvAttr, sizeof(AX_VIN_DEV_ATTR_ADV_T));
        memcpy(pPipeAttr, &gSc220atRawPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gSc220atRawChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(ptSnsClkAttr, &gSc220atRawSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        break;
    case SMARTSENS_SC220AT_YUV_ADV:
        memcpy(ptMipiRx, &gSc220atYuvMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptDevAttrAdv, &gSc220atYuvDevAdvAttr, sizeof(AX_VIN_DEV_ATTR_ADV_T));
        memcpy(pPipeAttr, &gSc220atYuvPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gSc220atYuvChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(ptSnsClkAttr, &gSc220atYuvSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        break;
    case OMNIVISION_OX01G10_YUV_ADV:
        memcpy(ptMipiRx, &gOx01g10YuvMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptDevAttrAdv, &gOx01g10YuvDevAdvAttr, sizeof(AX_VIN_DEV_ATTR_ADV_T));
        memcpy(pPipeAttr, &gOx01g10YuvPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOx01g10YuvChnAttr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(ptSnsClkAttr, &gOx01g10YuvSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        break;
    case OMNIVISION_OX02F10_ADV:
        memcpy(ptMipiRx, &gOx02f10RawMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptDevAttrAdv, &gOx02f10RawDevAdvAttr, sizeof(AX_VIN_DEV_ATTR_ADV_T));
        memcpy(pPipeAttr, &gOx02f10RawPipeAdvAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOx02f10RawChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(ptSnsClkAttr, &gOx02f10RawSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        break;
    case CHIPUP_XS9922B:
        memcpy(ptMipiRx, &gXs9922bMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptDevAttrAdv, &gXs9922bDevAdvAttr, sizeof(AX_VIN_DEV_ATTR_ADV_T));
        memcpy(pPipeAttr, &gXs9922bPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gXs9922bChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(ptSnsClkAttr, &gXs9922bSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        break;
    case CHIPUP_XS9915:
        memcpy(ptMipiRx, &gXs9915MipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptDevAttrAdv, &gXs9915DevAdvAttr, sizeof(AX_VIN_DEV_ATTR_ADV_T));
        memcpy(pPipeAttr, &gXs9915PipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gXs9915Chn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(ptSnsClkAttr, &gXs9915SnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        break;
    case SAMPLE_SNS_DUMMY_ADV:
        memcpy(ptMipiRx, &gDummyAdvMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptDevAttrAdv, &gDummyDevAdvAttr, sizeof(AX_VIN_DEV_ATTR_ADV_T));
        memcpy(pPipeAttr, &gDummyAdvPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gDummyAdvChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(ptSnsClkAttr, &gDummyAdvSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        break;
    case SAMPLE_CSITX_DUMMY_ADV:
        memcpy(ptMipiRx, &gCsitxDummyMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptDevAttrAdv, &gCsitxDummyDevAdvAttr, sizeof(AX_VIN_DEV_ATTR_ADV_T));
        memcpy(pPipeAttr, &gCsitxDummyPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gCsitxDummyChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(ptSnsClkAttr, &gCsitxDummySnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        break;
    case OMNIVISION_OX01N1B_YUV_ADV:
        memcpy(ptMipiRx, &gOx01n1bYuvMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptDevAttrAdv, &gOx01n1bYuvDevAdvAttr, sizeof(AX_VIN_DEV_ATTR_ADV_T));
        memcpy(pPipeAttr, &gOx01n1bYuvPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOx01n1bYuvChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(ptSnsClkAttr, &gOx01n1bYuvSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        break;
    case OMNIVISION_OX01N1B_RAW8_ADV:
        memcpy(ptMipiRx, &gOx01n1bRaw8MipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptDevAttrAdv, &gOx01n1bRaw8DevAdvAttr, sizeof(AX_VIN_DEV_ATTR_ADV_T));
        memcpy(pPipeAttr, &gOx01n1bRaw8PipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOx01n1bRaw8Chn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(ptSnsClkAttr, &gOx01n1bRaw8SnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        break;
    case OMNIVISION_OX03J10_YUV_ADV:
        memcpy(ptMipiRx, &gOx03j10YuvMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptDevAttrAdv, &gOx03j10YuvDevAdvAttr, sizeof(AX_VIN_DEV_ATTR_ADV_T));
        memcpy(pPipeAttr, &gOx03j10YuvPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOx03j10YuvChnAttr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(ptSnsClkAttr, &gOx03j10YuvSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        break;
    case OMNIVISION_OX05B1S_ADV:
        memcpy(ptMipiRx, &gOx05b1sRawMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptDevAttrAdv, &gOx05b1sRawDevAdvAttr, sizeof(AX_VIN_DEV_ATTR_ADV_T));
        memcpy(pPipeAttr, &gOx05b1sRawPipeAdvAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gOx05b1sRawChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        memcpy(ptSnsClkAttr, &gOx05b1sRawSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        break;
    default:
        COMM_VIN_PRT("Not support eSnsType %d\n", eSnsType);
        return -1;
    }

    switch (eDserType) {
        case SAMPLE_DSER_MAX96712:
            memcpy(tDserAttr, &gMax96712DserAttr6G, sizeof(AX_SNS_DSER_ATTR_T));
            break;
        case SAMPLE_DSER_MAX96716A:
            memcpy(tDserAttr, &gMax96716aDserAttr6G, sizeof(AX_SNS_DSER_ATTR_T));
            break;
        case SAMPLE_DSER_MAX96712_3G:
            memcpy(tDserAttr, &gMax96712DserAttr3G, sizeof(AX_SNS_DSER_ATTR_T));
            break;
        case SAMPLE_DSER_MAX96714_3G:
            memcpy(tDserAttr, &gMax96714DserAttr3G, sizeof(AX_SNS_DSER_ATTR_T));
            break;
        case SAMPLE_DSER_MAX96714_6G:
            memcpy(tDserAttr, &gMax96714DserAttr6G, sizeof(AX_SNS_DSER_ATTR_T));
            break;
        case SAMPLE_DSER_MAX96724_3G:
            memcpy(tDserAttr, &gMax96724DserAttr3G, sizeof(AX_SNS_DSER_ATTR_T));
            break;
        case SAMPLE_DSER_MAX96724_6G:
            memcpy(tDserAttr, &gMax96724DserAttr6G, sizeof(AX_SNS_DSER_ATTR_T));
            break;
        case SAMPLE_DES_DUMMY:
            memcpy(tDserAttr, &gDummyDesAttr, sizeof(AX_SNS_DSER_ATTR_T));
            break;
        case SAMPLE_DSER_TYPE_NONE:
            break;
        default:
            COMM_VIN_PRT("Not support eDserType %d\n", eDserType);
            return -1;
        }
    return 0;
}

static AX_S32 saveFile(AX_VOID *pImgAddr, AX_U32 nImgSize, AX_U32 nPipeId, AX_U32 nChnId, AX_U32 nWidth, AX_U32 nHeight, AX_U64 nSeqNo, AX_BOOL bRaw)
{
    int  nRet = 0;
    char szFilePath[128];
    FILE *pstFile = NULL;

    if (bRaw) {
        sprintf(szFilePath, "out_%u_%u_seq_%llu_pipe_%u_ch_%u.raw", nWidth, nHeight, nSeqNo, nPipeId, nChnId);
    } else {
        sprintf(szFilePath, "out_%u_%u_seq_%llu_pipe_%u_ch_%u.yuv", nWidth, nHeight, nSeqNo, nPipeId, nChnId);
    }


    pstFile = fopen(szFilePath, "wb");
    if(pstFile == NULL) {
        printf("Failed to open:%s\n", szFilePath);
        return -1;
    }
    nRet = fwrite(pImgAddr, 1, nImgSize, pstFile);

    fclose(pstFile);

    return nRet;
}

static AX_S32 saveFrameImgData(const AX_IMG_INFO_T *pImgInfo, AX_U32 nPipeId, AX_U32 nChnId, AX_BOOL bRaw)
{
    AX_S32 nRet = 0;
    AX_U64 nBlkPhyAddr = 0;
    AX_VOID * pBufViraddr = AX_NULL;

    nBlkPhyAddr = AX_POOL_Handle2PhysAddr(pImgInfo->tFrameInfo.stVFrame.u32BlkId[0]);

    COMM_VIN_PRT("PHYADDRl:0x%llx, framephyaddr:0x%llx\n", nBlkPhyAddr,
                pImgInfo->tFrameInfo.stVFrame.u64PhyAddr[0]);

    pBufViraddr = (AX_VOID *)AX_POOL_GetBlockVirAddr(pImgInfo->tFrameInfo.stVFrame.u32BlkId[0]);
    if (pBufViraddr != AX_NULL) {
        nRet = saveFile(pBufViraddr, pImgInfo->tFrameInfo.stVFrame.u32FrameSize, nPipeId, nChnId,
                            pImgInfo->tFrameInfo.stVFrame.u32Width,
                            pImgInfo->tFrameInfo.stVFrame.u32Height,
                            pImgInfo->tFrameInfo.stVFrame.u64SeqNum, bRaw);
    }
    return nRet;
}

static AX_S32 saveRawFrame(COMMON_VIN_CTX_T *pstVinCtx)
{
    AX_S32 nRet = 0;
    AX_U8 nIdx;
    AX_U8 nSnsMode;
    AX_U8 nFrmIdx = 0;
    AX_SNS_HDR_FRAME_E eSnsFrame[2] = {AX_SNS_HDR_FRAME_L, AX_SNS_HDR_FRAME_M};

    for (nIdx = 0; nIdx < pstVinCtx->nFrmCnt; nIdx++) {
        for(nSnsMode = 0; nSnsMode < pstVinCtx->nHdrMode; nSnsMode++) {
            nFrmIdx = nIdx * pstVinCtx->nHdrMode + nSnsMode;

            saveFrameImgData(&pstVinCtx->pstImgInfo[nFrmIdx], (AX_U32)pstVinCtx->nPipeId, (AX_U32)eSnsFrame[nSnsMode], AX_TRUE);

            if (pstVinCtx->bEmbValid) {
                saveFrameImgData(&pstVinCtx->pstNonImgInfo[nFrmIdx], (AX_U32)pstVinCtx->nPipeId, (AX_U32)eSnsFrame[nSnsMode], AX_TRUE);
            }
        }
    }

    return nRet;
}

static AX_S32 releaseRawFrame(COMMON_VIN_CTX_T *pstVinCtx)
{
    AX_S32 nRet = 0;
    AX_U8 nIdx;
    AX_U8 nSnsMode;
    AX_U8 nFrmIdx = 0;
    AX_SNS_HDR_FRAME_E eSnsFrame[2] = {AX_SNS_HDR_FRAME_L, AX_SNS_HDR_FRAME_M};

    for (nIdx = 0; nIdx < pstVinCtx->nFrmCnt; nIdx++) {
        for(nSnsMode = 0; nSnsMode < pstVinCtx->nHdrMode; nSnsMode++) {
            nFrmIdx = nIdx * pstVinCtx->nHdrMode + nSnsMode;
            if (pstVinCtx->eSnsIntfType == AX_SNS_INTF_TYPE_MIPI_YUV) {
                AX_VIN_ReleaseExtYuvFrame(pstVinCtx->nPipeId, &pstVinCtx->pstImgInfo[nFrmIdx]);
            } else {
                AX_VIN_ReleaseRawFrame(pstVinCtx->nPipeId, pstVinCtx->eDumpNode, eSnsFrame[nSnsMode], &pstVinCtx->pstImgInfo[nFrmIdx]);
            }
            if (pstVinCtx->bEmbValid) {
                AX_VIN_ReleaseNonImageData(pstVinCtx->nDevId, eSnsFrame[nSnsMode] , &pstVinCtx->pstNonImgInfo[nFrmIdx]);
            }
        }
    }

    return nRet;
}

static AX_S32 getRawFrame(COMMON_VIN_CTX_T *pstVinCtx)
{
    AX_S32 nRet = 0;
    AX_U8 nIdx;
    AX_U8 nSnsMode;
    AX_U8 nFrmIdx = 0;
    AX_SNS_HDR_FRAME_E eSnsFrame[2] = {AX_SNS_HDR_FRAME_L, AX_SNS_HDR_FRAME_M};

    for (nIdx = 0; nIdx < pstVinCtx->nFrmCnt; nIdx++) {
        for(nSnsMode = 0; nSnsMode < pstVinCtx->nHdrMode; nSnsMode++) {
            nFrmIdx = nIdx * pstVinCtx->nHdrMode + nSnsMode;
            if (pstVinCtx->eSnsIntfType == AX_SNS_INTF_TYPE_MIPI_YUV) {
                nRet = AX_VIN_GetExtYuvFrame(pstVinCtx->nPipeId, &pstVinCtx->pstImgInfo[nFrmIdx], -1);
                if (nRet) {
                    COMM_VIN_PRT("[pipe:%d], AX_VIN_GetExtYuvFrame failed, axRet=0x%x.\n", pstVinCtx->nPipeId, nRet);
                    break;
                }
            } else {
                nRet = AX_VIN_GetRawFrame(pstVinCtx->nPipeId, pstVinCtx->eDumpNode, eSnsFrame[nSnsMode], &pstVinCtx->pstImgInfo[nFrmIdx], -1);
                if (nRet) {
                    COMM_VIN_PRT("[pipe:%d], AX_VIN_GetRawFrame failed, axRet=0x%x.\n", pstVinCtx->nPipeId, nRet);
                    break;
                }
            }
            COMM_VIN_PRT("Get Frame: nPipeId=%u, SeqNum=%llu width=%d height=%d frame_size=%x, phyaddr=0x%llx\n",
                    pstVinCtx->nPipeId,
                    pstVinCtx->pstImgInfo[nFrmIdx].tFrameInfo.stVFrame.u64SeqNum,
                    pstVinCtx->pstImgInfo[nFrmIdx].tFrameInfo.stVFrame.u32Width,
                    pstVinCtx->pstImgInfo[nFrmIdx].tFrameInfo.stVFrame.u32Height,
                    pstVinCtx->pstImgInfo[nFrmIdx].tFrameInfo.stVFrame.u32FrameSize,
                    pstVinCtx->pstImgInfo[nFrmIdx].tFrameInfo.stVFrame.u64PhyAddr[0]);

            if (pstVinCtx->bEmbValid) {
                nRet = AX_VIN_GetNonImageData(pstVinCtx->nDevId, eSnsFrame[nSnsMode], &pstVinCtx->pstNonImgInfo[nFrmIdx], -1);
                if (nRet) {
                    COMM_VIN_PRT("[dev:%d], AX_VIN_GetNonImageData failed, axRet=0x%x.\n", pstVinCtx->nDevId, nRet);
                    break;
                } else {
                    COMM_VIN_PRT("AX_VIN_GetNonImageData: SeqNum=%llu width=%d height=%d frame_size=%x, phyaddr=0x%llx\n",
                     pstVinCtx->pstNonImgInfo[nFrmIdx].tFrameInfo.stVFrame.u64SeqNum,
                     pstVinCtx->pstNonImgInfo[nFrmIdx].tFrameInfo.stVFrame.u32Width,
                     pstVinCtx->pstNonImgInfo[nFrmIdx].tFrameInfo.stVFrame.u32Height,
                     pstVinCtx->pstNonImgInfo[nFrmIdx].tFrameInfo.stVFrame.u32FrameSize,
                     pstVinCtx->pstNonImgInfo[nFrmIdx].tFrameInfo.stVFrame.u64PhyAddr[0]);
                }
            }
        }
    }

    return nRet;
}

static AX_S32 saveYuvFrame(COMMON_VIN_CTX_T *pstVinCtx)
{
    AX_U8 nIdx;
    AX_VIN_CHN_ID_E eChnId = AX_VIN_CHN_ID_MAIN;

    for (nIdx = 0; nIdx < pstVinCtx->nFrmCnt; nIdx++) {
        saveFrameImgData(&pstVinCtx->pstImgInfo[nIdx], (AX_U32)pstVinCtx->nPipeId, (AX_U32)eChnId, AX_FALSE);
    }

    return 0;
}

static AX_S32 releaseYuvFrame(COMMON_VIN_CTX_T *pstVinCtx)
{
    AX_S32 nRet = 0;
    AX_U8 nIdx;
    AX_VIN_CHN_ID_E eChnId = AX_VIN_CHN_ID_MAIN;

    for (nIdx = 0; nIdx < pstVinCtx->nFrmCnt; nIdx++) {
        nRet = AX_VIN_ReleaseYuvFrame(pstVinCtx->nPipeId, eChnId, &pstVinCtx->pstImgInfo[nIdx]);
        if (nRet) {
            COMM_VIN_PRT("[pipe:%d] AX_VIN_ReleaseYuvFrame failed, axRet=0x%x.\n", pstVinCtx->nPipeId, nRet);
            break;
        }
    }

    return nRet;
}

static AX_S32 getYuvFrame(COMMON_VIN_CTX_T *pstVinCtx)
{
    AX_S32 nRet = 0;
    AX_U8 nIdx;
    AX_VIN_CHN_ID_E eChnId = AX_VIN_CHN_ID_MAIN;

    for (nIdx = 0; nIdx < pstVinCtx->nFrmCnt; nIdx++) {
        nRet = AX_VIN_GetYuvFrame(pstVinCtx->nPipeId, eChnId, &pstVinCtx->pstImgInfo[nIdx], -1);
        if (nRet) {
            COMM_VIN_PRT("[pipe:%d] AX_VIN_GetYuvFrame failed, axRet=0x%x.\n", pstVinCtx->nPipeId, nRet);
            break;
        }
        COMM_VIN_PRT("AX_VIN_GetYuvFrame [pipe:%d, chn:%d] seq_num %llu w %u h %u frame_size %u phyaddr:0x%llx\n", pstVinCtx->nPipeId, eChnId,
                     pstVinCtx->pstImgInfo[nIdx].tFrameInfo.stVFrame.u64SeqNum,
                     pstVinCtx->pstImgInfo[nIdx].tFrameInfo.stVFrame.u32Width,
                     pstVinCtx->pstImgInfo[nIdx].tFrameInfo.stVFrame.u32Height,
                     pstVinCtx->pstImgInfo[nIdx].tFrameInfo.stVFrame.u32FrameSize,
                     pstVinCtx->pstImgInfo[nIdx].tFrameInfo.stVFrame.u64PhyAddr[0]);
    }

    return nRet;
}

AX_S32 COMMON_VIN_GetRawFrame(COMMON_VIN_CTX_T *pstVinCtx)
{
    AX_S32 nRet = 0;

    nRet = getRawFrame(pstVinCtx);

    nRet = saveRawFrame(pstVinCtx);

    nRet = releaseRawFrame(pstVinCtx);

    return nRet;
}

AX_S32 COMMON_VIN_GetYuvFrame(COMMON_VIN_CTX_T *pstVinCtx)
{
    AX_S32 nRet = 0;

    nRet = getYuvFrame(pstVinCtx);

    nRet = saveYuvFrame(pstVinCtx);

    nRet = releaseYuvFrame(pstVinCtx);

    return nRet;
}

AX_S32 COMMON_VIN_SetDumpAttr(AX_U8 nPipeId, SAMPLE_DUMP_NODE_E eDumpNode)
{
    AX_S32 axRet = 0;
    AX_S32 dump_node = 0;
    AX_VIN_DUMP_ATTR_T tPipeDumpAttr = {0};

    tPipeDumpAttr.bEnable = AX_TRUE;
    tPipeDumpAttr.nDepth = 2;

    switch(eDumpNode) {
    case DUMP_NODE_IFE:
        dump_node = AX_VIN_PIPE_DUMP_NODE_IFE;
        break;
    default:
        dump_node = AX_VIN_PIPE_DUMP_NODE_MAIN;
        break;
    }
    if (dump_node >= AX_VIN_PIPE_DUMP_NODE_MAX) {
        COMM_PRT("current don't support, dump node:%u\n", dump_node);
        //axRet = AX_VIN_PRIV_SetPipeDumpAttr(nPipeId, (AX_VIN_PRIV_DATA_NODE_TYPE_E)dump_node, AX_VIN_DUMP_QUEUE_TYPE_DEV, &tPipeDumpAttr);
    } else {
        axRet = AX_VIN_SetPipeDumpAttr(nPipeId, (AX_VIN_PIPE_DUMP_NODE_E)dump_node, AX_VIN_DUMP_QUEUE_TYPE_DEV, &tPipeDumpAttr);
    }
    if (axRet) {
        COMM_PRT("pipe dump attr set failed, dump node:%d\n", dump_node);
    }

    return axRet;
}

AX_S32 COMMON_VIN_SetResetAttr(AX_U8 nPipeId, VIN_RESET_MODE_E eVinResetMode)
{
    AX_S32 axRet = 0;
    AX_VIN_RESET_ATTR_T tPipeResetAttr = {0};

    tPipeResetAttr.ptData = AX_NULL;  // not necessary, ptData can be setted to AX_NULL

    switch(eVinResetMode) {
    case VIN_RESET_ENABLE:
        tPipeResetAttr.pfCallback = __VIN_Reset_NotifyCallback;  // not necessary, pfCallback can be setted to AX_NULL
        tPipeResetAttr.bResetEnable = AX_TRUE;
        axRet = AX_VIN_SetPipeResetAttr(nPipeId, &tPipeResetAttr);
        break;
    case VIN_RESET_DISABLE:
        tPipeResetAttr.bResetEnable = AX_FALSE;
        axRet = AX_VIN_SetPipeResetAttr(nPipeId, &tPipeResetAttr);
        break;
    default:
        break;
    }

    if (axRet) {
        COMM_PRT("pipe reset attr set failed!\n");
    }

    return axRet;
}

AX_S32 COMMON_VIN_SetFrmEffectMode(AX_U8 nPipeId, AX_VIN_FRM_EFFECT_MODE_E eFrmEffectMode)
{
    AX_S32 axRet = 0;

    if (eFrmEffectMode >= AX_VIN_FRM_EFFECT_MODE_MAX) {
        COMM_PRT("invalid frame effect mode %d!\n", eFrmEffectMode);
        return -1;
    }

    axRet = AX_VIN_SetPipeFrmEffectMode(nPipeId, eFrmEffectMode);
    if (axRet) {
        COMM_PRT("pipe frame effect mode set failed!\n");
    }

    return axRet;
}
