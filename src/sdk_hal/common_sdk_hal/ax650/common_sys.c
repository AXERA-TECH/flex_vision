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
 * @file    common_sys.c
 * @brief   AX650 sample common layer (local copy in this project): AX_SYS initialization and common VB pool layout calculation.
 * @details Runs only once during process startup: first computes the pool layout, then calls AX_POOL_SetConfig/Init.
 *          Pools are merged by BlkSize to reduce the number of pool instances; the SDK derives BlkSize from the image format and stride,
 *          so the stride here must match the actual VIN output, otherwise "pool size too small" style errors occur.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ax_isp_api.h"
#include "common_sys.h"
#include "common_cam.h"
#include "common_type.h"
#include "ax_buffer_tool.h"
#include "ax_global_type.h"

/**
 * @brief  Merge one pool configuration into the layout table: add block count if BlkSize matches, otherwise append a new entry.
 * @param[in,out] pPoolFloorPlan Pool layout table.
 * @param[in]     nCfgCnt        Number of configuration entries currently in use.
 * @param[in]     pPoolConfig    Single configuration entry to merge.
 * @return Number of configuration entries after the merge.
 * @note   This function is not declared in common_sys.h and is used only in this file; the merge criterion is BlkSize only,
 *         because an identical BlkSize means the same kind of buffer block can be shared.
 */
AX_U32 COMMON_SYS_AddToPlan(AX_POOL_FLOORPLAN_T *pPoolFloorPlan, AX_U32 nCfgCnt, AX_POOL_CONFIG_T *pPoolConfig)
{
    AX_U32 i, done = 0;
    AX_POOL_CONFIG_T *pPC;

    /* Linear search for an existing entry with the same BlkSize; add the block count on a hit */
    for (i = 0; i < nCfgCnt; i++) {
        pPC = &pPoolFloorPlan->CommPool[i];
        if (pPC->BlkSize == pPoolConfig->BlkSize) {
            pPC->BlkCnt += pPoolConfig->BlkCnt;
            done = 1;
        }
    }

    if (!done) {
        /* Miss: append to the end of the table; i already equals nCfgCnt here and can be used as the new index */
        pPoolFloorPlan->CommPool[i] = *pPoolConfig;
        nCfgCnt += 1;
    }

    return nCfgCnt;
}

/**
 * @brief  Convert image-spec pool configurations into the SDK pool layout table.
 * @param[in]  pPoolCfg       Pool configuration array.
 * @param[in]  nCommPoolCnt   Number of configuration entries.
 * @param[out] pPoolFloorPlan Output layout table; the caller must clear it first.
 * @return 0 on success (always returns 0; failures are not exposed here).
 * @note   Compression mode is fixed to LOSSLESS with compress level 0 and must match the actual VIN channel compression configuration,
 *         otherwise blocks allocated by compressed size are too small.
 */
AX_S32 COMMON_SYS_CalcPool(COMMON_SYS_POOL_CFG_T *pPoolCfg, AX_U32 nCommPoolCnt, AX_POOL_FLOORPLAN_T *pPoolFloorPlan)
{
    AX_S32 i, nCfgCnt = 0;
    AX_FRAME_COMPRESS_INFO_T tCompressInfo;
    /* MetaSize reserves space for frame metadata; NONCACHE means no CPU cache coherency maintenance */
    AX_POOL_CONFIG_T tPoolConfig = {
        .MetaSize  = 10 * 1024,
        .CacheMode = POOL_CACHE_MODE_NONCACHE,
        .PartitionName = "anonymous"
    };
    for (i = 0; i < nCommPoolCnt; i++) {
        tCompressInfo.enCompressMode   = pPoolCfg->enCompressMode;
        tCompressInfo.u32CompressLevel = pPoolCfg->u32CompressLevel;
        /* The SDK derives the actual bytes per block from height, stride, format and compression info */
        tPoolConfig.BlkSize = AX_VIN_GetImgBufferSize(pPoolCfg->nHeight, pPoolCfg->nWidthStride, pPoolCfg->nFmt, &tCompressInfo, 0);
        tPoolConfig.BlkCnt  = pPoolCfg->nBlkCnt;
        nCfgCnt = COMMON_SYS_AddToPlan(pPoolFloorPlan, nCfgCnt, &tPoolConfig);
        pPoolCfg += 1;
    }

    return 0;
}

/**
 * @brief  Initialize AX_SYS and create the common VB pools.
 * @param[in] pCommonArgs System initialization parameters; pPoolCfg/nPoolCfgCnt must be valid.
 * @return 0 on success; -1 if AX_SYS_Init, SetConfig or Init fails.
 * @note   Calling AX_POOL_Exit() first supports repeated initialization (for example restarting the business in-process);
 *         its return value is only printed and does not abort the flow; this function is not thread-safe and should only run at startup.
 */
AX_S32 COMMON_SYS_Init(COMMON_SYS_ARGS_T *pCommonArgs)
{
    AX_S32 axRet = 0;
    AX_POOL_FLOORPLAN_T tPoolFloorPlan = {0};

    axRet = AX_SYS_Init();
    if (0 != axRet) {
        COMM_SYS_PRT("AX_SYS_Init failed, ret=0x%x.\n", axRet);
        return -1;
    }

    /* Release pool configuration possibly left over from a previous run so old pools do not hold memory on re-Init */
    axRet = AX_POOL_Exit();
    if (0 != axRet) {
        /* Usually no old pool exists on first start, so this failure is ignorable and only printed */
        COMM_SYS_PRT("AX_POOL_Exit fail!!Error Code:0x%X\n", axRet);
    }

    /* Compute BlkSize/BlkCnt for common pools, then apply them through AX_POOL_SetConfig */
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

/**
 * @brief  Deinitialize: exit the VB pools and deinitialize AX_SYS.
 * @return 0 on success.
 * @note   Must be called after all modules using the common pools (VIN/VENC/IVPS) have stopped.
 */
AX_S32 COMMON_SYS_DeInit()
{
    AX_POOL_Exit();
    AX_SYS_Deinit();
    return 0;
}

/**
 * @brief  Read the board ID from /proc/ax_proc/apd_plate_id.
 * @param[out] apd_plate_id Output buffer of at least BOARD_ID_LEN bytes.
 * @return 0 on success; -1 if the node cannot be opened.
 * @note   When the node content is shorter, the caller's zero-initialized buffer guarantees the string is '\0'-terminated;
 *         a failed read returns an error instead of partial data.
 */
AX_S32 COMMON_SYS_GetApdPlateId(AX_CHAR *apd_plate_id)
{
    FILE *pFile = NULL;
    AX_CHAR temp[BOARD_ID_LEN] = {0};

    pFile = fopen("/proc/ax_proc/apd_plate_id", "r");
    if (pFile) {
        fread(temp, BOARD_ID_LEN, 1, pFile);
        fclose(pFile);
    } else {
        COMM_SYS_PRT("fopen /proc/ax_proc/apd_plate_id failed!!!\n");
        return -1;
    }

    strncpy(apd_plate_id, temp, BOARD_ID_LEN * sizeof(AX_CHAR));
    return 0;
}
