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
 * @file    common_sys.h
 * @brief   AX650 sample common layer (local copy in this project): system-level initialization and common VB pool configuration.
 *
 * @details
 * This file is the vendored sample common layer and only handles AX_SYS/AX_POOL initialization and board ID reading,
 * which is a one-time action during process startup. sdk_hal calls it before initializing VIN to prepare the common VB pools,
 * so its boundary is "process-level resources" and it involves no business channel concepts.
 */

#ifndef __COMMON_SYS_H__
#define __COMMON_SYS_H__

#include "ax_base_type.h"
#include "ax_global_type.h"
#include "ax_pool_type.h"

#define MAX_POOLS 5
#define BOARD_ID_LEN 128

#ifndef COMM_SYS_PRT
/* System-layer debug print with function name and line number, formatted the same as the SDK sample */
#define COMM_SYS_PRT(fmt...)   \
do {\
    printf("[COMM_SYS][%30s][%5d] ", __FUNCTION__, __LINE__);\
    printf(fmt);\
}while(0)
#endif

/**
 * @brief Configuration description of one common VB pool.
 */
typedef struct {
    AX_U32          nWidth;         /* Image width */
    AX_U32          nHeight;        /* Image height */
    AX_U32          nWidthStride;   /* Line stride; must follow hardware alignment requirements and directly affects the actual BlkSize */
    AX_IMG_FORMAT_E nFmt;           /* Pixel format, used to derive the per-block memory size */
    AX_U32          nBlkCnt;        /* Number of buffer blocks of this spec */
    AX_COMPRESS_MODE_E enCompressMode; /* FBC mode used to size each block; NONE/LOSSLESS keep the raw size */
    AX_U32          u32CompressLevel;  /* FBC level, 1..8 for 8-bit YUV (4 = about half size) */
} COMMON_SYS_POOL_CFG_T;

/**
 * @brief Input parameter set for system initialization.
 */
typedef struct {
    AX_U8 nCamCnt;                      /* Number of cameras */
    AX_U32 nPoolCfgCnt;                 /* Number of pool configuration entries, i.e. pPoolCfg array length */
    COMMON_SYS_POOL_CFG_T* pPoolCfg;    /* Pool configuration array provided by the caller (sdk_hal) */
} COMMON_SYS_ARGS_T;

/**
 * @brief  Convert pool configurations into AX_POOL_FLOORPLAN_T for AX_POOL_SetConfig().
 * @param[in]  pPoolCfg       Pool configuration array.
 * @param[in]  nCommPoolCnt   Number of configuration entries.
 * @param[out] pPoolFloorPlan Output pool layout; the caller must clear it first.
 * @return 0 on success (the current implementation always returns 0).
 * @note   Merges pools with the same spec by BlkSize; BlkSize is computed by AX_VIN_GetImgBufferSize()
 *         from stride/format/compression info, so a wrong stride setting makes streaming fail.
 */
AX_S32 COMMON_SYS_CalcPool(COMMON_SYS_POOL_CFG_T *pPoolCfg, AX_U32 nCommPoolCnt, AX_POOL_FLOORPLAN_T *pPoolFloorPlan);

/**
 * @brief  Initialize AX_SYS and the common VB pools.
 * @param[in] pCommonArgs System initialization parameters; must not be NULL.
 * @return 0 on success; -1 if AX_SYS_Init/SetConfig/Init fails.
 * @note   Calls AX_POOL_Exit() first to release the previous pools, which makes repeated initialization safe;
 *         the function is not thread-safe and should be called only once during process startup.
 */
AX_S32 COMMON_SYS_Init(COMMON_SYS_ARGS_T *pCommonArgs);

/**
 * @brief  Deinitialize: exit the VB pools and deinitialize AX_SYS.
 * @return 0 on success.
 * @note   Must be paired with COMMON_SYS_Init() and called after all VIN/VENC resources are released.
 */
AX_S32 COMMON_SYS_DeInit();

/**
 * @brief  Read the board ID (apd_plate_id).
 * @param[out] apd_plate_id Output buffer of at least BOARD_ID_LEN bytes.
 * @return 0 on success; -1 if the /proc node cannot be opened.
 * @note   On read failure it only logs and returns an error without blocking later steps; the caller may ignore it as needed.
 */
AX_S32 COMMON_SYS_GetApdPlateId(AX_CHAR *apd_plate_id);

#endif //__COMMON_SYS_H__

