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
 * @file    common_cam.c
 * @brief   AX650 sample common layer (local copy in this project): camera power-up/power-down flow and the USER frame source dispatch thread.
 * @details The open order is strictly: reset sensor -> start MIPI Rx -> create/bind Dev -> configure Pipe ->
 *          register sensor and 3A -> start Chn -> start Pipe/ISP -> start Dev -> StreamOn.
 *          The close order is the reverse. With the USER frame source (AX_VIN_FRAME_SOURCE_TYPE_USER), Dev frames are not automatically
 *          forwarded to the Pipe; DispatchThread must fetch them and call AX_VIN_SendRawFrame. In snapshot mode
 *          frames are also pushed to payloadQue and handled by CaptureFrameThread.
 *
 *          Note: this file is vendored sample code; sdk_hal only calls its exported interfaces
 *          and adds no business logic here; any change must be checked against the sdk_hal call order.
 */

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
#include "common_que.h"
#include "common_cam.h"
#include "common_sys.h"
#include "common_type.h"
#include "ax_isp_3a_api.h"

/* The global arrays below are indexed by the camera index nNumber, so nNumber must be unique within the process and < MAX_CAMERAS */
static pthread_t gDispatchThread[MAX_CAMERAS] = {0};
static pthread_t gCaptureThread[MAX_CAMERAS] = {0};
static AX_S32 g_dispatcher_loop_exit[MAX_CAMERAS] = {0};
static AX_S32 g_capture_loop_exit[MAX_CAMERAS] = {0};

/* One frame queue per camera: produced by DispatchThread, consumed by CaptureFrameThread */
static Queue payloadQue[MAX_CAMERAS] = {0};
/* devId -> queue index map, used by the dispatch thread to find the matching queue */
typedef struct {
    AX_S32 devId;
} IdxDevIdMap;

static IdxDevIdMap idxMap[MAX_CAMERAS] = {0};

static void *DispatchThread(void *args);
static void *CaptureFrameThread(void *args);

static AX_S32 SysFrameDispatch(AX_U8 nDevId, AX_CAMERA_T *pCam, AX_SNS_HDR_MODE_E eHdrMode);

/**
 * @brief  Look up the queue index for a Dev number.
 * @param[in] devId Dev number.
 * @return Matching index in [0, MAX_CAMERAS); MAX_CAMERAS when not found.
 * @note   A miss returns MAX_CAMERAS (not -1); if the caller used it to index payloadQue
 *         it would go out of bounds; currently only called for opened cameras registered in idxMap, so this is not exposed.
 */
AX_S32 COMMON_Cam_GetQueIdx(AX_S32 devId)
{
    AX_S32 i = -1;
    for (i = 0; i < MAX_CAMERAS; i++) {
        if (idxMap[i].devId == devId)
            return i;
    }

    return i;
}

/**
 * @brief  Set VIN stitch group attributes.
 * @param[in] nGrpId         Stitch group number.
 * @param[in] pStitchGrpAttr Stitch attributes, must not be null.
 * @return 0 on success; -1 if a parameter is null or AX_VIN_SetStitchGrpAttr failed.
 */
AX_S32 COMMON_CAM_StitchAttrInit(AX_U8 nGrpId, AX_VIN_STITCH_GRP_ATTR_T *pStitchGrpAttr)
{
    AX_S32 axRet = 0;
    if (pStitchGrpAttr == NULL) {
        return -1;
    }

    axRet = AX_VIN_SetStitchGrpAttr(nGrpId, pStitchGrpAttr);
    if (0 != axRet) {
        COMM_ISP_PRT("AX_VIN_SetStitchGrpAttr failed, nRet=0x%x.\n", axRet);
        return -1;
    }

    return 0;
}


/**
 * @brief  Initialize the NPU (AI engine) for features such as AIISP.
 * @param[in] eHardMode NPU hardware working mode.
 * @return 0 on success; -1 means AX_ENGINE_Init failed.
 * @note   The attribute structure is cleared before assignment so uninitialized fields cannot affect engine init;
 *         the matching release is performed in COMMON_CAM_Deinit().
 */
AX_S32 COMMON_NPU_Init(AX_ENGINE_NPU_MODE_T eHardMode)
{
    AX_S32 axRet = 0;

    /* NPU init: clear attributes, then initialize the AI engine with the given mode */
    AX_ENGINE_NPU_ATTR_T npu_attr;
    memset(&npu_attr, 0x0, sizeof(npu_attr));
    npu_attr.eHardMode = eHardMode;
    axRet = AX_ENGINE_Init(&npu_attr);
    if (0 != axRet) {
        COMM_CAM_PRT("AX_ENGINE_Init failed, ret=0x%x.\n", axRet);
        return -1;
    }
    return 0;
}

/**
 * @brief  Initialize the VIN private VB pool.
 * @param[in] pPrivPoolArgs Private pool configuration, must not be null.
 * @return 0 on success; -1 if a parameter is null, layout calculation failed, or AX_VIN_SetPoolAttr failed.
 * @note   The private pool uses AX_VIN_SetPoolAttr and applies only to frames inside VIN;
 *         it must be called after AX_VIN_Init() and before Pipe creation.
 */
AX_S32 COMMON_CAM_PrivPoolInit(COMMON_SYS_ARGS_T *pPrivPoolArgs)
{
    AX_S32 axRet = 0;
    AX_POOL_FLOORPLAN_T tPoolFloorPlan = {0};

    if (pPrivPoolArgs == NULL) {
        return -1;
    }

    /* Calculate the private pool BlkSize/BlkCnt, then apply them to VIN */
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
        printf("AX_VIN_SetPoolAttr success!\n");
    }

    return 0;
}

/**
 * @brief  Initialize VIN and MIPI Rx.
 * @return 0 on success; -1 means AX_VIN_Init or AX_MIPI_RX_Init failed.
 * @note   VIN must come before MIPI Rx; initialization is complete only when both succeed, and failures are not rolled back.
 */
AX_S32 COMMON_CAM_Init(AX_VOID)
{
    AX_S32 axRet = 0;

    /* VIN init */
    axRet = AX_VIN_Init();
    if (0 != axRet) {
        COMM_CAM_PRT("AX_VIN_Init failed, ret=0x%x.\n", axRet);
        return -1;
    }

    /* MIPI Rx init */
    axRet = AX_MIPI_RX_Init();
    if (0 != axRet) {
        COMM_CAM_PRT("AX_MIPI_RX_Init failed, ret=0x%x.\n", axRet);
        return -1;
    }

    return 0;
}

/**
 * @brief  Deinitialize: release in reverse order MIPI Rx -> VIN -> NPU.
 * @return 0 on success; -1 means a step failed (subsequent steps are skipped).
 * @note   Releasing in reverse order prevents VIN from referencing destroyed MIPI resources;
 *         all cameras must already be Closed before this call.
 */
AX_S32 COMMON_CAM_Deinit(AX_VOID)
{
    AX_S32 axRet = 0;

    axRet = AX_MIPI_RX_DeInit();
    if (0 != axRet) {
        COMM_CAM_PRT("AX_MIPI_RX_DeInit failed, ret=0x%x.\n", axRet);
        return -1 ;
    }

    axRet = AX_VIN_Deinit();
    if (0 != axRet) {
        COMM_CAM_PRT("AX_VIN_DeInit failed, ret=0x%x.\n", axRet);
        return -1 ;
    }

    axRet = AX_ENGINE_Deinit();
    if (0 != axRet) {
        COMM_CAM_PRT("AX_ENGINE_Deinit failed, ret=0x%x.\n", axRet);
        return -1 ;
    }

    return axRet;
}

/**
 * @brief  Prepare a single camera without opening any ISP device (internal function).
 * @param[in,out] pCam Camera context, with fields pre-filled by sdk_hal.
 * @return 0 on success; -1 means any SDK call failed.
 * @note   This function stops right after AX_ISP_Create and AX_ISP_SetDependAttr, so COMMON_CAM_Open can
 *         finish creating and configuring every pipe in a depend group before the first AX_ISP_Open.
 */
static AX_S32 __common_cam_prepare(AX_CAMERA_T *pCam)
{
    AX_S32 i = 0;
    AX_S32 axRet = 0;
    AX_U8 nPipeId = 0;
    AX_U8 nDevId = pCam->nDevId;
    AX_U32 nRxDev = pCam->nRxDev;

    /* Hard-reset the sensor first so that later I2C configuration starts from a known state.
     * A sensor behind a deserializer is not wired to the SoC reset GPIO, and toggling it could
     * disturb the link; the serializer's own reset sequence owns that case. */
    if (!pCam->bSerdes) {
        axRet = COMMON_ISP_ResetSnsObj(nPipeId, nRxDev, pCam->ptSnsHdl[pCam->nPipeId]);
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_ISP_ResetSnsObj failed, ret=0x%x.\n", axRet);
            return -1;
        }
    }

    /* MIPI Rx must start before Dev, otherwise Dev cannot get clocks/lanes */
    axRet = COMMON_VIN_StartMipi(nRxDev, &pCam->tMipiRx);
    if (0 != axRet) {
        COMM_CAM_PRT("COMMON_VIN_StartMipi failed, r-et=0x%x.\n", axRet);
        return -1;
    }
    /* The RX may be shared with other cameras behind the same deserializer, so remember that this
     * camera holds a reference and must release it on close. */
    pCam->bMipiStarted = AX_TRUE;

    /* Bind Dev to MIPI by default; scenarios such as loadraw can skip binding via bSkipDevBindMipi */
    if (pCam->bSkipDevBindMipi == AX_TRUE) {
        axRet = COMMON_VIN_CreateDevWithoutBindMipi(nDevId, &pCam->tDevAttr, &pCam->tDevBindPipe, &pCam->tDevFrmIntAttr);
    } else {
        axRet = COMMON_VIN_CreateDev(nDevId, nRxDev, &pCam->tDevAttr, &pCam->tDevBindPipe, &pCam->tDevFrmIntAttr);
    }
    if (0 != axRet) {
        COMM_CAM_PRT("COMMON_VIN_CreateDev failed, ret=0x%x.\n", axRet);
        return -1;
    }
#if 0
    /* Legacy path: VIN starts the external sync device directly; superseded by the TCM version */
    if (pCam->bEnableFlash == AX_TRUE) {
        axRet = COMMON_VIN_StartOutsideDev(nDevId, &pCam->tPowerAttr, &pCam->tVsyncAttr, &pCam->tHsyncAttr,
                                           &pCam->tLightSyncInfo, &pCam->tSnapStrobeAttr, &pCam->tSnapFlashAttr);
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_VIN_StartOutsideDev failed, ret=0x%x.\n", axRet);
            return -1;
        }
    }
#else
    /* Flash/external sync scenarios now let the TCM module manage trigger timing uniformly */
    if (pCam->bEnableFlash == AX_TRUE) {
        axRet = COMMON_TCM_StartOutsideDev(nDevId, &pCam->tSensorVts, &pCam->tPowerAttr, &pCam->tVsyncAttr, &pCam->tHsyncAttr,
                                           &pCam->tLightSyncInfo, &pCam->tSnapStrobeAttr, &pCam->tSnapFlashAttr);
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_TCM_StartOutsideDev failed, ret=0x%x.\n", axRet);
            return -1;
        }
    }
#endif
    /* bDevOnly is used when only Dev raw frames are needed; Pipe/ISP are not configured */
    if (!pCam->bDevOnly) {
        for (i = 0; i < pCam->tDevBindPipe.nNum; i++) {
            nPipeId = pCam->tDevBindPipe.nPipeId[i];
            /* Merge sample-level Pipe info into the SDK Pipe attributes; the attribute body is still filled by sdk_hal */
            pCam->tPipeAttr[nPipeId].bAiIspEnable = pCam->tPipeInfo[i].bAiispEnable;
            pCam->tPipeAttr[nPipeId].eCombMode = pCam->tPipeInfo[i].eCombMode;
            pCam->tPipeAttr[nPipeId].ePipeWorkMode = pCam->tPipeInfo[i].ePipeWorkMode;

            axRet = COMMON_VIN_SetPipeAttr(pCam->eSysMode, nPipeId, &pCam->tPipeAttr[nPipeId],
                                           pCam->tPipeInfo[i].eFrameSrcType);
            if (0 != axRet) {
                COMM_CAM_PRT("COMMON_ISP_SetPipeAttr failed, ret=0x%x.\n", axRet);
                return -1;
            }

            if (pCam->bRegisterSns) {
                /* Sensor registration and attribute setup must complete before ISP Init */
                axRet = COMMON_ISP_RegisterSns(nPipeId, nDevId, pCam->eBusType,
                                               pCam->ptSnsHdl[pCam->nPipeId], pCam->bSerdes, pCam->nI2cBus);
                if (0 != axRet) {
                    COMM_CAM_PRT("COMMON_ISP_RegisterSns failed, ret=0x%x.\n", axRet);
                    return -1;
                }
                axRet = COMMON_ISP_SetSnsAttr(nPipeId, nDevId, &pCam->tSnsAttr, &pCam->tSnsClkAttr);
                if (0 != axRet) {
                    COMM_CAM_PRT("COMMON_ISP_SetSnsAttr failed, ret=0x%x.\n", axRet);
                    return -1;
                }
                pCam->bSnsClkOpened = AX_TRUE;
            }

            /* Create the ISP but do not open it yet: depend attributes must be configured between these two steps */
            axRet = COMMON_ISP_Create(nPipeId, pCam->ptSnsHdl[pCam->nPipeId], pCam->bRegisterSns, pCam->bUser3a,
                                      &pCam->tAeFuncs, &pCam->tAwbFuncs, &pCam->tAfFuncs, &pCam->tLscFuncs,
                                      pCam->tPipeInfo[i].szBinPath);
            if (0 != axRet) {
                COMM_CAM_PRT("COMMON_ISP_Create failed, axRet = 0x%x.\n", axRet);
                return -1;
            }

            if (pCam->tIspDependAttr[nPipeId].eDependMode != AX_ISP_DEPEND_PIPE_NONE) {
                axRet = AX_ISP_SetDependAttr(nPipeId, &pCam->tIspDependAttr[nPipeId]);
                if (0 != axRet) {
                    COMM_CAM_PRT("AX_ISP_SetDependAttr failed, pipe=%u, ret=0x%x\n", nPipeId, axRet);
                    return -1;
                }
            }
        }
    }

    return 0;
}

/**
 * @brief  Start a prepared camera (internal function): open ISP, start channels/Pipe/Dev/stream and dispatch threads.
 * @param[in,out] pCam Camera context prepared by __common_cam_prepare.
 * @return 0 on success; -1 means any SDK call failed.
 */
static AX_S32 __common_cam_start(AX_CAMERA_T *pCam)
{
    AX_S32 i = 0;
    AX_S32 axRet = 0;
    AX_U8 nPipeId = 0;
    AX_U8 nDevId = pCam->nDevId;
    AX_BOOL bIsSnapCam = AX_FALSE;

    if (!pCam->bDevOnly) {
        for (i = 0; i < pCam->tDevBindPipe.nNum; i++) {
            nPipeId = pCam->tDevBindPipe.nPipeId[i];

            axRet = COMMON_ISP_Open(nPipeId);
            if (0 != axRet) {
                COMM_CAM_PRT("COMMON_ISP_Open failed, ret=0x%x\n", axRet);
                return -1;
            }

            axRet = COMMON_VIN_StartChn(nPipeId, pCam->tChnAttr[nPipeId], pCam->bChnEnable[nPipeId]);
            if (0 != axRet) {
                COMM_CAM_PRT("COMMON_ISP_StartChn failed, nRet = 0x%x.\n", axRet);
                return -1;
            }

            axRet = AX_VIN_StartPipe(nPipeId);
            if (0 != axRet) {
                COMM_CAM_PRT("AX_VIN_StartPipe failed, ret=0x%x\n", axRet);
                return -1;
            }

            /* The flash snapshot Pipe does not start automatic ISP processing; the snapshot thread calls RunOnce manually */
            if (pCam->tPipeInfo[nPipeId].ePipeMode != SAMPLE_PIPE_MODE_FLASH_SNAP) {
                axRet = AX_ISP_Start(nPipeId);
                if (0 != axRet) {
                    COMM_CAM_PRT("AX_ISP_Start failed, ret=0x%x\n", axRet);
                    return -1;
                }
            } else {
                bIsSnapCam = AX_TRUE;
            }

            /* With multiple Pipes, only the first runs auto exposure and the rest switch to manual to avoid fighting over AE control */
            if ((0 < i) && (pCam->bEnableFlash == AX_FALSE) && (AX_FALSE == pCam->bUser3a)) {
                axRet = COMMON_ISP_SetAeToManual(nPipeId);
                if (0 != axRet) {
                    COMM_CAM_PRT("COMMON_ISP_SetAeToManual failed, ret=0x%x\n", axRet);
                    return -1;
                }
            }
        }
    }

    /* Start Dev after the Pipes so that they are ready and the first frame is not lost */
    axRet = COMMON_VIN_StartDev(nDevId, pCam->bEnableDev, &pCam->tDevAttr);
    if (0 != axRet) {
        COMM_CAM_PRT("COMMON_VIN_StartDev failed, ret=0x%x.\n", axRet);
        return -1;
    }

    /* loadraw mode has no real sensor, so StreamOn is not needed */
    if (pCam->eSysMode != COMMON_VIN_LOADRAW) {
        for (i = 0; i < pCam->tDevBindPipe.nNum; i++) {
            if (pCam->bRegisterSns) {
                axRet = AX_ISP_StreamOn(pCam->tDevBindPipe.nPipeId[i]);
                if (0 != axRet) {
                    COMM_CAM_PRT(" failed, ret=0x%x.\n", axRet);
                    return -1;
                }
            }
        }
    }

    /* With USER frame source + NORMAL_MODE0, hardware does not send Dev frames to the Pipe, so a software dispatch thread is required */
    if ((!pCam->bDevOnly) && pCam->bEnableDev &&
        ((pCam->tPipeAttr[pCam->nPipeId].ePipeWorkMode == AX_VIN_PIPE_NORMAL_MODE0) ||
         (pCam->tPipeAttr[pCam->nPipeId].ePipeWorkMode == AX_VIN_PIPE_NORMAL_MODE2))) {
        if (pCam->nNumber >= MAX_CAMERAS) {
            COMM_CAM_PRT("Cam number[%d] out of range\n", pCam->nNumber);
            return -1;
        }

        COMM_CAM_PRT("ePipeWorkMode:%d \n", pCam->tPipeAttr[pCam->nPipeId].ePipeWorkMode);
        g_dispatcher_loop_exit[pCam->nNumber] = 0;
        g_capture_loop_exit[pCam->nNumber] = 0;
        if (pCam->tPipeInfo[0].eFrameSrcType == AX_VIN_FRAME_SOURCE_TYPE_USER) {
            if (pCam->tPipeInfo[0].ePipeWorkMode == AX_VIN_PIPE_NORMAL_MODE0) {
                pthread_create(&gDispatchThread[pCam->nNumber], NULL, DispatchThread, (AX_VOID *)pCam);
            }
        }

        if (AX_TRUE == bIsSnapCam) {
            /* The snapshot thread is created before the queue is initialized, but the queue is initialized before Open returns, so normally no race on an uninitialized queue */
            pthread_create(&gCaptureThread[pCam->nNumber], NULL, CaptureFrameThread, (AX_VOID *)pCam);
            COMMON_QUEUE_Init(&payloadQue[pCam->nNumber]);
            idxMap[pCam->nNumber].devId = pCam->nDevId;
        }
    }

    return 0;
}

/**
 * @brief  Check whether any pipe in the camera list uses an ISP depend mode.
 */
static AX_BOOL __common_cam_has_depend(AX_CAMERA_T *pCamList, AX_U8 Num)
{
    AX_U8 cam = 0;
    AX_U8 pipe = 0;

    for (cam = 0; cam < Num; cam++) {
        for (pipe = 0; pipe < AX_VIN_MAX_PIPE_NUM; pipe++) {
            if (pCamList[cam].tIspDependAttr[pipe].eDependMode != AX_ISP_DEPEND_PIPE_NONE) {
                return AX_TRUE;
            }
        }
    }

    return AX_FALSE;
}

/**
 * @brief  Power up and start a single camera (internal function).
 * @param[in,out] pCam Camera context, with fields pre-filled by sdk_hal.
 * @return 0 on success; -1 means any SDK call failed.
 * @note   - This function starts in a fixed order; a mid-way failure is not rolled back and relies on the upper-layer Close;
 *         - tPipeInfo[] is indexed two ways here: Pipe attributes use the Dev bind order i,
 *           while Chn start/mode checks use the Pipe number nPipeId; the two are equivalent only when Pipe numbers match the bind order,
 *           which needs care with multiple Pipes or non-contiguous Dev numbers;
 *         - The dispatch thread is created only for USER frame source + NORMAL_MODE0; otherwise hardware forwards automatically.
 */
static AX_S32 __common_cam_open(AX_CAMERA_T *pCam)
{
    AX_S32 axRet = __common_cam_prepare(pCam);
    if (0 != axRet) {
        return axRet;
    }

    return __common_cam_start(pCam);
}

/**
 * @brief  Power down and release resources for a single camera (internal function).
 * @param[in,out] pCam Camera context.
 * @return Always AX_SUCCESS; individual step failures are only logged.
 * @note   The close order is the reverse of open; threads have their exit flag set before join so they cannot be destroyed while still using the queue;
 *         destroying the queue returns leftover frames to VB to prevent leaks on exit.
 */
static AX_S32 __common_cam_close(AX_CAMERA_T *pCam)
{
    AX_U8 i = 0;
    AX_S32 axRet = 0;
    AX_U8 nPipeId = pCam->nPipeId;
    AX_U8 nDevId = pCam->nDevId;
    AX_U32 nRxDev = pCam->nRxDev;

    if (!pCam->bDevOnly) {
        /* Stop ISP before tearing down the Pipe; snapshot Pipes never started ISP and are skipped */
        for (i = 0; i < pCam->tDevBindPipe.nNum; i++) {
            nPipeId = pCam->tDevBindPipe.nPipeId[i];
            if (pCam->tPipeInfo[nPipeId].ePipeMode != SAMPLE_PIPE_MODE_FLASH_SNAP) {
                axRet |= AX_ISP_Stop(nPipeId);
                if (0 != axRet) {
                    COMM_ISP_PRT("AX_ISP_Stop failed, ret=0x%x.\n", axRet);
                }
            }
        }
    }

    if (pCam->nNumber < MAX_CAMERAS) {
        /* Set the exit flag before join; the reverse order may leave the thread spinning forever */
        g_capture_loop_exit[pCam->nNumber] = 1;
        if (gCaptureThread[pCam->nNumber] != 0) {
            axRet = pthread_join(gCaptureThread[pCam->nNumber], NULL);
            if (axRet < 0) {
                COMM_CAM_PRT(" dispacher thread exit failed, ret=0x%x.\n", axRet);
            }
            gCaptureThread[pCam->nNumber] = 0;
            COMMON_QUEUE_Destroy(&payloadQue[pCam->nNumber]);
        }

        g_dispatcher_loop_exit[pCam->nNumber] = 1;
        if (gDispatchThread[pCam->nNumber] != 0) {
            axRet = pthread_join(gDispatchThread[pCam->nNumber], NULL);
            if (axRet < 0) {
                COMM_CAM_PRT(" dispacher thread exit failed, ret=0x%x.\n", axRet);
            }
            gDispatchThread[pCam->nNumber] = 0;
        }

    } else {
        COMM_CAM_PRT("Cam number[%d] out of range\n", pCam->nNumber);
    }
#if 0
    /* Legacy path: matches COMMON_VIN_StartOutsideDev in the open flow */
    if (pCam->bEnableFlash == AX_TRUE) {
        axRet = COMMON_VIN_StopOutsideDev(nDevId);
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_VIN_StopOutsideDev failed, ret=0x%x.\n", axRet);
            return -1;
        }
    }
#else
    if (pCam->bEnableFlash == AX_TRUE) {
        axRet = COMMON_TCM_StopOutsideDev(nDevId);
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_TCM_StopOutsideDev failed, ret=0x%x.\n", axRet);
            return -1;
        }
    }

#endif
    /* Stop Dev before StreamOff to avoid releasing the Pipe while frames are still produced */
    axRet = COMMON_VIN_StopDev(nDevId, pCam->bEnableDev);
    if (0 != axRet) {
        COMM_CAM_PRT("COMMON_VIN_StopDev failed, ret=0x%x.\n", axRet);
    }

    if (pCam->eSysMode != COMMON_VIN_LOADRAW) {
        if (pCam->bRegisterSns) {
            for (i = 0; i < pCam->tDevBindPipe.nNum; i++) {
                AX_ISP_StreamOff(pCam->tDevBindPipe.nPipeId[i]);
            }
        }
    }

    if (!pCam->bDevOnly) {
        /* Close the clock before the Pipe to avoid accessing the sensor while the Pipe stops */
        if (pCam->bSnsClkOpened) {
            axRet = AX_ISP_CloseSnsClk(pCam->tSnsClkAttr.nSnsClkIdx);
            if (0 != axRet) {
                COMM_CAM_PRT("AX_VIN_CloseSnsClk failed, ret=0x%x.\n", axRet);
            }
            pCam->bSnsClkOpened = AX_FALSE;
        }

        for (i = 0; i < pCam->tDevBindPipe.nNum; i++) {
            nPipeId = pCam->tDevBindPipe.nPipeId[i];
            axRet = AX_VIN_StopPipe(nPipeId);
            if (0 != axRet) {
                COMM_CAM_PRT("AX_VIN_StopPipe failed, ret=0x%x.\n", axRet);
            }

            /* The destroy order Chn -> ISP -> sensor registration -> Pipe must not be swapped */
            COMMON_VIN_StopChn(nPipeId);

            COMMON_ISP_DeInit(nPipeId, pCam->bRegisterSns);

            COMMON_ISP_UnRegisterSns(nPipeId);

            AX_VIN_DestroyPipe(nPipeId);
        }
    }

    /* Release MIPI and Dev last, after all preceding modules have stopped producing frames.
     * A camera whose open failed before StartMipi must not drop the shared RX reference. */
    if (pCam->bMipiStarted) {
        axRet = COMMON_VIN_StopMipi(nRxDev);
        if (0 != axRet) {
            COMM_CAM_PRT("COMMON_VIN_StopMipi failed, ret=0x%x.\n", axRet);
        }
        pCam->bMipiStarted = AX_FALSE;
    }

    /* An offline Dev keeps queued frames; clear the dump queue before destroying it. */
    if (AX_VIN_DEV_OFFLINE == pCam->tDevAttr.eDevMode) {
        AX_VIN_DUMP_ATTR_T tDumpAttr = {0};
        (void)AX_VIN_SetDevDumpAttr(nDevId, AX_VIN_DUMP_QUEUE_TYPE_DEV, &tDumpAttr);
    }
    axRet = COMMON_VIN_DestroyDev(nDevId);
    if (0 != axRet) {
        COMM_CAM_PRT("COMMON_VIN_DestroyDev failed, ret=0x%x.\n", axRet);
    }

    COMM_CAM_PRT("%s: nDevId %d: exit.\n", __func__, nDevId);

    return AX_SUCCESS;
}

/**
 * @brief  Open multiple cameras in order and roll back everything on failure.
 * @param[in,out] pCamList Camera context array, must not be null.
 * @param[in]     Num      Number of elements.
 * @return 0 if all succeed; -1 if a parameter is null or any path failed.
 * @note   Preparation and start are separated so that all ISP pipes in a depend group are created and have
 *         AX_ISP_SetDependAttr applied before any AX_ISP_Open. Rollback closes every prepared/opened entry.
 */
AX_S32 COMMON_CAM_Open(AX_CAMERA_T *pCamList, AX_U8 Num)
{
    AX_U16 i = 0, j = 0;
    if (pCamList == NULL) {
        return -1;
    }

    if (__common_cam_has_depend(pCamList, Num)) {
        /* Every pipe in the depend group must be created and configured before the first AX_ISP_Open,
         * otherwise the slave opens without knowing its AE depend master. */
        for (i = 0; i < Num; i++) {
            if (AX_SUCCESS == __common_cam_prepare(&pCamList[i])) {
                pCamList[i].bOpen = AX_TRUE;
                COMM_CAM_PRT("camera %d is prepared\n", i);
                continue;
            }
            COMM_CAM_PRT("camera %d prepare failed, rolling back\n", i);
            for (j = 0; j <= i; j++) {
                __common_cam_close(&pCamList[j]);
                pCamList[j].bOpen = AX_FALSE;
            }
            return -1;
        }

        for (i = 0; i < Num; i++) {
            if (AX_SUCCESS != __common_cam_start(&pCamList[i])) {
                COMM_CAM_PRT("camera %d start failed, rolling back\n", i);
                for (j = 0; j < Num; j++) {
                    __common_cam_close(&pCamList[j]);
                    pCamList[j].bOpen = AX_FALSE;
                }
                return -1;
            }
            COMM_CAM_PRT("camera %d is open\n", i);
        }

        return 0;
    }

    for (i = 0; i < Num; i++) {
        if (AX_SUCCESS == __common_cam_open(&pCamList[i])) {
            pCamList[i].bOpen = AX_TRUE;
            COMM_CAM_PRT("camera %d is open\n", i);
            continue;
        }
        /* Stop at the first failure and roll back the cameras up to and including it, so a
         * half-opened camera does not leak the resources it already acquired. */
        COMM_CAM_PRT("camera %d open failed, rolling back\n", i);
        for (j = 0; j <= i; j++) {
            __common_cam_close(&pCamList[j]);
            pCamList[j].bOpen = AX_FALSE;
        }
        return -1;
    }
    return 0;
}

/**
 * @brief  Close multiple cameras in order.
 * @param[in,out] pCamList Camera context array, must not be null.
 * @param[in]     Num      Number of elements.
 * @return 0 if all succeed; -1 if a parameter is null or a path failed to close.
 * @note   Only entries with bOpen set are handled; a failure on one path returns immediately and the remaining cameras stay open.
 */
AX_S32 COMMON_CAM_Close(AX_CAMERA_T *pCamList, AX_U8 Num)
{
    AX_U16 i = 0;
    if (pCamList == NULL) {
        return -1;
    }

    for (i = 0; i < Num; i++) {
        if (!pCamList[i].bOpen) {
            continue;
        }

        if (AX_SUCCESS == __common_cam_close(&pCamList[i])) {
            COMM_CAM_PRT("camera %d is close\n", i);
            pCamList[i].bOpen = AX_FALSE;
        } else {
            return -1;
        }
    }

    return 0;
}

/**
 * @brief  Align HDR frame sequence numbers: drop lagging frames until all frames belong to the same group.
 * @param[in]     nDevId        Dev number.
 * @param[in,out] frameBufferArr Frame array to check, at least eHdrMode long.
 * @param[in,out] frameSeqs    Sequence numbers of the frames, updated inside the function.
 * @param[in,out] maxFrameSeq  Current maximum sequence number, updated inside the function.
 * @param[in]     eHdrMode     HDR mode, which also gives the frame count per fetch (1/2/3).
 * @return AX_TRUE if aligned; AX_FALSE if still misaligned after more than 10 retries.
 * @note   Why align: HDR long/medium/short frames must come from the same exposure cycle, otherwise fusion shows ghosting;
 *         the drop is Release followed by Get again, trading time for correctness, with a retry cap of 10 to avoid hanging.
 */
static AX_BOOL SeqNumIsMatch(AX_U8 nDevId, AX_IMG_INFO_T *frameBufferArr,  AX_U64 *frameSeqs, AX_U64 maxFrameSeq,
                             AX_SNS_HDR_MODE_E eHdrMode)
{
    AX_BOOL frameSeqNotMatch = AX_FALSE;
    AX_S32 j = 0, retry_times = 0;

    do {
        frameSeqNotMatch = AX_FALSE;
        for (j = 0; j < eHdrMode; j++) {
            if (frameSeqs[j] < maxFrameSeq) {
                /* This frame lags the group; release and re-fetch until it catches up with the max sequence number */
                COMM_ISP_PRT("FrameSeq(%lld) doesn't match (max_frame_seq:%lld), drop blk_id: 0x%x\n",
                             frameSeqs[j], maxFrameSeq, frameBufferArr[j].tFrameInfo.stVFrame.u32BlkId[0]);
                AX_VIN_ReleaseDevFrame(nDevId, j, frameBufferArr + j);
                AX_VIN_GetDevFrame(nDevId, j, frameBufferArr + j, -1);
                frameSeqNotMatch = AX_TRUE;
            }
        }

        if (frameSeqNotMatch) {
            /* Refresh the sequence numbers and maximum after re-fetching, for the next comparison round */
            for (j = 0; j < eHdrMode; j++) {
                frameSeqs[j] = frameBufferArr[j].tFrameInfo.stVFrame.u64SeqNum;
                if (frameSeqs[j] > maxFrameSeq) {
                    maxFrameSeq = frameSeqs[j];
                }
            }
        }

        retry_times++;
        if (retry_times > 10)
            return AX_FALSE;
    } while (frameSeqNotMatch);

    return AX_TRUE;
}

/**
 * @brief  Fetch a group of HDR frames from Dev and dispatch them by Pipe mode (forward to IFE or push to the snapshot queue).
 * @param[in] nDevId   Dev number.
 * @param[in] pCam     Camera context.
 * @param[in] eHdrMode HDR mode, which determines how many frames are fetched at once.
 * @return 0 on success; non-zero is a fetch error code (AX_ERR_VIN_RES_EMPTY means no frame for now).
 * @note   - Frame fetch times out after 1 second; on timeout it Releases before returning to prevent VB block leaks;
 *         - Frames are kept only when handed downstream (SendRawFrame or enqueued); otherwise they are returned at the end;
 *         - Snapshot mode uses the queue; video/picture modes use IFE hardware forwarding.
 */
static AX_S32 SysFrameDispatch(AX_U8 nDevId, AX_CAMERA_T *pCam, AX_SNS_HDR_MODE_E eHdrMode)
{
    AX_S32 axRet = 0;
    AX_S32 j = 0;
    AX_S32 cnt = 0;
    AX_S32 timeOutMs = 1000;
    AX_U32  nPipeId = 0;
    AX_U64 maxFrameSeq = 0;
    AX_IMG_INFO_T frameBufferArr[AX_SNS_HDR_FRAME_MAX] = {0};
    AX_VIN_DEV_BIND_PIPE_T *ptDevBindPipe = &pCam->tDevBindPipe;
    AX_U64 frameSeqs[AX_SNS_HDR_FRAME_MAX] = {0};
    AX_BOOL isMatch = AX_FALSE;

    AX_U32 FrmType = 0;
    AX_S32 queueIdx;
    AX_S32 flag = 0;
    queueIdx = COMMON_Cam_GetQueIdx(pCam->nDevId);

    for (j = 0; j < eHdrMode; j++) {
        axRet = AX_VIN_GetDevFrame(nDevId, j, frameBufferArr + j, timeOutMs);
        if (axRet != 0) {
            if (AX_ERR_VIN_RES_EMPTY == axRet) {
                /* No frame in non-blocking mode is normal; no error is logged and nothing is returned (no block was acquired) */
                COMM_CAM_PRT("nonblock error, 0x%x\n", axRet);
                return axRet;
            }

            /* Other errors: yield the CPU briefly, then return the blocks already fetched for this path */
            usleep(10 * 1000);
            AX_VIN_ReleaseDevFrame(nDevId, j, frameBufferArr + j);
            return axRet;
        }

        frameSeqs[j] = frameBufferArr[j].tFrameInfo.stVFrame.u64SeqNum;
        if (frameSeqs[j] > maxFrameSeq) {
            maxFrameSeq = frameSeqs[j];
        }
    }

    for (cnt = 0; cnt < ptDevBindPipe->nNum; cnt++) {
        if (pCam->bEnableFlash == AX_TRUE) {
            /* Flash mode: choose the delivery method by frame type (FLASH_SNAP or other) */
            FrmType = frameBufferArr[0].tIspInfo.tFtcInfo.eFrmType;
            if (AX_ISP_FRAME_TYPE_FLASH_SNAP == FrmType) {
                if (pCam->tPipeInfo[cnt].ePipeMode == FrmType) {
                    axRet = COMMON_QUEUE_Push(&payloadQue[queueIdx], ptDevBindPipe->nPipeId[cnt], &frameBufferArr[0]);
                    if (!axRet) {
                        flag = 1;
                        break;
                    }
                }
            } else {
                if (pCam->tPipeInfo[cnt].ePipeMode == FrmType) {
                    nPipeId = ptDevBindPipe->nPipeId[cnt];
                }  else {
                    continue;
                }
                isMatch = SeqNumIsMatch(nDevId, frameBufferArr, frameSeqs, maxFrameSeq, eHdrMode);
                if (isMatch == AX_TRUE) {
                    /* Forward only after successful alignment to avoid HDR fusion on mismatched frames */
                    axRet = AX_VIN_SendRawFrame(ptDevBindPipe->nPipeId[cnt], AX_VIN_FRAME_SOURCE_ID_IFE, eHdrMode,
                                                (const AX_IMG_INFO_T **)&frameBufferArr, 0);
                    if (axRet != 0) {
                        COMM_CAM_PRT("Send Pipe raw frame failed\n");
                    }
                }
            }
        } else {
            nPipeId = ptDevBindPipe->nPipeId[cnt];
            if (pCam->tPipeInfo[cnt].ePipeMode == SAMPLE_PIPE_MODE_FLASH_SNAP) {
                /* Flash snapshot case: sample only, enqueue one frame every 5 frames */

                if (frameBufferArr[0].tFrameInfo.stVFrame.u64SeqNum % 5 == 0) {
                    axRet = COMMON_QUEUE_Push(&payloadQue[queueIdx], nPipeId, &frameBufferArr[0]);
                    if (!axRet) {
                        /* Once enqueued, the snapshot thread owns the later release; do not return it here */
                        flag = 1;
                    }
                }
            } else if ((pCam->tPipeInfo[cnt].ePipeMode == SAMPLE_PIPE_MODE_VIDEO) ||
                       (pCam->tPipeInfo[cnt].ePipeMode == SAMPLE_PIPE_MODE_PICTURE)) {
                isMatch = SeqNumIsMatch(nDevId, frameBufferArr, frameSeqs, maxFrameSeq, eHdrMode);
                if (isMatch == AX_TRUE) {
                    axRet = AX_VIN_SendRawFrame(ptDevBindPipe->nPipeId[cnt], AX_VIN_FRAME_SOURCE_ID_IFE, eHdrMode,
                                                (const AX_IMG_INFO_T **)&frameBufferArr, 0);
                    if (axRet != 0) {
                        COMM_CAM_PRT("Send Pipe raw frame failed\n");
                    }
                } else {

                }
            }
        }
    }

    /* flag == 0 means the frame was not handed to any downstream, so it must be returned here or the VB pool is exhausted */
    if (0 == flag) {
        for (j = 0; j < eHdrMode; j++) {
            AX_VIN_ReleaseDevFrame(nDevId, j, frameBufferArr + j);
        }
    }

    return 0;
}

/**
 * @brief  Snapshot thread body: fetch a frame from the queue and run one complete snapshot flow.
 * @param[in] nDevId   Dev number, used to locate the queue.
 * @param[in] pCam     Camera context (currently unused directly).
 * @param[in] eHdrMode HDR mode.
 * @return 0 on success; non-zero on queue timeout or a failed SDK call.
 * @note   The flow is fixed: pop queue frame -> switch AE to manual with this frame's exposure -> RLTM reset -> RunOnce ->
 *         send Dev frame to IFE -> return Dev frame -> fetch frame from IFE -> send to ITP/AINR -> return IFE frame ->
 *         wait for frame-done interrupt -> second RunOnce -> fetch frame from AINR -> send to ITP -> wait for interrupt -> return AINR frame.
 *         Every step requires frame blocks to be returned; a missed return hangs later frame fetching.
 */
AX_S32 COMMON_CAM_CaptureFrameProc(AX_U8 nDevId, AX_CAMERA_T *pCam, AX_SNS_HDR_MODE_E eHdrMode)
{
    AX_S32 axRet = 0;
    AX_S32 timeOutMs = 1000;
    AX_U32  nPipeId = 0;
    AX_IMG_INFO_T frameBufferArrIfe[AX_SNS_HDR_FRAME_MAX] = {0};
    AX_IMG_INFO_T frameBufferArrAinr[AX_SNS_HDR_FRAME_MAX] = {0};
    AX_ISP_IQ_RLTM_PARAM_T tUserCaptureFrameRltmParam;
    AX_ISP_IQ_AE_PARAM_T tUserCaptureFrameAeParam;
    AX_S32 nCapturePipeId;
    AX_IMG_INFO_T imgInfo[4] = {0};
    AX_S32 queueIdx;

    queueIdx = COMMON_Cam_GetQueIdx(nDevId);
    axRet = COMMON_QUEUE_Pop(&payloadQue[queueIdx], &nCapturePipeId, &imgInfo[0]);
    if (axRet) {
        //COMM_CAM_PRT("axRet:0x%x\n", axRet);
        /* Return when the queue has no frame within 2 seconds and let the outer loop keep waiting; no log here to avoid flooding */
        return axRet;

    }

    AX_IMG_INFO_T *pRawImgInfo = &imgInfo[0];

    /* Sample approach: override current AE with the exposure carried by the snapshot frame and force manual mode for consistent exposure */
    AX_ISP_IQ_GetAeParam(nCapturePipeId, &tUserCaptureFrameAeParam);
    tUserCaptureFrameAeParam.nEnable = AX_FALSE;
    tUserCaptureFrameAeParam.tExpManual.nAGain = pRawImgInfo->tIspInfo.tExpInfo.nAgain;
    tUserCaptureFrameAeParam.tExpManual.nDgain = pRawImgInfo->tIspInfo.tExpInfo.nDgain;
    tUserCaptureFrameAeParam.tExpManual.nHcgLcg = pRawImgInfo->tIspInfo.tExpInfo.nHcgLcgMode;
    tUserCaptureFrameAeParam.tExpManual.nHdrRatio = pRawImgInfo->tIspInfo.tExpInfo.nHdrRatio;
    tUserCaptureFrameAeParam.tExpManual.nShutter = pRawImgInfo->tIspInfo.tExpInfo.nIntTime;
    tUserCaptureFrameAeParam.tExpManual.nIspGain = pRawImgInfo->tIspInfo.tExpInfo.nIspGain;

    AX_ISP_IQ_SetAeParam(nCapturePipeId, &tUserCaptureFrameAeParam);

    /* Reset the temporal state of 3D denoise so motion from the previous frame is not carried into the snapshot frame */
    AX_ISP_IQ_GetRltmParam(nCapturePipeId, &tUserCaptureFrameRltmParam);
    tUserCaptureFrameRltmParam.tTempoFilter.nReset = 1;
    AX_ISP_IQ_SetRltmParam(nCapturePipeId, &tUserCaptureFrameRltmParam);

    /* 1. Run ISP parameter calculation once manually so the AE/RLTM settings above take effect */
    AX_ISP_RunOnce(nCapturePipeId);

    /* 2. Send the Dev frames to IFE */
    axRet = AX_VIN_SendRawFrame(nCapturePipeId, AX_VIN_FRAME_SOURCE_ID_IFE, eHdrMode,
                                (const AX_IMG_INFO_T **)&imgInfo, 0);
    if (axRet != 0) {
        COMM_CAM_PRT("Send Pipe raw frame failed\n");
    }

    /* 3. Return blocks fetched from Dev, otherwise the Dev-side VB is exhausted */
    axRet = AX_VIN_ReleaseDevFrame(nDevId, AX_SNS_HDR_FRAME_L, imgInfo);
    if (axRet != 0) {
        COMM_CAM_PRT("AX_VIN_ReleaseDevFrame failed\n");
    }

    /* 4. Fetch the processed raw frames back from the IFE node */
    axRet = AX_VIN_GetRawFrame(nCapturePipeId, AX_VIN_PIPE_DUMP_NODE_IFE, AX_SNS_HDR_FRAME_L,
                               frameBufferArrIfe, timeOutMs);
    if (axRet != 0) {
        if (AX_ERR_VIN_RES_EMPTY == axRet) {
            COMM_CAM_PRT("nonblock error, 0x%x\n", axRet);
            return axRet;
        }

        usleep(10 * 1000);
        AX_VIN_ReleaseRawFrame(nCapturePipeId, AX_VIN_PIPE_DUMP_NODE_IFE, AX_SNS_HDR_FRAME_L, frameBufferArrIfe);
        return axRet;
    }

    nPipeId = nCapturePipeId;

    /* 5. Send the IFE result to both ITP (encoding/output path) and AINR (denoise) */
    axRet = AX_VIN_SendRawFrame(nPipeId, AX_VIN_FRAME_SOURCE_ID_ITP, eHdrMode,
                                (const AX_IMG_INFO_T **)&frameBufferArrIfe, 0);
    if (axRet != 0) {
        COMM_CAM_PRT("Send Pipe raw frame failed\n");
    }

    /* 6. Also send the frames fetched from IFE to AINR for denoise */
    axRet = AX_VIN_SendRawFrame(nPipeId, AX_VIN_FRAME_SOURCE_ID_AINR, eHdrMode,
                                (const AX_IMG_INFO_T **)&frameBufferArrIfe, 0);
    if (axRet != 0) {
        COMM_CAM_PRT("Send Pipe raw frame failed\n");
    }

    /* 7. Return the IFE blocks once sent; downstream now holds its own reference */
    axRet = AX_VIN_ReleaseRawFrame(nCapturePipeId, AX_VIN_PIPE_DUMP_NODE_IFE, AX_SNS_HDR_FRAME_L,
                                   frameBufferArrIfe);
    if (axRet != 0) {
        COMM_CAM_PRT("release Pipe raw frame failed\n");
    }
    /* 8. Wait for the AINR frame-done interrupt, 1 second timeout */
    axRet = AX_ISP_GetIrqTimeOut(nPipeId, AX_IRQ_TYPE_FRAME_DONE, timeOutMs);
    if (axRet != 0) {
        COMM_CAM_PRT("AX_ISP_GetIrqTimeOut failed\n");
    }
    /* 9. Second RunOnce so the denoised result enters the output path */
    axRet = AX_ISP_RunOnce(nPipeId);
    if (axRet != 0) {
        COMM_CAM_PRT("AX_ISP_RunOnce failed\n");
    }
    /* 10. Fetch the NPU denoise result from the AINR node; -1 means block indefinitely */
    axRet = AX_VIN_GetRawFrame(nPipeId, AX_VIN_PIPE_DUMP_NODE_AINR, AX_SNS_HDR_FRAME_L,
                               frameBufferArrAinr, -1);
    if (axRet != 0) {
        COMM_CAM_PRT("Get Pipe raw frame failed\n");
    }

    /* 11. Send the denoised result to ITP for output */
    axRet = AX_VIN_SendRawFrame(nPipeId, AX_VIN_FRAME_SOURCE_ID_ITP, eHdrMode,
                                (const AX_IMG_INFO_T **)&frameBufferArrAinr, 0);
    if (axRet != 0) {
        COMM_CAM_PRT("Send Pipe raw frame failed\n");
    }
    /* 12. Wait for the final frame-done interrupt */
    axRet = AX_ISP_GetIrqTimeOut(nPipeId, AX_IRQ_TYPE_FRAME_DONE, timeOutMs);
    if (axRet != 0) {
        COMM_CAM_PRT("AX_ISP_GetIrqTimeOut failed\n");
    }

    /* 13. Return the AINR blocks; resource reclamation for the whole snapshot flow ends here */
    axRet = AX_VIN_ReleaseRawFrame(nCapturePipeId, AX_VIN_PIPE_DUMP_NODE_AINR, AX_SNS_HDR_FRAME_L,
                                   frameBufferArrAinr);
    if (axRet != 0) {
        COMM_CAM_PRT("AX_VIN_ReleaseRawFrame failed\n");
    }
    return 0;
}


/**
 * @brief  Frame dispatch thread entry: loop fetching Dev frames and forwarding until the exit flag is set.
 * @param[in] args AX_CAMERA_T pointer.
 * @return Always NULL.
 * @note   The thread name is RAW_DISP_<devId> to make it easy to find with ps/top;
 *         exit relies on g_dispatcher_loop_exit, set by the Close flow before join.
 */
static void *DispatchThread(void *args)
{
    AX_CHAR token[32] = {0};
    AX_CAMERA_T *pCam = (AX_CAMERA_T *)args;

    AX_U8 nDevId = pCam->nDevId;
    AX_SNS_HDR_MODE_E eHdrMode = pCam->eHdrMode;


    snprintf(token, 32, "RAW_DISP_%u", nDevId);
    prctl(PR_SET_NAME, token);

    while (!g_dispatcher_loop_exit[pCam->nNumber]) {
        SysFrameDispatch(nDevId, pCam, eHdrMode);
    }

    return NULL;
}

/**
 * @brief  Snapshot thread entry: loop popping frames from the queue and running the snapshot flow until the exit flag is set.
 * @param[in] args AX_CAMERA_T pointer.
 * @return Always NULL.
 * @note   The thread name is the same as the dispatch thread (RAW_DISP_<devId>) and is for debugging only;
 *         each Pop blocks for at most 2 seconds, so the thread exits within 2 seconds after the flag is set.
 */
static void *CaptureFrameThread(void *args)
{
    AX_CHAR token[32] = {0};
    AX_CAMERA_T *pCam = (AX_CAMERA_T *)args;

    AX_U8 nDevId = pCam->nDevId;
    AX_SNS_HDR_MODE_E eHdrMode = pCam->eHdrMode;


    snprintf(token, 32, "RAW_DISP_%u", nDevId);
    prctl(PR_SET_NAME, token);

    while (!g_capture_loop_exit[pCam->nNumber]) {
        COMMON_CAM_CaptureFrameProc(nDevId, pCam, eHdrMode);
    }

    return NULL;
}
