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
#include "ax_isp_api.h"
#include "ax_sys_api.h"
#include "ax_gzipd_api.h"
#include "common_sys.h"
#include "common_cam.h"
#include "common_type.h"
#include "ax_buffer_tool.h"
#include "ax_global_type.h"

AX_U32 COMMON_SYS_AddToPlan(AX_POOL_FLOORPLAN_T *pPoolFloorPlan, AX_U32 nCfgCnt, AX_POOL_CONFIG_T *pPoolConfig, AX_BOOL is_merge)
{
    AX_U32 i, done = 0;
    AX_POOL_CONFIG_T *pPC;

    if (AX_TRUE == is_merge) {
        for (i = 0; i < nCfgCnt; i++) {
            pPC = &pPoolFloorPlan->CommPool[i];
            if (pPC->BlkSize == pPoolConfig->BlkSize) {
                pPC->BlkCnt += pPoolConfig->BlkCnt;
                done = 1;
            }
        }

        if (!done) {
            pPoolFloorPlan->CommPool[i] = *pPoolConfig;
            nCfgCnt += 1;
        }
    } else {
        pPoolFloorPlan->CommPool[nCfgCnt] = *pPoolConfig;
        nCfgCnt += 1;
    }

    return nCfgCnt;
}

AX_S32 COMMON_SYS_CalcPool(COMMON_SYS_POOL_CFG_T *pPoolCfg, AX_U32 nCommPoolCnt, AX_POOL_FLOORPLAN_T *pPoolFloorPlan)
{
    AX_S32 i, nCfgCnt = 0;
    AX_FRAME_COMPRESS_INFO_T tCompressInfo = {0};
    AX_POOL_CONFIG_T tPoolConfig = {
        .MetaSize  = 4 * 1024,
        .CacheMode = AX_POOL_CACHE_MODE_NONCACHE,
        .PartitionName = "anonymous"
    };

    for (i = 0; i < nCommPoolCnt; i++) {
        tCompressInfo.enCompressMode = pPoolCfg->enCompressMode;
        tCompressInfo.u32CompressLevel = pPoolCfg->u32CompressLevel;
        tPoolConfig.BlkSize = AX_VIN_GetBufferSize(pPoolCfg->nHeight, pPoolCfg->nWidthStride, pPoolCfg->nFmt, &tCompressInfo, 0, pPoolCfg->nVinLowMemMode);
        tPoolConfig.BlkCnt  = pPoolCfg->nBlkCnt;
        if (pPoolCfg->szPoolName[0] != '\0') {
            memcpy(&tPoolConfig.PoolName[0], &pPoolCfg->szPoolName[0], sizeof(tPoolConfig.PoolName));
            nCfgCnt = COMMON_SYS_AddToPlan(pPoolFloorPlan, nCfgCnt, &tPoolConfig, 0);
        } else {
            nCfgCnt = COMMON_SYS_AddToPlan(pPoolFloorPlan, nCfgCnt, &tPoolConfig, 1);
        }
        pPoolCfg += 1;
    }

    return 0;
}

AX_S32 COMMON_SYS_Init(COMMON_SYS_ARGS_T *pCommonArgs)
{
    AX_S32 axRet = 0;
    AX_POOL_FLOORPLAN_T tPoolFloorPlan = {0};

    axRet = AX_SYS_Init();
    if (0 != axRet) {
        COMM_SYS_PRT("AX_SYS_Init failed, ret=0x%x.\n", axRet);
        return -1;
    }
    axRet = AX_GZIPD_Init();
    if (0 != axRet) {
        COMM_SYS_PRT("AX_GZIPD_Init failed, ret=0x%x.\n", axRet);
        return -1;
    }

    /* Release last Pool */
    axRet = AX_POOL_Exit();
    if (0 != axRet) {
        COMM_SYS_PRT("AX_POOL_Exit fail!!Error Code:0x%X\n", axRet);
    }

    /* Calc Pool BlkSize/BlkCnt */
    axRet = COMMON_SYS_CalcPool(pCommonArgs->pPoolCfg, pCommonArgs->nPoolCfgCnt, &tPoolFloorPlan);
    if (0 != axRet) {
        COMM_SYS_PRT("COMMON_SYS_CalcPool failed, ret=0x%x.\n", axRet);
        return -1;
    }

    axRet = AX_POOL_SetConfig(&tPoolFloorPlan);
    if (0 != axRet) {
        COMM_SYS_PRT("AX_POOL_SetConfig fail!Error Code:0x%X\n", axRet);
        return -1;
    } else {
        printf("AX_POOL_SetConfig success!\n");
    }

    axRet = AX_POOL_Init();
    if (0 != axRet) {
        COMM_SYS_PRT("AX_POOL_Init fail!!Error Code:0x%X\n", axRet);
        return -1;
    } else {
        COMM_SYS_PRT("AX_POOL_Init success!\n");
    }

    return 0;
}

AX_S32 COMMON_SYS_DeInit()
{
    AX_S32 axRet = 0;

    axRet = AX_POOL_Exit();
    if (0 != axRet) {
        COMM_SYS_PRT("AX_POOL_Exit fail!!Error Code:0x%X\n", axRet);
    }

    axRet = AX_GZIPD_Deinit();
    if (0 != axRet) {
        COMM_SYS_PRT("AX_GZIPD_Deinit failed, ret=0x%x.\n", axRet);
    }

    axRet = AX_SYS_Deinit();
    if (0 != axRet) {
        COMM_SYS_PRT("AX_SYS_Deinit failed, ret=0x%x.\n", axRet);
    }

    return 0;
}

AX_S8 COMMON_SYS_GetBoardId(AX_CHAR *board_id)
{
    FILE *pFile = NULL;
    AX_CHAR temp[BOARD_ID_LEN] = {0};

    pFile = fopen("/proc/ax_proc/board_id", "r");
    if (pFile) {
        size_t nRead = fread(temp, 1, BOARD_ID_LEN, pFile);
        if (0 == nRead && ferror(pFile)) {
            COMM_SYS_PRT("fread /proc/ax_proc/board_id failed!!!\n");
            fclose(pFile);
            return -1;
        }
        fclose(pFile);
    } else {
        COMM_SYS_PRT("fopen /proc/ax_proc/board_id failed!!!\n");
        return -1;
    }

    strncpy(board_id, temp, BOARD_ID_LEN * sizeof(AX_CHAR));
    return 0;
}

AX_S32 COMMON_SYS_SetMemParam(AX_U8 camCnt, AX_VOID *pCamlist)
{
    AX_S32 axRet = 0;
    AX_U32 i = 0;
    AX_CAMERA_T *pCams = (AX_CAMERA_T *)pCamlist;  /* Convert to full type for member access */
    AX_MOD_INFO_T modInfo;
    AX_CMM_PARTITION_INFO_T tPartitionInfo = {0};
    AX_S32 nVinCmmPartitionIndex = -1;
    AX_S32 nVinPoolPartitionIndex = -1;
    AX_S8 szPartitionName[AX_MAX_PARTITION_NAME_LEN] = {0};

    if (camCnt <= 0 || pCamlist == NULL) {
        COMM_SYS_PRT("Invalid parameter: camCnt=%d or pCamlist is NULL\n", camCnt);
        return -1;
    }

    /* Get partition info and find VIN_POOL and VIN partitions */
    AX_SYS_MemGetPartitionInfo(&tPartitionInfo);
    for (i = 0; i < tPartitionInfo.PartitionCnt; i++) {
        if (!strcmp((AX_CHAR *)tPartitionInfo.PartitionInfo[i].Name, "VIN_POOL") ||
            !strcmp((AX_CHAR *)tPartitionInfo.PartitionInfo[i].Name, "vin_pool")) {
            nVinPoolPartitionIndex = i;
        }
        if (!strcmp((AX_CHAR *)tPartitionInfo.PartitionInfo[i].Name, "VIN") ||
            !strcmp((AX_CHAR *)tPartitionInfo.PartitionInfo[i].Name, "vin")) {
            nVinCmmPartitionIndex = i;
        }
    }

    /* Set VIN module memory partition (third param = 1) */
    if (nVinPoolPartitionIndex != -1) {
        snprintf((AX_CHAR *)szPartitionName, sizeof(szPartitionName), "%s", tPartitionInfo.PartitionInfo[nVinPoolPartitionIndex].Name);
    } else {
        if (nVinCmmPartitionIndex != -1) {
            snprintf((AX_CHAR *)szPartitionName, sizeof(szPartitionName), "%s", tPartitionInfo.PartitionInfo[nVinCmmPartitionIndex].Name);
        } else {
            snprintf((AX_CHAR *)szPartitionName, sizeof(szPartitionName), "%s", "anonymous");
        }
    }

    modInfo.enModId = AX_ID_VIN;
    modInfo.s32GrpId = 0;
    modInfo.s32ChnId = 0;
    axRet = AX_SYS_MemSetParam(&modInfo, szPartitionName, AX_VIN_PARTITION_POOL);
    if (axRet != 0) {
        COMM_SYS_PRT("AX_SYS_MemSetParam VIN partitionName[%s] failed, ret=0x%x\n",
                     szPartitionName, axRet);
        return -1;
    }

    /* Set ISP Pipe memory partition (third param = 0) for all cameras */
    memset(szPartitionName, 0, sizeof(szPartitionName));
    if (nVinCmmPartitionIndex != -1) {
        snprintf((AX_CHAR *)szPartitionName, sizeof(szPartitionName), "%s", tPartitionInfo.PartitionInfo[nVinCmmPartitionIndex].Name);
    } else {
        snprintf((AX_CHAR *)szPartitionName, sizeof(szPartitionName), "%s", "anonymous");
    }

    for (i = 0; i < camCnt; i++) {
        modInfo.s32GrpId = pCams[i].nPipeId;
        axRet = AX_SYS_MemSetParam(&modInfo, szPartitionName, AX_VIN_PARTITION_CMM);
        if (axRet != 0) {
            COMM_SYS_PRT("AX_SYS_MemSetParam ISP Pipe[%d] partitionName[%s] failed, ret=0x%x\n",
                         pCams[i].nPipeId, szPartitionName, axRet);
            return -1;
        }
    }

    return 0;
}
