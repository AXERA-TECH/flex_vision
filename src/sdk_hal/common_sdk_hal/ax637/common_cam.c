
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
#include <sys/prctl.h>

#include "ax_vin_api.h"
#include "ax_isp_api.h"
#include "ax_vin_error_code.h"
#include "ax_mipi_rx_api.h"
#include "common_cam.h"
#include "common_sys.h"
#include "common_type.h"
#include "ax_isp_3a_api.h"
#include "ax_lpwm_api.h"

static pthread_t gDispatchThread[MAX_CAMERAS] = {0};
static pthread_t gCaptureThread[MAX_CAMERAS] = {0};
static pthread_t gGetYuvFrameThread[MAX_CAMERAS] = {0};
static volatile AX_S32 g_dispatcher_loop_exit[MAX_CAMERAS] = {0};
static volatile AX_S32 g_get_yuvframe_loop_exit[MAX_CAMERAS] = {0};
static void *DispatchThread(void *args);
static void *GetYuvFrame(void *arg);
static AX_S32 SysFrameDispatch(AX_U8 nPipeId, AX_CAMERA_T *pCam, AX_SNS_HDR_MODE_E eHdrMode);

//advance
typedef struct __AX_CAM_THREAD_PARAM_T__ {
    AX_S32 nCamIdx;
    AX_S32 nStreamIdx;
    AX_CAMERA_T *ptCam;
} AX_CAM_THREAD_PARAM_T;

static AX_BOOL __common_cam_share_sns_clk(AX_CAMERA_T *pCam, AX_CAMERA_T *pOtherCam)
{
    return pCam->bShareSnsClk && pOtherCam->bShareSnsClk &&
           pCam->tSnsClkAttr.nSnsClkIdx == pOtherCam->tSnsClkAttr.nSnsClkIdx;
}

static AX_BOOL __common_cam_need_open_sns_clk(AX_CAMERA_T *pCamList, AX_U8 Num, AX_U16 nCamIdx)
{
    AX_U16 i = 0;

    if (pCamList[nCamIdx].bShareSnsClk == AX_FALSE) {
        return AX_FALSE;
    }

    /* The first sharer opens the shared clk, independent of open order:
     * scan every other camera (not just lower indices), so a synchronized slave
     * opened later than its master does not re-open an already running MCLK. */
    for (i = 0; i < Num; i++) {
        if (i == nCamIdx) {
            continue;
        }
        if (!pCamList[i].bOpen) {
            continue;
        }
        if (__common_cam_share_sns_clk(&pCamList[nCamIdx], &pCamList[i])) {
            return AX_FALSE;
        }
    }

    return AX_TRUE;
}

static AX_BOOL __common_cam_need_close_sns_clk(AX_CAMERA_T *pCamList, AX_U8 Num, AX_U16 nCamIdx)
{
    AX_U16 i = 0;

    if (pCamList[nCamIdx].bShareSnsClk == AX_FALSE) {
        return AX_FALSE;
    }

    /* The last still-open sharer closes the shared clk, independent of close order:
     * scan every other camera (not just higher indices), so a synchronized slave
     * closed before its master keeps the MCLK alive for the master's stream-off. */
    for (i = 0; i < Num; i++) {
        if (i == nCamIdx) {
            continue;
        }
        if (!pCamList[i].bOpen) {
            continue;
        }
        if (__common_cam_share_sns_clk(&pCamList[nCamIdx], &pCamList[i])) {
            return AX_FALSE;
        }
    }

    return AX_TRUE;
}

static AX_S32 COMMON_CAM_StitchAttrInit()
{
    AX_U8  grpId = 0;
    AX_S32 axRet = 0;
    AX_VIN_STITCH_GRP_ATTR_T tStitchGrpAttr = {0};

    /* 1.read param */
    axRet = AX_VIN_GetStitchGrpAttr(grpId, &tStitchGrpAttr);
    if (0 != axRet) {
        COMM_ISP_PRT("AX_VIN_GetStitchGrpAttr failed, nRet=0x%x.\n", axRet);
        return -1;
    }

    /* 2.modify param : To do */

    /* 3.write param */
    axRet = AX_VIN_SetStitchGrpAttr(grpId, &tStitchGrpAttr);
    if (0 != axRet) {
        COMM_ISP_PRT("AX_VIN_SetStitchGrpAttr failed, nRet=0x%x.\n", axRet);
        return -1;
    }

    return 0;
}

AX_S32 COMMON_NPU_Init()
{
    //AX_S32 axRet = 0;

    // /* NPU Init */
    // AX_ENGINE_NPU_ATTR_T attr;
    // memset(&attr, 0, sizeof(AX_ENGINE_NPU_ATTR_T));
    // attr.eHardMode = AX_ENGINE_VIRTUAL_NPU_ENABLE;
    // axRet = AX_ENGINE_Init(&attr);
    // if (0 != axRet) {
    //     COMM_CAM_PRT("AX_ENGINE_Init failed, ret=0x%x.\n", axRet);
    //     return -1;
    // }
    return 0;
}

AX_S32 COMMON_CAM_PrivPoolInit(COMMON_SYS_ARGS_T *pPrivPoolArgs)
{
    AX_S32 axRet = 0;
    AX_POOL_FLOORPLAN_T tPoolFloorPlan = {0};

    if (pPrivPoolArgs == NULL) {
        return -1;
    }

    /* Calc Pool BlkSize/BlkCnt */
    axRet = COMMON_SYS_CalcPool(pPrivPoolArgs->pPoolCfg, pPrivPoolArgs->nPoolCfgCnt, &tPoolFloorPlan);
    if (0 != axRet) {
        COMM_CAM_PRT("COMMON_SYS_CalcPool failed, ret=0x%x.\n", axRet);
        return -1;
    }

    axRet = AX_VIN_SetPoolAttr(&tPoolFloorPlan);
    if (0 != axRet) {
        COMM_CAM_PRT("AX_VIN_SetPoolAttr fail!Error Code:0x%X\n", axRet);
        return -1;
    } else {
        COMM_CAM_PRT("AX_VIN_SetPoolAttr success!\n");
    }

    return 0;
}

AX_S32 COMMON_CAM_Init(AX_VOID)
{
    AX_S32 axRet = 0;
    AX_S32 nDeinitRet = 0;

    /* VIN Init */
    axRet = AX_VIN_Init();
    if (0 != axRet) {
        COMM_CAM_PRT("AX_VIN_Init failed, ret=0x%x.\n", axRet);
        return -1;
    }

    /* Stitch Init */
    axRet = COMMON_CAM_StitchAttrInit();
    if (0 != axRet) {
        COMM_CAM_PRT("COMMON_CAM_StitchAttrInit failed, ret=0x%x.\n", axRet);
        /* VIN is already up: release it, but keep the original failure as the return value */
        nDeinitRet = AX_VIN_Deinit();
        if (0 != nDeinitRet) {
            COMM_CAM_PRT("AX_VIN_Deinit during init rollback failed, ret=0x%x.\n", nDeinitRet);
        }
        return -1;
    }

    /* MIPI Init */
    axRet = AX_MIPI_RX_Init();
    if (0 != axRet) {
        COMM_CAM_PRT("AX_MIPI_RX_Init failed, ret=0x%x.\n", axRet);
        nDeinitRet = AX_VIN_Deinit();
        if (0 != nDeinitRet) {
            COMM_CAM_PRT("AX_VIN_Deinit during init rollback failed, ret=0x%x.\n", nDeinitRet);
        }
        return -1;
    }

    return 0;
}

AX_S32 COMMON_CAM_Deinit(AX_VOID)
{
    AX_S32 nMipiRet = 0;
    AX_S32 nVinRet  = 0;

    /* Always attempt both teardown steps: a MIPI failure must not leave VIN initialized. */
    nMipiRet = AX_MIPI_RX_DeInit();
    if (0 != nMipiRet) {
        COMM_CAM_PRT("AX_MIPI_RX_DeInit failed, ret=0x%x.\n", nMipiRet);
    }

    nVinRet = AX_VIN_Deinit();
    if (0 != nVinRet) {
        COMM_CAM_PRT("AX_VIN_Deinit failed, ret=0x%x.\n", nVinRet);
    }
    // axRet = AX_ENGINE_Deinit();
    // if (0 != axRet) {
    //     COMM_CAM_PRT("AX_ENGINE_Deinit failed, ret=0x%x.\n", axRet);
    //     return -1 ;
    // }
    return (0 != nMipiRet || 0 != nVinRet) ? -1 : 0;
}

static void *captureThread(void *args)
{
    AX_CHAR szToken[32] = {0};
    AX_U32 size = 0;
    AX_CAMERA_T *pCam = (AX_CAMERA_T *)args;
    COMMON_VIN_CTX_T tVinCtx = {0};

    tVinCtx.nPipeId  = pCam->nPipeId;
    tVinCtx.nDevId   = pCam->nDevId;
    tVinCtx.nHdrMode = pCam->eHdrMode;
    tVinCtx.nFrmCnt  = pCam->nDumpFrameCnt;
    tVinCtx.eSnsIntfType = pCam->tDevAttr.eSnsIntfType;
    if ( pCam->bEnableDev && ( pCam->tDevAttr.tEmbAttr.bTopEnable ||
                              pCam->tDevAttr.tEmbAttr.bBottomEnable)) {
        tVinCtx.bEmbValid = AX_TRUE;
    } else {
        tVinCtx.bEmbValid = AX_FALSE;
    }
    snprintf(szToken, 32, "Capture_Data_%u", tVinCtx.nPipeId);
    prctl(PR_SET_NAME, szToken);

    size = sizeof(AX_IMG_INFO_T) * tVinCtx.nFrmCnt * tVinCtx.nHdrMode;

    tVinCtx.pstImgInfo = (AX_IMG_INFO_T*)malloc(size);
    if (!tVinCtx.pstImgInfo) {
        COMM_ISP_PRT("malloc failed\n");
        return NULL;
    }
    memset(tVinCtx.pstImgInfo, 0, size);

    if (tVinCtx.bEmbValid) {
        tVinCtx.pstNonImgInfo = (AX_IMG_INFO_T*)malloc(size);
        if (!tVinCtx.pstNonImgInfo) {
            COMM_ISP_PRT("malloc failed\n");
            free(tVinCtx.pstImgInfo);
            return NULL;
        }
        memset(tVinCtx.pstNonImgInfo, 0, size);
    }

    if (pCam->eDumpNode == DUMP_NODE_IFE) {
        tVinCtx.eDumpNode = AX_VIN_PIPE_DUMP_NODE_IFE;
        COMMON_VIN_GetRawFrame(&tVinCtx);
    }else {
        COMMON_VIN_GetYuvFrame(&tVinCtx);
    }

    if(tVinCtx.pstNonImgInfo != AX_NULL) {
        free(tVinCtx.pstNonImgInfo);
        tVinCtx.pstNonImgInfo = AX_NULL;
    }
    if(tVinCtx.pstImgInfo != AX_NULL) {
        free(tVinCtx.pstImgInfo);
        tVinCtx.pstImgInfo = AX_NULL;
    }

    return NULL;
}

static AX_S32 __common_cam_open(AX_CAMERA_T *pCam)
{
    AX_S32 i = 0;
    AX_S32 axRet = 0;
    AX_U8 nPipeId = pCam->nPipeId;
    AX_U8 nDevId = pCam->nDevId;
    AX_U32 nRxDev = pCam->nRxDev;
    AX_INPUT_MODE_E eInputMode = pCam->eInputMode;
    AX_U16 nLpwmEnCnt = 0;
    AX_BOOL bSnsClkOpened = AX_FALSE;
    AX_BOOL bMipiStarted = AX_FALSE;
    AX_BOOL bDevCreated = AX_FALSE;
    AX_BOOL bDevStarted = AX_FALSE;
    AX_BOOL bPipeCfg[AX_VIN_MAX_PIPE_NUM] = {0};
    AX_BOOL bSnsRegistered[AX_VIN_MAX_PIPE_NUM] = {0};
    AX_BOOL bIspInited[AX_VIN_MAX_PIPE_NUM] = {0};
    AX_BOOL bChnStarted[AX_VIN_MAX_PIPE_NUM] = {0};
    AX_BOOL bPipeStarted[AX_VIN_MAX_PIPE_NUM] = {0};
    AX_BOOL bIspStarted[AX_VIN_MAX_PIPE_NUM] = {0};
    AX_BOOL bStreamOn[AX_VIN_MAX_PIPE_NUM] = {0};

    /* confige sensor == 0 clk */
    if (pCam->bShareSnsClk == AX_FALSE || (pCam->bShareSnsClk == AX_TRUE && pCam->bNeedOpenSnsClk == AX_TRUE)) {
        axRet = AX_ISP_OpenSnsClk(pCam->tSnsClkAttr.nSnsClkIdx, pCam->tSnsClkAttr.eSnsClkRate);
        if (0 != axRet) {
            COMM_ISP_PRT("AX_ISP_OpenSnsClk failed, nRet=0x%x.\n", axRet);
            goto EXIT_OPEN_FAIL;
        }
        bSnsClkOpened = AX_TRUE;
    }

    if (AX_FALSE == pCam->bSkipSnsReset) {
        if (pCam->bCustomResetGpioEn == AX_TRUE) {
            if (NULL != pCam->ptSnsHdl[nPipeId] && NULL != pCam->ptSnsHdl[nPipeId]->pfn_sensor_reset) {
                axRet = pCam->ptSnsHdl[nPipeId]->pfn_sensor_reset(nPipeId, pCam->nCustomResetGpio);
                if (0 != axRet) {
                    COMM_ISP_PRT("sensor reset failed with %#x!\n", axRet);
                    goto EXIT_OPEN_FAIL;
                }
            }
        } else {
            axRet = COMMON_ISP_ResetSnsObj(nPipeId, nRxDev, pCam->ptSnsHdl[nPipeId]);
            if (0 != axRet) {
                COMM_CAM_PRT("COMMON_ISP_ResetSnsObj failed, ret=0x%x.\n", axRet);
                goto EXIT_OPEN_FAIL;
            }
        }
    }

    if (eInputMode == AX_INPUT_MODE_SUBLVDS || eInputMode == AX_INPUT_MODE_LVDS) {
        axRet = COMMON_VIN_StartLvds(nRxDev, eInputMode, &pCam->tLvdsAttr);
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_VIN_StartMipi failed, r-et=0x%x.\n", axRet);
            goto EXIT_OPEN_FAIL;
        }
    } else {
        axRet = COMMON_VIN_StartMipi(nRxDev, eInputMode, &pCam->tMipiAttr);
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_VIN_StartMipi failed, r-et=0x%x.\n", axRet);
            goto EXIT_OPEN_FAIL;
        }
    }
    bMipiStarted = AX_TRUE;

    axRet = COMMON_VIN_CreateDev(nDevId, nRxDev, &pCam->tDevAttr, &pCam->tDevBindPipe);
    if (0 != axRet) {
        COMM_CAM_PRT("COMMON_VIN_CreateDev failed, ret=0x%x.\n", axRet);
        goto EXIT_OPEN_FAIL;
    }
    bDevCreated = AX_TRUE;

    for (i = 0; i < pCam->tDevBindPipe.nNum; i++) {
        nPipeId = pCam->tDevBindPipe.nPipeId[i];
        pCam->tPipeAttr[nPipeId].bAiIspEnable = pCam->tPipeInfo[i].bAiispEnable;
        axRet = COMMON_VIN_SetPipeAttr(pCam->eSysMode, pCam->eLoadRawNode, nPipeId, &pCam->tPipeAttr[nPipeId]);
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_ISP_SetPipeAttr failed, ret=0x%x.\n", axRet);
            goto EXIT_OPEN_FAIL;
        }
        bPipeCfg[nPipeId] = AX_TRUE;
        if (AX_VIN_PIPE_SUB_IFE_MODE == pCam->tPipeAttr[nPipeId].ePipeWorkMode ||
            AX_VIN_PIPE_SUB_IFE_MODE1 == pCam->tPipeAttr[nPipeId].ePipeWorkMode) {
            axRet = COMMON_VIN_SetDumpAttr(nPipeId, DUMP_NODE_IFE);
        } else {
            axRet = COMMON_VIN_SetDumpAttr(nPipeId, pCam->eDumpNode);
        }
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_VIN_SetDumpAttr failed, ret=0x%x.\n", axRet);
            goto EXIT_OPEN_FAIL;
        }

        // setting reset_attr is not necessary, it should be used according to actual needs.
        axRet = COMMON_VIN_SetResetAttr(nPipeId, pCam->eVinResetMode);
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_VIN_SetResetAttr failed, ret=0x%x.\n", axRet);
            goto EXIT_OPEN_FAIL;
        }

        if (AX_VIN_FRM_EFFECT_MODE_NORMAL != pCam->eFrmEffectMode) {
            axRet = COMMON_VIN_SetFrmEffectMode(nPipeId, pCam->eFrmEffectMode);
            if (0 != axRet) {
                COMM_CAM_PRT("COMMON_VIN_SetFrmEffectMode failed, ret=0x%x.\n", axRet);
                goto EXIT_OPEN_FAIL;
            }
        }

        if (pCam->bRegisterSns) {
            if (AX_TRUE == pCam->bCustomI2cEn) {
                axRet = COMMON_ISP_RegisterSns(nPipeId, nRxDev, pCam->eBusType, pCam->ptSnsHdl[nPipeId], pCam->nI2cAddr, pCam->nI2cId);
            } else {
                axRet = COMMON_ISP_RegisterSns(nPipeId, nRxDev, pCam->eBusType, pCam->ptSnsHdl[nPipeId], pCam->nI2cAddr, -1);
            }
            if (0 != axRet) {
                COMM_CAM_PRT("COMMON_ISP_RegisterSns failed, ret=0x%x.\n", axRet);
                goto EXIT_OPEN_FAIL;
            }
            bSnsRegistered[nPipeId] = AX_TRUE;
            axRet = COMMON_ISP_SetSnsAttr(nPipeId, &pCam->tSnsAttr, &pCam->tSnsClkAttr);
            if (0 != axRet) {
                COMM_CAM_PRT("COMMON_ISP_SetSnsAttr failed, ret=0x%x.\n", axRet);
                goto EXIT_OPEN_FAIL;
            }
        } else {
            if (!strncmp(pCam->tPipeInfo[i].szBinPath, "null.bin", strlen("null.bin") + 1)) {
                COMM_CAM_PRT("When bRegisterSns is false, szBinPath needs to be set\n");
                goto EXIT_OPEN_FAIL;
            }
        }

        if (AX_VIN_PIPE_SUB_IFE_MODE == pCam->tPipeAttr[nPipeId].ePipeWorkMode) {
            axRet = COMMON_ISP_Init(nPipeId, pCam->ptSnsHdl[nPipeId], AX_FALSE, pCam->bUser3a,
                                &pCam->tAeFuncs, &pCam->tAwbFuncs, &pCam->tAfFuncs, &pCam->tLscFuncs,
                                pCam->tPipeInfo[i].szBinPath, pCam->tSnsAttr.eRawType);
        } else {
            axRet = COMMON_ISP_Init(nPipeId, pCam->ptSnsHdl[nPipeId], pCam->bRegisterSns, pCam->bUser3a,
                                &pCam->tAeFuncs, &pCam->tAwbFuncs, &pCam->tAfFuncs, &pCam->tLscFuncs,
                                pCam->tPipeInfo[i].szBinPath, pCam->tSnsAttr.eRawType);
        }
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_ISP_StartIsp failed, axRet = 0x%x.\n", axRet);
            goto EXIT_OPEN_FAIL;
        }
        bIspInited[nPipeId] = AX_TRUE;
        axRet = COMMON_VIN_StartChn(nPipeId, &(pCam->tChnAttr[i * AX_VIN_CHN_ID_MAX]), pCam->bChnEn);
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_ISP_StartChn failed, nRet = 0x%x.\n", axRet);
            goto EXIT_OPEN_FAIL;
        }
        bChnStarted[nPipeId] = AX_TRUE;
        axRet = AX_VIN_StartPipe(nPipeId);
        if (0 != axRet) {
            COMM_CAM_PRT("AX_VIN_StartPipe failed, ret=0x%x\n", axRet);
            goto EXIT_OPEN_FAIL;
        }
        bPipeStarted[nPipeId] = AX_TRUE;

        axRet = AX_ISP_Start(nPipeId);
        if (0 != axRet) {
            COMM_CAM_PRT("AX_ISP_Start failed, ret=0x%x\n", axRet);
            goto EXIT_OPEN_FAIL;
        }
        bIspStarted[nPipeId] = AX_TRUE;
        // /* When there are multiple pipe, only the first pipe needs AE */
        // if (0 < i) {
        //     axRet = COMMON_ISP_SetAeToManual(nPipeId);
        //     if (0 != axRet) {
        //         COMM_CAM_PRT("COMMON_ISP_SetAeToManual failed, ret=0x%x\n", axRet);
        //         return -1;
        //     }
        // }
    }

    axRet = COMMON_VIN_StartDev(nDevId, pCam->bEnableDev, &pCam->tDevAttr);
    if (0 != axRet) {
        COMM_CAM_PRT("COMMON_VIN_StartDev failed, ret=0x%x.\n", axRet);
        goto EXIT_OPEN_FAIL;
    }
    bDevStarted = AX_TRUE;

    if (pCam->bEnableDev && pCam->eLoadRawNode == LOAD_RAW_ITP) {
        if (pCam->nNumber >= MAX_CAMERAS) {
            COMM_CAM_PRT("Access g_dispatcher_loop_exit[%d] out of bounds \n", pCam->nNumber);
            goto EXIT_OPEN_FAIL;
        }
        g_dispatcher_loop_exit[pCam->nNumber] = 0;
        axRet = pthread_create(&gDispatchThread[pCam->nNumber], NULL, DispatchThread, (AX_VOID *)(pCam));
        if (0 != axRet) {
            COMM_CAM_PRT("pthread_create failed, ret=0x%x.\n", axRet);
            goto EXIT_OPEN_FAIL;
        }
    }

    if (pCam->bRegisterSns && pCam->bEnableDev) {
        for (i = 0; i < pCam->tDevBindPipe.nNum; i++) {
            nPipeId = pCam->tDevBindPipe.nPipeId[i];
            axRet = AX_ISP_StreamOn(nPipeId);
            if (0 != axRet) {
                COMM_CAM_PRT(" failed, ret=0x%x.\n", axRet);
                goto EXIT_OPEN_FAIL;
            }
            bStreamOn[nPipeId] = AX_TRUE;
        }
    }

    if (pCam->tSnsAttr.eMasterSlaveSel == AX_SNS_SLAVE ||
        pCam->tSnsAttr.eMasterSlaveSel == AX_SNS_SYNC_SLAVE) {
        for (i = 0; i < pCam->nLpwmChnNum; i++) {
            axRet = AX_LPWM_API_EnableChn(pCam->tLpwmAttr[i].nCHn, &pCam->tLpwmAttr[i]);
            if (0 != axRet) {
                COMM_CAM_PRT("AX_LPWM_API_EnableChn failed, ret=0x%x.\n", axRet);
                goto EXIT_OPEN_FAIL;
            }
            nLpwmEnCnt++;
        }
    }

    if (pCam->nDumpFrameCnt > 0 && pCam->eDumpNode != DUMP_NODE_INVALID) {
        if (pCam->nNumber >= MAX_CAMERAS) {
            COMM_CAM_PRT("Access gCaptureThread[%d] out of bounds \n", pCam->nNumber);
            goto EXIT_OPEN_FAIL;
        }
        gCaptureThread[pCam->nNumber] = 0;
        axRet = pthread_create(&gCaptureThread[pCam->nNumber], NULL, captureThread, (AX_VOID *)(pCam));
        if (0 != axRet) {
            gCaptureThread[pCam->nNumber] = 0;
            COMM_CAM_PRT("pthread_create failed, ret=0x%x.\n", axRet);
            goto EXIT_OPEN_FAIL;
        }
    }

    return 0;

EXIT_OPEN_FAIL:
    /* The caller skips closing this camera because bOpen is still false, so undo here. */
    if (pCam->nNumber < MAX_CAMERAS) {
        g_dispatcher_loop_exit[pCam->nNumber] = 1;
        if (gDispatchThread[pCam->nNumber] != 0) {
            axRet = pthread_join(gDispatchThread[pCam->nNumber], NULL);
            if (axRet < 0) {
                COMM_CAM_PRT(" dispacher thread exit failed, ret=0x%x.\n", axRet);
            }
            gDispatchThread[pCam->nNumber] = 0;
        }
        if (gCaptureThread[pCam->nNumber] != 0) {
            axRet = pthread_join(gCaptureThread[pCam->nNumber], NULL);
            if (axRet < 0) {
                COMM_CAM_PRT(" capture thread exit failed, ret=0x%x.\n", axRet);
            }
            gCaptureThread[pCam->nNumber] = 0;
        }
    }

    for (i = 0; i < pCam->tDevBindPipe.nNum; i++) {
        nPipeId = pCam->tDevBindPipe.nPipeId[i];
        if (AX_TRUE == bIspStarted[nPipeId]) {
            axRet = AX_ISP_Stop(nPipeId);
            if (0 != axRet) {
                COMM_ISP_PRT("AX_ISP_Stop failed, ret=0x%x.\n", axRet);
            }
        }
    }

    if (AX_TRUE == bDevStarted) {
        axRet = COMMON_VIN_StopDev(nDevId, pCam->bEnableDev);
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_VIN_StopDev failed, ret=0x%x.\n", axRet);
        }
    }

    while (nLpwmEnCnt > 0) {
        nLpwmEnCnt--;
        axRet = AX_LPWM_API_DisableChn(pCam->tLpwmAttr[nLpwmEnCnt].nCHn);
        if (0 != axRet) {
            COMM_CAM_PRT("AX_LPWM_API_DisableChn failed, chn=%u.\n", pCam->tLpwmAttr[nLpwmEnCnt].nCHn);
        }
    }

    for (i = 0; i < pCam->tDevBindPipe.nNum; i++) {
        nPipeId = pCam->tDevBindPipe.nPipeId[i];
        if (AX_TRUE == bStreamOn[nPipeId]) {
            AX_ISP_StreamOff(nPipeId);
        }
    }

    if (AX_TRUE == bSnsClkOpened) {
        axRet = AX_ISP_CloseSnsClk(pCam->tSnsClkAttr.nSnsClkIdx);
        if (0 != axRet) {
            COMM_CAM_PRT("AX_ISP_CloseSnsClk failed, ret=0x%x.\n", axRet);
        }
    }

    for (i = 0; i < pCam->tDevBindPipe.nNum; i++) {
        nPipeId = pCam->tDevBindPipe.nPipeId[i];
        if (AX_TRUE == bPipeStarted[nPipeId]) {
            axRet = AX_VIN_StopPipe(nPipeId);
            if (0 != axRet) {
                COMM_CAM_PRT("AX_VIN_StopPipe failed, ret=0x%x.\n", axRet);
            }
        }
        if (AX_TRUE == bChnStarted[nPipeId]) {
            COMMON_VIN_StopChn(nPipeId);
        }
        if (AX_TRUE == bIspInited[nPipeId]) {
            if (AX_VIN_PIPE_SUB_IFE_MODE == pCam->tPipeAttr[nPipeId].ePipeWorkMode) {
                COMMON_ISP_DeInit(nPipeId, AX_FALSE, pCam->tSnsAttr.eRawType);
            } else {
                COMMON_ISP_DeInit(nPipeId, pCam->bRegisterSns, pCam->tSnsAttr.eRawType);
            }
        }
        if (AX_TRUE == bSnsRegistered[nPipeId]) {
            COMMON_ISP_UnRegisterSns(nPipeId);
        }
        if (AX_TRUE == bPipeCfg[nPipeId]) {
            AX_VIN_DestroyPipe(nPipeId);
        }
    }

    if (AX_TRUE == bMipiStarted) {
        axRet = COMMON_VIN_StopMipi(nRxDev);
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_VIN_StopMipi failed, ret=0x%x.\n", axRet);
        }
    }

    if (AX_TRUE == bDevCreated) {
        axRet = COMMON_VIN_DestroyDev(nDevId);
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_VIN_DestroyDev failed, ret=0x%x.\n", axRet);
        }
    }
    return -1;
}

static AX_S32 __common_cam_close(AX_CAMERA_T *pCam)
{
    AX_U8 i = 0;
    AX_S32 axRet = 0;
    AX_U8 nPipeId = pCam->nPipeId;
    AX_U8 nDevId = pCam->nDevId;
    AX_U32 nRxDev = pCam->nRxDev;

    if (pCam->nNumber < MAX_CAMERAS) {
        g_dispatcher_loop_exit[pCam->nNumber] = 1;
        if (gDispatchThread[pCam->nNumber] != 0) {
            axRet = pthread_join(gDispatchThread[pCam->nNumber], NULL);
            if (axRet < 0) {
                COMM_CAM_PRT(" dispacher thread exit failed, ret=0x%x.\n", axRet);
            }
            gDispatchThread[pCam->nNumber] = 0;
        }
    } else {
        COMM_CAM_PRT("Access g_dispatcher_loop_exit[%d] out of bounds \n", pCam->nNumber);
    }

    if (pCam->nNumber < MAX_CAMERAS && gCaptureThread[pCam->nNumber] != 0) {
        axRet = pthread_join(gCaptureThread[pCam->nNumber], NULL);
        if (axRet < 0) {
            COMM_CAM_PRT(" capture thread exit failed, ret=0x%x.\n", axRet);
        }
        gCaptureThread[pCam->nNumber] = 0;
    }

    for (i = 0; i < pCam->tDevBindPipe.nNum; i++) {
        nPipeId = pCam->tDevBindPipe.nPipeId[i];
        axRet |= AX_ISP_Stop(nPipeId);
        if (0 != axRet) {
            COMM_ISP_PRT("AX_ISP_Stop failed, ret=0x%x.\n", axRet);
        }
    }

    axRet = COMMON_VIN_StopDev(nDevId, pCam->bEnableDev);
    if (0 != axRet) {
        COMM_CAM_PRT("COMMON_VIN_StopDev failed, ret=0x%x.\n", axRet);
    }

    if (pCam->tSnsAttr.eMasterSlaveSel == AX_SNS_SLAVE ||
        pCam->tSnsAttr.eMasterSlaveSel == AX_SNS_SYNC_SLAVE) {
        for (i = pCam->nLpwmChnNum; i >= 1; i--) {
            axRet = AX_LPWM_API_DisableChn(pCam->tLpwmAttr[i - 1].nCHn);
            if (0 != axRet) {
                COMM_CAM_PRT("AX_LPWM_API_DisableChn failed, i=%u, chn=%u.\n", i, pCam->tLpwmAttr[i - 1].nCHn);
            }
        }
    }
    if (pCam->bRegisterSns && pCam->bEnableDev) {
        for (i = 0; i < pCam->tDevBindPipe.nNum; i++) {
            AX_ISP_StreamOff(pCam->tDevBindPipe.nPipeId[i]);
        }
    }

    if (pCam->bShareSnsClk == AX_FALSE || (pCam->bShareSnsClk == AX_TRUE && pCam->bNeedCloseSnsClk == AX_TRUE)) {
        axRet = AX_ISP_CloseSnsClk(pCam->tSnsClkAttr.nSnsClkIdx);
        if (0 != axRet) {
            COMM_CAM_PRT("AX_ISP_CloseSnsClk failed, ret=0x%x.\n", axRet);
        }
    }

    for (i = 0; i < pCam->tDevBindPipe.nNum; i++) {
        nPipeId = pCam->tDevBindPipe.nPipeId[i];
        axRet = AX_VIN_StopPipe(nPipeId);
        if (0 != axRet) {
            COMM_CAM_PRT("AX_VIN_StopPipe failed, ret=0x%x.\n", axRet);
        }

        COMMON_VIN_StopChn(nPipeId);

        if (AX_VIN_PIPE_SUB_IFE_MODE == pCam->tPipeAttr[nPipeId].ePipeWorkMode) {
            COMMON_ISP_DeInit(nPipeId, AX_FALSE, pCam->tSnsAttr.eRawType);
        } else {
            COMMON_ISP_DeInit(nPipeId, pCam->bRegisterSns, pCam->tSnsAttr.eRawType);
        }
        COMMON_ISP_UnRegisterSns(nPipeId);

        AX_VIN_DestroyPipe(nPipeId);
    }

    axRet = COMMON_VIN_StopMipi(nRxDev);
    if (0 != axRet) {
        COMM_CAM_PRT("COMMON_VIN_StopMipi failed, ret=0x%x.\n", axRet);
    }

    axRet = COMMON_VIN_DestroyDev(nDevId);
    if (0 != axRet) {
        COMM_CAM_PRT("COMMON_VIN_DestroyDev failed, ret=0x%x.\n", axRet);
    }

    COMM_CAM_PRT("%s: nDevId %d: exit.\n", __func__, nDevId);

    return AX_SUCCESS;
}

AX_S32 COMMON_CAM_Open(AX_CAMERA_T *pCamList, AX_U8 Num)
{
    AX_U16 i = 0, order = 0;
    AX_U8 openOrder[MAX_CAMERAS] = {0};
    AX_U8 masterPipeId = 0;
    AX_U8 masterCount = 0;
    if (pCamList == NULL) {
        return -1;
    }

    if (Num > MAX_CAMERAS) {
        Num = MAX_CAMERAS;
    }

    /* Open masters and ordinary pipes before synchronized slaves. */
    for (i = 0; i < Num; i++) {
        if (AX_SNS_SYNC_SLAVE == pCamList[i].tSnsAttr.eMasterSlaveSel) {
            continue;
        }
        if (AX_SNS_SYNC_MASTER == pCamList[i].tSnsAttr.eMasterSlaveSel) {
            masterPipeId = pCamList[i].nPipeId;
            masterCount++;
        }
        pCamList[i].tPipeAttr[pCamList[i].nPipeId].nMasterPipeId = 0;
        openOrder[order++] = (AX_U8)i;
    }
    for (i = 0; i < Num; i++) {
        if (AX_SNS_SYNC_SLAVE != pCamList[i].tSnsAttr.eMasterSlaveSel) {
            continue;
        }
        if (masterCount != 1) {
            COMM_CAM_PRT("Invalid sync configuration for slave pipe[%u], master count=%u.\n",
                         pCamList[i].nPipeId, masterCount);
            return -1;
        }
        pCamList[i].tPipeAttr[pCamList[i].nPipeId].nMasterPipeId = masterPipeId;
        openOrder[order++] = (AX_U8)i;
    }

    for (order = 0; order < Num; order++) {
        AX_U8 cameraIndex = openOrder[order];
        pCamList[cameraIndex].bNeedOpenSnsClk = __common_cam_need_open_sns_clk(pCamList, Num, cameraIndex);
        pCamList[cameraIndex].bNeedCloseSnsClk = AX_FALSE;
        if (AX_SUCCESS == __common_cam_open(&pCamList[cameraIndex])) {
            pCamList[cameraIndex].bOpen = AX_TRUE;
            COMM_CAM_PRT("camera %d is open\n", cameraIndex);
        } else {
            goto EXIT;
        }
    }
    return 0;
EXIT:
    while (order > 0) {
        i = openOrder[--order];
        if (!pCamList[i].bOpen) {
            continue;
        }
        pCamList[i].bNeedCloseSnsClk = __common_cam_need_close_sns_clk(pCamList, Num, i);
        __common_cam_close(&pCamList[i]);
        pCamList[i].bOpen = AX_FALSE;
    }
    return -1;
}

AX_S32 COMMON_CAM_Close(AX_CAMERA_T *pCamList, AX_U8 Num)
{
    AX_U16 i = 0;
    AX_U16 nCloseOrder[MAX_CAMERAS] = {0};
    AX_U16 nCloseCount = 0;
    AX_U16 order = 0;
    AX_S32 n = 0;
    if (pCamList == NULL) {
        return -1;
    }

    if (Num > MAX_CAMERAS) {
        Num = MAX_CAMERAS;
    }

    /* Synchronized slave pipes must release borrowed resources before their master pipes exit. */
    for (n = (AX_S32)Num - 1; n >= 0; n--) {
        if (AX_SNS_SYNC_SLAVE == pCamList[n].tSnsAttr.eMasterSlaveSel) {
            nCloseOrder[nCloseCount++] = n;
        }
    }
    for (n = (AX_S32)Num - 1; n >= 0; n--) {
        if (AX_SNS_SYNC_SLAVE != pCamList[n].tSnsAttr.eMasterSlaveSel) {
            nCloseOrder[nCloseCount++] = n;
        }
    }

    for (order = 0; order < nCloseCount; order++) {
        i = nCloseOrder[order];
        if (!pCamList[i].bOpen) {
            continue;
        }
        pCamList[i].bNeedCloseSnsClk = __common_cam_need_close_sns_clk(pCamList, Num, i);
        if (AX_SUCCESS == __common_cam_close(&pCamList[i])) {
            COMM_CAM_PRT("camera %d is close\n", i);
            pCamList[i].bOpen = AX_FALSE;
        } else {
            return -1;
        }
    }

    return 0;
}

/* Returns 0 when every HDR frame matches; on failure all held frames are released and a negative code returned. */
static AX_S32 SeqNumIsMatch(AX_U8 nDevId, AX_IMG_INFO_T *frameBufferArr,  AX_U64 *frameSeqs, AX_U64 maxFrameSeq,
                            AX_SNS_HDR_MODE_E eHdrMode, AX_U8 nCamIdx)
{
    const AX_U32 u32MaxRetry = 16;  /* Bound the whole match, not just one GetRawFrame. */
    AX_U32 u32Retry = 0;
    AX_BOOL frameSeqNotMatch = AX_FALSE;
    AX_S32 axRet = 0;
    AX_S32 j = 0;
    AX_S32 k = 0;

    do {
        /* The dispatcher must stay joinable while it is matching frames. */
        if (nCamIdx < MAX_CAMERAS && g_dispatcher_loop_exit[nCamIdx]) {
            COMM_ISP_PRT("dispatcher exit requested, release the held RAW frames\n");
            for (k = 0; k < eHdrMode; k++) {
                AX_VIN_ReleaseRawFrame(nDevId, AX_VIN_PIPE_DUMP_NODE_IFE, k, frameBufferArr + k);
            }
            return -1;
        }
        if (++u32Retry > u32MaxRetry) {
            COMM_ISP_PRT("frame seq still mismatched after %u retries, give up\n", u32MaxRetry);
            for (k = 0; k < eHdrMode; k++) {
                AX_VIN_ReleaseRawFrame(nDevId, AX_VIN_PIPE_DUMP_NODE_IFE, k, frameBufferArr + k);
            }
            return -1;
        }

        frameSeqNotMatch = AX_FALSE;
        for (j = 0; j < eHdrMode; j++) {
            if (frameSeqs[j] < maxFrameSeq) {
                COMM_ISP_PRT("FrameSeq(%lld) doesn't match (max_frame_seq:%lld), drop blk_id: 0x%x\n",
                             frameSeqs[j], maxFrameSeq, frameBufferArr[j].tFrameInfo.stVFrame.u32BlkId[0]);
                AX_VIN_ReleaseRawFrame(nDevId, AX_VIN_PIPE_DUMP_NODE_IFE, j, frameBufferArr + j);
                axRet = AX_VIN_GetRawFrame(nDevId, AX_VIN_PIPE_DUMP_NODE_IFE, j, frameBufferArr + j, 1000);
                if (0 != axRet) {
                    COMM_ISP_PRT("AX_VIN_GetRawFrame failed, ret=0x%x\n", axRet);
                    /* Frame j is no longer held; release the remaining ones so the caller does not double-free. */
                    for (k = 0; k < eHdrMode; k++) {
                        if (k != j) {
                            AX_VIN_ReleaseRawFrame(nDevId, AX_VIN_PIPE_DUMP_NODE_IFE, k, frameBufferArr + k);
                        }
                    }
                    return axRet;
                }
                frameSeqNotMatch = AX_TRUE;
            }
        }

        if (frameSeqNotMatch) {
            for (j = 0; j < eHdrMode; j++) {
                frameSeqs[j] = frameBufferArr[j].tFrameInfo.stVFrame.u64SeqNum;
                if (frameSeqs[j] > maxFrameSeq) {
                    maxFrameSeq = frameSeqs[j];
                }
            }
        }
    } while (frameSeqNotMatch);

    return 0;
}

static AX_S32 SysFrameDispatch(AX_U8 nPipeId, AX_CAMERA_T *pCam, AX_SNS_HDR_MODE_E eHdrMode)
{
    AX_S32 axRet = 0;
    AX_S32 j = 0;
    AX_S32 timeOutMs = 1000;
    AX_U64 maxFrameSeq = 0;
    AX_IMG_INFO_T frameBufferArr[AX_SNS_HDR_FRAME_MAX] = {0};
    AX_U64 frameSeqs[AX_SNS_HDR_FRAME_MAX] = {0};

    for (j = 0; j < eHdrMode; j++) {
        axRet = AX_VIN_GetRawFrame(nPipeId, AX_VIN_PIPE_DUMP_NODE_IFE, j, frameBufferArr + j, timeOutMs);
        if (axRet != 0) {
            if (AX_ERR_VIN_RES_EMPTY != axRet) {
                usleep(10 * 1000);
            } else {
                COMM_ISP_PRT("nonblock error, 0x%x\n", axRet);
            }
            /* Release the frames acquired before the failing one; the failing frame has no buffer. */
            while (--j >= 0) {
                AX_VIN_ReleaseRawFrame(nPipeId, AX_VIN_PIPE_DUMP_NODE_IFE, j, frameBufferArr + j);
            }
            return axRet;
        }

        frameSeqs[j] = frameBufferArr[j].tFrameInfo.stVFrame.u64SeqNum;
        if (frameSeqs[j] > maxFrameSeq) {
            maxFrameSeq = frameSeqs[j];
        }
    }

    axRet = SeqNumIsMatch(nPipeId, frameBufferArr, frameSeqs, maxFrameSeq, eHdrMode, pCam->nNumber);
    if (0 != axRet) {
        /* SeqNumIsMatch already released every frame it held. */
        return axRet;
    }

    /* AX_VIN_SendRawFrame() declares its 4th argument as const AX_IMG_INFO_T *pImgInfo[],
     * but the SDK implementation casts that pointer back to AX_IMG_INFO_T * and walks
     * nFrameNum contiguous AX_IMG_INFO_T entries (ax_hal_pipe_send_frame: img_info_[idx],
     * ax_hal_raw_frame_send: pImgInfo_++). Keep passing the contiguous frame array;
     * a real pointer array would make the SDK read pointer bytes as frame structs. */
    axRet = AX_VIN_SendRawFrame(nPipeId, AX_VIN_FRAME_SOURCE_ID_ITP, eHdrMode,
                                (const AX_IMG_INFO_T **)&frameBufferArr, timeOutMs);
    if (axRet != 0) {
        COMM_ISP_PRT("Send Pipe raw frame failed\n");
    }

    for (j = 0; j < eHdrMode; j++) {
        AX_VIN_ReleaseRawFrame(nPipeId, AX_VIN_PIPE_DUMP_NODE_IFE, j, frameBufferArr + j);
    }

    return 0;
}

static void *DispatchThread(void *args)
{
    AX_CAMERA_T *pCam = (AX_CAMERA_T *)args;
    AX_CHAR token[32] = {0};

    AX_U8 nPipeId = pCam->nPipeId;
    AX_SNS_HDR_MODE_E eHdrMode = pCam->eHdrMode;

    snprintf(token, 32, "RAW_DISP_%u", nPipeId);
    prctl(PR_SET_NAME, token);

    while (!g_dispatcher_loop_exit[pCam->nNumber]) {
        if (0 != SysFrameDispatch(nPipeId, pCam, eHdrMode)) {
            usleep(10 * 1000);
        }
    }

    return NULL;
}

static void *GetYuvFrame(void *arg) {
    AX_S32 timeout_ms = 500;
    int retval = -1;
    AX_CAMERA_T *p_cam = (AX_CAMERA_T*)arg;
    AX_U32 pipe_id = p_cam->nPipeId;
    AX_IMG_INFO_T img_info = {0};
    AX_S32 chn = AX_VIN_CHN_ID_MAIN;
    AX_CHAR szToken[16] = {0};

    snprintf(szToken, 16, "GetYuvFrame_%u", pipe_id);
    prctl(PR_SET_NAME, szToken);

    while (g_get_yuvframe_loop_exit[p_cam->nNumber] == 0) {
        if (p_cam->tDevAttrAdv.eSnsIntfType == AX_SNS_INTF_TYPE_MIPI_YUV) {
            retval = AX_VIN_GetExtYuvFrame(pipe_id, &img_info, timeout_ms);
            if (retval) {
                COMM_ISP_PRT("nPipeId %d return error! [%d] retval %d.\n", pipe_id, chn, retval);
                usleep(20 * 1000);
                continue;
            }
        } else {
            retval = AX_VIN_GetYuvFrame(pipe_id, chn, &img_info, timeout_ms);
            if (retval) {
                COMM_ISP_PRT("nPipeId %d return error! [%d] retval %d.\n", pipe_id, chn, retval);
                usleep(20 * 1000);
                continue;
            }
        }
        COMM_ISP_PRT("pipeId %d, GetYUVFrame width %u, height %u, frame_seq_num %llu, pts %llu, frame_size %u.\n",
                    pipe_id,
                    img_info.tFrameInfo.stVFrame.u32Width, img_info.tFrameInfo.stVFrame.u32Height,
                    img_info.tFrameInfo.stVFrame.u64SeqNum, img_info.tFrameInfo.stVFrame.u64PTS,
                    img_info.tFrameInfo.stVFrame.u32FrameSize);

        usleep(3 * 1000);
        if (p_cam->tDevAttrAdv.eSnsIntfType == AX_SNS_INTF_TYPE_MIPI_YUV) {
            AX_VIN_ReleaseExtYuvFrame(pipe_id, &img_info);
        } else {
            AX_VIN_ReleaseYuvFrame(pipe_id, chn, &img_info);
        }
    }

    COMM_ISP_PRT("GetYuvFrame exit!\n");

    return AX_NULL;
}

AX_S32 Save_Raw_File(AX_VOID *frame_addr, int frame_size, int chn)
{
    AX_S32 axRet = 0;
    FILE *pstFile = NULL;
    AX_U8 file_name[128] = "";

    sprintf((char *)file_name, "out_chn_%d.raw", chn);
    pstFile = fopen((char *)file_name, "wb");
    if (pstFile == NULL) {
        COMM_ISP_PRT("fail to open video file !\n");
        return -1;
    }
    fwrite((char *)frame_addr, frame_size, 1, pstFile);
    if (pstFile) {
        fclose(pstFile);
    }
    return axRet;
}

AX_S32 Save_YUV_File(AX_VOID *frame_addr, int frame_size, int chn)
{
    AX_S32 axRet = 0;
    FILE *pstFile = NULL;
    AX_U8 file_name[128] = "";

    sprintf((char *)file_name, "out_chn_%d.yuv", chn);
    pstFile = fopen((char *)file_name, "wb");
    if (pstFile == NULL) {
        COMM_ISP_PRT("fail to open video file !\n");
        return -1;
    }

    fwrite((char *)frame_addr, frame_size, 1, pstFile);
    if (pstFile) {
        fclose(pstFile);
    }
    return axRet;
}

AX_S32 COMMON_CAM_CaptureFrameProc(AX_U32 nCapturePipeId, const AX_IMG_INFO_T *pImgInfo[])
{
    AX_S32 axRet = 0;
    AX_IMG_INFO_T capture_img_info = {0};
    AX_U32 nRefPipeId = 0;
    AX_ISP_IQ_AE_PARAM_T tUserCaptureFrameAeParam;
    AX_ISP_IQ_AWB_PARAM_T tUserCaptureFrameAwbParam;
    //AX_ISP_IQ_AINR_PARAM_T  tUserCaptureFrameAinrParam;

    /* use your capture raw frame's ae in manual mode, this is just a sample*/
    AX_ISP_IQ_GetAeParam(nRefPipeId, &tUserCaptureFrameAeParam);
    tUserCaptureFrameAeParam.nEnable = AX_FALSE;
    AX_ISP_IQ_SetAeParam(nCapturePipeId, &tUserCaptureFrameAeParam);

    /* use your capture raw frame's awb in manual mode, this is just a sample*/
    AX_ISP_IQ_GetAwbParam(nRefPipeId, &tUserCaptureFrameAwbParam);
    tUserCaptureFrameAwbParam.nEnable = AX_FALSE;
    AX_ISP_IQ_SetAwbParam(nCapturePipeId, &tUserCaptureFrameAwbParam);

    /* 1. first send raw frame*/
    AX_ISP_RunOnce(nCapturePipeId);

    axRet = AX_VIN_SendRawFrame(nCapturePipeId, AX_VIN_FRAME_SOURCE_ID_IFE, AX_SNS_LINEAR_MODE,
                                pImgInfo, 3000);
    if (axRet != 0) {
        COMM_ISP_PRT("Send Pipe raw frame failed");
        return axRet;
    }
    /* The first frame data is invalid for the user */
    axRet = AX_VIN_GetYuvFrame(nCapturePipeId, AX_VIN_CHN_ID_MAIN, &capture_img_info, 3000);
    if (axRet != 0) {
        COMM_ISP_PRT("func:%s, return error!.\n", __func__);
        return axRet;
    }
    AX_VIN_ReleaseYuvFrame(nCapturePipeId, AX_VIN_CHN_ID_MAIN, &capture_img_info);

    AX_ISP_RunOnce(nCapturePipeId);

    axRet = AX_VIN_SendRawFrame(nCapturePipeId, AX_VIN_FRAME_SOURCE_ID_IFE, AX_SNS_LINEAR_MODE,
                                pImgInfo, 3000);
    if (axRet != 0) {
        COMM_ISP_PRT("Send Pipe raw frame failed");
        return axRet;
    }

    /* The second frame data is the final result frame */
    axRet = AX_VIN_GetYuvFrame(nCapturePipeId, AX_VIN_CHN_ID_MAIN, &capture_img_info, 3000);
    if (axRet != 0) {
        COMM_ISP_PRT("func:%s, return error!.\n", __func__);
        return axRet;
    }

    /* Users can use second YUV frame for application development */

    /* User Code */
    /* ...... */

    AX_VIN_ReleaseYuvFrame(nCapturePipeId, AX_VIN_CHN_ID_MAIN, &capture_img_info);

    COMM_ISP_PRT("Capture Frame Proc success.\n");
    return AX_SUCCESS;
}

//advancd
static AX_RAW_TYPE_E _pixelfmt_2_rawtype(AX_IMG_FORMAT_E ePixelFmt)
{
    AX_RAW_TYPE_E rt = AX_RT_RAW8;

    switch (ePixelFmt) {
    case AX_FORMAT_YUV420_PLANAR:
    case AX_FORMAT_YUV420_PLANAR_VU:
    case AX_FORMAT_YUV420_SEMIPLANAR:
    case AX_FORMAT_YUV420_SEMIPLANAR_VU:
    case AX_FORMAT_YUV420_PLANAR_10BIT_UV_PACKED_4Y5B:
    case AX_FORMAT_YUV420_PLANAR_10BIT_I010:
    case AX_FORMAT_YUV420_SEMIPLANAR_10BIT_P101010:
    case AX_FORMAT_YUV420_SEMIPLANAR_10BIT_P010:
    case AX_FORMAT_YUV420_SEMIPLANAR_10BIT_P016:
    case AX_FORMAT_YUV420_SEMIPLANAR_10BIT_I016:
        rt = AX_RT_YUV420;
        break;
    case AX_FORMAT_YUV422_PLANAR:
    case AX_FORMAT_YUV422_PLANAR_VU:
    case AX_FORMAT_YUV422_SEMIPLANAR:
    case AX_FORMAT_YUV422_SEMIPLANAR_VU:
    case AX_FORMAT_YUV422_INTERLEAVED_YUVY:
    case AX_FORMAT_YUV422_INTERLEAVED_YUYV:
    case AX_FORMAT_YUV422_INTERLEAVED_UYVY:
    case AX_FORMAT_YUV422_INTERLEAVED_VYUY:
    case AX_FORMAT_YUV422_SEMIPLANAR_10BIT_P101010:
    case AX_FORMAT_YUV422_SEMIPLANAR_10BIT_P010:
        rt = AX_RT_YUV422;
        break;
    case AX_FORMAT_BAYER_RAW_8BPP:
        rt = AX_RT_RAW8;
        break;
    case AX_FORMAT_BAYER_RAW_10BPP:
    case AX_FORMAT_BAYER_RAW_10BPP_PACKED:
        rt = AX_RT_RAW10;
        break;
    case AX_FORMAT_BAYER_RAW_12BPP:
    case AX_FORMAT_BAYER_RAW_12BPP_PACKED:
        rt = AX_RT_RAW12;
        break;
    case AX_FORMAT_BAYER_RAW_14BPP:
    case AX_FORMAT_BAYER_RAW_14BPP_PACKED:
        rt = AX_RT_RAW14;
        break;
    case AX_FORMAT_BAYER_RAW_16BPP:
        rt = AX_RT_RAW16;
        break;
    default:
        COMM_CAM_PRT("ePixelFmt %d to eRawType Error!\n", ePixelFmt);
    }

    return rt;
}

static void *captureThreadAdv(void *args)
{
    AX_CHAR szToken[32] = {0};
    AX_U32 size = 0;
    AX_CAMERA_T *pCam = (AX_CAMERA_T *)args;
    COMMON_VIN_CTX_T tVinCtx = {0};

    tVinCtx.nPipeId  = pCam->nPipeId;
    tVinCtx.nDevId   = pCam->tDevAttrAdv.tStream[0].nSifId;
    tVinCtx.nHdrMode = pCam->tDevAttrAdv.nStreamNum;
    tVinCtx.nFrmCnt  = pCam->nDumpFrameCnt;
    tVinCtx.eSnsIntfType = pCam->tDevAttrAdv.eSnsIntfType;
    if ( pCam->bEnableDev && ( pCam->tDevAttrAdv.tStream[0].tEmbInfo.bTopEnable ||
                              pCam->tDevAttrAdv.tStream[0].tEmbInfo.bBottomEnable)) {
        tVinCtx.bEmbValid = AX_TRUE;
    } else {
        tVinCtx.bEmbValid = AX_FALSE;
    }
    snprintf(szToken, 32, "Capture_Data_%u", tVinCtx.nPipeId);
    prctl(PR_SET_NAME, szToken);

    size = sizeof(AX_IMG_INFO_T) * tVinCtx.nFrmCnt * tVinCtx.nHdrMode;

    tVinCtx.pstImgInfo = (AX_IMG_INFO_T*)malloc(size);
    if (!tVinCtx.pstImgInfo) {
        COMM_ISP_PRT("malloc failed\n");
        return NULL;
    }
    memset(tVinCtx.pstImgInfo, 0, size);

    if (tVinCtx.bEmbValid) {
        tVinCtx.pstNonImgInfo = (AX_IMG_INFO_T*)malloc(size);
        if (!tVinCtx.pstNonImgInfo) {
            COMM_ISP_PRT("malloc failed\n");
            free(tVinCtx.pstImgInfo);
            return NULL;
        }
        memset(tVinCtx.pstNonImgInfo, 0, size);
    }

    if (pCam->eDumpNode == DUMP_NODE_IFE) {
        tVinCtx.eDumpNode = AX_VIN_PIPE_DUMP_NODE_IFE;
        COMMON_VIN_GetRawFrame(&tVinCtx);
    }else {
        COMMON_VIN_GetYuvFrame(&tVinCtx);
    }

    if(tVinCtx.pstNonImgInfo != AX_NULL) {
        free(tVinCtx.pstNonImgInfo);
        tVinCtx.pstNonImgInfo = AX_NULL;
    }
    if(tVinCtx.pstImgInfo != AX_NULL) {
        free(tVinCtx.pstImgInfo);
        tVinCtx.pstImgInfo = AX_NULL;
    }

    return NULL;
}

static AX_S32 __common_cam_open_adv(AX_CAMERA_T *pCam)
{
    AX_S32 axRet = 0;
    AX_U8 nPipeId = 0;
    AX_U32 i = 0;
    AX_U32 nMipiRxId = pCam->tDevAttrAdv.nMipiRxId;
    AX_U8 nDevId = pCam->nDevId;
    AX_RAW_TYPE_E eRawType = _pixelfmt_2_rawtype(pCam->tDevAttrAdv.tStream[0].ePixelFmt);
    AX_BOOL bSnsClkOpened = AX_FALSE;
    AX_BOOL bMipiStarted = AX_FALSE;
    AX_BOOL bDevCreated = AX_FALSE;
    AX_BOOL bPipeCfg[AX_VIN_MAX_PIPE_NUM] = {0};
    AX_BOOL bSnsRegistered[AX_VIN_MAX_PIPE_NUM] = {0};
    AX_BOOL bIspInited[AX_VIN_MAX_PIPE_NUM] = {0};
    AX_BOOL bChnStarted[AX_VIN_MAX_PIPE_NUM] = {0};
    AX_BOOL bPipeStarted[AX_VIN_MAX_PIPE_NUM] = {0};
    AX_BOOL bIspStarted[AX_VIN_MAX_PIPE_NUM] = {0};

    nPipeId = pCam->nPipeId;
    if (pCam->bFastBoot == AX_FALSE) {
        /* confige sensor clk */
        axRet = AX_ISP_OpenSnsClk(pCam->tSnsClkAttr.nSnsClkIdx, pCam->tSnsClkAttr.eSnsClkRate);
        if (0 != axRet) {
            COMM_ISP_PRT("AX_ISP_OpenSnsClk failed, nRet=0x%x.\n", axRet);
            goto EXIT_OPEN_FAIL_ADV;
        }
        bSnsClkOpened = AX_TRUE;
        if (AX_FALSE == pCam->bSkipSnsReset) {
            if (pCam->bCustomResetGpioEn == AX_TRUE) {
                if (NULL != pCam->ptSnsHdl[nPipeId] && NULL != pCam->ptSnsHdl[nPipeId]->pfn_sensor_reset) {
                    axRet = pCam->ptSnsHdl[nPipeId]->pfn_sensor_reset(nPipeId, pCam->nCustomResetGpio);
                    if (0 != axRet) {
                        COMM_ISP_PRT("sensor reset failed with %#x!\n", axRet);
                        goto EXIT_OPEN_FAIL_ADV;
                    }
                }
            } else {
                axRet = COMMON_ISP_ResetSnsObj(nPipeId, nMipiRxId, pCam->ptSnsHdl[pCam->nPipeId]);
                if (0 != axRet) {
                    COMM_CAM_PRT("COMMON_ISP_ResetSnsObj failed, ret=0x%x.\n", axRet);
                    goto EXIT_OPEN_FAIL_ADV;
                }
            }
        }

        axRet = COMMON_VIN_StartMipi(nMipiRxId, pCam->eInputMode, &pCam->tMipiAttr);
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_VIN_StartMipi failed, ret=0x%x.\n", axRet);
            goto EXIT_OPEN_FAIL_ADV;
        }
        bMipiStarted = AX_TRUE;
    } else {
        if (pCam->tMipiAttr.eLaneNum == AX_MIPI_DATA_LANE_4) {
            AX_MIPI_RX_SetLaneCombo(AX_LANE_COMBO_MODE_0);
        } else {
            AX_MIPI_RX_SetLaneCombo(AX_LANE_COMBO_MODE_1);
        }
        AX_MIPI_RX_DEV_T  tMipiDev = {0};
        tMipiDev.eInputMode = pCam->eInputMode;
        memcpy(&tMipiDev.tMipiAttr, &pCam->tMipiAttr, sizeof(AX_MIPI_RX_ATTR_T));
        axRet = AX_MIPI_RX_SetAttr(nMipiRxId, &tMipiDev);
        if (0 != axRet) {
            COMM_VIN_PRT("AX_MIPI_RX_SetAttr failed, ret=0x%x.\n", axRet);
            goto EXIT_OPEN_FAIL_ADV;
        }
    }
    axRet = COMMON_VIN_CreateDev_Adv(pCam->nDevId, &pCam->tDevAttrAdv, &pCam->tDevBindPipe);
    if (0 != axRet) {
        COMM_CAM_PRT("AX_VIN_CreateDev_Adv failed, ret=0x%x.\n", axRet);
        goto EXIT_OPEN_FAIL_ADV;
    }
    bDevCreated = AX_TRUE;
    for (i = 0; i < pCam->tDevBindPipe.nNum; i++) {
        nPipeId = pCam->tDevBindPipe.nPipeId[i];
        pCam->tPipeAttr[nPipeId].bAiIspEnable = pCam->tPipeInfo[i].bAiispEnable;
        pCam->tPipeAttr[nPipeId].nMasterPipeId = 0;
        axRet = COMMON_VIN_SetPipeAttr(pCam->eSysMode, pCam->eLoadRawNode, nPipeId, &pCam->tPipeAttr[nPipeId]);
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_ISP_SetPipeAttr failed, ret=0x%x.\n", axRet);
            goto EXIT_OPEN_FAIL_ADV;
        }
        bPipeCfg[nPipeId] = AX_TRUE;
        if (AX_VIN_PIPE_SUB_IFE_MODE == pCam->tPipeAttr[nPipeId].ePipeWorkMode ||
            AX_VIN_PIPE_SUB_IFE_MODE1 == pCam->tPipeAttr[nPipeId].ePipeWorkMode) {
            axRet = COMMON_VIN_SetDumpAttr(nPipeId, DUMP_NODE_IFE);
        } else {
            axRet = COMMON_VIN_SetDumpAttr(nPipeId, pCam->eDumpNode);
        }
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_VIN_SetDumpAttr failed, ret=0x%x.\n", axRet);
            goto EXIT_OPEN_FAIL_ADV;
        }

        // setting reset_attr is not necessary, it should be used according to actual needs.
        axRet = COMMON_VIN_SetResetAttr(nPipeId, pCam->eVinResetMode);
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_VIN_SetResetAttr failed, ret=0x%x.\n", axRet);
            goto EXIT_OPEN_FAIL_ADV;
        }

        if (AX_VIN_FRM_EFFECT_MODE_NORMAL != pCam->eFrmEffectMode) {
            axRet = COMMON_VIN_SetFrmEffectMode(nPipeId, pCam->eFrmEffectMode);
            if (0 != axRet) {
                COMM_CAM_PRT("COMMON_VIN_SetFrmEffectMode failed, ret=0x%x.\n", axRet);
                goto EXIT_OPEN_FAIL_ADV;
            }
        }

        if (pCam->bRegisterSns) {
            axRet = AX_ISP_RegisterSensor(nPipeId, pCam->ptSnsHdl[nPipeId]);
            if (0 != axRet) {
                COMM_CAM_PRT("AX_ISP_RegisterSensor failed, ret=0x%x.\n", axRet);
                goto EXIT_OPEN_FAIL_ADV;
            }
            bSnsRegistered[nPipeId] = AX_TRUE;
            if (pCam->bDisableDser[nPipeId] == AX_TRUE || pCam->eDserType == SAMPLE_DSER_TYPE_NONE) {
                AX_ISP_SetSnsAttr_Adv(nPipeId, &pCam->tDevAttrAdv, AX_NULL);
            } else {
                AX_ISP_SetSnsAttr_Adv(nPipeId, &pCam->tDevAttrAdv, &pCam->tDserAttr);
            }
        } else {
            if (!strncmp(pCam->tPipeInfo[i].szBinPath, "null.bin", strlen("null.bin") + 1)) {
                COMM_CAM_PRT("When bRegisterSns is false, szBinPath needs to be set\n");
                goto EXIT_OPEN_FAIL_ADV;
            }
        }

        if (AX_VIN_PIPE_SUB_IFE_MODE == pCam->tPipeAttr[nPipeId].ePipeWorkMode) {
            axRet = COMMON_ISP_Init(nPipeId, pCam->ptSnsHdl[nPipeId], AX_FALSE, pCam->bUser3a,
                                    &pCam->tAeFuncs, &pCam->tAwbFuncs, &pCam->tAfFuncs, &pCam->tLscFuncs,
                                    pCam->tPipeInfo[i].szBinPath, eRawType);
        } else {
            axRet = COMMON_ISP_Init(nPipeId, pCam->ptSnsHdl[nPipeId], pCam->bRegisterSns, pCam->bUser3a,
                                    &pCam->tAeFuncs, &pCam->tAwbFuncs, &pCam->tAfFuncs, &pCam->tLscFuncs,
                                    pCam->tPipeInfo[i].szBinPath, eRawType);
        }
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_ISP_StartIsp failed, axRet = 0x%x.\n", axRet);
            goto EXIT_OPEN_FAIL_ADV;
        }
        bIspInited[nPipeId] = AX_TRUE;

        axRet = COMMON_VIN_StartChn(nPipeId, &(pCam->tChnAttr[i * AX_VIN_CHN_ID_MAX]), pCam->bChnEn);
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_ISP_StartChn failed, nRet = 0x%x.\n", axRet);
            goto EXIT_OPEN_FAIL_ADV;
        }
        bChnStarted[nPipeId] = AX_TRUE;
        axRet = AX_VIN_StartPipe(nPipeId);
        if (0 != axRet) {
            COMM_CAM_PRT("AX_VIN_StartPipe failed, ret=0x%x\n", axRet);
            goto EXIT_OPEN_FAIL_ADV;
        }
        bPipeStarted[nPipeId] = AX_TRUE;
        axRet = AX_ISP_Start(nPipeId);
        if (0 != axRet) {
            COMM_CAM_PRT("AX_ISP_Start failed, ret=0x%x\n", axRet);
            goto EXIT_OPEN_FAIL_ADV;
        }
        bIspStarted[nPipeId] = AX_TRUE;
    }
    if (pCam->bEnableDev && pCam->eLoadRawNode == LOAD_RAW_ITP) {
        if (pCam->nNumber >= MAX_CAMERAS) {
            COMM_CAM_PRT("Access g_dispatcher_loop_exit[%d] out of bounds \n", pCam->nNumber);
            goto EXIT_OPEN_FAIL_ADV;
        }
        g_dispatcher_loop_exit[pCam->nNumber] = 0;
        axRet = pthread_create(&gDispatchThread[pCam->nNumber], NULL, DispatchThread, (AX_VOID *)(pCam));
        if (0 != axRet) {
            COMM_CAM_PRT("pthread_create failed, ret=0x%x.\n", axRet);
            goto EXIT_OPEN_FAIL_ADV;
        }
    }
    if (pCam->nDumpFrameCnt > 0 && pCam->eDumpNode != DUMP_NODE_INVALID) {
        if (pCam->nNumber >= MAX_CAMERAS) {
            COMM_CAM_PRT("Access gCaptureThread[%d] out of bounds \n", pCam->nNumber);
            goto EXIT_OPEN_FAIL_ADV;
        }
        gCaptureThread[pCam->nNumber] = 0;
        axRet = pthread_create(&gCaptureThread[pCam->nNumber], NULL, captureThreadAdv, (AX_VOID *)(pCam));
        if (0 != axRet) {
            gCaptureThread[pCam->nNumber] = 0;
            COMM_CAM_PRT("pthread_create failed, ret=0x%x.\n", axRet);
            goto EXIT_OPEN_FAIL_ADV;
        }
    }

    return 0;

EXIT_OPEN_FAIL_ADV:
    /* The caller skips closing this camera because bOpen is still false, so undo here. */
    if (pCam->nNumber < MAX_CAMERAS) {
        g_dispatcher_loop_exit[pCam->nNumber] = 1;
        if (gDispatchThread[pCam->nNumber] != 0) {
            axRet = pthread_join(gDispatchThread[pCam->nNumber], NULL);
            if (axRet < 0) {
                COMM_CAM_PRT(" dispacher thread exit failed, ret=0x%x.\n", axRet);
            }
            gDispatchThread[pCam->nNumber] = 0;
        }
        if (gCaptureThread[pCam->nNumber] != 0) {
            axRet = pthread_join(gCaptureThread[pCam->nNumber], NULL);
            if (axRet < 0) {
                COMM_CAM_PRT(" capture thread exit failed, ret=0x%x.\n", axRet);
            }
            gCaptureThread[pCam->nNumber] = 0;
        }
    }

    for (i = 0; i < pCam->tDevBindPipe.nNum; i++) {
        nPipeId = pCam->tDevBindPipe.nPipeId[i];
        if (AX_TRUE == bIspStarted[nPipeId]) {
            axRet = AX_ISP_Stop(nPipeId);
            if (0 != axRet) {
                COMM_ISP_PRT("AX_ISP_Stop failed, ret=0x%x.\n", axRet);
            }
        }
    }

    if (AX_TRUE == bSnsClkOpened) {
        axRet = AX_ISP_CloseSnsClk(pCam->tSnsClkAttr.nSnsClkIdx);
        if (0 != axRet) {
            COMM_CAM_PRT("AX_ISP_CloseSnsClk failed, ret=0x%x.\n", axRet);
        }
    }

    for (i = 0; i < pCam->tDevBindPipe.nNum; i++) {
        nPipeId = pCam->tDevBindPipe.nPipeId[i];
        if (AX_TRUE == bPipeStarted[nPipeId]) {
            axRet = AX_VIN_StopPipe(nPipeId);
            if (0 != axRet) {
                COMM_CAM_PRT("AX_VIN_StopPipe failed, ret=0x%x.\n", axRet);
            }
        }
        if (AX_TRUE == bChnStarted[nPipeId]) {
            COMMON_VIN_StopChn(nPipeId);
        }
        if (AX_TRUE == bIspInited[nPipeId]) {
            if (AX_VIN_PIPE_SUB_IFE_MODE == pCam->tPipeAttr[nPipeId].ePipeWorkMode) {
                COMMON_ISP_DeInit(nPipeId, AX_FALSE, eRawType);
            } else {
                COMMON_ISP_DeInit(nPipeId, pCam->bRegisterSns, eRawType);
            }
        }
        if (AX_TRUE == bSnsRegistered[nPipeId]) {
            COMMON_ISP_UnRegisterSns(nPipeId);
        }
        if (AX_TRUE == bPipeCfg[nPipeId]) {
            AX_VIN_DestroyPipe(nPipeId);
        }
    }

    if (AX_TRUE == bMipiStarted) {
        axRet = COMMON_VIN_StopMipi(nMipiRxId);
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_VIN_StopMipi failed, ret=0x%x.\n", axRet);
        }
    }

    if (AX_TRUE == bDevCreated) {
        axRet = AX_VIN_DestroyDev_Adv(nDevId);
        if (0 != axRet) {
            COMM_CAM_PRT("AX_VIN_DestroyDev_Adv failed, ret=0x%x.\n", axRet);
        }
    }
    return -1;
}

static AX_S32 __common_cam_close_adv(AX_CAMERA_T *pCam)
{
    AX_S32 axRet = 0;
    AX_U8 nPipeId = pCam->nPipeId;
    AX_U8 nDevId = pCam->nDevId;
    AX_U32 i = 0;
    AX_U32 nMipiRxId = pCam->tDevAttrAdv.nMipiRxId;
    AX_RAW_TYPE_E eRawType = _pixelfmt_2_rawtype(pCam->tDevAttrAdv.tStream[0].ePixelFmt);

    if (pCam->nNumber < MAX_CAMERAS) {
        g_dispatcher_loop_exit[pCam->nNumber] = 1;
        if (gDispatchThread[pCam->nNumber] != 0) {
            axRet = pthread_join(gDispatchThread[pCam->nNumber], NULL);
            if (axRet < 0) {
                COMM_CAM_PRT(" dispacher thread exit failed, ret=0x%x.\n", axRet);
            }
            gDispatchThread[pCam->nNumber] = 0;
        }
    } else {
        COMM_CAM_PRT("Access camera[%d] out of bounds \n", pCam->nNumber);
    }

    if (pCam->nNumber < MAX_CAMERAS && gCaptureThread[pCam->nNumber] != 0) {
        axRet = pthread_join(gCaptureThread[pCam->nNumber], NULL);
        if (axRet < 0) {
            COMM_CAM_PRT(" capture thread exit failed, ret=0x%x.\n", axRet);
        }
        gCaptureThread[pCam->nNumber] = 0;
    }

    for (i = 0; i < pCam->tDevBindPipe.nNum; i++) {
        nPipeId = pCam->tDevBindPipe.nPipeId[i];
        axRet |= AX_ISP_Stop(nPipeId);
        if (0 != axRet) {
            COMM_ISP_PRT("AX_ISP_Stop failed, ret=0x%x.\n", axRet);
        }
    }
    /* Shared sensor: stop the stream only after every bound pipe is stopped. */
    if (pCam->bRegisterSns && pCam->bEnableDev && pCam->bFastBoot == AX_FALSE) {
        for (i = 0; i < pCam->tDevBindPipe.nNum; i++) {
            nPipeId = pCam->tDevBindPipe.nPipeId[i];
            if (pCam->bDisableDser[nPipeId] == AX_TRUE) {
                continue;
            }
            AX_ISP_StreamOff(nPipeId);
        }
    }

    axRet = AX_VIN_DisableDev(nDevId);
    if (0 != axRet) {
        COMM_CAM_PRT("AX_VIN_DisableDev failed, ret=0x%x.\n", axRet);
    }
    if (pCam->bFastBoot == AX_FALSE) {
        axRet = AX_ISP_CloseSnsClk(pCam->tSnsClkAttr.nSnsClkIdx);
        if (0 != axRet) {
            COMM_CAM_PRT("AX_ISP_CloseSnsClk failed, ret=0x%x.\n", axRet);
        }
    }

    for (i = 0; i < pCam->tDevBindPipe.nNum; i++) {
        nPipeId = pCam->tDevBindPipe.nPipeId[i];
        axRet = AX_VIN_StopPipe(nPipeId);
        if (0 != axRet) {
            COMM_CAM_PRT("AX_VIN_StopPipe failed, ret=0x%x.\n", axRet);
        }

        COMMON_VIN_StopChn(nPipeId);

        if (AX_VIN_PIPE_SUB_IFE_MODE == pCam->tPipeAttr[nPipeId].ePipeWorkMode) {
            COMMON_ISP_DeInit(nPipeId, AX_FALSE, eRawType);
        } else {
            COMMON_ISP_DeInit(nPipeId, pCam->bRegisterSns, eRawType);
        }

        if (pCam->bRegisterSns) {
            COMMON_ISP_UnRegisterSns(nPipeId);
        }
        AX_VIN_DestroyPipe(nPipeId);
    }
    if (pCam->bFastBoot == AX_FALSE) {
        axRet = COMMON_VIN_StopMipi(nMipiRxId);
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_VIN_StopMipi failed, ret=0x%x.\n", axRet);
        }
    }

    axRet = AX_VIN_DestroyDev_Adv(nDevId);
    if (0 != axRet) {
        COMM_CAM_PRT("AX_VIN_DestroyDev_Adv failed, ret=0x%x.\n", axRet);
    }

    COMM_CAM_PRT("%s: nDevId %d: exit.\n", __func__, nDevId);

    return AX_SUCCESS;
}

AX_S32 COMMON_CAM_Open_Adv(AX_CAMERA_T *pCamList, AX_U8 Num)
{
    AX_U16 i = 0;
    AX_U16 j = 0;
    AX_U16 nLpwmEnCnt[MAX_CAMERAS] = {0};
    AX_U16 nCloseOrder[MAX_CAMERAS] = {0};
    AX_U16 nCloseCount = 0;
    AX_U16 order = 0;
    AX_S32 n = 0;
    if (pCamList == NULL) {
        return -1;
    }

    if (Num > MAX_CAMERAS) {
        Num = MAX_CAMERAS;
    }

    for (i = 0; i < Num; i++) {
        if (AX_SUCCESS == __common_cam_open_adv(&pCamList[i])) {
            pCamList[i].bOpen = AX_TRUE;
            COMM_CAM_PRT("camera %d is open\n", i);
        } else {
            COMM_CAM_PRT("camera %d open failed\n", i);
            goto EXIT;
        }
    }
    for (i = 0; i < Num; i++) {
        if (pCamList[i].bEnableDev) {
            if (AX_SUCCESS == AX_VIN_EnableDev(pCamList[i].nDevId)) {
                COMM_CAM_PRT("camera %d start.\n", i);
            } else {
                COMM_CAM_PRT("camera %d start failed\n", i);
                goto EXIT;
            }
        }
    }
    for (i = 0; i < Num; i++) {
        if (!(pCamList[i].bRegisterSns && pCamList[i].bEnableDev && pCamList[i].bFastBoot == AX_FALSE)) {
            continue;
        }
        /* Both pipes are already started. Stream the shared sensor once, from the pipe that owns it. */
        for (j = 0; j < pCamList[i].tDevBindPipe.nNum; j++) {
            AX_U8 nPipeId = pCamList[i].tDevBindPipe.nPipeId[j];

            if (pCamList[i].bDisableDser[nPipeId] == AX_TRUE) {
                continue;
            }
            if (AX_SUCCESS == AX_ISP_StreamOn(nPipeId)) {
                COMM_CAM_PRT(" camera %d pipe %u, stream on.\n", i, nPipeId);
            } else {
                COMM_CAM_PRT("camera %d pipe %u stream on failed\n", i, nPipeId);
                goto EXIT;
            }
        }
    }

    for (i = 0; i < Num; i++) {
        for (j = 0; j < pCamList[i].nLpwmChnNum; j++) {
            if (0 != AX_LPWM_API_EnableChn(pCamList[i].tLpwmAttr[j].nCHn, &pCamList[i].tLpwmAttr[j])) {
                COMM_CAM_PRT("AX_LPWM_API_EnableChn failed\n");
                goto EXIT;
            }
            nLpwmEnCnt[i]++;
        }
    }

    return 0;
EXIT:
    /* Undo the LPWM channels enabled above, then close slave pipes before their master. */
    for (i = 0; i < Num; i++) {
        while (nLpwmEnCnt[i] > 0) {
            nLpwmEnCnt[i]--;
            if (0 != AX_LPWM_API_DisableChn(pCamList[i].tLpwmAttr[nLpwmEnCnt[i]].nCHn)) {
                COMM_CAM_PRT("AX_LPWM_API_DisableChn failed\n");
            }
        }
    }
    for (n = (AX_S32)Num - 1; n >= 0; n--) {
        if (AX_SNS_SYNC_SLAVE == pCamList[n].tSnsAttr.eMasterSlaveSel) {
            nCloseOrder[nCloseCount++] = n;
        }
    }
    for (n = (AX_S32)Num - 1; n >= 0; n--) {
        if (AX_SNS_SYNC_SLAVE != pCamList[n].tSnsAttr.eMasterSlaveSel) {
            nCloseOrder[nCloseCount++] = n;
        }
    }
    for (order = 0; order < nCloseCount; order++) {
        i = nCloseOrder[order];
        if (!pCamList[i].bOpen) {
            continue;
        }
        __common_cam_close_adv(&pCamList[i]);
        pCamList[i].bOpen = AX_FALSE;
    }
    return -1;
}

AX_S32 COMMON_CAM_Close_Adv(AX_CAMERA_T *pCamList, AX_U8 Num)
{
    AX_U16 i = 0;
    AX_U16 j = 0;
    AX_U16 nCloseOrder[MAX_CAMERAS] = {0};
    AX_U16 nCloseCount = 0;
    AX_U16 order = 0;
    AX_S32 n = 0;
    if (pCamList == NULL) {
        return -1;
    }

    if (Num > MAX_CAMERAS) {
        Num = MAX_CAMERAS;
    }

    /* Synchronized slave pipes must release borrowed resources before their master pipes exit. */
    for (n = (AX_S32)Num - 1; n >= 0; n--) {
        if (AX_SNS_SYNC_SLAVE == pCamList[n].tSnsAttr.eMasterSlaveSel) {
            nCloseOrder[nCloseCount++] = n;
        }
    }
    for (n = (AX_S32)Num - 1; n >= 0; n--) {
        if (AX_SNS_SYNC_SLAVE != pCamList[n].tSnsAttr.eMasterSlaveSel) {
            nCloseOrder[nCloseCount++] = n;
        }
    }

    for (order = 0; order < nCloseCount; order++) {
        i = nCloseOrder[order];
        if (!pCamList[i].bOpen) {
            continue;
        }
        if (AX_SUCCESS == __common_cam_close_adv(&pCamList[i])) {
            COMM_CAM_PRT("camera %d is close\n", i);
            pCamList[i].bOpen = AX_FALSE;
        } else {
            return -1;
        }
    }

    for (i = 0; i < Num; i++) {
        for (j = 0; j < pCamList[i].nLpwmChnNum; j++) {
            if (0 != AX_LPWM_API_DisableChn(pCamList[i].tLpwmAttr[j].nCHn)) {
                COMM_CAM_PRT("AX_LPWM_API_DisableChn failed\n");
                return -1;
            }
        }
    }

    return 0;
}

AX_S32 AxGetYuvFrameThreadRun(AX_CAMERA_T *pCam)
{
    AX_S32 axRet = 0;

    if (pCam->nNumber >= MAX_CAMERAS) {
        COMM_CAM_PRT("Access camera [%d] out of bounds \n", pCam->nNumber);
        return -1;
    }

    g_get_yuvframe_loop_exit[pCam->nNumber] = 0;
    axRet = pthread_create(&gGetYuvFrameThread[pCam->nNumber], NULL, GetYuvFrame, (AX_VOID *)(pCam));
    if (0 != axRet) {
        COMM_CAM_PRT("pthread_create GetYuvFrame failed, ret=0x%x.\n", axRet);
        return -1;
    }

    return 0;
}

AX_S32 AxGetYuvFrameThreadExit(AX_CAMERA_T *pCam)
{
    AX_S32 axRet = 0;

    if (pCam->nNumber >= MAX_CAMERAS) {
        COMM_CAM_PRT("Access camera [%d] out of bounds \n", pCam->nNumber);
        return -1;
    }

    g_get_yuvframe_loop_exit[pCam->nNumber] = 1;
    if (gGetYuvFrameThread[pCam->nNumber] != 0) {
        axRet = pthread_join(gGetYuvFrameThread[pCam->nNumber], NULL);
        if (axRet < 0) {
            COMM_CAM_PRT(" GetYuvFrame thread exit failed, ret=0x%x.\n", axRet);
        }
        gGetYuvFrameThread[pCam->nNumber] = 0;
    }

    return 0;
}
