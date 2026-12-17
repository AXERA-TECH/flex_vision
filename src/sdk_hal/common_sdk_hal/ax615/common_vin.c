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

#include "ax_sensor_struct.h"
#include "ax_buffer_tool.h"
// #include "common_sys.h"
#include "ax_vin_api.h"
#include "common_vin.h"
#include "common_type.h"
#include "common_config.h"
#include "ax_mipi_rx_api.h"



AX_S32 COMMON_VIN_GetSnsConfig(SAMPLE_SNS_TYPE_E eSnsType,
                               AX_MIPI_RX_DEV_T *ptMipiAttr, AX_SNS_ATTR_T *ptSnsAttr,
                               AX_SNS_CLK_ATTR_T *ptSnsClkAttr, AX_VIN_DEV_ATTR_T *pDevAttr)
{
    switch (eSnsType) {
    case SAMPLE_SNS_DUMMY:
        memcpy(&ptMipiAttr->tMipiAttr, &gDummyMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gDummySnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gDummySnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gDummyDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        break;
    case SAMPLE_SNS_DVP:
        memcpy(ptSnsAttr, &gDVPSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gDVPSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gDVPDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        break;
    case SAMPLE_SNS_BT601:
    case SAMPLE_SNS_BT656:
        memcpy(ptSnsAttr, &gBT656SnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gBT656SnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gBT656DevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        break;
    case SAMPLE_SNS_BT1120:
        memcpy(ptSnsAttr, &gBT1120SnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gBT1120SnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gBT1120DevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        break;
    case SMARTSENS_SC438HAI:
        memcpy(&ptMipiAttr->tMipiAttr, &gSc438haiMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gSc438haiSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gSc438haiSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gSc438haiDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        break;
    case SMARTSENS_SC223AP:
        memcpy(&ptMipiAttr->tMipiAttr, &gSc223apMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gSc223apSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gSc223apSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gSc223apDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        break;
    case SMARTSENS_SC835HAI:
        memcpy(&ptMipiAttr->tMipiAttr, &gSc835haiMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gSc835haiSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gSc835haiSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gSc835haiDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        break;
    case SMARTSENS_SC5338:
        memcpy(&ptMipiAttr->tMipiAttr, &gSc5338MipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gSc5338SnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gSc5338SnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gSc5338DevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        break;
    case IMAGEDESIGN_MIS20S1:
        memcpy(&ptMipiAttr->tMipiAttr, &gMis20s1MipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gMis20s1SnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gMis20s1SnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gMis20s1DevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        break;
    case SMARTSENS_SC533HAI:
        memcpy(&ptMipiAttr->tMipiAttr, &gSc533haiMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gSc533haiSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gSc533haiSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gSc533haiDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        break;
    default:
        memcpy(&ptMipiAttr->tMipiAttr, &gSc438haiMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        memcpy(ptSnsAttr, &gSc438haiSnsAttr, sizeof(AX_SNS_ATTR_T));
        memcpy(ptSnsClkAttr, &gSc438haiSnsClkAttr, sizeof(AX_SNS_CLK_ATTR_T));
        memcpy(pDevAttr, &gSc438haiDevAttr, sizeof(AX_VIN_DEV_ATTR_T));
        break;
    }

    return 0;
}

AX_S32 COMMON_VIN_GetPipeConfig(SAMPLE_SNS_TYPE_E eSnsType,
                               AX_VIN_PIPE_ATTR_T *pPipeAttr, AX_VIN_CHN_ATTR_T *pChnAttr, AX_BOOL *pChnEnable)
{
    /* AX615 sensor tables only describe channel 0; the remaining channel slots
     * are cleared so a caller that walks all three channels sees a stable default. */
    memset(pChnAttr, 0, 3 * sizeof(AX_VIN_CHN_ATTR_T));
    pChnEnable[0] = AX_TRUE;
    pChnEnable[1] = AX_FALSE;
    pChnEnable[2] = AX_FALSE;

    switch (eSnsType) {
    case SAMPLE_SNS_DUMMY:
        memcpy(pPipeAttr, &gDummyPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gDummyChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case SAMPLE_SNS_DVP:
        memcpy(pPipeAttr, &gDVPPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gDVPChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case SAMPLE_SNS_BT656:
        memcpy(pPipeAttr, &gBT656PipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gBT656Chn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case SAMPLE_SNS_BT1120:
        memcpy(pPipeAttr, &gBT1120PipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gBT1120Chn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case SMARTSENS_SC438HAI:
        memcpy(pPipeAttr, &gSc438haiPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gSc438haiChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case SMARTSENS_SC223AP:
        memcpy(pPipeAttr, &gSc223apPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gSc223apChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case SMARTSENS_SC835HAI:
        memcpy(pPipeAttr, &gSc835haiPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gSc835haiChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case SMARTSENS_SC5338:
        memcpy(pPipeAttr, &gSc5338PipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gSc5338Chn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case IMAGEDESIGN_MIS20S1:
        memcpy(pPipeAttr, &gMis20s1PipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gMis20s1Chn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    case SMARTSENS_SC533HAI:
        memcpy(pPipeAttr, &gSc533haiPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gSc533haiChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    default:
        memcpy(pPipeAttr, &gSc438haiPipeAttr, sizeof(AX_VIN_PIPE_ATTR_T));
        memcpy(&pChnAttr[0], &gSc438haiChn0Attr, sizeof(AX_VIN_CHN_ATTR_T));
        break;
    }

    return 0;
}

AX_S32 COMMON_VIN_StartMipi(AX_U8 nRxDev, AX_INPUT_MODE_E eInputMode, AX_MIPI_RX_DEV_T *tMipiDevAttr, AX_LANE_COMBO_MODE_E eLaneComboMode)
{
    AX_S32 nRet = 0;
    AX_MIPI_RX_DEV_T  tMipiDev = {0};

    tMipiDev.eInputMode = eInputMode;
    if (eInputMode == AX_INPUT_MODE_MIPI) {
        memcpy(&tMipiDev.tMipiAttr, &tMipiDevAttr->tMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
    } else if (eInputMode == AX_INPUT_MODE_SUBLVDS ||
             eInputMode == AX_INPUT_MODE_LVDS) {
        memcpy(&tMipiDev.tLvdsAttr, &tMipiDevAttr->tLvdsAttr, sizeof(AX_LVDS_ATTR_T));
    } else if (eInputMode == AX_INPUT_MODE_BT601 ||
               eInputMode == AX_INPUT_MODE_BT656 ||
               eInputMode == AX_INPUT_MODE_BT1120) {
        tMipiDev.eBtClkMode = tMipiDevAttr->eBtClkMode;
    }

    AX_MIPI_RX_SetLaneCombo(eLaneComboMode);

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

AX_S32 COMMON_VIN_DestroyDev(AX_U8 devId)
{
    AX_S32 axRet;

    axRet = AX_VIN_DestroyDev(devId);
    if (0 != axRet) {
        COMM_VIN_PRT("AX_VIN_DestroyDev failed, devId=%d, ret=0x%x.\n", devId, axRet);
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
                COMM_PRT("pipe %d src %d frame source set failed....\n", nPipeId, AX_VIN_FRAME_SOURCE_ID_IFE);
        } else {
            axRet = AX_VIN_SetPipeFrameSource(nPipeId, AX_VIN_FRAME_SOURCE_ID_IFE, AX_VIN_FRAME_SOURCE_TYPE_DEV);
            if (axRet)
                COMM_PRT("pipe %d src %d frame source set failed....\n", nPipeId, AX_VIN_FRAME_SOURCE_ID_IFE);
            axRet = AX_VIN_SetPipeFrameSource(nPipeId, AX_VIN_FRAME_SOURCE_ID_YUV, AX_VIN_FRAME_SOURCE_TYPE_DEV);
            if (axRet)
                COMM_PRT("pipe %d src %d frame source set failed....\n", nPipeId, AX_VIN_FRAME_SOURCE_ID_IFE);
        }
        break;
    default:
        COMM_PRT("pipe work mode%x.\n", pPipeAttr->ePipeWorkMode);
        break;
    }

    return 0;
}

AX_S32 COMMON_VIN_StartChn(AX_U8 pipe, AX_VIN_CHN_ATTR_T *ptChnAttr, AX_BOOL *pChnEn)
{
    AX_S32 nRet = 0;
    AX_S32 chn = 0;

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
