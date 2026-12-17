/**************************************************************************************************
 *
 * Copyright (c) 2024-2025 Axera Semiconductor Co., Ltd. All Rights Reserved.
 *
 * This source file is the property of Axera Semiconductor Co., Ltd. and
 * may not be copied or distributed in any isomorphic form without the prior
 * written consent of Axera Semiconductor Co., Ltd.
 *
 **************************************************************************************************/

/**
 * @file    media_cfg.c
 * @brief   L2 media control layer - media service configuration construction.
 *
 * This file converts the parsed ini result into configuration and Setup parameters that each SDK HAL module can consume directly, including:
 * - VB memory pool configuration (private pools + public pools)
 * - IVPS/VENC/RTSP channel configuration
 * - Link table configuration
 * - Setup parameter structures of each module
 * - NT debug service configuration
 *
 * Key design points:
 * - all channel numbers are derived from the sensor count N and not exposed in the ini, avoiding user misconfiguration;
 * - public VB pools are split by distinct geometry so small taps do not occupy 4K blocks and exhaust DDR;
 * - stereo cameras take no part in the multimedia pipeline, so every camera loop skips them first;
 * - this file only builds configuration data, except for the optional SerDes probe: the locked link
 *   list is needed before the sensor count and aliases can be fixed.  Failures are rolled back by
 *   media_cfg_deinit().
 */

/*==============================================================================
 * Header files
 *============================================================================*/
#include <stdlib.h>
#include <string.h>
#include "com_define.h"
#include "platform.h"
#include "media_cfg.h"
/*
 * Stream channel pruning switch: APP_TRUE means the channel and its downstream services are pruned.
 * [0] main stream (VENC0), [1] JPEG (VENC1), [2] sub-stream (VENC2),
 * [3] SKEL, [4] IVES, [5] multi-camera extension main stream (VENC3).
 */

/*==============================================================================
 * VIN data path policy (software configuration, not exposed to the ini)
 *
 * eDevMode / ePipeWorkMode / eFrameSrcType / bSkipDevBindMipi only affect how RAW frames
 * flow between Dev and Pipe and are unrelated to board wiring, so they are decided here:
 *
 *   multi-camera sync profile (sync_mode != 0):
 *     OFFLINE + MODE0 + USER + skip binding
 *     The pipe is fed from user space by the sync (RAW transfer) thread.
 *   normal single/dual camera profile (sync_mode == 0):
 *     ONLINE + MODE1 + DEV + normal binding
 *     low-latency pass-through with no RAW transfer thread.
 *
 * The enums are the platform-neutral SDK_HAL_VIN_* ones, so the same policy builds on every chip.
 * The policy is applied in media_cfg_sensor_init().
 *============================================================================*/


/*==============================================================================
 * Function implementation
 *============================================================================*/

/**
 * @brief   Planning notes for the public VB memory pool configuration (see media_cfg_mem_init() for the implementation).
 *
 * The table is allocated at MEDIA_PUBLIC_POOL_CNT (the SDK ceiling, 64). The entries actually
 * filled are one per distinct camera geometry, one for the grid canvas tile, one per SKEL/IVES tap
 * and one per upscaled [pathN] output; media_cfg_mem_init() merges identical geometries at runtime
 * and only the filled entries are handed to the SDK, so the spare capacity registers no VB memory.
 */

/*==============================================================================
 * Local helper functions
 *============================================================================*/

/**
 * @brief Build the SDK base pre-init parameters (sync hardware + IMU kernel driver).
 *
 * The values are copied from [sensor_top] and [IMU]; the media layer no longer assembles them, it only
 * forwards pstBaseArgs to sdk_hal_base_init().
 *
 * @param[in]  pstComCfgIni INI configuration; input.
 * @param[out] pstMediaCfg  Media configuration; output (writes pstBaseArgs).
 *
 * @return APP_SUCCESS on success; APP_ERR_POINTER_INVALID / APP_ERR_MALLOC_FAILED on failure.
 */
static APP_S32 media_cfg_base_init(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    SDK_HAL_BASE_INIT_ARGS_S *pstBaseArgs = NULL;

    SAMPLE_CHECK((!pstComCfgIni || !pstMediaCfg), APP_ERR_POINTER_INVALID);

    pstBaseArgs = (SDK_HAL_BASE_INIT_ARGS_S *)calloc(1, sizeof(SDK_HAL_BASE_INIT_ARGS_S));
    SAMPLE_CHECK((!pstBaseArgs), APP_ERR_MALLOC_FAILED);

    pstBaseArgs->s32SyncMode = pstComCfgIni->s32SyncMode;
    pstBaseArgs->u32SyncFps  = pstComCfgIni->u32SyncFps;
    pstBaseArgs->bWirelessSyncEnable = pstComCfgIni->stWirelessSync.bEnable;
    pstBaseArgs->bImuEnable  = pstComCfgIni->stImu.bEnable;
    pstBaseArgs->s32ImuType  = pstComCfgIni->stImu.s32Type;
    pstBaseArgs->s32ImuMode  = pstComCfgIni->stImu.s32Mode;

    pstMediaCfg->pstBaseArgs = pstBaseArgs;
    APP_LOG("base pre-init: sync_mode=%d sync_fps=%u wireless_sync=%d imu=%d/%d/%d",
            pstBaseArgs->s32SyncMode, pstBaseArgs->u32SyncFps,
            pstBaseArgs->bWirelessSyncEnable,
            pstBaseArgs->bImuEnable, pstBaseArgs->s32ImuType, pstBaseArgs->s32ImuMode);
    return APP_SUCCESS;
}

/**
 * @brief   IVPS source engine that feeds one path's VENC link.
 *
 * chn0 always scales on the VPP; chn1..4 run a VGP overlay filter after the SCL stage when they
 * ask for VGP/OSD/in-place processing, otherwise they stay on the VPP as well.
 */
static APP_BOOL media_cfg_path_vgp(const COM_CFG_PATH_S *pPath)
{
    return ((pPath->bVgp || pPath->bInplace || pPath->bOsd) && 0 != pPath->s32IvpsChn)
           ? APP_TRUE : APP_FALSE;
}

/**
 * @brief   Effective IVPS->VENC link mode of one path.
 *
 * The low-memory (HSK) ring is an AX615-only hardware link. On AX650/AX637 every link is
 * software-offline, so this always returns APP_FALSE there. On AX615, a VGP ring only reaches
 * JPEG (syslink VPP_VGP cannot feed an H.26x VENC), and each group allows one ring per source
 * engine; a second ring on the same engine falls back to offline. linkMode=offline turns the
 * ring off explicitly, and the VB pool plan uses the exact same decision.
 */
static APP_BOOL media_cfg_path_lowmem(const COM_CFG_INI_S *pstComCfgIni, APP_U32 u32PathIdx)
{
    const COM_CFG_PATH_S *pPath = NULL;
    APP_U32 u32LinkMem = SDK_HAL_LINK_MEMORY_FULL;

    (void)sdk_hal_base_query(SDK_HAL_QUERY_LINK_MEMORY_MODE, 0, &u32LinkMem);
    if (SDK_HAL_LINK_MEMORY_LOW != u32LinkMem) {
        return APP_FALSE;
    }

    if (!pstComCfgIni || u32PathIdx >= pstComCfgIni->u32PathCnt) {
        return APP_FALSE;
    }
    pPath = &pstComCfgIni->stPath[u32PathIdx];

    if (!pPath->bEnable || COM_CFG_PATH_FUNC_VENC != pPath->eFunc || !pPath->bLink ||
        COM_CFG_LINK_MODE_OFFLINE == pPath->eLinkMode) {
        return APP_FALSE;
    }
    if (pPath->s32IvpsGrp < 0 || pPath->s32IvpsGrp >= SDK_HAL_IVPS_MAX_GRP_NUM) {
        return APP_FALSE;
    }
    /* A VGP ring only reaches JPEG; H.26x VENC is not a syslink VPP_VGP destination. */
    if (media_cfg_path_vgp(pPath) && 2 != pPath->nCodec) {
        return APP_FALSE;
    }

    /* One HSK ring per source engine per group; earlier paths that actually claim a ring keep theirs. */
    for (APP_U32 i = 0; i < u32PathIdx; i++) {
        const COM_CFG_PATH_S *pOther = &pstComCfgIni->stPath[i];

        if (!pOther->bEnable || COM_CFG_PATH_FUNC_VENC != pOther->eFunc || !pOther->bLink ||
            COM_CFG_LINK_MODE_OFFLINE == pOther->eLinkMode ||
            pOther->s32IvpsGrp != pPath->s32IvpsGrp) {
            continue;
        }
        /* An earlier VGP H.26x path cannot claim a VGP ring, so it must not block a later JPEG path. */
        if (media_cfg_path_vgp(pOther) && 2 != pOther->nCodec) {
            continue;
        }
        if (media_cfg_path_vgp(pOther) == media_cfg_path_vgp(pPath)) {
            return APP_FALSE;
        }
    }
    return APP_TRUE;
}

/**
 * @brief   Effective output compression mode of one [pathN] entry, matching media_cfg_ivps_init_paths().
 */
static SDK_HAL_COMPRESS_MODE_E media_cfg_path_compress_mode(const COM_CFG_PATH_S *pPath)
{
    APP_BOOL bFbc = pPath->bFbc ? APP_TRUE : APP_FALSE;

    if (2 == pPath->nCodec && bFbc && !(SDK_HAL_FBC_ALLOWED == SDK_HAL_VENC_JPEG_FBC_MODE)) {
        bFbc = APP_FALSE;
    }
    if ((pPath->bOsd || pPath->bVgp || pPath->bInplace) && 0 != pPath->s32IvpsChn &&
        pPath->bInplace && !PLAT_IVPS_FBC_WITH_INPLACE) {
        bFbc = APP_FALSE;
    }
    return bFbc ? SDK_HAL_COMPRESS_MODE_LOSSY : SDK_HAL_COMPRESS_MODE_NONE;
}

/**
 * @brief   Find an existing public pool entry matching (W, H, resolved compression, ring vs frame).
 */
static APP_S32 media_cfg_pool_find(const SDK_HAL_VB_POOL_CFG_S *pPool, APP_U32 u32PoolCnt,
                                   APP_U32 u32W, APP_U32 u32H,
                                   SDK_HAL_COMPRESS_MODE_E eCmp, APP_BOOL bRing)
{
    const SDK_HAL_COMPRESS_MODE_E eResolved = sdk_hal_compress_resolve(eCmp);
    APP_U32 k;

    for (k = 0; k < u32PoolCnt; k++) {
        const APP_BOOL bEntryRing = (SDK_HAL_POOL_ROLE_RING == pPool[k].eRole) ? APP_TRUE : APP_FALSE;

        if (bEntryRing != bRing) {
            continue;
        }
        if (pPool[k].u32Width == u32W && pPool[k].u32Height == u32H &&
            sdk_hal_compress_resolve(pPool[k].enCompressMode) == eResolved) {
            return (APP_S32)k;
        }
    }
    return -1;
}

/**
 * @brief   Merge block count into a matching public pool entry, or append a new geometry entry.
 */
static APP_S32 media_cfg_pool_add(SDK_HAL_VB_POOL_CFG_S *pPool, APP_U32 *pu32PoolCnt,
                                  APP_U32 u32W, APP_U32 u32H, APP_U32 u32BlkCnt,
                                  SDK_HAL_POOL_ROLE_E eRole,
                                  SDK_HAL_COMPRESS_MODE_E eCmp, APP_U32 u32CmpLevel)
{
    const APP_BOOL bRing = (SDK_HAL_POOL_ROLE_RING == eRole) ? APP_TRUE : APP_FALSE;
    APP_S32 s32Idx;
    SDK_HAL_VB_POOL_CFG_S tCfg = {0};

    if (0 == u32BlkCnt || 0 == u32W || 0 == u32H) {
        return APP_SUCCESS;
    }

    s32Idx = media_cfg_pool_find(pPool, *pu32PoolCnt, u32W, u32H, eCmp, bRing);
    if (s32Idx >= 0) {
        pPool[s32Idx].u32BlkCnt += u32BlkCnt;
        return APP_SUCCESS;
    }

    if (*pu32PoolCnt >= MEDIA_PUBLIC_POOL_CNT) {
        return APP_ERR_INVALID_PARAM;
    }

    tCfg.eRole            = eRole;
    tCfg.u32MergedCamCnt  = 0;
    tCfg.enCompressMode   = eCmp;
    tCfg.u32CompressLevel = u32CmpLevel;
    tCfg.u32VinLowMemMode = SDK_HAL_VIN_YUV_LAYOUT_NORMAL;
    MEDIA_ADD_POOL(pPool, pu32PoolCnt, tCfg, u32W, u32H, u32BlkCnt);
    return APP_SUCCESS;
}

static APP_S32 media_cfg_mem_init(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    APP_U32 u32CamCnt = 0; /* Read from pstComCfgIni after the NULL check below */
    SDK_HAL_VB_POOL_CFG_S *pPool = NULL;
    SDK_HAL_VB_POOL_ARGS_S *pArgs = NULL;
    APP_U32 u32PoolCnt = 0;
    APP_U32 i;

    SAMPLE_CHECK((!pstComCfgIni || !pstMediaCfg), APP_ERR_POINTER_INVALID);
    u32CamCnt = pstComCfgIni->u8CamCnt;

    pPool = (SDK_HAL_VB_POOL_CFG_S *)calloc(MEDIA_PUBLIC_POOL_CNT, sizeof(*pPool));
    SAMPLE_CHECK((!pPool), APP_ERR_MALLOC_FAILED);

    /* One public pool per distinct (geometry, compression) in the front-end pipeline.
     * In data-driven [pathN] mode, every enabled path's VB requirement (HSK ring, offline/unlinked
     * VENC/USER frame pool, SKEL/IVES analysis tap) is computed directly from stPath[] and folded
     * by matching geometry + compression, so downscaled streams get their own small pools instead
     * of borrowing full-size sensor blocks and multi-path layouts scale automatically. */
    {
        SDK_HAL_VB_POOL_CFG_S tCfg = {0};

        /* 1. VIN -> IVPS source pools: one base budget per camera, merged by sensor geometry. */
        for (i = 0; i < u32CamCnt && u32PoolCnt < MEDIA_PUBLIC_POOL_CNT; i++) {
            const APP_U32 u32W = pstComCfgIni->stCamera[i].u32Width;
            const APP_U32 u32H = pstComCfgIni->stCamera[i].u32Height;
            APP_U32 u32CamBlk = SDK_HAL_VB_SRC_BLK_PER_CAM;
            APP_BOOL bFound = APP_FALSE;
            APP_U32 k;

            /* Legacy role-driven mode on platforms with linked IVPS out-fifo (e.g. AX637)
             * reserves one default stream's worth of fifo blocks on the source pool. */
            if (0 == pstComCfgIni->u32PathCnt && SDK_HAL_IVPS_FIFO_DEPTH_LINKED > 0) {
                u32CamBlk += (SDK_HAL_IVPS_FIFO_DEPTH_LINKED + 1u);
            }

            for (k = 0; k < u32PoolCnt; k++) {
                if (SDK_HAL_POOL_ROLE_SRC == pPool[k].eRole &&
                    pPool[k].u32Width == u32W && pPool[k].u32Height == u32H) {
                    pPool[k].u32BlkCnt += u32CamBlk;
                    pPool[k].u32MergedCamCnt++;
                    bFound = APP_TRUE;
                    break;
                }
            }
            if (!bFound) {
                /* The SDK HAL resolves AUTO to the platform policy (NONE/LOSSY) and aligns the
                 * stride for the lossy case, so the block matches the VIN channel stride. */
                tCfg.eRole            = SDK_HAL_POOL_ROLE_SRC;
                tCfg.u32MergedCamCnt  = 1;
                tCfg.enCompressMode   = SDK_HAL_COMPRESS_MODE_AUTO;
                tCfg.u32CompressLevel = 0;
                tCfg.u32VinLowMemMode = SDK_HAL_VIN_YUV_LAYOUT_NORMAL;
                MEDIA_ADD_POOL(pPool, &u32PoolCnt, tCfg, u32W, u32H, u32CamBlk);
            }
        }

        /* 2. Grid canvas tap gets its own pool whenever stitch/grid display is enabled. */
        if (pstMediaCfg->pstGridDispCfg && u32CamCnt > 0) {
            tCfg.eRole            = SDK_HAL_POOL_ROLE_GRID;
            tCfg.u32MergedCamCnt  = u32CamCnt;
            tCfg.enCompressMode   = SDK_HAL_COMPRESS_MODE_NONE;
            tCfg.u32CompressLevel = 0;
            tCfg.u32VinLowMemMode = SDK_HAL_VIN_YUV_LAYOUT_NORMAL;
            MEDIA_ADD_POOL(pPool, &u32PoolCnt, tCfg,
                           pstMediaCfg->pstGridDispCfg->u32TileWidth,
                           pstMediaCfg->pstGridDispCfg->u32TileHeight,
                           2 * u32CamCnt);
        }

        /* 3. Per-path public pools: data-driven [pathN] mode vs legacy role-driven mode. */
        if (pstComCfgIni->u32PathCnt > 0) {
            APP_U32 u32RingLines = 0;
            APP_S32 s32AddRet = APP_SUCCESS;

            (void)sdk_hal_base_query(SDK_HAL_QUERY_LINK_RING_LINES, 0, &u32RingLines);

            for (i = 0; i < pstComCfgIni->u32PathCnt; i++) {
                const COM_CFG_PATH_S *pPath = &pstComCfgIni->stPath[i];

                if (!pPath->bEnable || 0 == pPath->u32Width || 0 == pPath->u32Height) {
                    continue;
                }
                if (COM_CFG_PATH_FUNC_STITCH_SRC == pPath->eFunc) {
                    continue; /* covered by the grid canvas pool above */
                }

                if (COM_CFG_PATH_FUNC_SKEL == pPath->eFunc) {
                    s32AddRet = media_cfg_pool_add(pPool, &u32PoolCnt,
                                                   pPath->u32Width, pPath->u32Height,
                                                   SDK_HAL_VB_SKEL_BLK_PER_CAM,
                                                   SDK_HAL_POOL_ROLE_IVPS_OUT,
                                                   SDK_HAL_COMPRESS_MODE_NONE, 0);
                } else if (COM_CFG_PATH_FUNC_IVES == pPath->eFunc) {
                    s32AddRet = media_cfg_pool_add(pPool, &u32PoolCnt,
                                                   pPath->u32Width, pPath->u32Height,
                                                   SDK_HAL_VB_IVES_BLK_PER_CAM,
                                                   SDK_HAL_POOL_ROLE_IVPS_OUT,
                                                   SDK_HAL_COMPRESS_MODE_NONE, 0);
                } else if (COM_CFG_PATH_FUNC_VENC == pPath->eFunc &&
                           media_cfg_path_lowmem(pstComCfgIni, i)) {
                    /* HSK lowmem path holds 1 slice ring block of (width x ringLines);
                     * it does not consume full-frame YUV output blocks. */
                    if (u32RingLines > 0) {
                        const SDK_HAL_COMPRESS_MODE_E eCmp = media_cfg_path_compress_mode(pPath);
                        const APP_U32 u32Lvl = (SDK_HAL_COMPRESS_MODE_LOSSY == eCmp)
                                               ? SDK_HAL_IVPS_FBC_LEVEL : 0;

                        s32AddRet = media_cfg_pool_add(pPool, &u32PoolCnt,
                                                       pPath->u32Width, u32RingLines, 1u,
                                                       SDK_HAL_POOL_ROLE_RING, eCmp, u32Lvl);
                    }
                } else if (COM_CFG_PATH_FUNC_VENC == pPath->eFunc ||
                           COM_CFG_PATH_FUNC_USER == pPath->eFunc) {
                    /* Offline linked VENC or unlinked VENC/USER path allocates full-frame output
                     * blocks matching its own (width, height, effective FBC). Same-geometry/FBC
                     * paths fold into the SRC pool; distinct sizes (downscaled or upscaled) or
                     * different compression modes get their own dedicated pool. */
                    const SDK_HAL_COMPRESS_MODE_E eCmp = media_cfg_path_compress_mode(pPath);
                    const APP_U32 u32Lvl = (SDK_HAL_COMPRESS_MODE_LOSSY == eCmp)
                                           ? SDK_HAL_IVPS_FBC_LEVEL : 0;
                    const APP_U32 u32Fifo = pPath->bLink
                                            ? SDK_HAL_IVPS_FIFO_DEPTH_LINKED
                                            : SDK_HAL_IVPS_FIFO_DEPTH_UNLINKED;
                    const APP_S32 s32Match = media_cfg_pool_find(pPool, u32PoolCnt,
                                                                 pPath->u32Width, pPath->u32Height,
                                                                 eCmp, APP_FALSE);

                    if (s32Match >= 0 && SDK_HAL_POOL_ROLE_SRC == pPool[s32Match].eRole) {
                        const APP_U32 u32Blk = (u32Fifo > 0) ? (u32Fifo + 1u) : 2u;

                        pPool[s32Match].u32BlkCnt += u32Blk;
                    } else {
                        const APP_U32 u32Blk = u32Fifo + 2u;

                        s32AddRet = media_cfg_pool_add(pPool, &u32PoolCnt,
                                                       pPath->u32Width, pPath->u32Height, u32Blk,
                                                       SDK_HAL_POOL_ROLE_IVPS_OUT, eCmp, u32Lvl);
                    }
                }

                if (APP_SUCCESS != s32AddRet) {
                    free(pPool);
                    APP_LOG_ERR("public pool geometries exceed capacity %u at path[%u]",
                                (APP_U32)MEDIA_PUBLIC_POOL_CNT, i);
                    return APP_ERR_INVALID_PARAM;
                }
            }
        } else {
            /* Legacy role-driven mode: SKEL/IVES analysis taps stay uncompressed. */
            if (pstComCfgIni->bLegacyEncodeChn) {
                /* Legacy per-channel layout: VENC chn2 sub stream is an offline 720x576 output. */
                tCfg.eRole            = SDK_HAL_POOL_ROLE_IVPS_OUT;
                tCfg.u32MergedCamCnt  = 0;
                tCfg.enCompressMode   = SDK_HAL_COMPRESS_MODE_LOSSY;
                tCfg.u32CompressLevel = SDK_HAL_IVPS_FBC_LEVEL;
                tCfg.u32VinLowMemMode = SDK_HAL_VIN_YUV_LAYOUT_NORMAL;
                MEDIA_ADD_POOL(pPool, &u32PoolCnt, tCfg, 720, 576, 4);
            }
            tCfg.eRole            = SDK_HAL_POOL_ROLE_IVPS_OUT;
            tCfg.u32MergedCamCnt  = 0;
            tCfg.enCompressMode   = SDK_HAL_COMPRESS_MODE_NONE;
            tCfg.u32CompressLevel = 0;
            tCfg.u32VinLowMemMode = SDK_HAL_VIN_YUV_LAYOUT_NORMAL;

            if (pstComCfgIni->bSkelEnable) {
                MEDIA_ADD_POOL(pPool, &u32PoolCnt, tCfg,
                               MEDIA_SKEL_CHN_WIDTH, MEDIA_SKEL_CHN_HEIGHT,
                               SDK_HAL_VB_SKEL_BLK_PER_CAM * u32CamCnt);
            }
            if (pstComCfgIni->bIvesEnable) {
                /* IVES tap 640x360 (16:9); it covers the 640x352 motion-detection window. */
                MEDIA_ADD_POOL(pPool, &u32PoolCnt, tCfg, 640, 360,
                               SDK_HAL_VB_IVES_BLK_PER_CAM * u32CamCnt);
            }
        }

        if (u32PoolCnt > MEDIA_PUBLIC_POOL_CNT) {
            free(pPool);
            APP_LOG_ERR("public pool geometries %u exceed capacity %u",
                        u32PoolCnt, (APP_U32)MEDIA_PUBLIC_POOL_CNT);
            return APP_ERR_INVALID_PARAM;
        }
    }

    pArgs = (SDK_HAL_VB_POOL_ARGS_S *)calloc(1, sizeof(*pArgs));
    if (!pArgs) { free(pPool); return APP_ERR_MALLOC_FAILED; }
    pArgs->u8PoolCfgCnt = (APP_U8)u32PoolCnt;
    pArgs->bExplicitRing = (pstComCfgIni->u32PathCnt > 0) ? APP_TRUE : APP_FALSE;
    pArgs->pPoolCfg = pPool;
    pstMediaCfg->pstPublicPoolArgs = pArgs;
    APP_LOG("public pool: %u geometries for %u sensor(s)", u32PoolCnt, u32CamCnt);

    return APP_SUCCESS;
}



/**
 * @brief  Probe the SerDes and build the effective per-camera configuration.
 *
 * The board profile owns every board-level detail (I2C bus, device addresses, link mask, CSI lanes/rate),
 * so the application only supplies the board id from the ini.  The locked links decide which cameras exist:
 * each link is mapped to camera index i in ascending link order, and the ini [sensorN] entry of that physical
 * link (nLinkId) supplies everything the board does not: tuning bin, resolution, clock rate and frame rate.
 *
 * @param[in]  pstSrc       Parsed ini configuration.
 * @param[out] pstMediaCfg  Media configuration; receives pstSerdes.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure (the board handle is already released).
 *
 * @note This is the only configuration-stage step that touches hardware, because the effective camera count
 *       cannot be known before the link state is read.
 * @note A link that did not lock is dropped from the effective table, so the rest of the pipeline is built
 *       for the cameras that actually exist instead of failing as a whole.
 * @note A locked link whose [sensorN] has enable=0 is dropped as well; the remaining links are renumbered
 *       densely because VIN Dev/Pipe ids must be contiguous.
 */
static APP_S32 media_cfg_serdes_init(const COM_CFG_INI_S *pstSrc, MEDIA_CFG_S *pstMediaCfg)
{
    APP_S32 s32Ret = APP_SUCCESS;
    SDK_HAL_SERDES_INFO_S stInfo;
    COM_CFG_INI_S *pstEff = NULL;
    MEDIA_CFG_SERDES_S *pstSerdes = NULL;
    APP_U32 i = 0;
    APP_U32 u32EffCnt = 0;

    SAMPLE_CHECK((!pstSrc || !pstMediaCfg), APP_ERR_POINTER_INVALID);

    pstSerdes = (MEDIA_CFG_SERDES_S *)calloc(1, sizeof(*pstSerdes));
    SAMPLE_CHECK((!pstSerdes), APP_ERR_MALLOC_FAILED);

    s32Ret = sdk_hal_serdes_open(pstSrc->u32SerdesBoardId, &pstSerdes->hSerdes);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("sdk_hal_serdes_open(board_id=%u) failed, s32Ret=0x%x",
                    pstSrc->u32SerdesBoardId, s32Ret);
        free(pstSerdes);
        return APP_ERR_INIT_FAILED;
    }

    s32Ret = sdk_hal_serdes_get_info(pstSerdes->hSerdes, &stInfo);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("sdk_hal_serdes_get_info failed, s32Ret=0x%x", s32Ret);
        (void)sdk_hal_serdes_close(&pstSerdes->hSerdes);
        free(pstSerdes);
        return APP_ERR_INIT_FAILED;
    }

    if (0 == stInfo.u8Count) {
        APP_LOG_ERR("serdes reports no locked link");
        (void)sdk_hal_serdes_close(&pstSerdes->hSerdes);
        free(pstSerdes);
        return APP_ERR_INIT_FAILED;
    }
    if (stInfo.u8Count > pstSrc->u8CamCnt) {
        APP_LOG_ERR("serdes has %u locked link(s) but the ini only defines %u sensor(s)",
                    stInfo.u8Count, pstSrc->u8CamCnt);
        (void)sdk_hal_serdes_close(&pstSerdes->hSerdes);
        free(pstSerdes);
        return APP_ERR_INVALID_PARAM;
    }
    if (stInfo.u8Count < pstSrc->u8CamCnt) {
        APP_LOG_WAR("serdes has %u locked link(s) of %u configured sensor(s)",
                    stInfo.u8Count, pstSrc->u8CamCnt);
    }
    if (SDK_HAL_SERDES_LINK_STATE_PARTIAL == stInfo.eLinkState) {
        APP_LOG_WAR("serdes link state is PARTIAL, locked mask=0x%02x configured mask=0x%02x",
                    stInfo.u8LockedMask, stInfo.u8ConfiguredMask);
    }
    /* media_cfg fixes the VIN DT to RAW10; a board profile with another DT needs that line changed too. */
    if (SDK_HAL_MIPI_CSI_DT_RAW10 != stInfo.u8DataType) {
        APP_LOG_ERR("serdes data type 0x%x is not the RAW10 supported by this pipeline", stInfo.u8DataType);
        (void)sdk_hal_serdes_close(&pstSerdes->hSerdes);
        free(pstSerdes);
        return APP_ERR_INVALID_PARAM;
    }

    pstEff = (COM_CFG_INI_S *)malloc(sizeof(*pstEff));
    if (!pstEff) {
        (void)sdk_hal_serdes_close(&pstSerdes->hSerdes);
        free(pstSerdes);
        return APP_ERR_MALLOC_FAILED;
    }
    memcpy(pstEff, pstSrc, sizeof(*pstEff));

    for (i = 0; i < stInfo.u8Count; i++) {
        SDK_HAL_SERDES_LINK_INFO_S stLink;
        COM_CFG_SENSOR_SINGLE_S *pDst = NULL;

        s32Ret = sdk_hal_serdes_get_link_info(pstSerdes->hSerdes, i, &stLink);
        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("sdk_hal_serdes_get_link_info(index=%u) failed, s32Ret=0x%x", i, s32Ret);
            free(pstEff);
            (void)sdk_hal_serdes_close(&pstSerdes->hSerdes);
            free(pstSerdes);
            return APP_ERR_INIT_FAILED;
        }
        /* The physical link id indexes the ini sensor table, so a sparse link mask keeps its camera mapping. */
        if (stLink.u32LinkId >= pstSrc->u8CamCnt) {
            APP_LOG_ERR("link %u has no [sensor%u] entry (ini defines %u sensors)",
                        stLink.u32LinkId, stLink.u32LinkId, pstSrc->u8CamCnt);
            free(pstEff);
            (void)sdk_hal_serdes_close(&pstSerdes->hSerdes);
            free(pstSerdes);
            return APP_ERR_INVALID_PARAM;
        }
        /* A locked link may still be turned off in the ini for cross testing.  Dropping it here keeps
         * the remaining links densely numbered, which is what VIN Dev/Pipe ids require. */
        if (!pstSrc->stCamera[stLink.u32LinkId].bEnable) {
            APP_LOG("serdes link%u disabled by ini [sensor%u] enable=0, skipped",
                    stLink.u32LinkId, stLink.u32LinkId);
            continue;
        }

        pDst = &pstEff->stCamera[u32EffCnt];
        *pDst = pstSrc->stCamera[stLink.u32LinkId];

        /* VIN mapping: every link shares one RX device; Dev/Pipe are dense 0..effective-1 in link order. */
        pDst->u32RxDev      = stInfo.u8RxDev;
        pDst->u32DevId      = u32EffCnt;
        pDst->u32PipeId     = u32EffCnt;
        pDst->u32SnsClkIdx  = 0;
        /* Sensor access: the alias visible through the serializer, on the deserializer's SoC bus. */
        pDst->u32I2cAddr    = stLink.u8SensorAddr;
        pDst->u32DevNode    = stInfo.u8I2cBus;
        pDst->u32BusType    = 0;
        /* CSI: the deserializer tags each link with its own virtual channel on the shared four-lane port. */
        pDst->u32ImgVc      = stLink.u8Vc;
        pDst->eInputMode    = 0;
        pDst->ePhyMode      = 0;
        pDst->eLaneNum      = stInfo.u8OutputLanes;
        pDst->u32DataRate   = stInfo.u32OutputMbps;
        pDst->u32SdrDataRate = stInfo.u32OutputMbps;
        pDst->u32HdrDataRate = stInfo.u32OutputMbps;
        for (APP_U32 k = 0; k < 4; k++) {
            pDst->nDataLaneMap[k] = (APP_U32)(APP_S32)stInfo.as8DataLaneMap[k];
        }
        for (APP_U32 k = 0; k < 2; k++) {
            pDst->nClkLane[k] = (APP_U32)(APP_S32)stInfo.as8ClockLaneMap[k];
        }
        /* Fixed by this board profile: linear mode, SoC master timing, online Dev binding. */
        pDst->eSnsMode        = SDK_HAL_SNS_LINEAR_MODE;
        pDst->eMasterSlaveSel = 0;
        pDst->bEnable         = APP_TRUE;
        pDst->bLdcEnable      = APP_FALSE;

        APP_LOG("serdes cam%u <- link%u alias=0x%02x vc=%u", u32EffCnt, stLink.u32LinkId,
                stLink.u8SensorAddr, stLink.u8Vc);
        u32EffCnt++;
    }

    if (0 == u32EffCnt) {
        APP_LOG_ERR("all locked serdes links are disabled by ini");
        free(pstEff);
        (void)sdk_hal_serdes_close(&pstSerdes->hSerdes);
        free(pstSerdes);
        return APP_ERR_INVALID_PARAM;
    }

    /* Only the links found above take part in the pipeline.  Multi-camera sync and stereo eye indices
     * refer to the original sensor table, so both are disabled rather than silently remapped. */
    pstEff->u8CamCnt        = (APP_U8)u32EffCnt;
    pstEff->s32SyncMode     = COM_CFG_SYNC_MODE_NONE;
    /* sync_fps is also the sensor/IVPS/VENC frame rate, not just the external trigger rate: keep the
     * configured value so the IVPS table never gets u32DstFps == 0, and fall back to the documented
     * 30fps default when the ini omits it. */
    if (0 == pstEff->u32SyncFps) {
        pstEff->u32SyncFps = SDK_HAL_SENSOR_SYNC_DEFAULT_FPS;
    }
    pstEff->stStereo.bEnable = APP_FALSE;

    pstSerdes->u8SerdesBus     = stInfo.u8I2cBus;
    pstSerdes->pstEffectiveCfg = pstEff;
    pstMediaCfg->pstSerdes     = pstSerdes;
    return APP_SUCCESS;
}

/**
 * @brief   Sensor configuration initialization.
 *
 * Two things are done:
 *   1. Private VB pool configuration (RAW sensor buffers): one RAW buffer pool per sensor,
 *      holding the raw Bayer data captured by VIN.
 *   2. Sensor initialization configuration: convert COM_CFG_SENSOR_SINGLE_S from the ini into
 *      SDK_HAL_SENSOR_CFG_S (sensor attributes, MIPI, VIN Dev/Pipe/Chn configuration).
 *
 * @param   pstComCfgIni  [in]  INI configuration context
 * @param   pstMediaCfg   [out] Media configuration structure pointer
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note    This function only fills the configuration and does not open I2C/MIPI; real streaming happens in sdk_hal_sensor_init().
 */
static APP_S32 media_cfg_sensor_init(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    SAMPLE_CHECK((!pstComCfgIni || !pstMediaCfg), APP_ERR_POINTER_INVALID);

    const APP_U8  u8CamCnt = pstComCfgIni->u8CamCnt;
    const APP_BOOL bSerdes = (NULL != pstMediaCfg->pstSerdes);
    const APP_BOOL bSlaveSyncMode = (COM_CFG_SYNC_MODE_NONE != pstComCfgIni->s32SyncMode);
    /* OFFLINE + MODE0 + USER is required both by external sync and by a shared SerDes CSI port. */
    const APP_BOOL bOffline = (bSlaveSyncMode || bSerdes);
    /* The VIN data path is decided by the profile policy (see the file header): sync profiles capture
     * OFFLINE with a user-fed pipe, normal profiles pass the Dev frame straight through. */
    const SDK_HAL_VIN_DEV_MODE_E          eVinDevMode  = bOffline ? SDK_HAL_VIN_DEV_OFFLINE
                                                                  : SDK_HAL_VIN_DEV_ONLINE;
    const SDK_HAL_VIN_PIPE_WORK_MODE_E    eVinPipeMode = bOffline ? SDK_HAL_VIN_PIPE_NORMAL_MODE0
                                                                  : SDK_HAL_VIN_PIPE_NORMAL_MODE1;
    const SDK_HAL_VIN_FRAME_SOURCE_TYPE_E eVinFrameSrc = bOffline ? SDK_HAL_VIN_FRAME_SOURCE_USER
                                                                  : SDK_HAL_VIN_FRAME_SOURCE_DEV;
    /* The reference SerDes flow binds every Dev to the shared RX; the sync profile skips that binding. */
    const APP_S32                         bSkipBind   = bSerdes ? 0 : (bSlaveSyncMode ? 1 : 0);
    APP_U32 i = 0;
    SDK_HAL_SENSOR_CFG_S *pSensorCfg = NULL;
    SDK_HAL_SENSOR_INIT_ARGS_S *pSensorArgs = NULL;
    SDK_HAL_VB_POOL_CFG_S *pPrivatePool = NULL;

    SAMPLE_CHECK((0 == u8CamCnt || u8CamCnt > APP_MAX_CAMERA_NUM), APP_ERR_INVALID_PARAM);

    /*==========================================================================
     * 1. Private VB pools: one RAW Bayer data buffer pool per sensor.
     *    These pools are used only during VIN capture and hold raw data not yet processed by the ISP.
     *==========================================================================*/
    pPrivatePool = (SDK_HAL_VB_POOL_CFG_S*)calloc(u8CamCnt, sizeof(SDK_HAL_VB_POOL_CFG_S));
    SAMPLE_CHECK((!pPrivatePool), APP_ERR_MALLOC_FAILED);

    {
        APP_U8 u8PrivCnt = 0;

        for (i = 0; i < u8CamCnt; i++) {
            const COM_CFG_SENSOR_SINGLE_S *pCam = &pstComCfgIni->stCamera[i];
            const APP_BOOL bSkipRawPool = (PLAT_VIN_ONLINE_SDR_RAW_SKIP &&
                                           !bOffline &&
                                           pCam->eSnsMode <= 1 &&
                                           pCam->u32HdrSettingIndex == 0 &&
                                           !pCam->bAiIspEnable &&
                                           pCam->u32Width <= 2688u);
            SDK_HAL_VB_POOL_CFG_S *pDstPool;

            if (bSkipRawPool) {
                continue;
            }
            pDstPool = &pPrivatePool[u8PrivCnt];

            /* Resolution and stride reuse the sensor RAW output size directly */
            pDstPool->u32Width         = pCam->u32Width;
            pDstPool->u32Height        = pCam->u32Height;
            pDstPool->u32WidthStride   = pCam->u32Width;
            if ((SDK_HAL_RAW_PACKING_PACKED == SDK_HAL_VIN_RAW_PACKING)) {
                /* AX615: the RAW pool must use the same packed format as the VIN Dev/Pipe, and its name must be
                 * "pipe<N>" so the VIN driver binds it as that pipe's private RAW pool (COMMON_SYS_CalcPool keeps
                 * named entries as separate pools); a different format/name makes AX_VIN_StartPipe fail. */
                const SDK_HAL_RAW_TYPE_E eRawType = (SDK_HAL_RAW_TYPE_E)pCam->eRawType;
                APP_U32 u32Blk = SDK_HAL_VB_RAW_BLK_PER_CAM;

                if (pCam->u32Height > 1080u && u32Blk < 5u) { u32Blk = 5u; }
                if (pCam->eSnsMode > 1 && u32Blk < 7u)      { u32Blk = 7u; }
                pDstPool->u32BlkCnt = u32Blk;
                pDstPool->nFmt = (SDK_HAL_RAW_TYPE_RAW8  == eRawType) ? SDK_HAL_PIXEL_FORMAT_BAYER_RAW_8BPP         :
                                 (SDK_HAL_RAW_TYPE_RAW12 == eRawType) ? SDK_HAL_PIXEL_FORMAT_BAYER_RAW_12BPP_PACKED :
                                 (SDK_HAL_RAW_TYPE_RAW14 == eRawType) ? SDK_HAL_PIXEL_FORMAT_BAYER_RAW_14BPP_PACKED :
                                 (SDK_HAL_RAW_TYPE_RAW16 == eRawType) ? SDK_HAL_PIXEL_FORMAT_BAYER_RAW_16BPP        :
                                                                        SDK_HAL_PIXEL_FORMAT_BAYER_RAW_10BPP_PACKED;
                pDstPool->enCompressMode   = SDK_HAL_COMPRESS_MODE_AUTO;   /* resolved by sdk_hal_sensor */
                pDstPool->u32CompressLevel = 0;
                /* Multi-camera RAW pools use the base-frame layout, single camera the per-slice layout.
                 * The SDK HAL drops the field on platforms whose pool config has no low-memory layout. */
                pDstPool->u32VinLowMemMode = (u8CamCnt > 1) ? SDK_HAL_VIN_RAW_LAYOUT_BASE : SDK_HAL_VIN_RAW_LAYOUT_SLICE;
                (void)snprintf((char *)pDstPool->szPoolName, sizeof(pDstPool->szPoolName),
                               "pipe%d", (int)pCam->u32PipeId);
            } else {
                /* AX650 stores RAW frames as RAW16 (see the private pool configuration of AX650 SC450AI) */
                pDstPool->nFmt             = SDK_HAL_PIXEL_FORMAT_BAYER_RAW_16BPP;
                pDstPool->u32BlkCnt        = bSerdes ? SDK_HAL_VB_RAW_BLK_PER_CAM_SERDES :
                                             (bSlaveSyncMode ? SDK_HAL_VB_RAW_BLK_PER_CAM_SYNC
                                                             : SDK_HAL_VB_RAW_BLK_PER_CAM);
                /* The pool name is used by cmd status / kernel pool listing; calloc keeps the other fields zero */
                (void)snprintf((char *)pDstPool->szPoolName, sizeof(pDstPool->szPoolName),
                               "RAW%d", (int)i);
            }
            u8PrivCnt++;
        }

        if (u8PrivCnt == 0) {
            free(pPrivatePool);
            pPrivatePool = NULL;
            APP_LOG("Private pool skipped: 0 entries (online SDR direct)");
        } else {
            APP_LOG("Private pool allocated: %u entries", u8PrivCnt);
        }

        /* Pack the private pool array into SDK_HAL_VB_POOL_ARGS_S for sdk_hal_sensor_init */
        pstMediaCfg->pstPrivatePoolArgs = (SDK_HAL_VB_POOL_ARGS_S*)malloc(sizeof(SDK_HAL_VB_POOL_ARGS_S));
        if (!pstMediaCfg->pstPrivatePoolArgs) { free(pPrivatePool); return APP_ERR_MALLOC_FAILED; }
        pstMediaCfg->pstPrivatePoolArgs->u8PoolCfgCnt = u8PrivCnt;
        pstMediaCfg->pstPrivatePoolArgs->pPoolCfg     = pPrivatePool;
    }

    /*==========================================================================
     * 2. Sensor configuration: convert the parsed INI result into the complete structure required by SDK HAL.
     *
     *    SDK_HAL_SENSOR_CFG_S contains 4 scalar sub-structures + one pipe/chn table:
     *      - stSensorAttr : sensor identity, imaging attributes and hardware wiring
     *      - stMipiAttr   : MIPI RX physical layer parameters
     *      - stDevAttr    : VIN Device attributes
     *      - stPipeAttr   : VIN Pipe attributes
     *      - astChnAttr[][] / au32ChnNum[] / u32PipeNum : VIN pipe/chn layout
     *==========================================================================*/
    pSensorCfg = (SDK_HAL_SENSOR_CFG_S *)malloc(u8CamCnt * sizeof(SDK_HAL_SENSOR_CFG_S));
    if (!pSensorCfg) {
        free(pPrivatePool);
        pstMediaCfg->pstPrivatePoolArgs->u8PoolCfgCnt = 0;
        pstMediaCfg->pstPrivatePoolArgs->pPoolCfg = NULL;
        return APP_ERR_MALLOC_FAILED;
    }
    memset(pSensorCfg, 0, u8CamCnt * sizeof(SDK_HAL_SENSOR_CFG_S));

    for (i = 0; i < u8CamCnt; i++) {
        const COM_CFG_SENSOR_SINGLE_S *pstComCfgSensorSingle = &pstComCfgIni->stCamera[i];
        SDK_HAL_SENSOR_CFG_S *pDst = &pSensorCfg[i];
        /* ini nRawType is the RAW bit depth (8/10/12/14/16) and also the SDK_HAL_RAW_TYPE_E value;
         * the VIN pixel format is derived from the same bit depth. */
        const SDK_HAL_RAW_TYPE_E eRawType = (SDK_HAL_RAW_TYPE_E)pstComCfgSensorSingle->eRawType;
        /* The AX615 ISP rejects unpacked RAW10/12/14 in every normal pipe mode (the kernel's
         * ioc_vin_pipe_create returns AX_ERR_VIN_ILLEGAL_PARAM; unpacked is only valid in ISP bypass),
         * so the packed variants are selected there. AX650 consumes the unpacked formats. */
        const SDK_HAL_PIXEL_FORMAT_E ePixelFmt = (SDK_HAL_RAW_PACKING_PACKED == SDK_HAL_VIN_RAW_PACKING) ?
            ((SDK_HAL_RAW_TYPE_RAW8  == eRawType) ? SDK_HAL_PIXEL_FORMAT_BAYER_RAW_8BPP         :
             (SDK_HAL_RAW_TYPE_RAW12 == eRawType) ? SDK_HAL_PIXEL_FORMAT_BAYER_RAW_12BPP_PACKED :
             (SDK_HAL_RAW_TYPE_RAW14 == eRawType) ? SDK_HAL_PIXEL_FORMAT_BAYER_RAW_14BPP_PACKED :
             (SDK_HAL_RAW_TYPE_RAW16 == eRawType) ? SDK_HAL_PIXEL_FORMAT_BAYER_RAW_16BPP        :
                                                    SDK_HAL_PIXEL_FORMAT_BAYER_RAW_10BPP_PACKED) :
            ((SDK_HAL_RAW_TYPE_RAW8  == eRawType) ? SDK_HAL_PIXEL_FORMAT_BAYER_RAW_8BPP  :
             (SDK_HAL_RAW_TYPE_RAW12 == eRawType) ? SDK_HAL_PIXEL_FORMAT_BAYER_RAW_12BPP :
             (SDK_HAL_RAW_TYPE_RAW14 == eRawType) ? SDK_HAL_PIXEL_FORMAT_BAYER_RAW_14BPP :
             (SDK_HAL_RAW_TYPE_RAW16 == eRawType) ? SDK_HAL_PIXEL_FORMAT_BAYER_RAW_16BPP :
                                                    SDK_HAL_PIXEL_FORMAT_BAYER_RAW_10BPP);
        /* MIPI CSI Data Type must match the sensor's actual output bit depth. It used to be fixed
         * at RAW10, so RAW12/14 sensors were parsed with the wrong DT. */
        const APP_U32 u32ImgDt =
            (SDK_HAL_RAW_TYPE_RAW8  == eRawType) ? SDK_HAL_MIPI_CSI_DT_RAW8  :
            (SDK_HAL_RAW_TYPE_RAW12 == eRawType) ? SDK_HAL_MIPI_CSI_DT_RAW12 :
            (SDK_HAL_RAW_TYPE_RAW14 == eRawType) ? SDK_HAL_MIPI_CSI_DT_RAW14 :
                                        SDK_HAL_MIPI_CSI_DT_RAW10;


        /*---- stSensorAttr: sensor identity and imaging attributes ----*/
        /* Strings: sensor library name, object name, SDR/HDR tuning bin paths */
        com_cfg_strncpy(pDst->stSensorAttr.strSensorObj, sizeof(pDst->stSensorAttr.strSensorObj), pstComCfgSensorSingle->strSensorObj);
        com_cfg_strncpy(pDst->stSensorAttr.strSensorLib, sizeof(pDst->stSensorAttr.strSensorLib), pstComCfgSensorSingle->strSensorLib);
        com_cfg_strncpy(pDst->stSensorAttr.strSdrTuningBin, sizeof(pDst->stSensorAttr.strSdrTuningBin),
                        pstComCfgSensorSingle->strSdrTuningBin);
        com_cfg_strncpy(pDst->stSensorAttr.strHdrTuningBin, sizeof(pDst->stSensorAttr.strHdrTuningBin),
                        pstComCfgSensorSingle->strHdrTuningBin);
        /* Resolution and register set */
        pDst->stSensorAttr.u32Width        = pstComCfgSensorSingle->u32Width;
        pDst->stSensorAttr.u32Height       = pstComCfgSensorSingle->u32Height;
        pDst->stSensorAttr.u32SdrSettingIndex = pstComCfgSensorSingle->u32SdrSettingIndex;
        pDst->stSensorAttr.u32HdrSettingIndex = pstComCfgSensorSingle->u32HdrSettingIndex;
        /* eMasterSlaveSel follows the ini exactly; when sync_mode=2/3 com_cfg_loadIni()
         * has already validated that it must be AX_SNS_SYNC_SLAVE(3), so nothing is overridden here. */
        pDst->stSensorAttr.eMasterSlaveSel = pstComCfgSensorSingle->eMasterSlaveSel;
        pDst->eMirrorFlip                  = (SDK_HAL_SNS_MIRRORFLIP_E)pstComCfgSensorSingle->eMirrorFlip;
        /* I2C/SPI bus and MCLK */
        pDst->stSensorAttr.u32BusType      = pstComCfgSensorSingle->u32BusType;
        pDst->stSensorAttr.u32DevNode      = pstComCfgSensorSingle->u32DevNode;
        pDst->stSensorAttr.bDevNodeSet     = pstComCfgSensorSingle->bDevNodeSet;
        pDst->stSensorAttr.s32ResetGpio    = pstComCfgSensorSingle->s32ResetGpio;
        pDst->stSensorAttr.u32SnsClkIdx    = pstComCfgSensorSingle->u32SnsClkIdx;
        pDst->stSensorAttr.u32SnsClkRate   = pstComCfgSensorSingle->u32SnsClkRate;
        /* VIN mapping (MIPI RX, Dev, Pipe) */
        pDst->stSensorAttr.u32RxDev        = pstComCfgSensorSingle->u32RxDev;
        pDst->stSensorAttr.u32DevId        = pstComCfgSensorSingle->u32DevId;
        pDst->stSensorAttr.u32PipeId       = pstComCfgSensorSingle->u32PipeId;
        pDst->stSensorAttr.u32DependPipeId = pstComCfgSensorSingle->u32DependPipeId;
        pDst->stSensorAttr.eDependMode     = pstComCfgSensorSingle->eDependMode;
        pDst->stSensorAttr.u32I2cAddr      = pstComCfgSensorSingle->u32I2cAddr;
        /* SDK fixed defaults. In sync mode fps must match the trigger rate of ini sync_fps.
         * The sensor output always runs at the default frame rate: os08a20 only has 25/30/50/60fps register sets,
         * and passing a reduced multi-camera rate such as 10fps fails because the driver cannot find the setting.
         * Downstream IVPS/VENC are rate-limited separately from the sensor rate. */
        /* sync_fps is optional (only emitted for sync modes); without it the sensor falls back to the
         * L3 default fps, otherwise fFrameRate=0 reaches AX_ISP_SetSnsAttr and VIN never produces frames. */
        pDst->stSensorAttr.fFrameRate    = (APP_F32)MEDIA_CFG_SENSOR_FPS(pstComCfgIni);
        pDst->stSensorAttr.eSnsMode      = pstComCfgSensorSingle->eSnsMode;    /* From ini eSnsMode: 1=SDR, 2=HDR */
        /* The RAW bit depth comes from the ini, so the same firmware can support both RAW10 (sc450ai) and
         * RAW12 (os08a20) sensors. */
        pDst->stSensorAttr.eRawType      = eRawType;
        pDst->stSensorAttr.eBayerPattern = SDK_HAL_BAYER_RGGB;        /* RGGB */
        pDst->stSensorAttr.bTestPattern  = APP_FALSE;

        /*---- stMipiAttr: MIPI RX physical layer ----*/
        pDst->stMipiAttr.eInputMode   = pstComCfgSensorSingle->eInputMode;
        pDst->stMipiAttr.ePhyMode     = pstComCfgSensorSingle->ePhyMode;
        pDst->stMipiAttr.eLaneNum     = pstComCfgSensorSingle->eLaneNum;
        /* MIPI lane rate: the ini declares one rate per mode (sdrDataRate / hdrDataRate) and both
         * are passed through as-is. There is no "effective rate" cache: the mode-dependent value
         * is derived at every conversion by sdk_hal_sensor_cfg_to_ax_camera(), so the ini stays the
         * single source of truth. */
        pDst->stMipiAttr.u32SdrDataRate = pstComCfgSensorSingle->u32SdrDataRate;
        pDst->stMipiAttr.u32HdrDataRate = pstComCfgSensorSingle->u32HdrDataRate;
        memcpy(pDst->stMipiAttr.nDataLaneMap, pstComCfgSensorSingle->nDataLaneMap, sizeof(pstComCfgSensorSingle->nDataLaneMap));
        memcpy(pDst->stMipiAttr.nClkLane, pstComCfgSensorSingle->nClkLane, sizeof(pstComCfgSensorSingle->nClkLane));
        pDst->stMipiAttr.eLaneComboMode = (4 == pstComCfgSensorSingle->eLaneNum)? SDK_HAL_LANE_COMBO_MODE_0 : SDK_HAL_LANE_COMBO_MODE_1;  /* AX650 ignores this field: StartMipi is fixed to MODE_4 */

        /*---- stDevAttr: VIN Device ----*/
        /* The Dev/Pipe path is decided by the profile policy (see media_cfg_sensor_init()):
         * sync profiles use OFFLINE so RAW frames are handed to the common_cam RAW_DISP thread;
         * normal profiles use ONLINE pass-through. */
        pDst->stDevAttr.eDevMode       = eVinDevMode;
        pDst->stDevAttr.eSnsIntfType   = SDK_HAL_SNS_INTF_TYPE_MIPI_RAW;  /* MIPI_raw; the HAL switches to sub-LVDS from eInputMode */
        pDst->stDevAttr.u32StartX      = 0;
        pDst->stDevAttr.u32StartY      = 0;
        pDst->stDevAttr.u32Width       = pstComCfgSensorSingle->u32Width;
        pDst->stDevAttr.u32Height      = pstComCfgSensorSingle->u32Height;
        pDst->stDevAttr.ePixelFmt      = ePixelFmt;
        pDst->stDevAttr.enCompressMode = SDK_HAL_COMPRESS_MODE_NONE;        /* NONE */
        pDst->stDevAttr.u32ImgVc       = pstComCfgSensorSingle->u32ImgVc;        /* image VC */
        pDst->stDevAttr.u32ImgDt       = u32ImgDt;          /* image DT follows eRawType */

        pDst->stDevAttr.u32InfoVc      = pstComCfgSensorSingle->u32ImgVc;        /* info VC */
        pDst->stDevAttr.u32InfoDt      = 0;        /* info DT */
        pDst->stDevAttr.bSkipDevBindMipi = bSkipBind;
        pDst->stDevAttr.u32LineNum     = pstComCfgSensorSingle->u32LineNum;

        /*---- stPipeAttr: VIN Pipe ----*/
        /* MODE0 + USER is used for sync profiles (with OFFLINE, frames are sent by the RAW_DISP thread);
         * MODE1 + DEV is used for normal profiles (ONLINE pass-through). They must be used as a pair,
         * for example USER + MODE1 creates no frame transfer thread and the pipe receives no RAW. */
        pDst->stPipeAttr.ePipeWorkMode = eVinPipeMode;
        pDst->stPipeAttr.eFrameSrcType = eVinFrameSrc;
        pDst->stPipeAttr.bAiIspEnable  = pstComCfgSensorSingle->bAiIspEnable;
        pDst->stPipeAttr.u32Width      = pstComCfgSensorSingle->u32Width;
        pDst->stPipeAttr.u32Height     = pstComCfgSensorSingle->u32Height;
        pDst->stPipeAttr.ePixelFmt     = ePixelFmt;
        pDst->stPipeAttr.eBayerPattern = SDK_HAL_BAYER_RGGB;                        /* RGGB */
        pDst->stPipeAttr.enCompressMode = SDK_HAL_COMPRESS_MODE_AUTO;   /* resolved by sdk_hal_sensor */
        pDst->stPipeAttr.en3dnrCompressMode = pDst->stPipeAttr.enCompressMode;
        pDst->stPipeAttr.enAinrCompressMode = pDst->stPipeAttr.enCompressMode;


        /* === Single pipe / single VIN channel layout ==============================
         * Each camera has one pipe and one VIN channel (chn0, source resolution):
         *     chn0 source resolution -> IVPS grp(camera index), and IVPS fans out the main stream and grid tap.
         * The VIN channel cannot scale, so the source resolution is always used here.
         *
         * The queue depth follows how the channel is consumed, not the platform:
         *   - Linked to IVPS: the frame is handed over as it is produced, so the channel must not
         *     queue. The vendor app leaves it at 0; with 1 the channel keeps one frame stashed
         *     that nobody pops, which shows up as OutFrmDrop=N-1 / OutBufCnt=1 on every frame and
         *     permanently ties up one source pool block - measured on a test board.
         *   - Stereo eye: it has no Link at all (media_cfg_link_init skips it) because
         *     media_stereo.c pulls its frames with AX_VIN_GetYuvFrame, so the channel needs a
         *     queue or every fetch returns AX_ERR_VIN_RES_EMPTY (0x80110127). Measured on AX650:
         *     depth 0 gave the stereo worker processed=0 timeout=217, depth 2 processes normally.
         * ======================================================================== */
        {
            const APP_BOOL bStereoCam = com_cfg_is_stereo_cam(pstComCfgIni, i);
            SDK_HAL_VIN_CHN_ATTR_S *pc = pDst->astChnAttr[0];

            pDst->u32PipeNum    = 1;
            /* One VIN channel per pipe (chn0, source resolution); IVPS fans out from there. */
            pDst->au32ChnNum[0] = 1u;


            pc[0].bEnable          = APP_TRUE;
            pc[0].u32Width         = pstComCfgSensorSingle->u32Width;
            pc[0].u32Height        = pstComCfgSensorSingle->u32Height;
            pc[0].ePixelFmt        = SDK_HAL_PIXEL_FORMAT_YUV420_SEMIPLANAR;
            /* Keep the VIN chn0 YUV compressed (matches the source pool layout in media_cfg_mem_init). */
            pc[0].enCompressMode   = SDK_HAL_COMPRESS_MODE_AUTO;   /* resolved by sdk_hal_sensor */
            pc[0].u32CompressLevel = 0;
            pc[0].u32Depth         = bStereoCam ? SDK_HAL_VIN_CHN_DEPTH_USER
                                                : SDK_HAL_VIN_CHN_DEPTH_LINKED;

        }
    }

    /* Pack the sensor configuration array into SDK_HAL_SENSOR_INIT_ARGS_S */
    pSensorArgs = (SDK_HAL_SENSOR_INIT_ARGS_S *)malloc(sizeof(SDK_HAL_SENSOR_INIT_ARGS_S));
    if (!pSensorArgs) {
        free(pSensorCfg);
        free(pPrivatePool);
        pstMediaCfg->pstPrivatePoolArgs->u8PoolCfgCnt = 0;
        pstMediaCfg->pstPrivatePoolArgs->pPoolCfg = NULL;
        return APP_ERR_MALLOC_FAILED;
    }
    memset(pSensorArgs, 0, sizeof(SDK_HAL_SENSOR_INIT_ARGS_S));
    pSensorArgs->u8CamNum       = u8CamCnt;         /* Total sensor count */
    pSensorArgs->pstSensorCfg   = pSensorCfg;        /* Sensor configuration table */
    pSensorArgs->s32LoadRawMode = 0;                 /* 0: stream from the sensor in real time, no loadraw */
    pSensorArgs->s32SyncMode    = pstComCfgIni->s32SyncMode; /* Sync source started by sdk_hal_sensor_init */
    pSensorArgs->u32SyncFps     = pstComCfgIni->u32SyncFps;
    pSensorArgs->bExtFrameTrigger = pstComCfgIni->stWirelessSync.bEnable; /* external frame trigger when [wireless_sync] enable=1 */
    pSensorArgs->bSerdesEnable  = bSerdes;           /* Group open through the shared SerDes RX */
    pSensorArgs->u8SerdesBus    = pstMediaCfg->pstSerdes ? pstMediaCfg->pstSerdes->u8SerdesBus : 0;

    pstMediaCfg->pstSensorArgs = pSensorArgs;
    APP_LOG("Sensor config allocated: %u entries", u8CamCnt);
    return APP_SUCCESS;
}
/**
 * @brief   Build the Group Setup parameters from the IVPS channel table.
 *
 * Derives the group count and the channel parameters of each group automatically.
 * Originally in media_cfg_ivps_utils.c, now merged into this file as a static function.
 *
 * @param[in]  pIvpsChn     IVPS channel configuration table; input.
 * @param[out] ppIvpsArgs   Built IVPS Setup parameters; output (not allocated on failure).
 * @param[in]  pstComCfgIni INI configuration (per-camera source resolution and LDC switch); input.
 *
 * @return  APP_SUCCESS on success; APP_ERR_POINTER_INVALID / APP_ERR_INVALID_PARAM /
 *          APP_ERR_MALLOC_FAILED on failure.
 *
 * @note    Channel numbers within a group must be contiguous and start at 0, the filter table is stored at offset chn+1,
 *          and index 0 is reserved for the group root filter; validation failures go through INVALID_CFG for a common release.
 * @note    This function only reads pIvpsChn and does not modify the caller channel table.
 */
static APP_S32 media_cfg_ivps_build_args(const MEIDA_CFG_IVPS_CHN_CFG_S *pIvpsChn,
                                          SDK_HAL_IVPS_SETUP_ARGS_S **ppIvpsArgs,
                                          const COM_CFG_INI_S *pstComCfgIni)
{
    APP_U8 au8GrpChnCnt[SDK_HAL_IVPS_MAX_GRP_NUM] = {0};
    APP_U8 au8GrpOrder[SDK_HAL_IVPS_MAX_GRP_NUM]  = {0};
    APP_U8 u8GrpNum = 0;
    APP_U8 u8CamCnt = 0;
    SDK_HAL_IVPS_SETUP_ARGS_S *pIvpsArgs = NULL;

    SAMPLE_CHECK((!pIvpsChn), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!ppIvpsArgs), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstComCfgIni), APP_ERR_POINTER_INVALID);

    u8CamCnt = pstComCfgIni->u8CamCnt;

    *ppIvpsArgs = NULL;

    for (APP_U32 i = 0; i < MEDIA_IVPS_CHN_NUM; i++) {
        const MEIDA_CFG_IVPS_FILTER_CFG_S *pFilter0 = &pIvpsChn[i].stIvpsFilter[0];
        APP_S32 s32Grp = pFilter0->s32IvpsGrp;
        APP_S32 s32Chn = pFilter0->s32IvpsChn;

        if (!pFilter0->bChnEnable) continue;
        SAMPLE_CHECK((s32Grp < 0 || s32Grp >= SDK_HAL_IVPS_MAX_GRP_NUM), APP_ERR_INVALID_PARAM);
        SAMPLE_CHECK((s32Chn < 0 || s32Chn >= SDK_HAL_IVPS_MAX_OUTCHN_NUM), APP_ERR_INVALID_PARAM);

        if (0 == au8GrpChnCnt[s32Grp]) {
            au8GrpOrder[u8GrpNum++] = (APP_U8)s32Grp;
        }
        au8GrpChnCnt[s32Grp]++;
    }
    /* No group can be built without an enabled channel: the pure stereo case returns an empty configuration from media_cfg_ivps_init. */
    SAMPLE_CHECK((0 == u8GrpNum), APP_ERR_INVALID_PARAM);

    pIvpsArgs = (SDK_HAL_IVPS_SETUP_ARGS_S*)malloc(sizeof(SDK_HAL_IVPS_SETUP_ARGS_S));
    SAMPLE_CHECK((!pIvpsArgs), APP_ERR_MALLOC_FAILED);
    memset(pIvpsArgs, 0, sizeof(SDK_HAL_IVPS_SETUP_ARGS_S));

    pIvpsArgs->u8GrpNum = u8GrpNum;
    pIvpsArgs->pstSdkHalIvpsGrp = (SDK_HAL_IVPS_GRP_CFG_S*)malloc(sizeof(SDK_HAL_IVPS_GRP_CFG_S) * u8GrpNum);
    if (!pIvpsArgs->pstSdkHalIvpsGrp) {
        free(pIvpsArgs);
        return APP_ERR_MALLOC_FAILED;
    }
    memset(pIvpsArgs->pstSdkHalIvpsGrp, 0, sizeof(SDK_HAL_IVPS_GRP_CFG_S) * u8GrpNum);

    for (APP_U8 u8GrpIdx = 0; u8GrpIdx < u8GrpNum; u8GrpIdx++) {
        APP_S32 s32GrpId = au8GrpOrder[u8GrpIdx];
        SDK_HAL_IVPS_GRP_CFG_S *pIvpsGrp = &pIvpsArgs->pstSdkHalIvpsGrp[u8GrpIdx];

        pIvpsGrp->s32IvpsGrp    = s32GrpId;
        pIvpsGrp->bGrpEnable    = APP_TRUE;
        pIvpsGrp->u32IvpsChnNum = au8GrpChnCnt[s32GrpId];
        /* The IVPS group input rate must match what the VIN delivers: the sensor runs at the ini
         * sync_fps (the same value applied to the sensor attribute), or the platform default when
         * sync_fps is unset (then the L3 sensor default applies). Hardcoding 30fps declared a 30fps
         * source for a 60fps sensor (for example IMX273@60), which rate-limited every downstream
         * channel to half rate. Existing role-driven INIs all use sync_fps=30, so their behaviour is unchanged. */
        pIvpsGrp->u32SrcFps     = MEDIA_CFG_SENSOR_FPS(pstComCfgIni);


        /* Group input geometry = size of the VIN channel feeding the group. LDC needs it because GDC cannot scale:
         * the root filter remaps at the input resolution and the channel filters still handle all scaling.
         * (Historical note: earlier versions had 3 groups per camera and selected the VIN channel with group%3 -- 0/1 used full resolution
         *   and 2 used sub resolution; now there is one group per sensor and the group number is the camera index.) */
        {
            /* Group input = the sensor feeding this group. In the legacy role-driven layout the
             * group number is the camera index; in the data-driven layout the [pathN] entries map
             * each group to an explicit sensor index (s32Sensor), so resolve it from stPath[] here. */
            APP_U32 u32CamIdx = (APP_U32)s32GrpId;

            if (pstComCfgIni->u32PathCnt > 0) {
                APP_S32 s32Sensor = -1;
                for (APP_U32 i = 0; i < pstComCfgIni->u32PathCnt; i++) {
                    if (pstComCfgIni->stPath[i].s32IvpsGrp == s32GrpId) {
                        s32Sensor = pstComCfgIni->stPath[i].s32Sensor;
                        break;
                    }
                }
                if (s32Sensor < 0 || s32Sensor >= (APP_S32)u8CamCnt) {
                    goto INVALID_CFG;
                }
                u32CamIdx = (APP_U32)s32Sensor;
            }

            if (u32CamIdx >= u8CamCnt) {
                goto INVALID_CFG;
            }
            pIvpsGrp->u32SrcWidth  = pstComCfgIni->stCamera[u32CamIdx].u32Width;
            pIvpsGrp->u32SrcHeight = pstComCfgIni->stCamera[u32CamIdx].u32Height;
            pIvpsGrp->bGrpLdc      = pstComCfgIni->stCamera[u32CamIdx].bLdcEnable;
            if (pIvpsGrp->bGrpLdc) {
                /* Fixed LDC tuning, not exposed to the ini: change here and rebuild. Keep the
                 * aspect ratio and only use XY_RATIO=15 (about 13% horizontal / 14% vertical
                 * crop), otherwise DISTORTION_RATIO=500 pulls edge samples outside the source
                 * and leaves black borders. Center offset 0 (no optical-axis eccentricity),
                 * spread off. GDC costs ~12.5ms per 4K frame: one main group is ~77% load at
                 * 30fps, all three groups per camera ~173% and the main stream drops to ~17.6fps. */
                pIvpsGrp->stGrpLdc.bAspect          = APP_TRUE;  /* keep aspect, XY_RATIO only */
                pIvpsGrp->stGrpLdc.nXRatio          = 100;       /* X/Y unused while bAspect=1 */
                pIvpsGrp->stGrpLdc.nYRatio          = 100;
                pIvpsGrp->stGrpLdc.nXYRatio         = 15;
                pIvpsGrp->stGrpLdc.nCenterXOffset   = 0;
                pIvpsGrp->stGrpLdc.nCenterYOffset   = 0;
                pIvpsGrp->stGrpLdc.nDistortionRatio = 500;       /* >0 barrel, <0 pincushion */
                pIvpsGrp->stGrpLdc.s8SpreadCoef     = 0;         /* spread off */
            }
        }

        for (APP_U32 i = 0; i < MEDIA_IVPS_CHN_NUM; i++) {
            const MEIDA_CFG_IVPS_FILTER_CFG_S *pFilter0 = &pIvpsChn[i].stIvpsFilter[0];
            APP_S32 s32Chn = pFilter0->s32IvpsChn;
            APP_U32 u32PipeIdx = (APP_U32)s32Chn + 1;

            if (!pFilter0->bChnEnable) continue;
            if (pFilter0->s32IvpsGrp != s32GrpId) continue;

            /* Non-linked taps get depth 1: each unit occupies a whole VB frame,
             * and software consumers (SKEL / IVES / grid composer) take them promptly.
             * The depths are platform defaults: on the ADV-based IVPS a VENC-linked channel
             * needs a non-zero out-fifo as well, otherwise its SCL task never completes. */
            pIvpsGrp->u8OutFifoDepth[s32Chn] = (APP_TRUE == pFilter0->bLinked) ?
                                               SDK_HAL_IVPS_FIFO_DEPTH_LINKED : SDK_HAL_IVPS_FIFO_DEPTH_UNLINKED;

            pIvpsGrp->tSdkHalIvpsFilter[u32PipeIdx][0].s32IvpsChn      = pFilter0->s32IvpsChn;
            pIvpsGrp->tSdkHalIvpsFilter[u32PipeIdx][0].u32Width        = pFilter0->u32Width;
            pIvpsGrp->tSdkHalIvpsFilter[u32PipeIdx][0].u32Height       = pFilter0->u32Height;
            pIvpsGrp->tSdkHalIvpsFilter[u32PipeIdx][0].u32DstFps       = pFilter0->u32DstFps;
            pIvpsGrp->tSdkHalIvpsFilter[u32PipeIdx][0].bCascadePrevChn = pFilter0->bCascadePrevChn;
            pIvpsGrp->tSdkHalIvpsFilter[u32PipeIdx][0].bInplace        = pFilter0->bInplace;
            pIvpsGrp->tSdkHalIvpsFilter[u32PipeIdx][0].bVgpEngine      = pFilter0->bVgpEngine;
            pIvpsGrp->tSdkHalIvpsFilter[u32PipeIdx][0].eFbcPolicy      = pFilter0->eFbcPolicy;
            pIvpsGrp->tSdkHalIvpsFilter[u32PipeIdx][0].eSclType        = pFilter0->eSclType;

            {
                const MEIDA_CFG_IVPS_FILTER_CFG_S *pFilter1 = &pIvpsChn[i].stIvpsFilter[1];
                /* The second filter is considered valid when width and height are non-zero; when unconfigured the whole entry stays zero. */
                if (pFilter1->u32Width != 0 && pFilter1->u32Height != 0) {
                    pIvpsGrp->tSdkHalIvpsFilter[u32PipeIdx][1].s32IvpsChn      = pFilter1->s32IvpsChn;
                    pIvpsGrp->tSdkHalIvpsFilter[u32PipeIdx][1].u32Width        = pFilter1->u32Width;
                    pIvpsGrp->tSdkHalIvpsFilter[u32PipeIdx][1].u32Height       = pFilter1->u32Height;
                    pIvpsGrp->tSdkHalIvpsFilter[u32PipeIdx][1].u32DstFps       = pFilter1->u32DstFps;
                    pIvpsGrp->tSdkHalIvpsFilter[u32PipeIdx][1].bCascadePrevChn = pFilter1->bCascadePrevChn;
                    pIvpsGrp->tSdkHalIvpsFilter[u32PipeIdx][1].bInplace        = pFilter1->bInplace;
                    pIvpsGrp->tSdkHalIvpsFilter[u32PipeIdx][1].bVgpEngine      = pFilter1->bVgpEngine;
                    pIvpsGrp->tSdkHalIvpsFilter[u32PipeIdx][1].eFbcPolicy      = pFilter1->eFbcPolicy;
                    pIvpsGrp->tSdkHalIvpsFilter[u32PipeIdx][1].eSclType        = pFilter1->eSclType;
                }
            }
        }

        /* Per-channel self-check: the channel number must match the table position and width/height/frame rate must be non-zero;
         * cascaded channels also require the previous filter to be configured, otherwise the SDK silently drops frames. */
        for (APP_U32 chnIdx = 0; chnIdx < pIvpsGrp->u32IvpsChnNum; chnIdx++) {
            const SDK_HAL_IVPS_FILTER_CFG_S *pFilter = &pIvpsGrp->tSdkHalIvpsFilter[chnIdx + 1][0];
            if (pFilter->s32IvpsChn != (APP_S32)chnIdx ||
                pFilter->u32Width == 0 || pFilter->u32Height == 0 || pFilter->u32DstFps == 0) {
                goto INVALID_CFG;
            }
            if (pFilter->bCascadePrevChn) {
                const SDK_HAL_IVPS_FILTER_CFG_S *pPrevFilter = NULL;
                if (0 == chnIdx) goto INVALID_CFG;
                pPrevFilter = &pIvpsGrp->tSdkHalIvpsFilter[chnIdx][0];
                if (pPrevFilter->u32Width == 0 || pPrevFilter->u32Height == 0 || pPrevFilter->u32DstFps == 0) {
                    goto INVALID_CFG;
                }
            }
        }

        /* The root filter (index 0) takes the size of channel 0 as the group input geometry baseline. */
        pIvpsGrp->tSdkHalIvpsFilter[0][0].u32Width  = pIvpsGrp->tSdkHalIvpsFilter[1][0].u32Width;
        pIvpsGrp->tSdkHalIvpsFilter[0][0].u32Height = pIvpsGrp->tSdkHalIvpsFilter[1][0].u32Height;
    }

    *ppIvpsArgs = pIvpsArgs;
    return APP_SUCCESS;

INVALID_CFG:
    /* Common exit: the group table and the parameter structure must be freed together, otherwise the failure path leaks memory. */
    free(pIvpsArgs->pstSdkHalIvpsGrp);
    free(pIvpsArgs);
    return APP_ERR_INVALID_PARAM;
}


/**
 * @brief   IVPS channel configuration + Group Setup parameter initialization.
 *
 * One group per sensor: chn0 main stream (linked to VENC), followed by the optional grid tap,
 * SKEL tap and IVES tap (all not linked, numbered contiguously).
 *
 * @param   pstComCfgIni  [in]  INI configuration context
 * @param   pstMediaCfg   [out] Media configuration structure pointer
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note    The tile size is derived here from the capture aspect ratio, and downstream grid parameters must match it.
 * @note    When all cameras are stereo eyes there is no multimedia pipeline, but an empty configuration is still returned
 *          so sdk_hal_ivps_setup creates a handle (the grid composition is attached to that handle).
 */
/**
 * @brief   Data-driven IVPS channel assembly: one [pathN] entry == one IVPS output channel.
 *
 * The data-driven counterpart of the role-driven media_cfg_ivps_init(). When [pathN] sections are
 * present (u32PathCnt > 0), channels are assembled directly from stPath[]: each path maps to one
 * IVPS output channel whose consumer is selected by eFunc. The VGP overlay stage (filter 1) is
 * engaged only when the path requests OSD / VGP / in-place output and is not channel 0 (channel 0
 * draws OSD on the VPP directly, so its overlay requests need no VGP stage).
 *
 * @param   pstComCfgIni  [in]  INI configuration context
 * @param   pstMediaCfg   [out] media configuration struct pointer
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 */
static APP_S32 media_cfg_ivps_init_paths(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    const APP_U32 u32PathCnt = pstComCfgIni->u32PathCnt;
    MEIDA_CFG_IVPS_CHN_CFG_S *pIvpsChn = NULL;
    SDK_HAL_IVPS_SETUP_ARGS_S *pIvpsArgs = NULL;
    APP_S32 s32Ret = APP_SUCCESS;
    APP_U32 i = 0;

    SAMPLE_CHECK((u32PathCnt > MEDIA_IVPS_CHN_NUM), APP_ERR_INVALID_PARAM);

    pIvpsChn = (MEIDA_CFG_IVPS_CHN_CFG_S *)calloc(MEDIA_IVPS_CHN_NUM, sizeof(*pIvpsChn));
    SAMPLE_CHECK((!pIvpsChn), APP_ERR_MALLOC_FAILED);

    for (i = 0; i < u32PathCnt; i++) {
        const COM_CFG_PATH_S *pPath = &pstComCfgIni->stPath[i];
        MEIDA_CFG_IVPS_FILTER_CFG_S *pFilter0 = &pIvpsChn[i].stIvpsFilter[0];
        MEIDA_CFG_IVPS_FILTER_CFG_S *pFilter1 = &pIvpsChn[i].stIvpsFilter[1];

        pFilter0->s32IvpsGrp       = pPath->s32IvpsGrp;
        pFilter0->s32IvpsChn       = pPath->s32IvpsChn;
        pFilter0->s32FilterId      = 0;
        pFilter0->bChnEnable       = APP_TRUE;
        pFilter0->u32Width         = pPath->u32Width;
        pFilter0->u32Height        = pPath->u32Height;
        pFilter0->u32DstFps        = pPath->u32Fps;
        pFilter0->bLinked          = pPath->bLink ? APP_TRUE : APP_FALSE;
        pFilter0->bCascadePrevChn  = pPath->bCascade ? APP_TRUE : APP_FALSE;
        pFilter0->eSclType         = (SDK_HAL_IVPS_SCL_TYPE_E)pPath->nSclType;
        pFilter0->bVgpEngine       = APP_FALSE;
        pFilter0->bInplace         = APP_FALSE;
        pFilter0->eFbcPolicy       = pPath->bFbc ? SDK_HAL_FBC_POLICY_ON : SDK_HAL_FBC_POLICY_OFF;
        /* The MJPEG encoder cannot decode an FBC-compressed input frame: on AX650 such a channel
         * never gets a frame and its GetStream loop times out. Drop fbc for JPEG paths on platforms
         * whose encoder has no FBC input support. */
        if (2 == pPath->nCodec && (SDK_HAL_FBC_POLICY_ON == pFilter0->eFbcPolicy) &&
            !(SDK_HAL_FBC_ALLOWED == SDK_HAL_VENC_JPEG_FBC_MODE)) {
            APP_LOG("path[%u]: JPEG encoder has no FBC input, fbc forced to 0", i);
            pFilter0->eFbcPolicy = SDK_HAL_FBC_POLICY_OFF;
        }

        if (COM_CFG_PATH_FUNC_VENC == pPath->eFunc) {
            pFilter0->eFunc = (2 == pPath->nCodec) ? MEIDA_IVPS_CHN_FUNC_JPEG
                             : (0 == pPath->s32IvpsChn) ? MEIDA_IVPS_CHN_FUNC_VENC_MAIN
                                                        : MEIDA_IVPS_CHN_FUNC_VENC_SUB;
        } else if (COM_CFG_PATH_FUNC_SKEL == pPath->eFunc) {
            pFilter0->eFunc = MEIDA_IVPS_CHN_FUNC_SKEL;
        } else if (COM_CFG_PATH_FUNC_IVES == pPath->eFunc) {
            pFilter0->eFunc = MEIDA_IVPS_CHN_FUNC_IVES;
        } else {
            /* STITCH_SRC and USER taps feed the software canvas / application directly and are not
             * consumed by the SDK, so they reuse the generic sub-stream channel purpose. */
            pFilter0->eFunc = MEIDA_IVPS_CHN_FUNC_VENC_SUB2;
        }

        /* VGP is an overlay engine, never the main scaler: it can only be engaged as the second
         * filter of a channel, after the SCL/VPP stage. chn0 draws OSD on the VPP, so its overlay
         * requests do not need a VGP stage. */
        if ((pPath->bOsd || pPath->bVgp || pPath->bInplace) && 0 != pPath->s32IvpsChn) {
            *pFilter1 = *pFilter0;
            pFilter1->s32FilterId      = 1;
            pFilter1->bVgpEngine       = APP_TRUE;
            pFilter1->bCascadePrevChn  = APP_FALSE;
            pFilter1->bInplace         = pPath->bInplace ? APP_TRUE : APP_FALSE;
            pFilter1->bChnEnable       = APP_TRUE;
            /* In-place output and FBC normally exclude each other: the filter writes back to its
             * own source frame. The AX615 vendor pipeline nevertheless ran in-place overlays on
             * top of compressed frames for every encoder channel, so the restriction is lifted
             * where the platform confirms it (PLAT_IVPS_FBC_WITH_INPLACE). */
            if (pFilter1->bInplace && !PLAT_IVPS_FBC_WITH_INPLACE) {
                pFilter0->eFbcPolicy = SDK_HAL_FBC_POLICY_OFF;
                pFilter1->eFbcPolicy = SDK_HAL_FBC_POLICY_OFF;
            }
        }
    }

    pstMediaCfg->stOutput.u32IvpsChnCnt = u32PathCnt;

    s32Ret = media_cfg_ivps_build_args(pIvpsChn, &pIvpsArgs, pstComCfgIni);
    if (APP_SUCCESS != s32Ret) {
        free(pIvpsChn);
        return s32Ret;
    }

    pstMediaCfg->pIvpsChnCfg = pIvpsChn;
    pstMediaCfg->pstIvpsArgs = pIvpsArgs;
    APP_LOG("front_ppl IVPS (data-driven): %u paths over %u groups", u32PathCnt, pIvpsArgs->u8GrpNum);
    return APP_SUCCESS;
}


/**
 * @brief Legacy per-channel [EncodeChnN] role-driven IVPS layout (AX615 compatibility).
 *
 * Rebuilds the original AX615 channel plan so existing INIs and UTs keep working:
 *   grp0 chn0: main stream (cam0)      -> VENC chn0
 *   grp0 chn1: JPEG snapshot (cam0)    -> VENC chn1
 *   grp0 chn2: sub stream 720x576      -> VENC chn2
 *   grp0 chn3/4: SKEL / IVES taps
 *   grp1 chn0: main stream (cam1)      -> VENC chn3
 *   grp1 chn1/2: SKEL / IVES taps
 */
static APP_S32 media_cfg_ivps_init_legacy(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    MEIDA_CFG_IVPS_CHN_CFG_S *pIvpsChn = NULL;
    SDK_HAL_IVPS_SETUP_ARGS_S *pIvpsArgs = NULL;
    const APP_U32 u32Fps = MEDIA_CFG_SENSOR_FPS(pstComCfgIni);
    APP_U32 idx = 0;
    APP_U32 cam;
    APP_S32 s32Ret;

    if (pstComCfgIni->u8CamCnt > 2) {
        APP_LOG_ERR("legacy [EncodeChnN] layout supports at most 2 sensors");
        return APP_ERR_INVALID_PARAM;
    }

    pIvpsChn = (MEIDA_CFG_IVPS_CHN_CFG_S *)calloc(MEDIA_IVPS_CHN_NUM, sizeof(*pIvpsChn));
    SAMPLE_CHECK((!pIvpsChn), APP_ERR_MALLOC_FAILED);
    pstMediaCfg->stOutput.u32IvpsChnCnt = 0;

    for (cam = 0; cam < pstComCfgIni->u8CamCnt; cam++) {
        const APP_U32 g       = cam;
        const APP_U32 u32CamW = pstComCfgIni->stCamera[cam].u32Width;
        const APP_U32 u32CamH = pstComCfgIni->stCamera[cam].u32Height;
        APP_U32 u32Chn = 0;
        MEIDA_CFG_IVPS_FILTER_CFG_S *pF0;
        MEIDA_CFG_IVPS_FILTER_CFG_S *pF1;

        if (com_cfg_is_stereo_cam(pstComCfgIni, cam)) {
            continue;
        }

        /* chn0: main stream (cam0 -> VENC chn0, cam1 -> VENC chn3) */
        pF0 = &pIvpsChn[idx].stIvpsFilter[0];
        pF0->s32IvpsGrp  = (APP_S32)g;
        pF0->s32IvpsChn  = (APP_S32)u32Chn;
        pF0->bChnEnable  = APP_TRUE;
        pF0->eFunc       = MEIDA_IVPS_CHN_FUNC_VENC_MAIN;
        pF0->u32Width    = u32CamW;
        pF0->u32Height   = u32CamH;
        pF0->u32DstFps   = u32Fps;
        pF0->bLinked     = APP_TRUE;
        pF0->eFbcPolicy  = SDK_HAL_FBC_POLICY_AUTO;
        u32Chn++;
        idx++;

        if (0 == cam) {
            /* chn1: JPEG snapshot channel */
            pF0 = &pIvpsChn[idx].stIvpsFilter[0];
            pF1 = &pIvpsChn[idx].stIvpsFilter[1];
            pF0->s32IvpsGrp      = (APP_S32)g;
            pF0->s32IvpsChn      = (APP_S32)u32Chn;
            pF0->bChnEnable      = APP_TRUE;
            pF0->eFunc           = MEIDA_IVPS_CHN_FUNC_JPEG;
            pF0->u32Width        = u32CamW;
            pF0->u32Height       = u32CamH;
            pF0->u32DstFps       = 1;
            pF0->bLinked         = APP_TRUE;
            pF0->bCascadePrevChn = APP_TRUE;
            pF0->bVgpEngine      = APP_FALSE;
            pF0->bInplace        = APP_FALSE;
            pF0->eFbcPolicy      = SDK_HAL_FBC_POLICY_AUTO;
            *pF1 = *pF0;
            pF1->s32FilterId     = 1;
            pF1->bVgpEngine      = APP_TRUE;
            pF1->bCascadePrevChn = APP_FALSE;
            pF1->bInplace        = APP_TRUE;
            if (pF1->bInplace && !PLAT_IVPS_FBC_WITH_INPLACE) {
                pF0->eFbcPolicy = SDK_HAL_FBC_POLICY_OFF;
                pF1->eFbcPolicy = SDK_HAL_FBC_POLICY_OFF;
            }
            u32Chn++;
            idx++;

            /* chn2: sub stream 720x576 */
            pF0 = &pIvpsChn[idx].stIvpsFilter[0];
            pF1 = &pIvpsChn[idx].stIvpsFilter[1];
            pF0->s32IvpsGrp      = (APP_S32)g;
            pF0->s32IvpsChn      = (APP_S32)u32Chn;
            pF0->bChnEnable      = APP_TRUE;
            pF0->eFunc           = MEIDA_IVPS_CHN_FUNC_VENC_SUB;
            pF0->u32Width        = 720;
            pF0->u32Height       = 576;
            pF0->u32DstFps       = u32Fps;
            pF0->bLinked         = APP_TRUE;
            pF0->bCascadePrevChn = APP_FALSE;
            pF0->eFbcPolicy      = SDK_HAL_FBC_POLICY_AUTO;
            *pF1 = *pF0;
            pF1->s32FilterId     = 1;
            pF1->bVgpEngine      = APP_TRUE;
            pF1->bCascadePrevChn = APP_FALSE;
            pF1->bInplace        = APP_TRUE;
            if (pF1->bInplace && !PLAT_IVPS_FBC_WITH_INPLACE) {
                pF0->eFbcPolicy = SDK_HAL_FBC_POLICY_OFF;
                pF1->eFbcPolicy = SDK_HAL_FBC_POLICY_OFF;
            }
            u32Chn++;
            idx++;
        }

        if (pstComCfgIni->bSkelEnable) {
            APP_U32 u32SkelW = MEDIA_SKEL_CHN_WIDTH;
            APP_U32 u32SkelH = MEDIA_SKEL_CHN_HEIGHT;

            if (u32CamW > 0 && u32CamH > 0) {
                if ((APP_U64)u32CamW * MEDIA_SKEL_CHN_HEIGHT > (APP_U64)u32CamH * MEDIA_SKEL_CHN_WIDTH) {
                    u32SkelW = MEDIA_SKEL_CHN_WIDTH;
                    u32SkelH = (APP_U32)(((APP_U64)u32CamH * MEDIA_SKEL_CHN_WIDTH) / u32CamW);
                } else {
                    u32SkelH = MEDIA_SKEL_CHN_HEIGHT;
                    u32SkelW = (APP_U32)(((APP_U64)u32CamW * MEDIA_SKEL_CHN_HEIGHT) / u32CamH);
                }
                u32SkelW &= ~1u;
                u32SkelH &= ~1u;
                if (0 == u32SkelW) { u32SkelW = 2u; }
                if (0 == u32SkelH) { u32SkelH = 2u; }
            }
            pF0 = &pIvpsChn[idx].stIvpsFilter[0];
            pF0->s32IvpsGrp = (APP_S32)g;
            pF0->s32IvpsChn = (APP_S32)u32Chn;
            pF0->bChnEnable = APP_TRUE;
            pF0->eFunc      = MEIDA_IVPS_CHN_FUNC_SKEL;
            pF0->u32Width   = u32SkelW;
            pF0->u32Height  = u32SkelH;
            pF0->u32DstFps  = MEDIA_SKEL_CHN_FPS;
            pF0->bLinked    = APP_FALSE;
            pF0->eFbcPolicy = SDK_HAL_FBC_POLICY_OFF;
            u32Chn++;
            idx++;
        }

        if (pstComCfgIni->bIvesEnable && cam < APP_MD_CHN_NUM) {
            pF0 = &pIvpsChn[idx].stIvpsFilter[0];
            pF0->s32IvpsGrp = (APP_S32)g;
            pF0->s32IvpsChn = (APP_S32)u32Chn;
            pF0->bChnEnable = APP_TRUE;
            pF0->eFunc      = MEIDA_IVPS_CHN_FUNC_IVES;
            pF0->u32Width   = 640;
            pF0->u32Height  = 360;
            pF0->u32DstFps  = MEDIA_IVES_CHN_FPS;
            pF0->bLinked    = APP_FALSE;
            pF0->eFbcPolicy = SDK_HAL_FBC_POLICY_OFF;
            idx++;
        }
    }
    pstMediaCfg->stOutput.u32IvpsChnCnt = idx;

    if (0 == idx) {
        free(pIvpsChn);
        pIvpsArgs = (SDK_HAL_IVPS_SETUP_ARGS_S *)calloc(1, sizeof(*pIvpsArgs));
        SAMPLE_CHECK((!pIvpsArgs), APP_ERR_MALLOC_FAILED);
        pIvpsArgs->u8GrpNum = 0;
        pIvpsArgs->pstSdkHalIvpsGrp = NULL;
        pstMediaCfg->pIvpsChnCfg = NULL;
        pstMediaCfg->pstIvpsArgs = pIvpsArgs;
        return APP_SUCCESS;
    }

    s32Ret = media_cfg_ivps_build_args(pIvpsChn, &pIvpsArgs, pstComCfgIni);
    if (APP_SUCCESS != s32Ret) { free(pIvpsChn); return s32Ret; }
    pstMediaCfg->pIvpsChnCfg = pIvpsChn;
    pstMediaCfg->pstIvpsArgs = pIvpsArgs;
    APP_LOG("front_ppl IVPS (legacy EncodeChn layout): %u channel entries over %u groups",
            idx, pIvpsArgs->u8GrpNum);
    return APP_SUCCESS;
}

static APP_S32 media_cfg_ivps_init(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    /* Data-driven mode: when [pathN] sections are present, assemble IVPS channels directly from
     * stPath[] instead of the legacy role-driven flags below. */
    if (pstComCfgIni->u32PathCnt > 0) {
        return media_cfg_ivps_init_paths(pstComCfgIni, pstMediaCfg);
    }
    if (pstComCfgIni->bLegacyEncodeChn) {
        return media_cfg_ivps_init_legacy(pstComCfgIni, pstMediaCfg);
    }

    APP_U32 u32SrcW = 0;
    APP_U32 u32SrcH = 0;
    APP_U32 u32TileW = 0;
    APP_U32 u32TileH = 0;
    MEIDA_CFG_IVPS_CHN_CFG_S *pIvpsChn = NULL;
    SDK_HAL_IVPS_SETUP_ARGS_S *pIvpsArgs = NULL;
    APP_U32 cam, idx = 0;
    APP_S32 s32Ret;

    com_cfg_query_gride_src_size(pstComCfgIni, &u32SrcW, &u32SrcH);
    SAMPLE_CHECK((0 == u32SrcW || 0 == u32SrcH), APP_ERR_INVALID_PARAM);
    /* The AVS tap is scaled to the tile size by the VPP here, so the composer only copies tiles;
     * if TDP had to scale 1080p, each composed frame would take about 6ms and push VENC[N] below
     * the sensor rate. The tile size follows the capture resolution. */
    if (pstComCfgIni->bMultiGrideDisplay) {
        SAMPLE_CHECK((!pstMediaCfg->pstGridDispCfg), APP_ERR_INVALID_PARAM);
        u32TileW = pstMediaCfg->pstGridDispCfg->u32TileWidth;
        u32TileH = pstMediaCfg->pstGridDispCfg->u32TileHeight;
    }

    /*==========================================================================
     * front_ppl IVPS layout -- one group per sensor
     *
     *   grp(cam) <- VIN pipe/chn0 (source resolution)
     *     chn<n> : main stream, source resolution, linked to VENC (separate H26x encoding)
     *     chn<n> : grid stitch tap, tile size, not linked, frames fetched by the composer
     *     chn<n> : SKEL tap, <=1280x720, not linked, frames sent to the NPU by software
     *     chn<n> : IVES tap, 640x360, not linked, frames consumed by motion detection
     *
     * Only channels for non-stereo cameras exist, and their numbers stay contiguous from 0.
     * Stereo cameras take no part in the multimedia pipeline and get no group; their picture fills grid cells from depth visualization frames.
     * The total grid cell count = sensor_num, and the layout is computed from the cell count in media_cfg_griddisp_init().
     *==========================================================================*/
    pIvpsChn = (MEIDA_CFG_IVPS_CHN_CFG_S *)calloc(MEDIA_IVPS_CHN_NUM, sizeof(*pIvpsChn));
    SAMPLE_CHECK((!pIvpsChn), APP_ERR_MALLOC_FAILED);
    pstMediaCfg->stOutput.u32IvpsChnCnt = 0;

    {
        /* Role-driven layout: every streaming sensor owns exactly one per-camera main stream;
         * several streams per camera are expressed with [pathN]. */
        const APP_U32 u32MainNum = pstComCfgIni->u8CamCnt;

        for (cam = 0; cam < pstComCfgIni->u8CamCnt; cam++) {
            const APP_U32 g       = cam;                                   /* One group per sensor */
            const APP_U32 u32CamW = pstComCfgIni->stCamera[cam].u32Width;
            const APP_U32 u32CamH = pstComCfgIni->stCamera[cam].u32Height;
            const APP_BOOL bVencCam = (cam < u32MainNum) ? APP_TRUE : APP_FALSE;
            APP_U32 u32Chn = 0;                                            /* Next free channel number in this group */


            /* Stereo cameras do not build a multimedia pipeline. */
            if (com_cfg_is_stereo_cam(pstComCfgIni, cam)) {
                continue;
            }

            /* chn<n>: main stream (separate H26x encoding). Cameras beyond the RTSP capacity do not get this channel,
             * nor the SKEL/IVES taps: without a main stream there is no stream to draw analysis boxes on. */
            if (!bVencCam) {
                continue;
            }

            /* chn<n>: main stream (separate H26x encoding). In grid mode the stitched canvas is
             * the only output, so the main channel is skipped and the grid tap becomes chn0. */
            if (!pstComCfgIni->bMultiGrideDisplay) {
                pIvpsChn[idx].stIvpsFilter[0].s32IvpsGrp  = (APP_S32)g;
                pIvpsChn[idx].stIvpsFilter[0].s32IvpsChn  = (APP_S32)u32Chn;
                pIvpsChn[idx].stIvpsFilter[0].bChnEnable  = APP_TRUE;
                pIvpsChn[idx].stIvpsFilter[0].eFunc       = MEIDA_IVPS_CHN_FUNC_VENC_MAIN;
                pIvpsChn[idx].stIvpsFilter[0].u32Width    = u32CamW;
                pIvpsChn[idx].stIvpsFilter[0].u32Height   = u32CamH;
                pIvpsChn[idx].stIvpsFilter[0].u32DstFps   = MEDIA_CFG_SENSOR_FPS(pstComCfgIni);
                pIvpsChn[idx].stIvpsFilter[0].bLinked     = APP_TRUE;
                /* AX615: the main stream shares the source-resolution pool with VIN, which is
                 * LOSSY level 4 there, so the IVPS output must be FBC compressed as well. */
                pIvpsChn[idx].stIvpsFilter[0].eFbcPolicy = SDK_HAL_FBC_POLICY_AUTO;   /* resolved by sdk_hal_ivps */
                u32Chn++;
                idx++;
            }

            /* Grid stitch tap (not linked, the composer fetches frames directly).
             * With [multiGrideDisplay] enable=0 no tap is built, saving one scaling pass and the VB usage. */
            if (pstComCfgIni->bMultiGrideDisplay) {
                pIvpsChn[idx].stIvpsFilter[0].s32IvpsGrp  = (APP_S32)g;
                pIvpsChn[idx].stIvpsFilter[0].s32IvpsChn  = (APP_S32)u32Chn;
                pIvpsChn[idx].stIvpsFilter[0].bChnEnable  = APP_TRUE;
                pIvpsChn[idx].stIvpsFilter[0].eFunc       = MEIDA_IVPS_CHN_FUNC_AVS;
                pIvpsChn[idx].stIvpsFilter[0].u32Width    = u32TileW;
                pIvpsChn[idx].stIvpsFilter[0].u32Height   = u32TileH;
                pIvpsChn[idx].stIvpsFilter[0].u32DstFps   = MEDIA_CFG_SENSOR_FPS(pstComCfgIni);
                pIvpsChn[idx].stIvpsFilter[0].bLinked     = APP_FALSE;
                u32Chn++;
                idx++;
            }

            /* SKEL tap: software reads it and pushes it to the NPU, so it stays uncompressed.
             * [Skel] enable=0 drops the tap (and its RGN consumer) from the pipeline. */
            if (pstComCfgIni->bSkelEnable) {
                APP_U32 u32SkelW = MEDIA_SKEL_CHN_WIDTH;
                APP_U32 u32SkelH = MEDIA_SKEL_CHN_HEIGHT;

                if (u32CamW > 0 && u32CamH > 0) {
                    if ((APP_U64)u32CamW * MEDIA_SKEL_CHN_HEIGHT > (APP_U64)u32CamH * MEDIA_SKEL_CHN_WIDTH) {
                        u32SkelW = MEDIA_SKEL_CHN_WIDTH;
                        u32SkelH = (APP_U32)(((APP_U64)u32CamH * MEDIA_SKEL_CHN_WIDTH) / u32CamW);
                    } else {
                        u32SkelH = MEDIA_SKEL_CHN_HEIGHT;
                        u32SkelW = (APP_U32)(((APP_U64)u32CamW * MEDIA_SKEL_CHN_HEIGHT) / u32CamH);
                    }
                    u32SkelW &= ~1u;
                    u32SkelH &= ~1u;
                    if (0 == u32SkelW) { u32SkelW = 2u; }
                    if (0 == u32SkelH) { u32SkelH = 2u; }
                }
                pIvpsChn[idx].stIvpsFilter[0].s32IvpsGrp  = (APP_S32)g;
                pIvpsChn[idx].stIvpsFilter[0].s32IvpsChn  = (APP_S32)u32Chn;
                pIvpsChn[idx].stIvpsFilter[0].bChnEnable  = APP_TRUE;
                pIvpsChn[idx].stIvpsFilter[0].eFunc       = MEIDA_IVPS_CHN_FUNC_SKEL;
                pIvpsChn[idx].stIvpsFilter[0].u32Width    = u32SkelW;
                pIvpsChn[idx].stIvpsFilter[0].u32Height   = u32SkelH;
                pIvpsChn[idx].stIvpsFilter[0].u32DstFps   = MEDIA_SKEL_CHN_FPS;
                pIvpsChn[idx].stIvpsFilter[0].bLinked     = APP_FALSE;
                u32Chn++;
                idx++;
            }

            /* IVES tap: same reasoning, and the HAL exposes only APP_MD_CHN_NUM MD channels. */
            if (pstComCfgIni->bIvesEnable && cam < APP_MD_CHN_NUM) {
                pIvpsChn[idx].stIvpsFilter[0].s32IvpsGrp  = (APP_S32)g;
                pIvpsChn[idx].stIvpsFilter[0].s32IvpsChn  = (APP_S32)u32Chn;
                pIvpsChn[idx].stIvpsFilter[0].bChnEnable  = APP_TRUE;
                pIvpsChn[idx].stIvpsFilter[0].eFunc       = MEIDA_IVPS_CHN_FUNC_IVES;
                pIvpsChn[idx].stIvpsFilter[0].u32Width    = 640;
                pIvpsChn[idx].stIvpsFilter[0].u32Height   = 360;
                pIvpsChn[idx].stIvpsFilter[0].u32DstFps   = MEDIA_IVES_CHN_FPS;
                pIvpsChn[idx].stIvpsFilter[0].bLinked     = APP_FALSE;
                idx++;
            }

        }
    }
    pstMediaCfg->stOutput.u32IvpsChnCnt = idx;

    if (0 == idx) {
        /* All cameras are stereo eyes: there is no multimedia IVPS group, but an empty configuration is still returned
         * so sdk_hal_ivps_setup creates a handle (the grid composition is attached to it). */
        free(pIvpsChn);
        pIvpsArgs = (SDK_HAL_IVPS_SETUP_ARGS_S *)calloc(1, sizeof(*pIvpsArgs));
        SAMPLE_CHECK((!pIvpsArgs), APP_ERR_MALLOC_FAILED);
        pIvpsArgs->u8GrpNum = 0;
        pIvpsArgs->pstSdkHalIvpsGrp = NULL;
        pstMediaCfg->pIvpsChnCfg = NULL;
        pstMediaCfg->pstIvpsArgs = pIvpsArgs;
        APP_LOG("front_ppl IVPS: no channel (all cameras are stereo eyes)");
        return APP_SUCCESS;
    }

    s32Ret = media_cfg_ivps_build_args(pIvpsChn, &pIvpsArgs, pstComCfgIni);
    if (APP_SUCCESS != s32Ret) { free(pIvpsChn); return s32Ret; }
    pstMediaCfg->pIvpsChnCfg = pIvpsChn;
    pstMediaCfg->pstIvpsArgs = pIvpsArgs;
    APP_LOG("front_ppl IVPS: %u channel entries over %u groups", idx, pIvpsArgs->u8GrpNum);
    return APP_SUCCESS;
}

/**
 * @brief   VENC channel configuration + H26x index + VENC Setup parameter initialization.
 *
 * Converts ini COM_CFG_VENC_CHN_S into SDK_HAL_VENC_CHN_CFG_S.
 * The codec type and rate control mode conversions are done by static helper logic inside the function.
 *
 * @param   pstComCfgIni  [in]  INI configuration context
 * @param   pstMediaCfg   [out] Media configuration structure pointer
 *
 * @return  APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note    VENC[0..N-1] are the sensor main streams and VENC[N] is the grid canvas (UNLINK, fed by SendFrame).
 * @note    Channels of stereo cameras are disabled; only truly enabled H26x channels are written into
 *          stOutput.au32H26xChnIndices, and both RTSP/UVC create channels from that table.
 */
/**
 * @brief   Map the ini [pathN] rc value to the neutral VENC rate-control mode.
 *
 * The data-driven rc field uses the 176023 numbering (1=CBR 2=VBR 3=AVBR 5=CVBR 6=FIXQP);
 * any other value falls back to CBR.
 */
static SDK_HAL_VENC_RC_E media_cfg_venc_rc_map(APP_S32 nRcMode)
{
    switch (nRcMode) {
        case 1:  return SDK_HAL_VENC_RC_CBR;
        case 2:  return SDK_HAL_VENC_RC_VBR;
        case 3:  return SDK_HAL_VENC_RC_AVBR;
        case 5:  return SDK_HAL_VENC_RC_CVBR;
        case 6:  return SDK_HAL_VENC_RC_FIXQP;
        default: return SDK_HAL_VENC_RC_CBR;
    }
}

/**
 * @brief   Data-driven VENC channel assembly: each [pathN] func=venc owns the VENC channel named
 *          by vencChn, and each [stitchN] owns one UNLINK canvas channel.
 *
 * The VENC table is indexed by channel number (s32VeChn == table index), so disabled slots stay
 * zeroed and the SDK HAL skips them; the channel count is the full MEDIA_VENC_CHN_NUM table.
 *
 * @param   pstComCfgIni  [in]  INI configuration context
 * @param   pstMediaCfg   [out] media configuration struct pointer
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 */
static APP_S32 media_cfg_venc_init_paths(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    const APP_U32 u32PathCnt = pstComCfgIni->u32PathCnt;
    SDK_HAL_VENC_CHN_CFG_S    *pVencChn = NULL;
    SDK_HAL_VENC_SETUP_ARGS_S *pVencArgs = NULL;
    APP_U32 i = 0;

    pVencChn = (SDK_HAL_VENC_CHN_CFG_S *)calloc(MEDIA_VENC_CHN_NUM, sizeof(*pVencChn));
    SAMPLE_CHECK((!pVencChn), APP_ERR_MALLOC_FAILED);

    /* One [pathN] entry with func=venc owns the VENC channel named by vencChn. */
    for (i = 0; i < u32PathCnt; i++) {
        const COM_CFG_PATH_S *pPath = &pstComCfgIni->stPath[i];
        const APP_U32 u32Venc = (APP_U32)pPath->s32VencChn;
        SDK_HAL_VENC_CHN_CFG_S *pDst = NULL;

        if (COM_CFG_PATH_FUNC_VENC != pPath->eFunc) {
            continue;
        }
        if (u32Venc >= MEDIA_VENC_CHN_NUM) {
            free(pVencChn);
            return APP_ERR_INVALID_PARAM;
        }
        pDst = &pVencChn[u32Venc];
        pDst->s32VeChn        = (APP_S32)u32Venc;
        /* codec=jpeg splits by rtsp: rtsp=1 publishes an MJPEG stream, while rtsp=0 (the default
         * for codec=2) makes this the timed snapshot channel. PT_JPEG is what
         * media_jpeg_getStreamStart() and the dumpjpeg command drive, and it is exactly the channel
         * the legacy [EncodeChn1] built, so a data-driven INI can reproduce the vendor layout. */
        pDst->eType           = (0 == pPath->nCodec) ? SDK_HAL_VENC_PAYLOAD_H264
                              : (1 == pPath->nCodec) ? SDK_HAL_VENC_PAYLOAD_H265
                              : (pPath->bRtsp ? SDK_HAL_VENC_PAYLOAD_MJPEG
                                              : SDK_HAL_VENC_PAYLOAD_JPEG);
        pDst->u32Gop          = pPath->u32Gop;
        pDst->u32SrcFrameRate = pPath->u32Fps;
        pDst->u32DstFrameRate = pPath->u32Fps;
        pDst->u32Width        = pPath->u32Width;
        pDst->u32Height       = pPath->u32Height;
        pDst->bChnEnable      = APP_TRUE;
        pDst->eLinkMode       = pPath->bLink ? SDK_HAL_VENC_LINK_MODE : SDK_HAL_VENC_UNLINK_MODE;
        /* Rate control is initialized for every codec: codec=2 becomes PT_MJPEG, and the kernel still
         * validates its CBR target bitrate and QP range at AX_VENC_CreateChn. Leaving these fields at 0
         * (the old behaviour) makes the AX637 JPEG encoder reject the channel with AX_ERR_VENC_ILLEGAL_PARAM. */
        pDst->stRcInfo.eRcType         = media_cfg_venc_rc_map(pPath->nRcMode);
        pDst->stRcInfo.u32MinQp        = 10;
        pDst->stRcInfo.u32MaxQp        = 51;
        pDst->stRcInfo.u32MinIQp       = 10;
        pDst->stRcInfo.u32MaxIQp       = 51;
        pDst->stRcInfo.s32MinFrameQp   = 10;
        pDst->stRcInfo.s32MaxFrameQp   = 51;
        pDst->stRcInfo.s32MinIFrameQp  = 10;
        pDst->stRcInfo.s32MaxIFrameQp  = 51;
        pDst->stRcInfo.s32IntraQpDelta = -2;
        pDst->u32Bitrate               = pPath->u32Bitrate ? pPath->u32Bitrate : 512;
        if (2 == pPath->nCodec) {
            /* The Qfactor is only consumed by the single-frame PT_JPEG path; MJPEG uses the RC above. */
            pDst->u32Qfactor = pPath->u32Qfactor;
        }
    }

    /* A software stitch canvas owns an UNLINK VENC channel: frames are composed in software. */
    for (i = 0; i < APP_MAX_STITCH_NUM; i++) {
        const COM_CFG_STITCH_S *pStitch = &pstComCfgIni->stStitch[i];
        const APP_U32 u32Venc = (APP_U32)pStitch->s32VencChn;
        SDK_HAL_VENC_CHN_CFG_S *pDst = NULL;

        if (!pStitch->bEnable) {
            continue;
        }
        if (u32Venc >= MEDIA_VENC_CHN_NUM) {
            free(pVencChn);
            return APP_ERR_INVALID_PARAM;
        }
        pDst = &pVencChn[u32Venc];
        pDst->s32VeChn        = (APP_S32)u32Venc;
        pDst->eType           = (0 == pStitch->nCodec) ? SDK_HAL_VENC_PAYLOAD_H264
                              : (1 == pStitch->nCodec) ? SDK_HAL_VENC_PAYLOAD_H265
                                                       : SDK_HAL_VENC_PAYLOAD_MJPEG;
        pDst->u32Gop          = pStitch->u32Gop;
        pDst->u32SrcFrameRate = pStitch->u32Fps;
        pDst->u32DstFrameRate = pStitch->u32Fps;
        pDst->u32Width        = pStitch->u32OutWidth;
        pDst->u32Height       = pStitch->u32OutHeight;
        pDst->bChnEnable      = APP_TRUE;
        pDst->eLinkMode       = SDK_HAL_VENC_UNLINK_MODE;
        if (2 == pStitch->nCodec) {
            pDst->u32Qfactor = 90;   /* JPEG snapshot quality */
        } else {
            pDst->stRcInfo.eRcType         = media_cfg_venc_rc_map(pStitch->nRcMode);
            pDst->stRcInfo.u32MinQp        = 10;
            pDst->stRcInfo.u32MaxQp        = 51;
            pDst->stRcInfo.u32MinIQp       = 10;
            pDst->stRcInfo.u32MaxIQp       = 51;
            pDst->stRcInfo.s32MinFrameQp   = 10;
            pDst->stRcInfo.s32MaxFrameQp   = 51;
            pDst->stRcInfo.s32MinIFrameQp  = 10;
            pDst->stRcInfo.s32MaxIFrameQp  = 51;
            pDst->stRcInfo.s32IntraQpDelta = -2;
            pDst->u32Bitrate               = pStitch->u32Bitrate ? pStitch->u32Bitrate : 512;
        }
    }

    /* Streamable indices + channel count: H.264/H.265/MJPEG can all be streamed over RTSP or UVC.
     * PT_JPEG (single-frame snapshot) is excluded from this table. */
    pstMediaCfg->stOutput.u32H26xChnCnt = 0;
    pstMediaCfg->stOutput.u32VencChnCnt = 0;
    for (i = 0; i < MEDIA_VENC_CHN_NUM; i++) {
        if (!pVencChn[i].bChnEnable) {
            continue;
        }
        pstMediaCfg->stOutput.u32VencChnCnt++;
        if (SDK_HAL_VENC_PAYLOAD_H264 == pVencChn[i].eType ||
            SDK_HAL_VENC_PAYLOAD_H265 == pVencChn[i].eType ||
            SDK_HAL_VENC_PAYLOAD_MJPEG == pVencChn[i].eType) {
            pstMediaCfg->stOutput.au32H26xChnIndices[pstMediaCfg->stOutput.u32H26xChnCnt++] = i;
        }
    }

    pVencArgs = (SDK_HAL_VENC_SETUP_ARGS_S *)calloc(1, sizeof(*pVencArgs));
    if (!pVencArgs) { free(pVencChn); return APP_ERR_MALLOC_FAILED; }
    pVencArgs->u32ChnCnt          = MEDIA_VENC_CHN_NUM;
    pVencArgs->pChnCfg            = pVencChn;
    pVencArgs->bJpegOneShotEnable = APP_FALSE;

    pstMediaCfg->pstVencArgs = pVencArgs;
    APP_LOG("front_ppl VENC (data-driven): %u enabled channels, %u streamable",
            pstMediaCfg->stOutput.u32VencChnCnt, pstMediaCfg->stOutput.u32H26xChnCnt);
    return APP_SUCCESS;
}


static SDK_HAL_VENC_PAYLOAD_E media_cfg_legacy_payload(APP_S32 s32EncoderType)
{
    if (0 == s32EncoderType) {
        return SDK_HAL_VENC_PAYLOAD_H264;
    }
    if (1 == s32EncoderType) {
        return SDK_HAL_VENC_PAYLOAD_H265;
    }
    return SDK_HAL_VENC_PAYLOAD_JPEG;
}

static APP_VOID media_cfg_legacy_rc_set(SDK_HAL_VENC_CHN_CFG_S *pCfg, APP_S32 s32RcMode, APP_U32 u32Bitrate)
{
    switch (s32RcMode) {
    case 2:  pCfg->stRcInfo.eRcType = SDK_HAL_VENC_RC_VBR; break;
    case 3:  pCfg->stRcInfo.eRcType = SDK_HAL_VENC_RC_AVBR; break;
    case 5:  pCfg->stRcInfo.eRcType = SDK_HAL_VENC_RC_CVBR; break;
    case 6:  pCfg->stRcInfo.eRcType = SDK_HAL_VENC_RC_FIXQP; break;
    case 1:
    default: pCfg->stRcInfo.eRcType = SDK_HAL_VENC_RC_CBR; break;
    }
    pCfg->stRcInfo.u32MinQp       = 10;
    pCfg->stRcInfo.u32MaxQp       = 51;
    pCfg->stRcInfo.u32MinIQp      = 10;
    pCfg->stRcInfo.u32MaxIQp      = 51;
    pCfg->stRcInfo.s32MinFrameQp  = 10;
    pCfg->stRcInfo.s32MaxFrameQp  = 51;
    pCfg->stRcInfo.s32MinIFrameQp = 10;
    pCfg->stRcInfo.s32MaxIFrameQp = 51;
    pCfg->stRcInfo.s32IntraQpDelta = -2;
    pCfg->u32Bitrate              = u32Bitrate;
}

/**
 * @brief Legacy per-channel [EncodeChnN] VENC layout (AX615 compatibility).
 *
 *   chn0: cam0 main stream   (profile from [EncodeChn0])
 *   chn1: JPEG snapshot       ([EncodeChn1])
 *   chn2: sub stream 720x576  ([EncodeChn2])
 *   chn3: cam1 main stream    ([EncodeChn3], only when sensor_num > 1)
 */
static APP_S32 media_cfg_venc_init_legacy(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    const COM_CFG_VENC_CHN_S *pIni = pstComCfgIni->stVencChn;
    const APP_U32 u32CamCnt = pstComCfgIni->u8CamCnt;
    const APP_U32 u32Fps    = MEDIA_CFG_SENSOR_FPS(pstComCfgIni);
    const APP_U32 u32MainW  = pstComCfgIni->stCamera[0].u32Width;
    const APP_U32 u32MainH  = pstComCfgIni->stCamera[0].u32Height;
    const APP_U32 u32ExtW   = (u32CamCnt > 1) ? pstComCfgIni->stCamera[1].u32Width : u32MainW;
    const APP_U32 u32ExtH   = (u32CamCnt > 1) ? pstComCfgIni->stCamera[1].u32Height : u32MainH;
    SDK_HAL_VENC_SETUP_ARGS_S *pArgs = NULL;
    SDK_HAL_VENC_CHN_CFG_S *pChn = NULL;
    APP_U32 i;

    if (u32CamCnt > 2) {
        APP_LOG_ERR("legacy [EncodeChnN] layout supports at most 2 sensors");
        return APP_ERR_INVALID_PARAM;
    }

    pArgs = (SDK_HAL_VENC_SETUP_ARGS_S *)calloc(1, sizeof(*pArgs));
    SAMPLE_CHECK((!pArgs), APP_ERR_MALLOC_FAILED);
    pChn = (SDK_HAL_VENC_CHN_CFG_S *)calloc(MEDIA_VENC_CHN_NUM, sizeof(*pChn));
    if (!pChn) { free(pArgs); return APP_ERR_MALLOC_FAILED; }

    /* chn0: cam0 main stream */
    pChn[0].s32VeChn        = 0;
    pChn[0].eType           = media_cfg_legacy_payload(pIni[0].s32EncoderType);
    pChn[0].u32Gop          = u32Fps;
    pChn[0].u32SrcFrameRate = u32Fps;
    pChn[0].u32DstFrameRate = u32Fps;
    pChn[0].u32Width        = u32MainW;
    pChn[0].u32Height       = u32MainH;
    media_cfg_legacy_rc_set(&pChn[0], pIni[0].enRcMode, pIni[0].u32Bitrate);
    pChn[0].bChnEnable      = APP_TRUE;
    pChn[0].eLinkMode       = SDK_HAL_VENC_LINK_MODE;

    /* chn1: JPEG snapshot channel */
    pChn[1].s32VeChn        = 1;
    pChn[1].eType           = SDK_HAL_VENC_PAYLOAD_JPEG;
    pChn[1].u32SrcFrameRate = 1;
    pChn[1].u32DstFrameRate = 1;
    pChn[1].u32Width        = u32MainW;
    pChn[1].u32Height       = u32MainH;
    pChn[1].u32Qfactor      = 70;
    pChn[1].bChnEnable      = APP_TRUE;
    pChn[1].eLinkMode       = SDK_HAL_VENC_LINK_MODE;

    /* chn2: H264 sub stream 720x576 */
    pChn[2].s32VeChn        = 2;
    pChn[2].eType           = media_cfg_legacy_payload(pIni[2].s32EncoderType);
    pChn[2].u32Gop          = u32Fps;
    pChn[2].u32SrcFrameRate = u32Fps;
    pChn[2].u32DstFrameRate = u32Fps;
    pChn[2].u32Width        = 720;
    pChn[2].u32Height       = 576;
    media_cfg_legacy_rc_set(&pChn[2], pIni[2].enRcMode,
                            pIni[2].u32Bitrate ? pIni[2].u32Bitrate : 512);
    pChn[2].bChnEnable      = APP_TRUE;
    pChn[2].eLinkMode       = SDK_HAL_VENC_LINK_MODE;

    /* chn3: cam1 main stream (multi-camera) */
    if (u32CamCnt > 1) {
        pChn[3].s32VeChn        = 3;
        pChn[3].eType           = media_cfg_legacy_payload(pIni[3].s32EncoderType);
        pChn[3].u32Gop          = u32Fps;
        pChn[3].u32SrcFrameRate = u32Fps;
        pChn[3].u32DstFrameRate = u32Fps;
        pChn[3].u32Width        = u32ExtW;
        pChn[3].u32Height       = u32ExtH;
        media_cfg_legacy_rc_set(&pChn[3], pIni[3].enRcMode, pIni[3].u32Bitrate);
        pChn[3].bChnEnable      = APP_TRUE;
        pChn[3].eLinkMode       = SDK_HAL_VENC_LINK_MODE;
    }

    pArgs->u32ChnCnt          = (u32CamCnt > 1) ? 4u : 3u;
    pArgs->pChnCfg            = pChn;
    pArgs->bJpegOneShotEnable = APP_FALSE;
    pstMediaCfg->pstVencArgs  = pArgs;

    pstMediaCfg->stOutput.u32VencChnCnt = pArgs->u32ChnCnt;
    pstMediaCfg->stOutput.u32H26xChnCnt = 0;
    for (i = 0; i < pArgs->u32ChnCnt; i++) {
        if (pChn[i].bChnEnable &&
            (SDK_HAL_VENC_PAYLOAD_H264 == pChn[i].eType ||
             SDK_HAL_VENC_PAYLOAD_H265 == pChn[i].eType ||
             SDK_HAL_VENC_PAYLOAD_MJPEG == pChn[i].eType)) {
            pstMediaCfg->stOutput.au32H26xChnIndices[pstMediaCfg->stOutput.u32H26xChnCnt++] = i;
        }
    }

    APP_LOG("front_ppl VENC (legacy EncodeChn layout): %u channel(s), %u streamable",
            pstMediaCfg->stOutput.u32VencChnCnt, pstMediaCfg->stOutput.u32H26xChnCnt);
    return APP_SUCCESS;
}

static APP_S32 media_cfg_venc_init(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    /* Data-driven mode: assemble VENC channels from [pathN]/[stitchN] instead of the role-driven
     * sensor/grid layout below. */
    if (pstComCfgIni->u32PathCnt > 0) {
        return media_cfg_venc_init_paths(pstComCfgIni, pstMediaCfg);
    }
    if (pstComCfgIni->bLegacyEncodeChn) {
        return media_cfg_venc_init_legacy(pstComCfgIni, pstMediaCfg);
    }

    const APP_U32 u32CamCnt   = pstComCfgIni->u8CamCnt;
    const APP_U32 u32SensorFps = MEDIA_CFG_SENSOR_FPS(pstComCfgIni);
    /* Role-driven layout invariant: one main stream per streaming sensor, so the grid canvas
     * takes channel N. Multiple VENC channels per camera are configured through [pathN] instead. */
    const APP_U32 u32MainNum  = u32CamCnt;
    const APP_BOOL bGrid      = pstComCfgIni->stGrid.bEnable;  /* Multi-grid canvas switch */
    const APP_U32 u32MergeChn = u32MainNum;          /* The grid canvas takes the next channel */
    /* The stereo result has no VENC channel of its own: the depth worker composes the left thumbnail
     * and the false-color depth view into the grid canvas, so [StereoDepth] stream_out_mode is unused. */
    const APP_U32 u32TotalChn = u32MainNum + (bGrid ? 1u : 0u);
    SDK_HAL_VENC_SETUP_ARGS_S *pArgs = NULL;
    SDK_HAL_VENC_CHN_CFG_S *pChn = NULL;
    APP_U32 i;
    APP_U32 u32StereoCamCnt = 0;
    APP_U32 u32EnabledChn = 0;
    /* Single-camera channels always feed RTSP, which only implements H.26x RTP packetization, so an
     * MJPEG [Encode] setting degrades to H.264 with a warning. The grid stream has its own codec in
     * [multiGrideDisplay] and may use MJPEG when it is sent over UVC. */
    APP_S32 s32CamEncoderType  = pstComCfgIni->stVencChn[0].s32EncoderType;
    APP_S32 s32GridEncoderType = pstComCfgIni->stGrid.s32EncoderType;

    SAMPLE_CHECK((0 == u32CamCnt || u32CamCnt > APP_MAX_CAMERA_NUM), APP_ERR_INVALID_PARAM);

    if (2 == s32CamEncoderType) {
        APP_LOG_WAR("[Encode] nEncoderType=2 (MJPEG) is not supported on RTSP; cameras use H.264");
        s32CamEncoderType = 0;
    }
    if (2 == s32GridEncoderType &&
        COM_CFG_STREAM_OUT_RTSP == pstComCfgIni->stGrid.eStreamOutMode) {
        APP_LOG_WAR("[multiGrideDisplay] MJPEG over RTSP is not supported; grid uses H.264");
        s32GridEncoderType = 0;
    }

    for (i = 0; i < u32CamCnt; i++) {
        if (com_cfg_is_stereo_cam(pstComCfgIni, i)) {
            u32StereoCamCnt++;
        }
    }
    SAMPLE_CHECK((u32TotalChn > MEDIA_VENC_CHN_NUM), APP_ERR_INVALID_PARAM);

    pArgs = (SDK_HAL_VENC_SETUP_ARGS_S *)calloc(1, sizeof(*pArgs));
    SAMPLE_CHECK((!pArgs), APP_ERR_MALLOC_FAILED);
    pChn = (SDK_HAL_VENC_CHN_CFG_S *)calloc(MEDIA_VENC_CHN_NUM, sizeof(*pChn));
    if (!pChn) { free(pArgs); return APP_ERR_MALLOC_FAILED; }

    /*==========================================================================
     * VENC / JENC layout (front_ppl), derived from the sensor count N in the ini:
     *   VENC[0 .. 2N-1]  : two per sensor, even=main, odd=sub
     *   VENC[2N]         : grid canvas, fed by AX_VENC_SendFrame (UNLINK)
     *   VENC[2N+1 .. 3N] : timed JPEG, one per sensor
     * For N=2 this is the former 0/1 = cam0 main/sub, 2/3 = cam1 main/sub,
     * 4 = grid canvas, 5/6 = JENC.
     *==========================================================================*/
    /* Grid mode is an exclusive output: when [multiGrideDisplay] is enabled the scene only
     * streams the stitched canvas, so no per-camera main channel is created. Without grid each
     * streaming sensor keeps its own source-resolution main stream. */
    for (i = 0; !bGrid && i < u32MainNum; i++) {
        /* Every camera main stream takes the slot-0 profile. In the legacy [EncodeChn0..3] layout
         * slots 1/2 describe the JPEG and sub channels, so indexing by camera would hand cam1 a
         * JPEG profile; in the [Encode] layout all slots hold the same profile anyway. */
        const COM_CFG_VENC_CHN_S *pIni = &pstComCfgIni->stVencChn[0];

        pChn[i].s32VeChn = (APP_S32)i;
        /* Stereo cameras do not stream: the channel is disabled and skipped by later statistics to avoid using encoding resources. */
        if (com_cfg_is_stereo_cam(pstComCfgIni, i)) {
            pChn[i].bChnEnable = APP_FALSE;
            continue;
        }
        /* ini codec type: 1=H265, 2=MJPEG, anything else is treated as H264. */
        pChn[i].eType           = (pIni->s32EncoderType == 2) ? SDK_HAL_VENC_PAYLOAD_MJPEG
                                : (pIni->s32EncoderType == 1) ? SDK_HAL_VENC_PAYLOAD_H265 : SDK_HAL_VENC_PAYLOAD_H264;
        pChn[i].u32Gop          = u32SensorFps;
        pChn[i].u32SrcFrameRate = u32SensorFps;
        pChn[i].u32DstFrameRate = u32SensorFps;

        pChn[i].u32Width        = pstComCfgIni->stCamera[i].u32Width;
        pChn[i].u32Height       = pstComCfgIni->stCamera[i].u32Height;
        switch (pIni->enRcMode) {
        case 2:  pChn[i].stRcInfo.eRcType = SDK_HAL_VENC_RC_VBR; break;
        case 3:  pChn[i].stRcInfo.eRcType = SDK_HAL_VENC_RC_AVBR; break;
        case 5:  pChn[i].stRcInfo.eRcType = SDK_HAL_VENC_RC_CVBR; break;
        case 6:  pChn[i].stRcInfo.eRcType = SDK_HAL_VENC_RC_FIXQP; break;
        case 1:
        default: pChn[i].stRcInfo.eRcType = SDK_HAL_VENC_RC_CBR; break;
        }
        /* QP range is used by FIXQP only; the other RC modes use the HAL's Appendix-1 recommendations. */
        pChn[i].stRcInfo.u32MinQp = 10;
        pChn[i].stRcInfo.u32MaxQp = 51;
        pChn[i].stRcInfo.u32MinIQp = 10;
        pChn[i].stRcInfo.u32MaxIQp = 51;
        pChn[i].stRcInfo.s32MinFrameQp = 10;
        pChn[i].stRcInfo.s32MaxFrameQp = 51;
        pChn[i].stRcInfo.s32MinIFrameQp = 10;
        pChn[i].stRcInfo.s32MaxIFrameQp = 51;
        pChn[i].stRcInfo.s32IntraQpDelta = -2;
        pChn[i].u32Bitrate      = pIni->u32Bitrate;
        pChn[i].bChnEnable      = APP_TRUE;
        pChn[i].eLinkMode       = SDK_HAL_VENC_LINK_MODE;   /* main stream: IVPS -> VENC over the hardware link */
    }

    /* Grid canvas channel: the canvas lives in ordinary memory and is fed by AX_VENC_SendFrame, so it is UNLINK mode.
     * With [multiGrideDisplay] enable=0 this channel is not created (u32MergeChn is then beyond the table range). */
    if (bGrid) {
        SDK_HAL_VENC_CHN_CFG_S *pCfg = &pChn[u32MergeChn];

        pCfg->s32VeChn        = (APP_S32)u32MergeChn;
        /* The grid canvas has its own codec in [multiGrideDisplay]; do not inherit [Encode]
         * (the per-camera profile) or the host-visible stream type would change with it. */
        pCfg->eType           = (2 == s32GridEncoderType) ? SDK_HAL_VENC_PAYLOAD_MJPEG
                              : (1 == s32GridEncoderType) ? SDK_HAL_VENC_PAYLOAD_H265
                                                          : SDK_HAL_VENC_PAYLOAD_H264;

        pCfg->u32Gop          = u32SensorFps;
        pCfg->u32SrcFrameRate = u32SensorFps;
        pCfg->u32DstFrameRate = u32SensorFps;
        pCfg->u32Width        = pstMediaCfg->pstGridDispCfg ? pstMediaCfg->pstGridDispCfg->u32CanvasWidth : 0;
        pCfg->u32Height       = pstMediaCfg->pstGridDispCfg ? pstMediaCfg->pstGridDispCfg->u32CanvasHeight : 0;
        if (SDK_HAL_VENC_PAYLOAD_MJPEG == pCfg->eType) {
            /* MJPEG quality is QP driven. CBR at a low bitrate only pushes QP up (the 3840x1440 grid
             * at 4Mbps gets ~17KB per frame), and changing the bitrate barely helps. Follow the
             * proven multi_cam_uvc configuration: MJPEGFIXQP with a fixed QP (24 by default,
             * lower = better). The HAL derives stMjpegFixQp.s32FixedQp from (MinQp + MaxQp) / 2. */
            pCfg->stRcInfo.eRcType = SDK_HAL_VENC_RC_FIXQP;
            pCfg->stRcInfo.u32MinQp  = (APP_U32)pstComCfgIni->stGrid.s32FixedQp;
            pCfg->stRcInfo.u32MaxQp  = (APP_U32)pstComCfgIni->stGrid.s32FixedQp;
            pCfg->stRcInfo.u32MinIQp = (APP_U32)pstComCfgIni->stGrid.s32FixedQp;
            pCfg->stRcInfo.u32MaxIQp = (APP_U32)pstComCfgIni->stGrid.s32FixedQp;
        } else {
            pCfg->stRcInfo.eRcType = (2 == pstComCfgIni->stGrid.enRcMode)
                                      ? SDK_HAL_VENC_RC_VBR : SDK_HAL_VENC_RC_CBR;
            pCfg->stRcInfo.u32MinQp = 10;
            pCfg->stRcInfo.u32MaxQp = 51;
            pCfg->stRcInfo.u32MinIQp = 10;
            pCfg->stRcInfo.u32MaxIQp = 51;
        }
        pCfg->stRcInfo.s32MinFrameQp = 10;
        pCfg->stRcInfo.s32MaxFrameQp = 51;
        pCfg->stRcInfo.s32MinIFrameQp = 10;
        pCfg->stRcInfo.s32MaxIFrameQp = 51;
        pCfg->stRcInfo.s32IntraQpDelta = -2;
        pCfg->u32Bitrate      = pstComCfgIni->stGrid.u32Bitrate;
        pCfg->bChnEnable      = pstMediaCfg->pstGridDispCfg ? APP_TRUE : APP_FALSE;
        pCfg->eLinkMode       = SDK_HAL_VENC_UNLINK_MODE;  /* canvas frames come from user space */
    }

    /* Timed JPEG snapshot has been removed from the new PPL: only main + grid remain. */
    pArgs->u32ChnCnt = u32TotalChn;
    pArgs->pChnCfg   = pChn;

    /* Disable the built-in one-shot JPEG channel of the VENC module; manual snapshots use the separate OneFrame interface. */
    pArgs->bJpegOneShotEnable = APP_FALSE;

    for (i = 0; i < u32TotalChn; i++) {
        if (pChn[i].bChnEnable) {
            u32EnabledChn++;
        }
    }
    pstMediaCfg->stOutput.u32VencChnCnt = u32EnabledChn;

    /* Streamable channels (H26x/MJPEG) enter RTSP: main streams and the stitch canvas;
     * PT_JPEG single-frame channels do not exist in the role-driven layout. */
    pstMediaCfg->stOutput.u32H26xChnCnt = 0;
    for (i = 0; i < u32TotalChn; i++) {
        if (pChn[i].bChnEnable) {
            pstMediaCfg->stOutput.au32H26xChnIndices[pstMediaCfg->stOutput.u32H26xChnCnt++] = i;
        }
    }

    pstMediaCfg->pstVencArgs = pArgs;
    if (bGrid) {
        APP_LOG("front_ppl VENC: %u sensor(s) -> grid only (VENC chn %u, %ux%u)",
                u32CamCnt, u32MergeChn,
                pChn[u32MergeChn].u32Width, pChn[u32MergeChn].u32Height);
    } else {
        APP_LOG("front_ppl VENC: %u sensor(s) -> %u main channel(s) (grid off)",
                u32CamCnt, u32EnabledChn);
    }
    return APP_SUCCESS;
}

/**
 * @brief SKEL inference result callback: converts each frame detection box into an RGN rectangle and dispatches it.
 *
 * @param[in] hHandle   SKEL handle (unused by this callback).
 * @param[in] pstResult SKEL inference result, with the original image size and object list.
 * @param[in] pUserData MEDIA_CFG_SKEL_CB_PARAM_S pointer (passed in at callback registration).
 *
 * @return None.
 *
 * @note Runs in the SKEL callback thread context, so it only does coordinate conversion + one RGN update
 *       and performs no blocking operation.
 * @note Detection box coordinates are scaled by RGN target width/height over the original image width/height: the SKEL model input and
 *       the overlay target resolution differ, so conversion is required or the boxes shift as a whole.
 * @note When the frame has no object, an empty table is not dispatched; instead the region is hidden with bShow=APP_FALSE:
 *       AX_IVPS_RGN_Update rejects u32DispNum=0 with AX_ERR_ILLEGAL_PARAM.
 */
static APP_VOID media_cfg_skel_cb(SKEL_HANDLE hHandle, SDK_HAL_SKEL_RESULT_S *pstResult, APP_VOID *pUserData)
{
    MEDIA_CFG_SKEL_CB_PARAM_S *pCbParam = (MEDIA_CFG_SKEL_CB_PARAM_S *)pUserData;
    APP_U32 u32ObjNum = 0;
    (void)hHandle;

    /* A NULL result or an object count without an object array is treated as an invalid frame and dropped. */
    if (!pstResult) {
        return;
    }

    if (pstResult->nObjectSize > 0 && !pstResult->pstObjectItems) {
        return;
    }

    /* The number of polygons per RGN update is limited; the excess is not drawn this frame, avoiding an out-of-bounds write to stPolygonAttr. */
    u32ObjNum = pstResult->nObjectSize;
    if (u32ObjNum > SDK_HAL_IVPS_REGION_MAX_DISP_NUM) {
        u32ObjNum = SDK_HAL_IVPS_REGION_MAX_DISP_NUM;
    }

    if (!pCbParam || !pCbParam->hRgn || 0 == pCbParam->u32RgnCnt) {
        return;
    }

    for (APP_U32 u32RgnIdx = 0; u32RgnIdx < pCbParam->u32RgnCnt; u32RgnIdx++) {
        const MEDIA_CFG_SKEL_RGN_CFG_S *pRgnCfg = &pCbParam->stRgnCfg[u32RgnIdx];
        SDK_HAL_RGN_DISP_ATTR_S stRgnAttr = {0};
        APP_U32 u32SrcWidth = pstResult->nOriginalWidth;
        APP_U32 u32SrcHeight = pstResult->nOriginalHeight;

        /* Role-driven only: nStreamId is the SKEL channel number and equals the sensor index, so only the RGN of the camera that
         * produced this result is updated. In data-driven mode there is a single SKEL channel whose results are drawn on every
         * OSD-enabled encode path of the same IVPS group, so no stream filtering is applied. */
        if (pCbParam->bFilterByStream && u32RgnIdx != (APP_U32)pstResult->nStreamId) {
            continue;
        }

        if (!pRgnCfg->bEnable || u32SrcWidth == 0 || u32SrcHeight == 0 ||
            pRgnCfg->u32Width == 0 || pRgnCfg->u32Height == 0) {
            continue;
        }

        stRgnAttr.bShow = APP_TRUE;
        stRgnAttr.eType = SDK_HAL_IVPS_RGN_TYPE_RECT;
        stRgnAttr.s32IvpsGrp = pRgnCfg->s32IvpsGrp;
        stRgnAttr.s32IvpsChn = pRgnCfg->s32IvpsChn;

        if (0 == u32ObjNum) {
            /* No object detected in this frame: hide the region instead of dispatching an empty display table
             * (u32DispNum = 0 is rejected by AX_IVPS_RGN_Update with AX_ERR_ILLEGAL_PARAM). */
            stRgnAttr.bShow = APP_FALSE;
            stRgnAttr.u32DispNum = 0;
            (void)sdk_hal_rgn_update(pCbParam->hRgn, pRgnCfg->u32RgnHandleId, &stRgnAttr);
            continue;
        }

        stRgnAttr.u32DispNum = u32ObjNum;

        /* Proportional conversion from source frame coordinates to overlay target coordinates. */
        for (APP_U32 u32ObjIdx = 0; u32ObjIdx < u32ObjNum; u32ObjIdx++) {
            const SDK_HAL_SKEL_RECT_S *pSrcRect = &pstResult->pstObjectItems[u32ObjIdx].stRect;
            APP_S32 s32X = (APP_S32)(pSrcRect->fX * pRgnCfg->u32Width / u32SrcWidth);
            APP_S32 s32Y = (APP_S32)(pSrcRect->fY * pRgnCfg->u32Height / u32SrcHeight);
            APP_S32 s32W = (APP_S32)(pSrcRect->fW * pRgnCfg->u32Width / u32SrcWidth);
            APP_S32 s32H = (APP_S32)(pSrcRect->fH * pRgnCfg->u32Height / u32SrcHeight);

            /* Out-of-bounds clipping: a detection box may partly fall outside the picture, so clamp it to the valid area before dispatch,
             * otherwise RGN treats the whole frame as an illegal rectangle. */
            if (s32X < 0) { s32W += s32X; s32X = 0; }
            if (s32Y < 0) { s32H += s32Y; s32Y = 0; }
            if (s32X + s32W > (APP_S32)pRgnCfg->u32Width) { s32W = (APP_S32)pRgnCfg->u32Width - s32X; }
            if (s32Y + s32H > (APP_S32)pRgnCfg->u32Height) { s32H = (APP_S32)pRgnCfg->u32Height - s32Y; }

            stRgnAttr.stPolygonAttr[u32ObjIdx].stRect.nX = APP_CLAMP_S16(s32X);
            stRgnAttr.stPolygonAttr[u32ObjIdx].stRect.nY = APP_CLAMP_S16(s32Y);
            stRgnAttr.stPolygonAttr[u32ObjIdx].stRect.nW = APP_CLAMP_U16(s32W);
            stRgnAttr.stPolygonAttr[u32ObjIdx].stRect.nH = APP_CLAMP_U16(s32H);
            stRgnAttr.stPolygonAttr[u32ObjIdx].nLineWidth = 3;
            stRgnAttr.stPolygonAttr[u32ObjIdx].nColor = 0x00FF00;
            stRgnAttr.stPolygonAttr[u32ObjIdx].nAlpha = 255;
            stRgnAttr.stPolygonAttr[u32ObjIdx].bSolid = APP_FALSE;
        }

        if (sdk_hal_rgn_update(pCbParam->hRgn, pRgnCfg->u32RgnHandleId, &stRgnAttr) != APP_SUCCESS) {
            APP_LOG_ERR("SKEL update rect RGN failed, grp=%d chn=%d handle=%u",
                        pRgnCfg->s32IvpsGrp, pRgnCfg->s32IvpsChn, pRgnCfg->u32RgnHandleId);
        }
    }
}

/**
 * @brief   Number of OSD-enabled encode paths in data-driven mode.
 *
 * In data-driven RGN layout every OSD-enabled encode path owns exactly one timestamp OSD handle,
 * so this is also the handle base offset at which the SKEL result rectangles start.
 */
static APP_U32 media_cfg_rgn_osd_paths(const COM_CFG_INI_S *pstComCfgIni)
{
    APP_U32 u32Cnt = 0;

    for (APP_U32 i = 0; i < pstComCfgIni->u32PathCnt; i++) {
        const COM_CFG_PATH_S *pPath = &pstComCfgIni->stPath[i];

        if (COM_CFG_PATH_FUNC_VENC == pPath->eFunc && pPath->bOsd) {
            /* One timestamp handle, plus the logo handle where the platform layout has one. */
            u32Cnt += (PLAT_RGN_OSD_LOGO ? 2u : 1u);
        }
    }
    /* The group mosaics are created before the SKEL rectangles, so they shift the base too. */
    if (PLAT_RGN_OSD_MOSAIC) {
        u32Cnt += pstComCfgIni->u8CamCnt;
    }
    return u32Cnt;
}

/**
 * @brief   Return the IVPS group observed by the func=skel path, or -1 when none exists.
 *
 * Detection coordinates are only valid on the sensor view the algorithm was given, so the display
 * targets are restricted to encode paths from the same IVPS group.
 */
static APP_S32 media_cfg_skel_src_grp(const COM_CFG_INI_S *pstComCfgIni)
{
    for (APP_U32 i = 0; i < pstComCfgIni->u32PathCnt; i++) {
        if (COM_CFG_PATH_FUNC_SKEL == pstComCfgIni->stPath[i].eFunc) {
            return pstComCfgIni->stPath[i].s32IvpsGrp;
        }
    }
    return -1;
}

/**
 * @brief   Data-driven SKEL setup from the func=skel path.
 *
 * A single SKEL channel is created from the func=skel path (if any). Its results are drawn as
 * rectangles on the OSD-enabled H.26x encode paths that observe the same IVPS group. The RGN
 * handle base (media_cfg_rgn_osd_paths) is shared with media_cfg_rgn_init_paths so both agree
 * on the SKEL rectangle slots. When no func=skel path exists the channel is created disabled and
 * media_flow skips SKEL setup, mirroring the role-driven [Skel] enable=0 case.
 *
 * @param[in]  pstComCfgIni INI configuration; input.
 * @param[out] pstMediaCfg  Media configuration; output (writes pstSkelArgs).
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 */
static APP_S32 media_cfg_skel_init_paths(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    SDK_HAL_SKEL_SETUP_ARGS_S *pSkelArgs    = NULL;
    SDK_HAL_SKEL_CHN_CFG_S    *pSkelChnCfg  = NULL;
    MEDIA_CFG_SKEL_CB_PARAM_S *pSkelCbParam = NULL;
    const COM_CFG_PATH_S *pSkelPath = NULL;
    const APP_U32 u32RgnBase = media_cfg_rgn_osd_paths(pstComCfgIni);
    APP_U32 u32RgnCnt = 0;
    APP_U32 i = 0;

    for (i = 0; i < pstComCfgIni->u32PathCnt; i++) {
        if (COM_CFG_PATH_FUNC_SKEL == pstComCfgIni->stPath[i].eFunc) {
            pSkelPath = &pstComCfgIni->stPath[i];
            break;
        }
    }

    pSkelArgs = (SDK_HAL_SKEL_SETUP_ARGS_S*)calloc(1, sizeof(*pSkelArgs));
    SAMPLE_CHECK((!pSkelArgs), APP_ERR_MALLOC_FAILED);

    pSkelChnCfg = (SDK_HAL_SKEL_CHN_CFG_S*)calloc(1, sizeof(*pSkelChnCfg));
    if (!pSkelChnCfg) { free(pSkelArgs); return APP_ERR_MALLOC_FAILED; }

    /* Boxes are drawn on OSD-enabled H.26x encode paths observing the same IVPS group as the SKEL
     * input; a path from another group would get boxes scaled by the wrong sensor view. Count them
     * first so the flexible stRgnCfg[] array is allocated to the exact number of entries. */
    if (pSkelPath) {
        for (i = 0; i < pstComCfgIni->u32PathCnt; i++) {
            const COM_CFG_PATH_S *pPath = &pstComCfgIni->stPath[i];

            if (COM_CFG_PATH_FUNC_VENC == pPath->eFunc && pPath->bOsd && 2 != pPath->nCodec &&
                pPath->s32IvpsGrp == pSkelPath->s32IvpsGrp) {
                u32RgnCnt++;
            }
        }
    }

    pSkelCbParam = (MEDIA_CFG_SKEL_CB_PARAM_S *)calloc(1, sizeof(*pSkelCbParam) +
                                                       u32RgnCnt * sizeof(pSkelCbParam->stRgnCfg[0]));
    if (!pSkelCbParam) { free(pSkelChnCfg); free(pSkelArgs); return APP_ERR_MALLOC_FAILED; }

    {
        APP_U32 u32Idx = 0;

        for (i = 0; pSkelPath && i < pstComCfgIni->u32PathCnt && u32Idx < u32RgnCnt; i++) {
            const COM_CFG_PATH_S *pPath = &pstComCfgIni->stPath[i];

            if (COM_CFG_PATH_FUNC_VENC != pPath->eFunc || !pPath->bOsd || 2 == pPath->nCodec ||
                pPath->s32IvpsGrp != pSkelPath->s32IvpsGrp) {
                continue;
            }
            pSkelCbParam->stRgnCfg[u32Idx].bEnable        = APP_TRUE;
            pSkelCbParam->stRgnCfg[u32Idx].s32IvpsGrp     = pPath->s32IvpsGrp;
            pSkelCbParam->stRgnCfg[u32Idx].s32IvpsChn     = pPath->s32IvpsChn;
            pSkelCbParam->stRgnCfg[u32Idx].u32RgnHandleId = u32RgnBase + u32Idx;
            pSkelCbParam->stRgnCfg[u32Idx].u32Width       = pPath->u32Width;
            pSkelCbParam->stRgnCfg[u32Idx].u32Height      = pPath->u32Height;
            u32Idx++;
        }
    }
    pSkelCbParam->u32RgnCnt = u32RgnCnt;
    /* bFilterByStream stays 0: a single SKEL channel draws on every matching path. */

    pSkelChnCfg[0].bChnEnable         = pSkelPath ? APP_TRUE : APP_FALSE;
    pSkelChnCfg[0].ePpl               = SDK_HAL_SKEL_PPL;
    pSkelChnCfg[0].u32Width           = pSkelPath ? pSkelPath->u32Width  : 1280;
    pSkelChnCfg[0].u32Height          = pSkelPath ? pSkelPath->u32Height : 720;
    pSkelChnCfg[0].u32FrameDepth      = 1;
    pSkelChnCfg[0].u32FrameCacheDepth = 0;
    pSkelChnCfg[0].u32NpuType         = 0;
    pSkelChnCfg[0].s32SkelChn         = 0;
    pSkelChnCfg[0].func_cb            = media_cfg_skel_cb;
    pSkelChnCfg[0].pUserData          = pSkelCbParam;
    pSkelArgs->u32ChnCnt = 1;
    pSkelArgs->pChnCfg   = pSkelChnCfg;

    /* SKEL only takes the model deployment directory; the platform macro picks the AX615 flat
     * layout or the AX650 <W>x<H>/full layout, matching the role-driven path. */
    {
        static APP_CHAR szSkelModelPath[APP_PATH_LEN] = {0};
        SDK_HAL_SKEL_MODEL_PATH_BUF(szSkelModelPath, sizeof(szSkelModelPath), APP_SKEL_MODEL_PATH,
                                 MEDIA_SKEL_MODEL_WIDTH, MEDIA_SKEL_MODEL_HEIGHT);
        pSkelArgs->pStrModelPath = szSkelModelPath;
    }

    pstMediaCfg->pstSkelArgs = pSkelArgs;
    APP_LOG("SKEL (data-driven): %s", pSkelPath ? "func=skel path enabled" : "no func=skel path");
    return APP_SUCCESS;
}

/**
 * @brief   SKEL Setup parameter initialization.
 *
 * One SKEL channel per non-stereo camera, fed by that camera's SKEL IVPS tap
 * (MEIDA_IVPS_CHN_FUNC_SKEL). Results are drawn as rectangles on the main stream channel.
 *
 * @param[in]  pstComCfgIni INI configuration; input.
 * @param[out] pstMediaCfg  Media configuration; output (writes pstSkelArgs).
 *
 * @return  APP_SUCCESS on success; APP_ERR_MALLOC_FAILED / APP_ERR_POINTER_INVALID on failure.
 *
 * @note    The channel table is indexed by camera number: s32SkelChn equals the camera index,
 *          which is also the value the library reports as nStreamId in the result callback.
 */
static APP_S32 media_cfg_skel_init(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    SAMPLE_CHECK((!pstComCfgIni || !pstMediaCfg), APP_ERR_POINTER_INVALID);

    /* Data-driven mode: when [pathN] sections are present, build the single SKEL channel from the
     * func=skel path instead of the legacy one-per-sensor role-driven layout below. */
    if (pstComCfgIni->u32PathCnt > 0) {
        return media_cfg_skel_init_paths(pstComCfgIni, pstMediaCfg);
    }

    const APP_U32 u32CamCnt = pstComCfgIni->u8CamCnt;
    SDK_HAL_SKEL_SETUP_ARGS_S *pSkelArgs    = NULL;
    SDK_HAL_SKEL_CHN_CFG_S    *pSkelChnCfg  = NULL;
    MEDIA_CFG_SKEL_CB_PARAM_S *pSkelCbParam = NULL;

    SAMPLE_CHECK((0 == u32CamCnt || u32CamCnt > APP_MAX_CAMERA_NUM), APP_ERR_INVALID_PARAM);

    if (!pstComCfgIni->bSkelEnable) {
        /* Empty configuration keeps the pointer valid; media_flow skips SKEL setup and its thread. */
        pSkelArgs = (SDK_HAL_SKEL_SETUP_ARGS_S*)calloc(1, sizeof(*pSkelArgs));
        SAMPLE_CHECK((!pSkelArgs), APP_ERR_MALLOC_FAILED);
        pSkelArgs->u32ChnCnt = 0;
        pSkelArgs->pChnCfg   = NULL;
        pstMediaCfg->pstSkelArgs = pSkelArgs;
        APP_LOG("SKEL disabled by ini ([Skel] enable=0)");
        return APP_SUCCESS;
    }

    pSkelArgs = (SDK_HAL_SKEL_SETUP_ARGS_S*)malloc(sizeof(SDK_HAL_SKEL_SETUP_ARGS_S));
    SAMPLE_CHECK((!pSkelArgs), APP_ERR_MALLOC_FAILED);
    memset(pSkelArgs, 0, sizeof(SDK_HAL_SKEL_SETUP_ARGS_S));

    pSkelChnCfg = (SDK_HAL_SKEL_CHN_CFG_S*)malloc(u32CamCnt * sizeof(SDK_HAL_SKEL_CHN_CFG_S));
    if (!pSkelChnCfg) { free(pSkelArgs); return APP_ERR_MALLOC_FAILED; }
    memset(pSkelChnCfg, 0, u32CamCnt * sizeof(SDK_HAL_SKEL_CHN_CFG_S));

    /* Flexible stRgnCfg[]: one entry per camera. */
    pSkelCbParam = (MEDIA_CFG_SKEL_CB_PARAM_S *)calloc(1, sizeof(*pSkelCbParam) +
                                                       u32CamCnt * sizeof(pSkelCbParam->stRgnCfg[0]));
    if (!pSkelCbParam) { free(pSkelChnCfg); free(pSkelArgs); return APP_ERR_MALLOC_FAILED; }
    {
        /* SKEL result boxes are drawn on the main stream channel of each camera (IVPS grp(cam)/chn0), which is what is actually
         * encoded and displayed. The handle ID is aligned with the SKEL rectangle slot of media_cfg_rgn_init. */
        pSkelCbParam->bFilterByStream = APP_TRUE;   /* One SKEL channel per camera; match results by nStreamId. */
        pSkelCbParam->u32RgnCnt = u32CamCnt;
        for (APP_U32 c = 0; c < u32CamCnt; c++) {
            const APP_S32 s32GrpMain = (APP_S32)c;
            const MEIDA_CFG_IVPS_FILTER_CFG_S *pMain = NULL;
            APP_U32 j;

            for (j = 0; pstMediaCfg->pIvpsChnCfg && j < MEDIA_IVPS_CHN_NUM; j++) {
                const MEIDA_CFG_IVPS_FILTER_CFG_S *pF = &pstMediaCfg->pIvpsChnCfg[j].stIvpsFilter[0];
                if (pF->s32IvpsGrp == s32GrpMain && pF->s32IvpsChn == 0 && APP_TRUE == pF->bChnEnable) {
                    pMain = pF;
                    break;
                }
            }
            if (!pMain) { continue; }

            pSkelCbParam->stRgnCfg[c].bEnable        = APP_TRUE;
            pSkelCbParam->stRgnCfg[c].s32IvpsGrp     = pMain->s32IvpsGrp;
            pSkelCbParam->stRgnCfg[c].s32IvpsChn     = pMain->s32IvpsChn;
            pSkelCbParam->stRgnCfg[c].u32RgnHandleId = c * 2 + 1;   /* OSD slot, SKEL rect is +1 */
            pSkelCbParam->stRgnCfg[c].u32Width       = pMain->u32Width;
            pSkelCbParam->stRgnCfg[c].u32Height      = pMain->u32Height;
        }
    }
    for (APP_U32 c = 0; c < u32CamCnt; c++) {
        APP_U32 u32TapW = MEDIA_SKEL_CHN_WIDTH;
        APP_U32 u32TapH = MEDIA_SKEL_CHN_HEIGHT;
        APP_U32 j;

        if (com_cfg_is_stereo_cam(pstComCfgIni, c)) {
            pSkelChnCfg[c].bChnEnable = APP_FALSE;
            continue;
        }
        /* Reuse the SKEL tap geometry already computed for this group by media_cfg_ivps_init(). */
        for (j = 0; pstMediaCfg->pIvpsChnCfg && j < MEDIA_IVPS_CHN_NUM; j++) {
            const MEIDA_CFG_IVPS_FILTER_CFG_S *pF = &pstMediaCfg->pIvpsChnCfg[j].stIvpsFilter[0];
            if (pF->bChnEnable && pF->s32IvpsGrp == (APP_S32)c &&
                pF->eFunc == MEIDA_IVPS_CHN_FUNC_SKEL) {
                u32TapW = pF->u32Width;
                u32TapH = pF->u32Height;
                break;
            }
        }
        pSkelChnCfg[c].bChnEnable         = APP_TRUE;
        pSkelChnCfg[c].ePpl               = SDK_HAL_SKEL_PPL;
        /* nWidth/nHeight describe the source frame size received by the library; internally it scales to the model size
         * indicated by the model directory (see below). */
        pSkelChnCfg[c].u32Width           = u32TapW;
        pSkelChnCfg[c].u32Height          = u32TapH;
        /* Matches the official sample (app/sample/skel): nFrameDepth=1, nFrameCacheDepth=0. */
        pSkelChnCfg[c].u32FrameDepth      = 1;
        pSkelChnCfg[c].u32FrameCacheDepth = 0;
        pSkelChnCfg[c].u32NpuType         = 0;
        pSkelChnCfg[c].s32SkelChn         = (APP_S32)c;   /* One SKEL channel number per sensor */
        pSkelChnCfg[c].func_cb            = media_cfg_skel_cb;
        pSkelChnCfg[c].pUserData          = pSkelCbParam;
    }
    pSkelArgs->u32ChnCnt     = u32CamCnt;   /* One SKEL channel per sensor */
    pSkelArgs->pChnCfg       = pSkelChnCfg;
    /* SKEL only takes the model deployment directory; the platform macro picks the
     * AX615 flat layout or the AX650 <W>x<H>/full layout. */
    {
        static APP_CHAR szSkelModelPath[APP_PATH_LEN] = {0};
        SDK_HAL_SKEL_MODEL_PATH_BUF(szSkelModelPath, sizeof(szSkelModelPath), APP_SKEL_MODEL_PATH,
                                 MEDIA_SKEL_MODEL_WIDTH, MEDIA_SKEL_MODEL_HEIGHT);
        pSkelArgs->pStrModelPath = szSkelModelPath;
        APP_LOG("SKEL model root: %s (model %ux%u)", szSkelModelPath,
                (APP_U32)MEDIA_SKEL_MODEL_WIDTH, (APP_U32)MEDIA_SKEL_MODEL_HEIGHT);
    }

    pstMediaCfg->pstSkelArgs = pSkelArgs;
    return APP_SUCCESS;
}

/**
 * @brief   Data-driven IVES motion-detection setup from the func=ives path.
 *
 * One motion-detection channel is created from the single func=ives path (if any); its source
 * dimensions come from the path itself so the detection window matches the IVPS tap feeding it.
 * When no func=ives path exists the channel is created disabled and media_flow skips the IVES
 * setup and its thread, exactly like the role-driven [Ives] enable=0 case.
 *
 * @param[in]  pstComCfgIni INI configuration; input.
 * @param[out] pstMediaCfg  Media configuration; output (writes pstIvesMdArgs).
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 */
static APP_S32 media_cfg_ives_init_paths(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    SDK_HAL_IVES_MD_SETUP_ARGS_S *pIvesArgs     = NULL;
    SDK_HAL_IVES_MD_CHN_CFG_S    *pIvesMdChnCfg = NULL;
    const COM_CFG_PATH_S *pIvesPath = NULL;
    APP_U32 i = 0;

    for (i = 0; i < pstComCfgIni->u32PathCnt; i++) {
        if (COM_CFG_PATH_FUNC_IVES == pstComCfgIni->stPath[i].eFunc) {
            pIvesPath = &pstComCfgIni->stPath[i];
            break;
        }
    }

    pIvesArgs = (SDK_HAL_IVES_MD_SETUP_ARGS_S*)calloc(1, sizeof(*pIvesArgs));
    SAMPLE_CHECK((!pIvesArgs), APP_ERR_MALLOC_FAILED);

    pIvesMdChnCfg = (SDK_HAL_IVES_MD_CHN_CFG_S*)calloc(1, sizeof(*pIvesMdChnCfg));
    if (!pIvesMdChnCfg) { free(pIvesArgs); return APP_ERR_MALLOC_FAILED; }

    pIvesMdChnCfg[0].bChnEnable = pIvesPath ? APP_TRUE : APP_FALSE;
    pIvesMdChnCfg[0].mdChn      = 0;
    pIvesMdChnCfg[0].enAlgMode  = SDK_HAL_IVES_ALG_MODE_REF;
    pIvesMdChnCfg[0].u32MbSize  = APP_MD_DEF_MB_SIZE_W;
    pIvesMdChnCfg[0].u32Width   = pIvesPath ? pIvesPath->u32Width  : MEDIA_IVES_MD_WIDTH;
    pIvesMdChnCfg[0].u32Height  = pIvesPath ? pIvesPath->u32Height : MEDIA_IVES_MD_HEIGHT;
    /* The MD detection window must be a whole number of macro blocks (mbSize), so round the
     * path geometry down: the IVPS tap may be e.g. 640x360 while MD processes a 640x352 region. */
    pIvesMdChnCfg[0].u32Width  &= ~(pIvesMdChnCfg[0].u32MbSize - 1);
    pIvesMdChnCfg[0].u32Height &= ~(pIvesMdChnCfg[0].u32MbSize - 1);
    pIvesMdChnCfg[0].u8ThrY     = 50;

    pIvesArgs->u32ChnCnt = 1;
    pIvesArgs->pChnCfg   = pIvesMdChnCfg;
    pstMediaCfg->pstIvesMdArgs = pIvesArgs;
    APP_LOG("IVES (data-driven): %s", pIvesPath ? "func=ives path enabled" : "no func=ives path");
    return APP_SUCCESS;
}

/**
 * @brief   IVES motion detection Setup parameter initialization.
 *
 * One motion detection channel per camera, fed by the 640x360 IVPS tap of that sensor
 * (MEIDA_IVPS_CHN_FUNC_IVES), so the detection window is 640x352: both 640 and 352 are
 * multiples of the 32px macroblock, while the tap height 360 is not.
 *
 * @param[in]  pstComCfgIni INI configuration; input.
 * @param[out] pstMediaCfg  Media configuration; output (writes pstIvesMdArgs).
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note    The channel table is indexed by camera number. Stereo cameras and cameras beyond
 *          APP_MD_CHN_NUM stay disabled; the IVPS tap follows the same rule.
 */
static APP_S32 media_cfg_ives_init(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    SAMPLE_CHECK((!pstComCfgIni || !pstMediaCfg), APP_ERR_POINTER_INVALID);

    /* Data-driven mode: when [pathN] sections are present, build the single IVES channel from the
     * func=ives path instead of the legacy one-per-sensor role-driven layout below. */
    if (pstComCfgIni->u32PathCnt > 0) {
        return media_cfg_ives_init_paths(pstComCfgIni, pstMediaCfg);
    }

    SDK_HAL_IVES_MD_SETUP_ARGS_S *pIvesArgs     = NULL;
    SDK_HAL_IVES_MD_CHN_CFG_S    *pIvesMdChnCfg = NULL;
    APP_U32 u32CamCnt = pstComCfgIni->u8CamCnt;

    SAMPLE_CHECK((0 == u32CamCnt || u32CamCnt > APP_MAX_CAMERA_NUM), APP_ERR_INVALID_PARAM);

    if (!pstComCfgIni->bIvesEnable) {
        /* Empty configuration keeps the pointer valid; media_flow skips IVES setup and its thread. */
        pIvesArgs = (SDK_HAL_IVES_MD_SETUP_ARGS_S*)calloc(1, sizeof(*pIvesArgs));
        SAMPLE_CHECK((!pIvesArgs), APP_ERR_MALLOC_FAILED);
        pIvesArgs->u32ChnCnt = 0;
        pIvesArgs->pChnCfg   = NULL;
        pstMediaCfg->pstIvesMdArgs = pIvesArgs;
        APP_LOG("IVES disabled by ini ([Ives] enable=0)");
        return APP_SUCCESS;
    }

    pIvesArgs = (SDK_HAL_IVES_MD_SETUP_ARGS_S*)malloc(sizeof(SDK_HAL_IVES_MD_SETUP_ARGS_S));
    SAMPLE_CHECK((!pIvesArgs), APP_ERR_MALLOC_FAILED);
    memset(pIvesArgs, 0, sizeof(SDK_HAL_IVES_MD_SETUP_ARGS_S));

    pIvesMdChnCfg = (SDK_HAL_IVES_MD_CHN_CFG_S*)malloc(u32CamCnt * sizeof(SDK_HAL_IVES_MD_CHN_CFG_S));
    if (!pIvesMdChnCfg) { free(pIvesArgs); return APP_ERR_MALLOC_FAILED; }
    memset(pIvesMdChnCfg, 0, u32CamCnt * sizeof(SDK_HAL_IVES_MD_CHN_CFG_S));

    for (APP_U32 c = 0; c < u32CamCnt; c++) {
        if (com_cfg_is_stereo_cam(pstComCfgIni, c) || c >= APP_MD_CHN_NUM) {
            pIvesMdChnCfg[c].bChnEnable = APP_FALSE;
            continue;
        }
        pIvesMdChnCfg[c].bChnEnable = APP_TRUE;
        pIvesMdChnCfg[c].mdChn      = (APP_S32)c;      /* One motion detection channel per sensor */
        pIvesMdChnCfg[c].enAlgMode  = SDK_HAL_IVES_ALG_MODE_REF;
        pIvesMdChnCfg[c].u32Width   = MEDIA_IVES_MD_WIDTH;
        pIvesMdChnCfg[c].u32Height  = MEDIA_IVES_MD_HEIGHT;
        pIvesMdChnCfg[c].u32MbSize  = APP_MD_DEF_MB_SIZE_W;
        pIvesMdChnCfg[c].u8ThrY     = 50;
    }
    /* The HAL exposes only APP_MD_CHN_NUM MD channels; cameras beyond it keep their entry
     * disabled above and the array is truncated to the channels that can actually exist. */
    pIvesArgs->u32ChnCnt = (u32CamCnt > APP_MD_CHN_NUM) ? APP_MD_CHN_NUM : u32CamCnt;
    pIvesArgs->pChnCfg   = pIvesMdChnCfg;

    pstMediaCfg->pstIvesMdArgs = pIvesArgs;
    return APP_SUCCESS;
}

/**
 * @brief   Audio AI + AO Setup parameter initialization.
 *
 * Fixed G711A mono capture + G711A decode playback, with sample rate and period taken from the APP_AUDIO_* constants.
 *
 * @param[out] pstMediaCfg Media configuration; output (writes pstAudioAiArgs / pstAudioAoArgs).
 *
 * @return  APP_SUCCESS on success; APP_ERR_MALLOC_FAILED on failure.
 *
 * @note    Audio is an auxiliary pipeline: only parameters are built here, and media_flow only warns when the actual setup fails.
 * @note    The AI/AO card/device numbers are board-fixed values and must match the nodes under /dev/snd.
 */
static APP_S32 media_cfg_audio_init(MEDIA_CFG_S *pstMediaCfg)
{
    SDK_HAL_AUDIO_AI_SETUP_ARGS_S *pAudioAiArgs = NULL;
    SDK_HAL_AUDIO_AO_SETUP_ARGS_S *pAudioAoArgs = NULL;

    pAudioAiArgs = (SDK_HAL_AUDIO_AI_SETUP_ARGS_S*)malloc(sizeof(SDK_HAL_AUDIO_AI_SETUP_ARGS_S));
    SAMPLE_CHECK((!pAudioAiArgs), APP_ERR_MALLOC_FAILED);
    memset(pAudioAiArgs, 0, sizeof(SDK_HAL_AUDIO_AI_SETUP_ARGS_S));
    pAudioAiArgs->stAiCfg.u8Card            = 0;
    pAudioAiArgs->stAiCfg.u8Device          = SDK_HAL_AUDIO_AI_DEVICE; /* per-platform ALSA capture device */
    pAudioAiArgs->stAiCfg.u32ChnCnt         = SDK_HAL_AUDIO_AI_CHN_CNT; /* per-platform AI channel count */
    pAudioAiArgs->stAiCfg.enSampleRate      = APP_AUDIO_SAMPLE_RATE;
    pAudioAiArgs->stAiCfg.enBitwidth        = SDK_HAL_AUDIO_BIT_WIDTH_16;
    pAudioAiArgs->stAiCfg.enLayoutMode      = SDK_HAL_AI_LAYOUT_MIC_REF;
    pAudioAiArgs->stAencCfg.u8AencChn       = 0;
    pAudioAiArgs->stAencCfg.enType          = SDK_HAL_AUDIO_PAYLOAD_G711A;
    pAudioAiArgs->stAencCfg.u32PtNumPerFrm  = 1024;  /* Standard samples per G711A frame, aligned with sample_audio */
    pAudioAiArgs->stAencCfg.u32BufSize      = 8;
    pAudioAiArgs->u32PoolBlkSize            = APP_AUDIO_POOL_BLK_SIZE;
    pAudioAiArgs->u32PoolBlkCnt             = APP_AUDIO_POOL_BLK_CNT;


    pAudioAoArgs = (SDK_HAL_AUDIO_AO_SETUP_ARGS_S*)malloc(sizeof(SDK_HAL_AUDIO_AO_SETUP_ARGS_S));
    if (!pAudioAoArgs) { free(pAudioAiArgs); return APP_ERR_MALLOC_FAILED; }
    memset(pAudioAoArgs, 0, sizeof(SDK_HAL_AUDIO_AO_SETUP_ARGS_S));
    pAudioAoArgs->stAoCfg.u8Card            = 0;
    pAudioAoArgs->stAoCfg.u8Device          = SDK_HAL_AUDIO_AO_DEVICE; /* per-platform ALSA playback device */
    pAudioAoArgs->stAoCfg.u32ChnCnt         = SDK_HAL_AUDIO_AO_CHN_CNT; /* per-platform AO channel count */
    pAudioAoArgs->stAoCfg.enSampleRate      = APP_AUDIO_SAMPLE_RATE;
    pAudioAoArgs->stAoCfg.enBitwidth        = SDK_HAL_AUDIO_BIT_WIDTH_16;
    pAudioAoArgs->stAoCfg.enSoundmode       = SDK_HAL_AUDIO_AO_STEREO ?
                                                  SDK_HAL_AUDIO_SOUND_MODE_STEREO :
                                                  SDK_HAL_AUDIO_SOUND_MODE_MONO;
    pAudioAoArgs->stAdecCfg.u8AdecChn       = 0;
    pAudioAoArgs->stAdecCfg.enType          = SDK_HAL_AUDIO_PAYLOAD_G711A;
    pAudioAoArgs->stAdecCfg.u32PtNumPerFrm  = APP_AUDIO_PERIOD_SIZE;
    pAudioAoArgs->stAdecCfg.u32BufSize      = 8;
    pAudioAoArgs->u32PoolBlkSize            = APP_AUDIO_POOL_BLK_SIZE;
    pAudioAoArgs->u32PoolBlkCnt             = APP_AUDIO_POOL_BLK_CNT;

    pstMediaCfg->pstAudioAiArgs = pAudioAiArgs;
    pstMediaCfg->pstAudioAoArgs = pAudioAoArgs;
    return APP_SUCCESS;
}

/**
 * @brief Fill the OSD fields shared by every RGN handle.
 *
 * @note  A color-inversion threshold of the full 0..255 range means no inversion.
 */
static APP_VOID media_cfg_rgn_fill_osd_common(SDK_HAL_RGN_HANDLE_CFG_S *pCfg,
                                             APP_S32 s32IvpsGrp,
                                             APP_S32 s32IvpsChn,
                                             APP_BOOL bSingleCanvas,
                                             SDK_HAL_PIXEL_FORMAT_E eFormat,
                                             APP_U32 u32Width,
                                             APP_U32 u32Height,
                                             APP_S16 s16Zindex,
                                             SDK_HAL_RGN_CANVAS_SOURCE_E enCanvasSource,
                                             APP_S32 s32StartX,
                                             APP_S32 s32StartY)
{
    const APP_U16 u16Alpha = SDK_HAL_RGN_DEFAULT_ALPHA;

    pCfg->bSingleCanvas   = bSingleCanvas;
    pCfg->eFormat         = eFormat;
    pCfg->u32Width        = u32Width;
    pCfg->u32Height       = u32Height;
    pCfg->s16Zindex       = s16Zindex;
    pCfg->u16Alpha        = u16Alpha;
    pCfg->enCanvasSource  = enCanvasSource;

    pCfg->stRgnAttr.bShow = APP_TRUE;
    pCfg->stRgnAttr.eType = SDK_HAL_IVPS_RGN_TYPE_OSD;

    pCfg->stRgnAttr.s32IvpsGrp = s32IvpsGrp;
    pCfg->stRgnAttr.s32IvpsChn = s32IvpsChn;
    pCfg->stRgnAttr.stOsdAttr.s32StartX = s32StartX;
    pCfg->stRgnAttr.stOsdAttr.s32StartY = s32StartY;
    /* The per-display alpha follows the IVPS convention 0..1024 (fully opaque = 1024). */
    pCfg->stRgnAttr.stOsdAttr.u16Alpha  = 1024;
    pCfg->stRgnAttr.stOsdAttr.u32Color  = 0;
    pCfg->stRgnAttr.stOsdAttr.bColorInv = APP_FALSE;
    pCfg->stRgnAttr.stOsdAttr.u32ColorInv       = 0x000000;
    pCfg->stRgnAttr.stOsdAttr.u16ColorInvThrLo  = 0;
    pCfg->stRgnAttr.stOsdAttr.u16ColorInvThrHi  = 0;
}

/**
 * @brief Fill the system-timestamp RGN configuration (seconds resolution).
 *
 * @return None.
 *
 * @note  The bitmap is redrawn periodically by sdk_hal_nt/com_bitmap; this function only defines the geometry and format
 *        and not the time content itself.

 */
static APP_VOID media_cfg_rgn_fill_time_osd(SDK_HAL_RGN_HANDLE_CFG_S *pCfg,
                                           APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn)
{
    media_cfg_rgn_fill_osd_common(pCfg, s32IvpsGrp, s32IvpsChn, APP_FALSE, SDK_HAL_PIXEL_FORMAT_BITMAP,
                                  512, 64, 1, SDK_HAL_RGN_CANVAS_SOURCE_TYPE,
                                  16, 96);
    pCfg->stBitmapAttr.eType = COM_BITMAP_GEN_TYPE_TIME_STAMP;
    pCfg->stBitmapAttr.eAlign = COM_BITMAP_GEN_ALIGN_LEFT_TOP;
    pCfg->stBitmapAttr.eDateFmt = COM_BITMAP_GEN_DATE_YYMMDD_HHmmSS;
    pCfg->stBitmapAttr.u32OsdWidth = pCfg->u32Width;
    pCfg->stBitmapAttr.u32OsdHeight = pCfg->u32Height;
    pCfg->stBitmapAttr.s32StartX = 0;
    pCfg->stBitmapAttr.s32StartY = 0;
    pCfg->stBitmapAttr.u32FontSize = 48;

}

/**
 * @brief Fill the SKEL detection-box RGN configuration.
 *
 * A RECT region on the main stream filter; it draws no bitmap, so its canvas size is 0 and
 * sdk_hal_rgn allocates no canvas for it. It starts hidden and is shown by the SKEL callback.
 *
 * @param[out] pCfg       RGN handle configuration to fill; output.
 * @param[in]  s32IvpsGrp IVPS group number for the overlay; input.
 * @param[in]  s32IvpsChn IVPS channel number for the overlay; input.
 *
 * @return None.
 */
static APP_VOID media_cfg_rgn_fill_skel_rect(SDK_HAL_RGN_HANDLE_CFG_S *pCfg, APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn)
{
    media_cfg_rgn_fill_osd_common(pCfg, s32IvpsGrp, s32IvpsChn, APP_TRUE, SDK_HAL_PIXEL_FORMAT_ARGB1555,
                                  0, 0, 4, SDK_HAL_RGN_CANVAS_SOURCE_NONE, 0, 0);
    pCfg->stRgnAttr.bShow = APP_FALSE;
    pCfg->stRgnAttr.eType = SDK_HAL_IVPS_RGN_TYPE_RECT;
}

/**
 * @brief Fill the static-logo RGN configuration for one encode channel.
 *
 * The canvas is pre-filled from a raw bitmap file at handle creation, so the logo costs one
 * canvas buffer and no per-frame work. It is drawn by the same overlay stage as the timestamp,
 * below it (zIndex 0), matching the vendor layout.
 */
static APP_VOID media_cfg_rgn_fill_logo_osd(SDK_HAL_RGN_HANDLE_CFG_S *pCfg,
                                           APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn)
{
    media_cfg_rgn_fill_osd_common(pCfg, s32IvpsGrp, s32IvpsChn, APP_TRUE,
                                  SDK_HAL_PIXEL_FORMAT_BITMAP_4, 256, 64, 0,
                                  SDK_HAL_RGN_CANVAS_SOURCE_FILE, 160, 160);
    (void)snprintf(pCfg->szBitmapFile, sizeof(pCfg->szBitmapFile), "%s", PLAT_RGN_LOGO_FILE);
}

/**
 * @brief Fill the privacy-mosaic RGN configuration of one IVPS group.
 *
 * A MOSAIC region is group-scoped: it is bound to the group instead of one output channel, so a
 * single handle covers every channel the group fans out to.
 */
static APP_VOID media_cfg_rgn_fill_mosaic(SDK_HAL_RGN_HANDLE_CFG_S *pCfg, APP_S32 s32IvpsGrp)
{
    memset(pCfg, 0, sizeof(*pCfg));
    pCfg->bSingleCanvas            = APP_TRUE;
    pCfg->eFormat                  = SDK_HAL_PIXEL_FORMAT_ARGB8888;
    pCfg->u32Width                 = 240;
    pCfg->u32Height                = 180;
    pCfg->s16Zindex                = 3;
    pCfg->u16Alpha                 = SDK_HAL_RGN_DEFAULT_ALPHA;
    pCfg->enCanvasSource           = SDK_HAL_RGN_CANVAS_SOURCE_NONE;
    pCfg->stRgnAttr.bShow          = APP_TRUE;
    pCfg->stRgnAttr.eType          = SDK_HAL_IVPS_RGN_TYPE_MOSAIC;
    pCfg->stRgnAttr.s32IvpsGrp     = s32IvpsGrp;
    pCfg->stRgnAttr.s32IvpsChn     = SDK_HAL_RGN_IVPS_GRP_CHN;
    pCfg->stRgnAttr.stMosaic.stRect.nX = 520;
    pCfg->stRgnAttr.stMosaic.stRect.nY = 220;
    pCfg->stRgnAttr.stMosaic.stRect.nW = 240;
    pCfg->stRgnAttr.stMosaic.stRect.nH = 180;
    pCfg->stRgnAttr.stMosaic.eBklSize = SDK_HAL_IVPS_MOSAIC_BLK_SIZE_64;
}

/**
 * @brief   Data-driven RGN setup from the flexible path table.
 *
 * Handles are laid out from stPath[] instead of a fixed per-camera mapping: every OSD-enabled
 * encode path owns one timestamp OSD handle, followed by one SKEL detection-box rectangle per
 * OSD-enabled H.26x encode path that observes the same IVPS group as the func=skel path. The SKEL
 * rectangle slots start at media_cfg_rgn_osd_paths(), which media_cfg_skel_init_paths() also uses
 * as its handle base, keeping both layouts in agreement.
 *
 * @param[in]  pstComCfgIni INI configuration; input.
 * @param[out] pstMediaCfg  Media configuration; output (writes pstRgnArgs).
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 */
static APP_S32 media_cfg_rgn_init_paths(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    SDK_HAL_RGN_SETUP_ARGS_S *pRgnArgs = NULL;
    SDK_HAL_RGN_HANDLE_CFG_S *pRgnHandleCfg = NULL;
    const APP_S32 s32SkelGrp = media_cfg_skel_src_grp(pstComCfgIni);
    APP_U32 u32HandleCnt = 0;
    APP_U32 u32RgnCnt = 0;
    APP_U32 i;

    pRgnArgs = (SDK_HAL_RGN_SETUP_ARGS_S*)calloc(1, sizeof(*pRgnArgs));
    SAMPLE_CHECK((!pRgnArgs), APP_ERR_MALLOC_FAILED);

    /* Count the handles first: one timestamp OSD per OSD-enabled encode path, plus one SKEL
     * rectangle per OSD-enabled H.26x path observing the SKEL group. */
    {
        APP_U32 u32OsdCnt  = 0;
        APP_U32 u32RectCnt = 0;

        for (i = 0; i < pstComCfgIni->u32PathCnt; i++) {
            const COM_CFG_PATH_S *pPath = &pstComCfgIni->stPath[i];

            if (COM_CFG_PATH_FUNC_VENC != pPath->eFunc || !pPath->bOsd) {
                continue;
            }
            u32OsdCnt++;
            if (2 != pPath->nCodec && s32SkelGrp >= 0 && pPath->s32IvpsGrp == s32SkelGrp) {
                u32RectCnt++;
            }
        }
        /* The logo rides on the same channels as the timestamp; the mosaic is group-scoped so it
         * is one handle per camera group. */
        u32HandleCnt = u32OsdCnt * (PLAT_RGN_OSD_LOGO ? 2u : 1u) + u32RectCnt;
        if (PLAT_RGN_OSD_MOSAIC) {
            u32HandleCnt += pstComCfgIni->u8CamCnt;
        }
    }

    pRgnHandleCfg = (SDK_HAL_RGN_HANDLE_CFG_S*)calloc(u32HandleCnt, sizeof(*pRgnHandleCfg));
    if (u32HandleCnt > 0 && !pRgnHandleCfg) { free(pRgnArgs); return APP_ERR_MALLOC_FAILED; }
    u32HandleCnt = 0;

    /* Every OSD-enabled encode path gets a timestamp OSD handle (and, on platforms whose vendor
     * layout had one, a static logo handle on the same channel). */
    for (i = 0; i < pstComCfgIni->u32PathCnt; i++) {
        const COM_CFG_PATH_S *pPath = &pstComCfgIni->stPath[i];

        if (COM_CFG_PATH_FUNC_VENC != pPath->eFunc || !pPath->bOsd) {
            continue;
        }
        media_cfg_rgn_fill_time_osd(&pRgnHandleCfg[u32HandleCnt], pPath->s32IvpsGrp, pPath->s32IvpsChn);
        pRgnHandleCfg[u32HandleCnt].bEnable = APP_TRUE;
        u32HandleCnt++;

        if (PLAT_RGN_OSD_LOGO) {
            media_cfg_rgn_fill_logo_osd(&pRgnHandleCfg[u32HandleCnt], pPath->s32IvpsGrp, pPath->s32IvpsChn);
            pRgnHandleCfg[u32HandleCnt].bEnable = APP_TRUE;
            u32HandleCnt++;
        }
    }

    if (PLAT_RGN_OSD_MOSAIC) {
        /* One privacy mosaic per camera group: bound to the group, so it covers every channel. */
        for (i = 0; i < pstComCfgIni->u8CamCnt; i++) {
            media_cfg_rgn_fill_mosaic(&pRgnHandleCfg[u32HandleCnt], (APP_S32)i);
            pRgnHandleCfg[u32HandleCnt].bEnable = APP_TRUE;
            u32HandleCnt++;
        }
    }

    /* SKEL result rectangles; ids match media_cfg_skel_init_paths()'s base + index layout. */
    for (i = 0; i < pstComCfgIni->u32PathCnt; i++) {
        const COM_CFG_PATH_S *pPath = &pstComCfgIni->stPath[i];

        if (COM_CFG_PATH_FUNC_VENC != pPath->eFunc || !pPath->bOsd || 2 == pPath->nCodec ||
            s32SkelGrp < 0 || pPath->s32IvpsGrp != s32SkelGrp) {
            continue;
        }
        media_cfg_rgn_fill_skel_rect(&pRgnHandleCfg[u32HandleCnt], pPath->s32IvpsGrp, pPath->s32IvpsChn);
        pRgnHandleCfg[u32HandleCnt].bEnable = APP_TRUE;
        u32HandleCnt++;
        u32RgnCnt++;
    }

    pRgnArgs->u32HandleNum = u32HandleCnt;
    pRgnArgs->pHandleCfg   = pRgnHandleCfg;
    pstMediaCfg->pstRgnArgs = pRgnArgs;
    APP_LOG("RGN config (data-driven): %u handle(s)", u32HandleCnt);
    return APP_SUCCESS;
}

/**
 * @brief   RGN Setup parameter initialization.
 *
 * Creates, per streaming camera, a timestamp OSD handle and a SKEL detection-box rectangle handle
 * on the main stream; the position in the table is the handle ID, which must be contiguous,
 * otherwise sdk_hal_rgn indexes the wrong entry.

 *
 * @param[in]  pstComCfgIni INI configuration; input.
 * @param[out] pstMediaCfg  Media configuration; output (writes pstRgnArgs).
 *
 * @return  APP_SUCCESS on success; APP_ERR_POINTER_INVALID / APP_ERR_MALLOC_FAILED on failure.
 *
 * @note    Handle IDs are derived from the camera number (camera * 2 + slot):
 *          media_cfg_skel_cb uses "camera number == nStreamId" to select the RGN to update.
 */
static APP_S32 media_cfg_rgn_init(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    SAMPLE_CHECK((!pstComCfgIni || !pstMediaCfg), APP_ERR_POINTER_INVALID);

    /* Data-driven mode: when [pathN] sections are present, lay out RGN handles from the path
     * table instead of the legacy per-camera mapping below. */
    if (pstComCfgIni->u32PathCnt > 0) {
        return media_cfg_rgn_init_paths(pstComCfgIni, pstMediaCfg);
    }

    APP_U32 u32CamCnt;

    SDK_HAL_RGN_SETUP_ARGS_S *pRgnArgs = NULL;
    SDK_HAL_RGN_HANDLE_CFG_S *pRgnHandleCfg = NULL;
    APP_U32 u32HandleCnt = 0;
    APP_U32 cam;

    SAMPLE_CHECK((!pstComCfgIni || !pstMediaCfg), APP_ERR_POINTER_INVALID);

    u32CamCnt = pstComCfgIni->u8CamCnt;
    SAMPLE_CHECK((0 == u32CamCnt || u32CamCnt > APP_MAX_CAMERA_NUM), APP_ERR_INVALID_PARAM);

    pRgnArgs = (SDK_HAL_RGN_SETUP_ARGS_S *)calloc(1, sizeof(*pRgnArgs));
    SAMPLE_CHECK((!pRgnArgs), APP_ERR_MALLOC_FAILED);

    /* Count the handles first: timestamp OSD + optional SKEL rect per non-stereo camera. The
     * camera*stride layout is kept, so a handle id still equals its table position. */
    {
        const APP_U32 u32Stride = pstComCfgIni->bSkelEnable ? 2u : 1u;

        for (cam = 0; !pstComCfgIni->bMultiGrideDisplay && cam < u32CamCnt; cam++) {
            if (com_cfg_is_stereo_cam(pstComCfgIni, cam)) {
                continue;
            }
            u32HandleCnt = cam * u32Stride + u32Stride;
        }
    }

    pRgnHandleCfg = (SDK_HAL_RGN_HANDLE_CFG_S *)calloc(u32HandleCnt, sizeof(*pRgnHandleCfg));
    if (u32HandleCnt > 0 && !pRgnHandleCfg) {
        free(pRgnArgs);
        return APP_ERR_MALLOC_FAILED;
    }
    u32HandleCnt = 0;

    /* Main stream overlays: timestamp OSD + SKEL detection-box rectangle.
     * The grid canvas no longer overlays timestamp/occlusion/mosaic;
     * occlusion and mosaic have been removed.
     * Both handles of a camera are attached to IVPS grp(cam)/chn0 filter0;
     * with [Skel] enable=0 there is no detection box, so only the OSD is created. */
    /* Grid mode has no per-camera main stream to attach the timestamp OSD to: the canvas is
     * composed after the taps, so the handles list stays empty in that mode. */
    for (cam = 0; !pstComCfgIni->bMultiGrideDisplay && cam < u32CamCnt; cam++) {
        const APP_U32 u32Stride = pstComCfgIni->bSkelEnable ? 2u : 1u;
        const APP_U32 u32Base   = cam * u32Stride;

        if (com_cfg_is_stereo_cam(pstComCfgIni, cam)) {
            continue;
        }
        media_cfg_rgn_fill_time_osd(&pRgnHandleCfg[u32Base], (APP_S32)cam, 0);
        pRgnHandleCfg[u32Base].bEnable = APP_TRUE;
        if (pstComCfgIni->bSkelEnable) {
            media_cfg_rgn_fill_skel_rect(&pRgnHandleCfg[u32Base + 1], (APP_S32)cam, 0);
            pRgnHandleCfg[u32Base + 1].bEnable = APP_TRUE;
        }
        u32HandleCnt = u32Base + u32Stride;

    }

    pRgnArgs->u32HandleNum  = u32HandleCnt;
    pRgnArgs->pHandleCfg    = pRgnHandleCfg;
    pstMediaCfg->pstRgnArgs = pRgnArgs;
    if (pstComCfgIni->bMultiGrideDisplay) {
        APP_LOG("RGN config: 0 handle(s) (grid-only, no main stream)");
    } else {
        APP_LOG("RGN config: %u main-stream handle(s) (%s)", u32HandleCnt,
                pstComCfgIni->bSkelEnable ? "timestamp OSD + SKEL rect per camera"
                                          : "timestamp OSD per camera, SKEL rect off");
    }

    return APP_SUCCESS;
}


/**
 * @brief   Link table configuration initialization.
 *
 * Only two links are registered: VIN pipe/chn0 -> IVPS grp(cam)/chn0, and
 * IVPS grp(cam)/chn0 -> VENC main(cam). The grid tap is a non-linked channel
 * fetched directly by the composer and does not appear in the link table.
 *
 * @param[in]  pstComCfgIni INI configuration; input.
 * @param[out] pstMediaCfg  Media configuration; output (writes pstLinkTable).
 *
 * @return  APP_SUCCESS on success; APP_ERR_MALLOC_FAILED on failure.
 *
 * @note    The link table is only a description; the actual creation is deferred to Step 12.1 of media_flow_setup
 *          because AX_SYS_Link requires both end modules to exist.
 * @note    The VIN side group number must come from ini u32PipeId and must not be derived from the camera index:
 *          in multi-camera mode pipe numbers are not contiguous, and deriving by index links to an unprogrammed pipe.
 */
/* media_cfg_path_vgp() and media_cfg_path_lowmem() are defined above media_cfg_mem_init()
 * so VB pool planning and link table assembly share the exact same HSK lowmem decision. */

/**
 * @brief   Data-driven link table: one VIN->IVPS entry per group plus one IVPS->VENC entry per
 *          linked [pathN] func=venc path.
 *
 * The VIN->IVPS entries run software-offline everywhere; the IVPS->VENC entries use the low-memory
 * ring only where media_cfg_path_lowmem() allows it (AX615), otherwise software-offline.
 *
 * @param   pstComCfgIni  [in]  INI configuration context
 * @param   pstMediaCfg   [out] media configuration struct pointer
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 */
static APP_S32 media_cfg_link_init_paths(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    SDK_HAL_LINK_TABLE_S *pstLinkTable = NULL;
    APP_U32 linkIdx = 0;
    APP_U32 i = 0;

    pstLinkTable = (SDK_HAL_LINK_TABLE_S *)calloc(1, sizeof(*pstLinkTable));
    SAMPLE_CHECK((!pstLinkTable), APP_ERR_MALLOC_FAILED);

    /* VIN -> IVPS: one link per used group; the source sensor is that group's first path. */
    for (APP_S32 s32Grp = 0; s32Grp < SDK_HAL_IVPS_MAX_GRP_NUM && linkIdx < SDK_HAL_MAX_LINK_NUM; s32Grp++) {
        APP_S32 s32Sensor = -1;

        for (i = 0; i < pstComCfgIni->u32PathCnt; i++) {
            if (pstComCfgIni->stPath[i].s32IvpsGrp == s32Grp) {
                s32Sensor = pstComCfgIni->stPath[i].s32Sensor;
                break;
            }
        }
        if (s32Sensor < 0 || s32Sensor >= (APP_S32)pstComCfgIni->u8CamCnt) {
            continue;
        }

        pstLinkTable->astLinks[linkIdx].stSrcMod.enModId  = SDK_HAL_MOD_ID_VIN;
        /* The VIN module's GrpId is the VIN pipe number, not the sensor index: with 4x imx678 the
         * pipes are 0/2/4/6 while the sensors are 0/1/2/3, so a sensor index would point the link
         * at a pipe nobody feeds. Read the pipe number the sensor config programmed. */
        pstLinkTable->astLinks[linkIdx].stSrcMod.s32GrpId = (APP_S32)pstComCfgIni->stCamera[s32Sensor].u32PipeId;
        pstLinkTable->astLinks[linkIdx].stSrcMod.s32ChnId = 0;
        pstLinkTable->astLinks[linkIdx].stDstMod.enModId  = SDK_HAL_MOD_ID_IVPS;
        pstLinkTable->astLinks[linkIdx].stDstMod.s32GrpId = s32Grp;
        pstLinkTable->astLinks[linkIdx].stDstMod.s32ChnId = 0;
        pstLinkTable->astLinks[linkIdx].bUseLinkV2 = APP_TRUE;
        pstLinkTable->astLinks[linkIdx].stLinkAttr.eDataFlowMode = SDK_HAL_MOD_DATA_FLOW_SW_OFFLINE;
        pstLinkTable->astLinks[linkIdx].stLinkAttr.nRingLineCnt  = 0;
        pstLinkTable->astLinks[linkIdx].bChnEnable = APP_TRUE;
        linkIdx++;
    }

    /* IVPS channel -> VENC channel for every linked VENC path. */
    for (i = 0; i < pstComCfgIni->u32PathCnt && linkIdx < SDK_HAL_MAX_LINK_NUM; i++) {
        const COM_CFG_PATH_S *pPath = &pstComCfgIni->stPath[i];
        SDK_HAL_LINK_ITEM_S *pLink = &pstLinkTable->astLinks[linkIdx];
        APP_BOOL bLowMem = media_cfg_path_lowmem(pstComCfgIni, i);
        const APP_BOOL bVgp = media_cfg_path_vgp(pPath);

        if (COM_CFG_PATH_FUNC_VENC != pPath->eFunc || !pPath->bLink) {
            continue;
        }
        if (!bLowMem && COM_CFG_LINK_MODE_OFFLINE != pPath->eLinkMode) {
            APP_LOG("link: grp%d chn%d %s HSK unavailable, using offline",
                    pPath->s32IvpsGrp, pPath->s32IvpsChn, bVgp ? "VGP" : "VPP");
        }

        pLink->stSrcMod.enModId  = SDK_HAL_MOD_ID_IVPS;
        pLink->stSrcMod.s32GrpId = pPath->s32IvpsGrp;
        pLink->stSrcMod.s32ChnId = pPath->s32IvpsChn;
        pLink->stDstMod.enModId  = SDK_HAL_MOD_ID_VENC;
        pLink->stDstMod.s32GrpId = 0;
        pLink->stDstMod.s32ChnId = pPath->s32VencChn;
        pLink->bUseLinkV2 = APP_TRUE;
        pLink->stLinkAttr.eDataFlowMode = bLowMem ? SDK_HAL_MOD_DATA_FLOW_SW_LOW_MEM
                                                  : SDK_HAL_MOD_DATA_FLOW_SW_OFFLINE;
        pLink->stLinkAttr.nRingLineCnt  = 0;   /* L3 fills the platform ring size */
        if (bLowMem) {
            pLink->stLinkAttr.eSrcEngine = bVgp ? SDK_HAL_ENGINE_VPP_VGP : SDK_HAL_ENGINE_VPP;
            pLink->stLinkAttr.eDstEngine = (2 == pPath->nCodec) ? SDK_HAL_ENGINE_JENC : SDK_HAL_ENGINE_VENC;
        }
        pLink->bChnEnable = APP_TRUE;
        APP_LOG("link: IVPS grp%d chn%d -> VENC chn%d (%s)", pPath->s32IvpsGrp,
                pPath->s32IvpsChn, pPath->s32VencChn, bLowMem ? "lowmem" : "offline");
        linkIdx++;
    }

    pstLinkTable->u32LinkCnt = linkIdx;
    pstMediaCfg->pstLinkTable = pstLinkTable;
    APP_LOG("front_ppl link table (data-driven): %u links", linkIdx);
    return APP_SUCCESS;
}


static APP_VOID media_cfg_legacy_add_ivps_venc(SDK_HAL_LINK_TABLE_S *p, APP_U32 *pn,
                                                APP_S32 s32Grp, APP_S32 s32Chn, APP_S32 s32Venc,
                                                SDK_HAL_MOD_DATA_FLOW_E eMode,
                                                SDK_HAL_ENGINE_E eSrc, SDK_HAL_ENGINE_E eDst)
{
    SDK_HAL_LINK_ITEM_S *pLink = &p->astLinks[*pn];

    pLink->stSrcMod.enModId  = SDK_HAL_MOD_ID_IVPS;
    pLink->stSrcMod.s32GrpId = s32Grp;
    pLink->stSrcMod.s32ChnId = s32Chn;
    pLink->stDstMod.enModId  = SDK_HAL_MOD_ID_VENC;
    pLink->stDstMod.s32GrpId = 0;
    pLink->stDstMod.s32ChnId = s32Venc;
    pLink->bUseLinkV2        = APP_TRUE;
    pLink->stLinkAttr.eDataFlowMode = eMode;
    pLink->stLinkAttr.nRingLineCnt  = 0;
    if (SDK_HAL_MOD_DATA_FLOW_SW_LOW_MEM == eMode) {
        pLink->stLinkAttr.eSrcEngine = eSrc;
        pLink->stLinkAttr.eDstEngine = eDst;
    }
    pLink->bChnEnable = APP_TRUE;
    (*pn)++;
}

/**
 * @brief Legacy per-channel [EncodeChnN] link table (AX615 compatibility).
 *
 * VIN -> IVPS and IVPS -> VENC links for the original AX615 channel plan:
 *   grp0 chn0 -> VENC0 main, grp0 chn1 -> VENC1 JPEG, grp0 chn2 -> VENC2 sub,
 *   grp1 chn0 -> VENC3 cam1 main.
 */
static APP_S32 media_cfg_link_init_legacy(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    SDK_HAL_LINK_TABLE_S *p = (SDK_HAL_LINK_TABLE_S *)calloc(1, sizeof(*p));
    APP_U32 n = 0;
    APP_U32 cam;

    SAMPLE_CHECK((!p), APP_ERR_MALLOC_FAILED);

    /* VIN pipe/chn0 -> IVPS grp(cam)/chn0 */
    for (cam = 0; cam < pstComCfgIni->u8CamCnt; cam++) {
        if (com_cfg_is_stereo_cam(pstComCfgIni, cam)) {
            continue;
        }
        p->astLinks[n].stSrcMod.enModId  = SDK_HAL_MOD_ID_VIN;
        p->astLinks[n].stSrcMod.s32GrpId = (APP_S32)pstComCfgIni->stCamera[cam].u32PipeId;
        p->astLinks[n].stSrcMod.s32ChnId = 0;
        p->astLinks[n].stDstMod.enModId  = SDK_HAL_MOD_ID_IVPS;
        p->astLinks[n].stDstMod.s32GrpId = (APP_S32)cam;
        p->astLinks[n].stDstMod.s32ChnId = 0;
        p->astLinks[n].bUseLinkV2        = APP_TRUE;
        p->astLinks[n].stLinkAttr.eDataFlowMode = SDK_HAL_MOD_DATA_FLOW_SW_OFFLINE;
        p->astLinks[n].stLinkAttr.nRingLineCnt  = 0;
        p->astLinks[n].bChnEnable        = APP_TRUE;
        n++;
    }

    /* grp0 chn0 -> VENC chn0 (cam0 main, HSK low-memory link) */
    media_cfg_legacy_add_ivps_venc(p, &n, 0, 0, 0,
                                   SDK_HAL_MOD_DATA_FLOW_SW_LOW_MEM,
                                   SDK_HAL_ENGINE_VPP, SDK_HAL_ENGINE_VENC);
    /* grp0 chn1 -> VENC chn1 (JPEG / JENC, HSK low-memory link through VGP) */
    media_cfg_legacy_add_ivps_venc(p, &n, 0, 1, 1,
                                   SDK_HAL_MOD_DATA_FLOW_SW_LOW_MEM,
                                   SDK_HAL_ENGINE_VPP_VGP, SDK_HAL_ENGINE_JENC);
    /* grp0 chn2 -> VENC chn2 (sub stream, software-offline) */
    media_cfg_legacy_add_ivps_venc(p, &n, 0, 2, 2,
                                   SDK_HAL_MOD_DATA_FLOW_SW_OFFLINE,
                                   SDK_HAL_ENGINE_VPP, SDK_HAL_ENGINE_VENC);
    /* grp1 chn0 -> VENC chn3 (cam1 main, multi-camera) */
    if (pstComCfgIni->u8CamCnt > 1) {
        media_cfg_legacy_add_ivps_venc(p, &n, 1, 0, 3,
                                       SDK_HAL_MOD_DATA_FLOW_SW_LOW_MEM,
                                       SDK_HAL_ENGINE_VPP, SDK_HAL_ENGINE_VENC);
    }

    p->u32LinkCnt = n;
    pstMediaCfg->pstLinkTable = p;
    APP_LOG("front_ppl link table (legacy EncodeChn layout): %u entries", n);
    return APP_SUCCESS;
}

static APP_S32 media_cfg_link_init(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    /* Data-driven mode: assemble the link table from [pathN] instead of the role-driven
     * sensor/grid layout below. */
    if (pstComCfgIni->u32PathCnt > 0) {
        return media_cfg_link_init_paths(pstComCfgIni, pstMediaCfg);
    }
    if (pstComCfgIni->bLegacyEncodeChn) {
        return media_cfg_link_init_legacy(pstComCfgIni, pstMediaCfg);
    }

    SDK_HAL_LINK_TABLE_S *p = (SDK_HAL_LINK_TABLE_S *)calloc(1, sizeof(*p));
    APP_U32 n = 0;
    APP_U32 cam;

    SAMPLE_CHECK((!p), APP_ERR_MALLOC_FAILED);

    /*==========================================================================
     * front_ppl Link table
     *
     * VIN side: the link GrpId is the VIN PIPE number and ChnId is the VIN channel number.
     * One pipe and three channels per camera -> three IVPS groups (old layout):
     *   cam c: pipe(c) chn0/chn1/chn2 -> IVPS grp(3c+0)/grp(3c+1)/grp(3c+2)
     * The pipe number is read from the ini (stCamera[c].u32PipeId), the same value that sdk_hal_sensor.c programs
     * for the single-pipe camera. Keeping a single data source avoids problems such as the link table pointing to a pipe
     * that nobody configured.
     * IVPS side: main/sub/timed JPEG taps are linked to their own encoding channels;
     *          SKEL/IVES/grid taps are not linked (frames are fetched by user-space consumers).
     *==========================================================================*/
    /* New PPL links:
     *   VIN pipe/chn0 -> IVPS grp(cam)/chn0
     *   IVPS grp(cam)/chn0 -> VENC main(cam)
     * The grid tap is a non-linked channel fetched directly by the composer and does not appear in the link table. */
    for (cam = 0; cam < pstComCfgIni->u8CamCnt; cam++) {
        const APP_U32 u32PipeId = pstComCfgIni->stCamera[cam].u32PipeId;

        if (com_cfg_is_stereo_cam(pstComCfgIni, cam)) {
            continue;
        }

        p->astLinks[n].stSrcMod.enModId  = SDK_HAL_MOD_ID_VIN;
        p->astLinks[n].stSrcMod.s32GrpId = (APP_S32)u32PipeId;
        p->astLinks[n].stSrcMod.s32ChnId = 0;
        p->astLinks[n].stDstMod.enModId  = SDK_HAL_MOD_ID_IVPS;
        p->astLinks[n].stDstMod.s32GrpId = (APP_S32)cam;
        p->astLinks[n].stDstMod.s32ChnId = 0;
        p->astLinks[n].bChnEnable = APP_TRUE;
        /* VIN hands frames to IVPS in software-offline mode; L3 decides whether to use LinkV2. */
        p->astLinks[n].bUseLinkV2 = APP_TRUE;
        p->astLinks[n].stLinkAttr.eDataFlowMode = SDK_HAL_MOD_DATA_FLOW_SW_OFFLINE;
        p->astLinks[n].stLinkAttr.nRingLineCnt  = 0;
        n++;
    }

    {
        /* Role-driven layout: every streaming sensor owns exactly one per-camera main stream;
         * several streams per camera are expressed with [pathN]. */
        const APP_U32 u32MainNum = pstComCfgIni->u8CamCnt;

        for (cam = 0; cam < u32MainNum; cam++) {
            if (com_cfg_is_stereo_cam(pstComCfgIni, cam)) {
                continue;
            }
            /* Skip disabled VENC channels (UVC-only disables per-camera main streams). */
            if (!pstMediaCfg->pstVencArgs || !pstMediaCfg->pstVencArgs->pChnCfg ||
                !pstMediaCfg->pstVencArgs->pChnCfg[cam].bChnEnable) {
                continue;
            }

            p->astLinks[n].stSrcMod.enModId  = SDK_HAL_MOD_ID_IVPS;
        p->astLinks[n].stSrcMod.s32GrpId = (APP_S32)cam;
        p->astLinks[n].stSrcMod.s32ChnId = 0;
        p->astLinks[n].stDstMod.enModId  = SDK_HAL_MOD_ID_VENC;
        p->astLinks[n].stDstMod.s32GrpId = 0;
            p->astLinks[n].stDstMod.s32ChnId = (APP_S32)cam;
            p->astLinks[n].bChnEnable = APP_TRUE;
            /* Main stream requests the low-memory slice link; L3 applies it where supported
             * and fills the platform ring size. */
            p->astLinks[n].bUseLinkV2 = APP_TRUE;
            p->astLinks[n].stLinkAttr.eDataFlowMode = SDK_HAL_MOD_DATA_FLOW_SW_LOW_MEM;
            p->astLinks[n].stLinkAttr.nRingLineCnt  = 0;
            p->astLinks[n].stLinkAttr.eSrcEngine    = SDK_HAL_ENGINE_VPP;
            p->astLinks[n].stLinkAttr.eDstEngine    = SDK_HAL_ENGINE_VENC;
            n++;
        }
    }

    p->u32LinkCnt = n;
    pstMediaCfg->pstLinkTable = p;
    APP_LOG("front_ppl link table: %u entries for %u sensor(s), stereo eyes excluded",
            n, pstComCfgIni->u8CamCnt);
    return APP_SUCCESS;
}

/**
 * @brief   UVC channel configuration (in-process gadget).
 *
 * Every single-camera stream is published over RTSP. One optional stream may additionally use UVC,
 * controlled by its own ini section:
 *   - the stitched grid canvas ([multiGrideDisplay] stream_out_mode=1) -> /dev/video0.
 * The stereo depth view is composed into that canvas, so it has no UVC device of its own.
 *
 * Generates one COM_UVC_CFG_S per UVC stream (device node /dev/video{i}, codec type and geometry taken from
 * the VENC configuration). com_uvc_init() then opens the whole table in one call; channels whose /dev/videoN
 * does not exist are skipped there.

 *
 * @param[in]  pstComCfgIni INI configuration; input.
 * @param[out] pstMediaCfg  Media configuration; output (UVC table, gadget description, RTSP count).
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note When no section selects UVC, pstRtspTable->u32ChnCnt is set to the full H26x count and nothing is allocated.
 * @note A UVC channel's device index follows its position in the table; the gadget creates uvc.0 first, so
 *       the grid canvas is /dev/video0 (control interface 0).
 */
static APP_S32 media_cfg_uvc_init(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    COM_UVC_CFG_S aCfg[2];
    COM_UVC_CFG_S *pCfg = NULL;
    const SDK_HAL_VENC_CHN_CFG_S *pVencChn = NULL;
    const SDK_HAL_VENC_SETUP_ARGS_S *pVencArgs = NULL;
    APP_U32 u32H26xCnt;
    APP_U32 u32MainNum;
    APP_U32 u32GridChn;
    APP_BOOL bColor = APP_FALSE;
    APP_U32 u32ColorW = 0;
    APP_U32 u32ColorH = 0;
    APP_U32 u32ColorFps = 0;
    APP_U32 u32ColorMaxSize = 0;
    APP_S32 s32Codec = COM_UVCG_CODEC_H264;
    APP_U32 u32Count = 0;
    APP_U32 i;

    SAMPLE_CHECK((!pstComCfgIni || !pstMediaCfg), APP_ERR_POINTER_INVALID);
    u32ColorFps = MEDIA_CFG_SENSOR_FPS(pstComCfgIni);

    u32H26xCnt = pstMediaCfg->stOutput.u32H26xChnCnt;
    /* Default: every H26x channel stays on RTSP. */
    pstMediaCfg->pstRtspTable->u32ChnCnt = u32H26xCnt;
    memset(&pstMediaCfg->stUvcGadgetCfg, 0, sizeof(pstMediaCfg->stUvcGadgetCfg));

    /* Each output stream chooses its own backend:
     *   single cameras -> always RTSP (not part of the UVC table);
     *   grid canvas    -> [multiGrideDisplay] stream_out_mode. */
    /* Take the pointer first, then check it, then dereference: keeping the null check and the
     * first dereference in one expression trips static analyzers (dereferenceBeforeCheck). */
    pVencArgs = pstMediaCfg->pstVencArgs;
    SAMPLE_CHECK((!pVencArgs), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((!pVencArgs->pChnCfg), APP_ERR_INVALID_PARAM);
    pVencChn = pVencArgs->pChnCfg;

    memset(aCfg, 0, sizeof(aCfg));

    /*==========================================================================
     * 1. Color channel: the multi-camera grid canvas (VENC[N], index = camera count)
     *==========================================================================*/
    u32MainNum  = pstComCfgIni->u8CamCnt;
    u32GridChn  = u32MainNum;
    /* Remember the canvas VENC channel: the GetStream thread uses it to decide
     * whether to attach the scene-PTS override and the stereo tile PTS.  The
     * merge thread's own s32VencChn is assigned later, inside itself, so it
     * still reads 0 while the canvas channel is 8. */
    if (COM_CFG_STREAM_OUT_UVC == pstComCfgIni->stGrid.eStreamOutMode &&
        pstMediaCfg->pstGridDispCfg &&
        u32GridChn < pVencArgs->u32ChnCnt &&
        pVencChn[u32GridChn].bChnEnable) {
        u32ColorW   = pVencChn[u32GridChn].u32Width;
        u32ColorH   = pVencChn[u32GridChn].u32Height;
        u32ColorFps = (pVencChn[u32GridChn].u32DstFrameRate > 0)
                      ? pVencChn[u32GridChn].u32DstFrameRate : MEDIA_CFG_SENSOR_FPS(pstComCfgIni);

        if (SDK_HAL_VENC_PAYLOAD_MJPEG == pVencChn[u32GridChn].eType) {
            s32Codec = COM_UVCG_CODEC_MJPEG;
            /* The bound goes into the gadget's dwMaxVideoFrameBufferSize and into the UVC
             * PROBE/COMMIT reply (dwMaxVideoFrameSize / dwMaxPayloadTransferSize). Windows/DirectShow
             * builds its transfer buffers from it and refuses to start reading when it is too large:
             * with W*H (5.5MB) PotPlayer completed COMMIT but never issued a single IN token, while the
             * same host accepted 2.76MB for H.264. Actual MJPEG frames are ~88KB at this bitrate, so
             * W*H/2 (2,764,800) leaves plenty of headroom and matches the proven value. */
            u32ColorMaxSize = u32ColorW * u32ColorH / 2;
        } else {
            s32Codec = (SDK_HAL_VENC_PAYLOAD_H265 == pVencChn[u32GridChn].eType)
                       ? COM_UVCG_CODEC_H265 : COM_UVCG_CODEC_H264;
            u32ColorMaxSize = u32ColorW * u32ColorH / 2;          /* H.26x access unit bound */
        }
        bColor = APP_TRUE;
        APP_LOG("UVC color channel: /dev/video%u = grid canvas chn%u %ux%u codec=%d",
                u32Count, u32GridChn, u32ColorW, u32ColorH, s32Codec);
        u32Count++;
    } else {
        APP_LOG_WAR("UVC: no grid canvas channel available, image preview over UVC disabled");
    }

    /*==========================================================================
     * 2. Depth: no device of its own
     *
     * The stereo result is composed into the grid canvas (left thumbnail + false-color depth), so it
     * reaches the host through the color channel above. A standalone YUY2 depth carrier is therefore
     * not created and [StereoDepth] stream_out_mode has no effect.
     *==========================================================================*/

    if (0 == u32Count) {
        APP_LOG("no stream selected UVC (grid is RTSP or disabled), RTSP-only output");
        return APP_SUCCESS;
    }

    /*==========================================================================
     * 3. Color channel table entry (index 0 when present)
     *==========================================================================*/
    if (bColor) {
        COM_UVC_CFG_S *pColorCfg = &aCfg[0];

        snprintf(pColorCfg->szDevName, sizeof(pColorCfg->szDevName), "/dev/video0");
        pColorCfg->eFormat = (COM_UVCG_CODEC_MJPEG == s32Codec) ? COM_UVC_FMT_MJPEG
                           : (COM_UVCG_CODEC_H265 == s32Codec) ? COM_UVC_FMT_H265
                                                               : COM_UVC_FMT_H264;
        pColorCfg->u32Width           = u32ColorW;
        pColorCfg->u32Height          = u32ColorH;
        pColorCfg->u32Fps             = u32ColorFps;
        pColorCfg->u32BufCnt          = COM_UVC_DEFAULT_BUF_CNT;
        pColorCfg->s32VeChn           = (APP_S32)u32GridChn;
        pColorCfg->bBulk              = APP_TRUE;
        pColorCfg->u8FormatIndex      = 1;
        pColorCfg->u8ControlInterface = 0;
        pColorCfg->u32MaxFrameSize    = u32ColorMaxSize;
        pColorCfg->u32MaxPayload      = 0;
        pColorCfg->bStartOnCommit     = APP_TRUE;                    /* bulk: start on VS_COMMIT */
        pColorCfg->bIsDepth           = APP_FALSE;
    }

    pCfg = (COM_UVC_CFG_S *)calloc(u32Count, sizeof(*pCfg));
    SAMPLE_CHECK((!pCfg), APP_ERR_MALLOC_FAILED);
    memcpy(pCfg, aCfg, u32Count * sizeof(*pCfg));

    pstMediaCfg->stUvcTable.pstCfgs = pCfg;
    pstMediaCfg->stUvcTable.u32ChnCnt = u32Count;

    /*==========================================================================
     * 4. Gadget description + RTSP channel accounting
     *==========================================================================*/
    pstMediaCfg->stUvcGadgetCfg.bColorEnable       = bColor;
    pstMediaCfg->stUvcGadgetCfg.s32Codec           = s32Codec;
    pstMediaCfg->stUvcGadgetCfg.u32Width           = u32ColorW;
    pstMediaCfg->stUvcGadgetCfg.u32Height          = u32ColorH;
    pstMediaCfg->stUvcGadgetCfg.u32Fps             = u32ColorFps;
    pstMediaCfg->stUvcGadgetCfg.u32MaxFrameSize    = u32ColorMaxSize;

    /* RTSP keeps every channel that is not carried by UVC (the grid canvas goes to UVC). */
    pstMediaCfg->pstRtspTable->u32ChnCnt = 0;
    for (i = 0; i < u32H26xCnt; i++) {
        const APP_U32 u32VencIdx = pstMediaCfg->stOutput.au32H26xChnIndices[i];

        if (bColor && u32VencIdx == u32GridChn) {
            continue;
        }
        pstMediaCfg->pstRtspTable->u32ChnCnt++;
    }

    APP_LOG("UVC channel config: %u entr%s (color=%d), RTSP keeps %u channel(s)",
            u32Count, (u32Count > 1) ? "ies" : "y", (APP_S32)bColor,
            pstMediaCfg->pstRtspTable->u32ChnCnt);
    return APP_SUCCESS;
}

/**
 * @brief   Stereo depth configuration assembly.
 *
 * Resolves the left/right eyes from [sensorN] stereo_role and copies the [StereoDepth] section.
 * The depth worker fetches with the VIN pipe (not the sensor index), so the pipe number is taken from the ini mapping.
 *
 * @param[in]  pstComCfgIni INI configuration; input.
 * @param[out] pstMediaCfg  Media configuration; output (allocates pstStereo).
 *
 * @return  APP_SUCCESS on success; APP_ERR_INVALID_PARAM when the left/right eye configuration is incomplete.
 *
 * @note    When disabled it only sets s32LeftSensor/s32RightSensor to -1 and returns without validating the other fields.
 * @note    The visualization tile height is derived from the calibration image aspect ratio and aligned to 2: NV12/H26x both require even rows.
 */
static APP_S32 media_cfg_stereo_init(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    const COM_CFG_STEREO_S *pSrc = &pstComCfgIni->stStereo;
    MEDIA_CFG_STEREO_S *pDst = NULL;
    APP_U32 i;

    pDst = (MEDIA_CFG_STEREO_S *)calloc(1, sizeof(*pDst));
    SAMPLE_CHECK((!pDst), APP_ERR_MALLOC_FAILED);
    pstMediaCfg->pstStereo = pDst;
    pDst->bEnable = pSrc->bEnable;
    pDst->s32LeftSensor  = -1;
    pDst->s32RightSensor = -1;
    if (!pSrc->bEnable) {
        return APP_SUCCESS;
    }

    pDst->u32CalibWidth  = pSrc->u32CalibWidth;
    pDst->u32CalibHeight = pSrc->u32CalibHeight;
    pDst->u32OutWidth    = pSrc->u32OutWidth;
    pDst->u32OutHeight   = pSrc->u32OutHeight;
    pDst->u32Fps         = pSrc->u32Fps;
    pDst->u32PtsTolMs    = pSrc->u32PtsTolMs;
    pDst->bEnableGdc     = pSrc->bEnableGdc;
    pDst->bDisplay       = pSrc->bDisplay;
    if (pstMediaCfg->pstGridDispCfg) {
        const APP_U32 u32TileW = pstMediaCfg->pstGridDispCfg->u32TileWidth;

        pDst->u32VizWidth  = u32TileW;
        pDst->u32VizHeight = (APP_U32)(((APP_U64)u32TileW * pSrc->u32CalibHeight) /
                                       (pSrc->u32CalibWidth ? pSrc->u32CalibWidth : 1));
        pDst->u32VizHeight = (pDst->u32VizHeight + 1u) & ~1u;
    } else {
        pDst->bDisplay = APP_FALSE;
        APP_LOG_WAR("stereo display: no grid layout, depth view disabled");
    }
    com_cfg_strncpy(pDst->szModelPath, sizeof(pDst->szModelPath), pSrc->szModelPath);
    com_cfg_strncpy(pDst->szLeftMesh, sizeof(pDst->szLeftMesh), pSrc->szLeftMesh);
    com_cfg_strncpy(pDst->szRightMesh, sizeof(pDst->szRightMesh), pSrc->szRightMesh);

    for (i = 0; i < pstComCfgIni->u8CamCnt; i++) {
        const COM_CFG_SENSOR_SINGLE_S *pCam = &pstComCfgIni->stCamera[i];

        if ((APP_S32)i == pSrc->s32LeftSensor) {
            pDst->bHasLeft      = APP_TRUE;
            pDst->u8LeftPipe    = (APP_U8)pCam->u32PipeId;
            pDst->s32LeftSensor = (APP_S32)i;
        } else if ((APP_S32)i == pSrc->s32RightSensor) {
            pDst->bHasRight      = APP_TRUE;
            pDst->u8RightPipe    = (APP_U8)pCam->u32PipeId;
            pDst->s32RightSensor = (APP_S32)i;
        }
    }

    if (!pDst->bHasLeft || !pDst->bHasRight) {
        /* One eye alone cannot do stereo matching: this is treated as a configuration error rather than a silent degradation. */
        APP_LOG_ERR("stereo depth enabled but stereo_role left/right is incomplete");
        return APP_ERR_INVALID_PARAM;
    }

    APP_LOG("stereo depth config: L(pipe=%u) R(pipe=%u) model=%s gdc=%d calib=%ux%u out=%ux%u fps=%u",
            pDst->u8LeftPipe, pDst->u8RightPipe, pDst->szModelPath, pDst->bEnableGdc,
            pDst->u32CalibWidth, pDst->u32CalibHeight, pDst->u32OutWidth, pDst->u32OutHeight,
            pDst->u32Fps);
    return APP_SUCCESS;
}

/**
 * @brief Map a VENC payload type to the L4 RTSP payload enum.
 *
 * @note  PT_JPEG is a single-frame image encoder and never enters the RTSP table; MJPEG is a video
 *        payload and is streamed as RTSP_PT_MJPEG.
 */
static COM_RTSP_PT_E media_cfg_venc_payload_to_rtsp(SDK_HAL_VENC_PAYLOAD_E eType)
{
    switch (eType) {
        case SDK_HAL_VENC_PAYLOAD_H265: return COM_RTSP_PT_H265;
        case SDK_HAL_VENC_PAYLOAD_MJPEG: return COM_RTSP_PT_MJPEG;
        default:                         return COM_RTSP_PT_H264;
    }
}

/**
 * @brief Map an audio encoder payload type to the L4 RTSP payload enum.
 *
 * @note  PCM has no RTP payload mapping in the streaming library; G.711A is used as the
 *        fallback because it is the encoder the audio path configures.
 */
static COM_RTSP_PT_E media_cfg_audio_payload_to_rtsp(SDK_HAL_AUDIO_PAYLOAD_E eType)
{
    switch (eType) {
    case SDK_HAL_AUDIO_PAYLOAD_G711U: return COM_RTSP_PT_G711U;
    case SDK_HAL_AUDIO_PAYLOAD_AAC:   return COM_RTSP_PT_AAC;
    case SDK_HAL_AUDIO_PAYLOAD_PCM:
    case SDK_HAL_AUDIO_PAYLOAD_G711A:
    default:                          return COM_RTSP_PT_G711A;
    }
}

/**
 * @brief   RTSP + NT configuration initialization.
 *
 * @param[in]  pstComCfgIni INI configuration; input.
 * @param[out] pstMediaCfg  Media configuration; output (writes pstRtspTable->pstChnCfg / pstNtCfg).
 *
 * @return  APP_SUCCESS on success; APP_ERR_MALLOC_FAILED on failure.
 *
 * @note    RTSP builds a table only for H26x channels; pstRtspTable->pstChnCfg stays NULL when there is no streamable channel.
 * @note    Audio is only multiplexed onto the first H26x channel (main stream); the others are video only.
 */
static APP_S32 media_cfg_rtsp_nt_init(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    APP_U32 i;
    APP_U8  u8CamCnt = pstComCfgIni->u8CamCnt;
    const SDK_HAL_VENC_CHN_CFG_S *pVencChn = pstMediaCfg->pstVencArgs->pChnCfg;
    APP_U32 *pH26xIdx = pstMediaCfg->stOutput.au32H26xChnIndices;
    APP_U32 u32H26xChnCnt = pstMediaCfg->stOutput.u32H26xChnCnt;
    MEIDA_CFG_IVPS_CHN_CFG_S *pIvpsChn = pstMediaCfg->pIvpsChnCfg;
    COM_RTSP_CHN_CFG_S *pRtspChn = NULL;

    /* RTSP channel configuration.
     * In UVC mode pstRtspTable->u32ChnCnt already excludes the grid canvas carried over USB; every remaining
     * per-camera stream keeps its own RTSP session (URL channel == VENC channel). */
    if (pstMediaCfg->pstRtspTable->u32ChnCnt > 0) {
        APP_U32 u32Out = 0;

        pRtspChn = (COM_RTSP_CHN_CFG_S*)malloc(pstMediaCfg->pstRtspTable->u32ChnCnt * sizeof(COM_RTSP_CHN_CFG_S));
        SAMPLE_CHECK((!pRtspChn), APP_ERR_MALLOC_FAILED);
        for (i = 0; i < u32H26xChnCnt && u32Out < pstMediaCfg->pstRtspTable->u32ChnCnt; i++) {
            APP_U32 vencIdx = pH26xIdx[i];
            pRtspChn[i].u32VencChn    = pVencChn[vencIdx].s32VeChn;
            /* Only H26x channels enter the RTSP table, so the mapping is limited to H.264/H.265. */
            pRtspChn[i].ePayloadType  = media_cfg_venc_payload_to_rtsp(pVencChn[vencIdx].eType);
            pRtspChn[i].bEnableVideo  = APP_TRUE;

            /* Audio is mixed only into the main stream (the first H26x channel). */
            pRtspChn[i].bEnableAudio       = (0 == i) ? APP_TRUE : APP_FALSE;
            pRtspChn[i].eAudioPayloadType  =
                media_cfg_audio_payload_to_rtsp(pstMediaCfg->pstAudioAiArgs->stAencCfg.enType);
            pRtspChn[i].u32AudioSampleRate = (APP_U32)pstMediaCfg->pstAudioAiArgs->stAiCfg.enSampleRate;
            pRtspChn[i].u8AudioChnCnt      = pstMediaCfg->pstAudioAiArgs->stAiCfg.u32ChnCnt;

        }
        APP_LOG("RTSP channel config allocated: %u entries", u32Out);
    }

    /* NT configuration */
    pstMediaCfg->pstNtCfg = (SDK_HAL_NT_CFG_S *)malloc(sizeof(SDK_HAL_NT_CFG_S));
    if (!pstMediaCfg->pstNtCfg) {
        if (pRtspChn) { free(pRtspChn); }
        return APP_ERR_MALLOC_FAILED;
    }
    memset(pstMediaCfg->pstNtCfg, 0, sizeof(SDK_HAL_NT_CFG_S));
    pstMediaCfg->pstNtCfg->u32SensorCnt = u8CamCnt;
    pstMediaCfg->pstNtCfg->u32VppCnt    = 0;

    {
        APP_U32 u32NtIvpsCnt = 0;
        APP_U32 u32NtVencCnt = 0;

        for (APP_U8 camIdx = 0; camIdx < u8CamCnt; camIdx++) {
            SDK_HAL_NT_SENSOR_CFG_S *pSensorCfg = &pstMediaCfg->pstNtCfg->stSensorCfg[camIdx];

            /* NT debug ports: stream=6000, control=8082 */
            pSensorCfg->u32StreamPort = 6000;
            pSensorCfg->u32CtrlPort   = 8082;

            /* The VIN pipe must come from the ini: front_ppl pipe numbers are not contiguous
             * (cam0 -> pipe0, cam1 -> pipe2), and the tuning tool indexes each request by pipe number.
             * Using the sensor array index here would bind camera 1 to a pipe with no sensor behind it. */
            pSensorCfg->u32PipeId = pstComCfgIni->stCamera[camIdx].u32PipeId;

            {
                const APP_CHAR *pBin = (SDK_HAL_SNS_LINEAR_MODE == pstComCfgIni->stCamera[camIdx].eSnsMode)
                    ? pstComCfgIni->stCamera[camIdx].strSdrTuningBin
                    : pstComCfgIni->stCamera[camIdx].strHdrTuningBin;
                if (pBin[0]) {
                    com_cfg_strncpy(pSensorCfg->strTuningBin, sizeof(pSensorCfg->strTuningBin), pBin);
                }
            }
        }

        /* Pure stereo mode has no IVPS channels, so pIvpsChn is NULL. */
        for (i = 0; pIvpsChn && i < MEDIA_IVPS_CHN_NUM; i++) {
            if (!pIvpsChn[i].stIvpsFilter[0].bChnEnable) continue;
            if (u32NtIvpsCnt >= SDK_HAL_NT_MOD_MAX_NUM) break;
            pstMediaCfg->pstNtCfg->stIvpsChnCfg[u32NtIvpsCnt].u32IvpsChn = pIvpsChn[i].stIvpsFilter[0].s32IvpsChn;
            pstMediaCfg->pstNtCfg->stIvpsChnCfg[u32NtIvpsCnt].s32GrpId   = pIvpsChn[i].stIvpsFilter[0].s32IvpsGrp;
            u32NtIvpsCnt++;
        }
        pstMediaCfg->pstNtCfg->u32IvpsCnt = u32NtIvpsCnt;

        for (i = 0; i < MEDIA_VENC_CHN_NUM; i++) {
            if (!pVencChn[i].bChnEnable) continue;
            if (u32NtVencCnt >= SDK_HAL_NT_MOD_MAX_NUM) break;
            pstMediaCfg->pstNtCfg->stVencChnCfg[u32NtVencCnt].u32VencChn = pVencChn[i].s32VeChn;
            pstMediaCfg->pstNtCfg->stVencChnCfg[u32NtVencCnt].bJpeg      =
                (SDK_HAL_VENC_PAYLOAD_JPEG == pVencChn[i].eType) ? APP_TRUE : APP_FALSE;
            /* Map the VENC channel back to the camera that produced it, then take that camera VIN pipe from the ini.
             * Channel layout (media_cfg_venc_init):
             *   [0, 2N)     : main/sub per camera (main = 2*cam, sub = 2*cam + 1)
             *   [2N]        : multi-camera grid canvas (reported under cam0)
             *   [2N+3, +N)  : timed JPEG, one per camera (sdk_hal_nt skips JPEG later)
             * The old code used the IVPS group number from the link table as the pipe, but group numbers are 0..3N-1 while VIN pipes are
             * ini nPipeId (0, 2, ...), so only one channel per pipe could match. */
            {
                const APP_U32 u32VencChnNo = (APP_U32)pVencChn[i].s32VeChn;
                APP_U32 u32CamIdx = 0u;

                if (pstComCfgIni->bLegacyEncodeChn) {
                    /* Legacy layout: VENC chn3 is cam1 main; chn0/1/2 belong to cam0. */
                    u32CamIdx = (3u == u32VencChnNo && u8CamCnt > 1) ? 1u : 0u;
                } else {
                    /* New layout: VENC[0..N-1] are the sensor main streams and VENC[N] is the grid canvas.
                     * The grid channel belongs to no single camera and is reported under the pipe of cam0. */
                    u32CamIdx = (u32VencChnNo < u8CamCnt) ? u32VencChnNo : 0u;
                }

                pstMediaCfg->pstNtCfg->stVencChnCfg[u32NtVencCnt].u32PipeId =
                    pstComCfgIni->stCamera[u32CamIdx].u32PipeId;
            }
            u32NtVencCnt++;
        }
        pstMediaCfg->pstNtCfg->u32VencCnt = u32NtVencCnt;
    }

    /* VPP channels (not scanned from the ini after the COM_CFG_INI_S simplification; can be extended later) */
    (void)i;

    pstMediaCfg->pstRtspTable->pstChnCfg = pRtspChn;
    return APP_SUCCESS;
}

/**
 * @brief   Media configuration parsing and normalization.
 *
 * Aggregates the configurations built by the media_cfg_init sub-modules into stOutput:
 *   - count the channels of each media service
 *   - initialize the stream channel mapping table (IVPS -> SDK channel numbers of VENC/SKEL/IVES)
 *
 * @param   pstMediaCfg  [in,out] Media configuration structure pointer.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note    VENC channel numbers are looked up from the link table instead of a hard-coded index table: the earlier hand-written table
 *          silently shifted whenever the IVPS layout changed (which happened when the manual snapshot tap was added).
 * @note    This function runs after every sub-module has been built, so the non-NULL pointers can be trusted.
 */
static APP_S32 media_cfg_parse(MEDIA_CFG_S *pstMediaCfg)
{
    MEDIA_CFG_OUTPUT_S *pOut = NULL;
    APP_U32 u32VencCnt = 0;

    SAMPLE_CHECK((!pstMediaCfg), APP_ERR_POINTER_INVALID);
    if (!pstMediaCfg) {
        return APP_ERR_POINTER_INVALID;
    }
    /* The sub-configurations must be built by media_cfg_init; check all of them for NULL first, then dereference them in the loops. */
    if (!pstMediaCfg->pstVencArgs || !pstMediaCfg->pstLinkTable ||
        !pstMediaCfg->pstRgnArgs || !pstMediaCfg->pstPublicPoolArgs ||
        !pstMediaCfg->pstSkelArgs || !pstMediaCfg->pstIvesMdArgs) {
        APP_LOG_ERR("media_cfg_parse: incomplete sub-config");
        return APP_ERR_POINTER_INVALID;
    }
    pOut = &pstMediaCfg->stOutput;
    /* Pure stereo mode has no IVPS channels, so 0 is valid. */
    SAMPLE_CHECK((pOut->u32IvpsChnCnt > MEDIA_IVPS_CHN_NUM), APP_ERR_INVALID_PARAM);

    /*==========================================================================
     * 1. Count the channels of each media service
     *==========================================================================*/
    pOut->u32VencChnCnt = 0;
    for (APP_U32 i = 0; i < pstMediaCfg->pstVencArgs->u32ChnCnt; i++) {
        if (pstMediaCfg->pstVencArgs->pChnCfg[i].bChnEnable) {
            pOut->u32VencChnCnt++;
        }
    }
    pOut->u32LinkTableCnt  = pstMediaCfg->pstLinkTable->u32LinkCnt;
    pOut->u32RgnHandleCnt  = pstMediaCfg->pstRgnArgs->u32HandleNum;
    pOut->u32PublicPoolCnt = pstMediaCfg->pstPublicPoolArgs->u8PoolCfgCnt;

    pOut->u32SkelChnCnt = 0;
    for (APP_U32 i = 0; i < pstMediaCfg->pstSkelArgs->u32ChnCnt; i++) {
        if (pstMediaCfg->pstSkelArgs->pChnCfg[i].bChnEnable) {
            pOut->u32SkelChnCnt++;
        }
    }

    pOut->u32IvesMdChnCnt = 0;
    for (APP_U32 i = 0; i < pstMediaCfg->pstIvesMdArgs->u32ChnCnt; i++) {
        if (pstMediaCfg->pstIvesMdArgs->pChnCfg[i].bChnEnable) {
            pOut->u32IvesMdChnCnt++;
        }
    }

    /*==========================================================================
     * 2. Initialize the stream channel mapping table (IVPS channel -> SDK service channel)
     *==========================================================================*/
    for (APP_U32 u32Idx = 0; u32Idx < pOut->u32IvpsChnCnt && u32Idx < MEDIA_IVPS_CHN_NUM; u32Idx++) {
        MEDIA_STREAM_CHN_MAP_S *pMap = &pOut->stStreamChnMap[u32Idx];
        MEIDA_CFG_IVPS_CHN_CFG_S *pCfg = &pstMediaCfg->pIvpsChnCfg[u32Idx];

        pMap->enFunc = (MEIDA_IVPS_CHN_FUNC_E)pCfg->stIvpsFilter[0].eFunc;
        pMap->u32SdkChnIdx = (APP_U32)-1;

        if (!pCfg->stIvpsFilter[0].bChnEnable) {
            continue;
        }

        if (pCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_VENC_MAIN ||
            pCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_VENC_SUB ||
            pCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_JPEG) {
            /* Derive the VENC channel from the LINK table (IVPS grp/chn -> VENC chn) instead of a
             * hand-written slot table: previously the index table silently shifted on every IVPS layout change
             * (as happened when the manual snapshot tap was added, see the StreamChnMap issue recorded in the test notes). */
            const SDK_HAL_LINK_TABLE_S *pLink = pstMediaCfg->pstLinkTable;
            APP_S32 s32VeChn    = -1;
            APP_U32 u32VencIdx  = (APP_U32)-1;
            APP_U32 k;

            for (k = 0; pLink && k < pLink->u32LinkCnt; k++) {
                const SDK_HAL_LINK_ITEM_S *pL = &pLink->astLinks[k];

                if (pL->bChnEnable && SDK_HAL_MOD_ID_IVPS == pL->stSrcMod.enModId &&
                    SDK_HAL_MOD_ID_VENC == pL->stDstMod.enModId &&
                    pL->stSrcMod.s32GrpId == pCfg->stIvpsFilter[0].s32IvpsGrp &&
                    pL->stSrcMod.s32ChnId == pCfg->stIvpsFilter[0].s32IvpsChn) {
                    s32VeChn = pL->stDstMod.s32ChnId;
                    break;
                }
            }
            for (k = 0; s32VeChn >= 0 && k < pstMediaCfg->pstVencArgs->u32ChnCnt; k++) {
                if (pstMediaCfg->pstVencArgs->pChnCfg[k].s32VeChn == s32VeChn) {
                    u32VencIdx = k;
                    break;
                }
            }
            if ((APP_U32)-1 == u32VencIdx) {
                if (APP_FALSE == pCfg->stIvpsFilter[0].bLinked) {
                    /* Grid-source camera: chn0 is intentionally not linked (shown via the canvas only),
                     * so it has no stream map entry. */
                    continue;
                }
                APP_LOG_ERR("StreamChnMap[%u]: no VENC channel linked from grp%d/chn%d",
                            u32Idx, pCfg->stIvpsFilter[0].s32IvpsGrp, pCfg->stIvpsFilter[0].s32IvpsChn);
                return APP_ERR_INVALID_PARAM;
            }
            pMap->u32SdkChnIdx = pstMediaCfg->pstVencArgs->pChnCfg[u32VencIdx].s32VeChn;
            u32VencCnt++;
        } else if (pCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_JPEG_MANUAL) {
            /* On-demand snapshot tap. AX_VENC_JpegEncodeOneFrame() has no channel of its own,
             * so the IVPS channel number identifies this stream. */
            pMap->u32SdkChnIdx = (APP_U32)pCfg->stIvpsFilter[0].s32IvpsChn;
        } else if (pCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_AVS) {
            /* Grid stitch tap: no dedicated SDK channel, also identified by the IVPS channel number */
            pMap->u32SdkChnIdx = (APP_U32)pCfg->stIvpsFilter[0].s32IvpsChn;
        } else if (pCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_SKEL) {
            /* SKEL and IVES channel tables are indexed by camera, and the IVPS group number is
             * the camera index, so a stereo camera (which owns no group) leaves no hole here. */
            const APP_U32 u32CamIdx = (APP_U32)pCfg->stIvpsFilter[0].s32IvpsGrp;

            if (u32CamIdx >= pstMediaCfg->pstSkelArgs->u32ChnCnt) {
                APP_LOG_ERR("StreamChnMap[%u]: SKEL camera %u out of range (max %u)",
                            u32Idx, u32CamIdx, pstMediaCfg->pstSkelArgs->u32ChnCnt);
                return APP_ERR_INVALID_PARAM;
            }
            pMap->u32SdkChnIdx = (APP_U32)pstMediaCfg->pstSkelArgs->pChnCfg[u32CamIdx].s32SkelChn;
        } else if (pCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_IVES) {
            const APP_U32 u32CamIdx = (APP_U32)pCfg->stIvpsFilter[0].s32IvpsGrp;

            if (u32CamIdx >= pstMediaCfg->pstIvesMdArgs->u32ChnCnt) {
                APP_LOG_ERR("StreamChnMap[%u]: IVES camera %u out of range (max %u)",
                            u32Idx, u32CamIdx, pstMediaCfg->pstIvesMdArgs->u32ChnCnt);
                return APP_ERR_INVALID_PARAM;
            }
            pMap->u32SdkChnIdx = (APP_U32)pstMediaCfg->pstIvesMdArgs->pChnCfg[u32CamIdx].mdChn;
        } else if (pCfg->stIvpsFilter[0].eFunc == MEIDA_IVPS_CHN_FUNC_VENC_SUB2) {
            /* USER taps have no SDK consumer channel (frames are not consumed by the SDK), so
             * leave u32SdkChnIdx = -1. Commands that address stream channels check enFunc and
             * skip such entries; rejecting them here would make a "IVPS runs, encoder off"
             * topology impossible to start. */
            continue;
        } else {
            APP_LOG_ERR("StreamChnMap[%u]: unknown func=%d, check IVPS channel config",
                        u32Idx, pCfg->stIvpsFilter[0].eFunc);
            return APP_ERR_INVALID_PARAM;
        }
    }

    return APP_SUCCESS;
}

/**
 * @brief Build the multi-camera grid canvas configuration.
 *
 * The tile count comes from the sensor count, the tile height is derived from the real capture aspect ratio, and the column count adapts to the cell count
 * so the canvas size covers every cell exactly (no unwritten whole rows).
 *
 * @param[in]  pstComCfgIni INI configuration; input.
 * @param[out] pstMediaCfg  Media configuration; output (writes pstGridDispCfg, set to NULL when disabled).
 *
 * @return APP_SUCCESS on success; APP_ERR_INVALID_PARAM / APP_ERR_MALLOC_FAILED on failure.
 *
 * @note When there is no video camera and depth display is off, returns success directly with pstGridDispCfg = NULL,
 *       and neither the grid VENC channel nor the composer thread is created.
 * @note This function must be called before media_cfg_venc_init: the grid encoding channel geometry comes from this canvas.
 */
static APP_S32 media_cfg_griddisp_init(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    SDK_HAL_MULTIGRIDEDISP_CFG_S *pCfg = NULL;
    APP_U32 u32SrcW = 0;
    APP_U32 u32SrcH = 0;
    APP_U32 u32TileW = 0;
    APP_U32 u32TileH = 0;
    APP_U32 u32Rows = 0;
    APP_U32 u32Cols = 0;
    APP_U32 u32TileNum = 0;

    com_cfg_query_gride_src_size(pstComCfgIni, &u32SrcW, &u32SrcH);
    SAMPLE_CHECK((0 == u32SrcW || 0 == u32SrcH), APP_ERR_INVALID_PARAM);

    /* Data-driven mode: the grid canvas is driven by a func=stitch_src path, not the legacy
     * [multiGrideDisplay] switch. With no stitch_src path there is no composer input, so the merge
     * is disabled (otherwise media_griddisp_start finds no taps and aborts setup). */
    if (pstComCfgIni->u32PathCnt > 0) {
        APP_BOOL bHasStitch = APP_FALSE;
        APP_U32 i;
        for (i = 0; i < pstComCfgIni->u32PathCnt; i++) {
            if (COM_CFG_PATH_FUNC_STITCH_SRC == pstComCfgIni->stPath[i].eFunc) {
                bHasStitch = APP_TRUE;
                break;
            }
        }
        if (!bHasStitch) {
            pstMediaCfg->pstGridDispCfg = NULL;
            APP_LOG("griddisp disabled: data-driven pipeline has no func=stitch_src path");
            return APP_SUCCESS;
        }
    }

    /* [multiGrideDisplay] enable=0: the whole grid pipeline (tap -> composer -> encoding channel) is not created. */
    if (!pstComCfgIni->bMultiGrideDisplay) {
        pstMediaCfg->pstGridDispCfg = NULL;
        APP_LOG("multi-grid display disabled by ini, skip tile canvas");
        return APP_SUCCESS;
    }

    /* Grid cell count = sensor count: a video camera takes one cell, a stereo camera is filled by two cells (left image + depth map).
     * If there is no video camera and depth display is off, there is nothing to display. */
    {
        APP_U32 c;
        APP_U32 u32VideoCamNum = 0;

        for (c = 0; c < pstComCfgIni->u8CamCnt; c++) {
            if (!com_cfg_is_stereo_cam(pstComCfgIni, c)) {
                u32VideoCamNum++;
            }
        }
        if (0 == u32VideoCamNum && !pstComCfgIni->stStereo.bDisplay) {
            pstMediaCfg->pstGridDispCfg = NULL;
            APP_LOG("griddisp disabled: no video tile and depth display is off");
            return APP_SUCCESS;
        }
        u32TileNum = com_cfg_query_gride_src(pstComCfgIni);
    }

    /* Tile size follows the capture resolution; rows/columns come from the ini or adapt to the
     * cell count. Unused cells stay NV12 black, and the canvas covers exactly the rows in use,
     * so no whole unwritten row can appear at the bottom. */
    SAMPLE_CHECK((0 == u32TileNum), APP_ERR_INVALID_PARAM);

    u32TileW = (APP_U32)(((APP_U64)u32SrcW * MEDIA_GRIDDISP_TILE_SCALE_NUM) /
                         MEDIA_GRIDDISP_TILE_SCALE_DEN);
    u32TileW &= ~1u;                        /* NV12 / H26x need an even width */
    if (u32TileW < 2u) { u32TileW = 2u; }
    u32TileH = (APP_U32)(((APP_U64)u32TileW * u32SrcH) / u32SrcW);
    u32TileH = (u32TileH + 1u) & ~1u;
    if (u32TileH < 2u) { u32TileH = 2u; }

    if (pstComCfgIni->stGrid.u32GridLine > 0 && pstComCfgIni->stGrid.u32GridRow > 0) {
        u32Cols = pstComCfgIni->stGrid.u32GridLine;
        u32Rows = pstComCfgIni->stGrid.u32GridRow;
    } else if (u32TileNum <= 1u) {
        u32Cols = 1u; u32Rows = 1u;
    } else if (u32TileNum <= 2u) {
        u32Cols = 2u; u32Rows = 1u;
    } else if (u32TileNum <= 4u) {
        u32Cols = 2u; u32Rows = 2u;
    } else if (u32TileNum <= 6u) {
        u32Cols = 3u; u32Rows = 2u;
    } else {
        u32Cols = 3u; u32Rows = 3u;
    }

    pCfg = (SDK_HAL_MULTIGRIDEDISP_CFG_S *)malloc(sizeof(*pCfg));
    SAMPLE_CHECK((!pCfg), APP_ERR_MALLOC_FAILED);
    memset(pCfg, 0, sizeof(*pCfg));

    pCfg->u32TileWidth    = u32TileW;
    pCfg->u32TileHeight   = u32TileH;
    pCfg->u32Columns      = u32Cols;
    pCfg->u32TileCount    = u32TileNum;
    pCfg->u32CanvasWidth  = u32TileW * u32Cols;
    pCfg->u32CanvasHeight = u32TileH * u32Rows;
    pCfg->u32CanvasCount  = 3;
    pCfg->bStretchAspect  = APP_TRUE;

    pstMediaCfg->pstGridDispCfg = pCfg;
    APP_LOG("griddisp config: %ux%u canvas, tile %ux%u (from %ux%u src), %u cols x %u rows, %u tiles",
            pCfg->u32CanvasWidth, pCfg->u32CanvasHeight, pCfg->u32TileWidth, pCfg->u32TileHeight,
            u32SrcW, u32SrcH, pCfg->u32Columns, u32Rows, pCfg->u32TileCount);
    return APP_SUCCESS;
}

/**
 * @brief Manual (on-demand) JPEG snapshot configuration.
 *
 * Resolves the non-linked IVPS channels tagged MEIDA_IVPS_CHN_FUNC_JPEG_MANUAL for each camera.
 * The table is allocated by media_cfg_venc_init() only when these taps exist, so a NULL table
 * means the feature is disabled in the current build/configuration.
 *
 * @param[in]  pstComCfgIni INI configuration; input.
 * @param[out] pstMediaCfg  Media configuration; output (fills the pstJpegManual entries).
 *
 * @return APP_SUCCESS on success (also when the feature is disabled); APP_ERR_POINTER_INVALID when an argument is NULL.
 *
 * @note Only reads the IVPS channel table and does not modify it; when no tap is found, the camera bEnable is set to APP_FALSE.
 */
static APP_S32 media_cfg_jpeg_manual_init(const COM_CFG_INI_S *pstComCfgIni, MEDIA_CFG_S *pstMediaCfg)
{
    SAMPLE_CHECK((!pstComCfgIni || !pstMediaCfg), APP_ERR_POINTER_INVALID);

    const APP_U32 u32CamCnt = pstComCfgIni->u8CamCnt;

    if (!pstMediaCfg->pstJpegManual) {
        APP_LOG("manual JPEG: no snapshot tap, feature disabled");
        return APP_SUCCESS;
    }

    for (APP_U32 c = 0; c < u32CamCnt; c++) {
        MEDIA_CFG_JPEG_MANUAL_S *pOut = &pstMediaCfg->pstJpegManual[c];
        APP_U32 j;

        pOut->bEnable = APP_FALSE;

        for (j = 0; pstMediaCfg->pIvpsChnCfg && j < MEDIA_IVPS_CHN_NUM; j++) {
            const MEIDA_CFG_IVPS_FILTER_CFG_S *pF = &pstMediaCfg->pIvpsChnCfg[j].stIvpsFilter[0];

            if (!pF->bChnEnable || pF->eFunc != MEIDA_IVPS_CHN_FUNC_JPEG_MANUAL) {
                continue;
            }
            /* Camera c owns IVPS groups c*3 .. c*3+2; the snapshot tap is in the main-stream group. */
            if (pF->s32IvpsGrp != (APP_S32)(c * 3 + 1)) {
                continue;
            }

            pOut->bEnable    = APP_TRUE;
            pOut->s32IvpsGrp = pF->s32IvpsGrp;
            pOut->s32IvpsChn = pF->s32IvpsChn;
            pOut->u32Width   = pF->u32Width;
            pOut->u32Height  = pF->u32Height;
            pOut->u32Qfactor = 90;   /* manual (capjpeg) snapshot quality */
            APP_LOG("manual JPEG tap: cam%u <- IVPS grp%d/chn%d (%ux%u q=%u)",
                    c, pOut->s32IvpsGrp, pOut->s32IvpsChn,
                    pOut->u32Width, pOut->u32Height, pOut->u32Qfactor);
            break;
        }
    }
    return APP_SUCCESS;
}

/**
 * @brief   Media configuration initialization.
 *

 * @param   pComCfgCtx    [in]  Configuration context
 * @param   pstMediaCfg   [out] Media configuration structure pointer
 *
 * @return  APP_SUCCESS(0x00000000)              Success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  NULL input pointer
 * @return  APP_ERR_INVALID_PARAM(0x80000001)    Invalid input value
 * @return  APP_ERR_MALLOC_FAILED(0x80000003)    Memory allocation failed
 *
 * ======================================
 * Design flow:
 * ======================================
 *   1. Validate the arguments and fetch the runtime parameters
 *   2. Call the sub-functions in order: mem -> ivps -> venc -> skel -> ives -> audio -> link -> rtsp_nt
 *   3. If any sub-function fails, call media_cfg_deinit to roll back
 *
 * @note The actual call order follows the function body: mem -> sensor -> ivps -> stereo -> griddisp ->
 *       venc -> uvc -> jpeg_manual -> ives -> audio -> rgn -> skel -> link -> rtsp_nt
 *       -> parse. The order matters: grid must precede venc, and jpeg_manual depends on the output of ivps/venc.
 * @note On failure the internal pointers of pstMediaCfg are already cleared by deinit, so the caller need not free them again.
 */
APP_S32 media_cfg_init(const COM_CFG_INI_S *pComCfgCtx, MEDIA_CFG_S *pstMediaCfg)
{
    APP_S32 s32Ret        = APP_SUCCESS;
    APP_U8  u8CamCnt      = 0;
    const COM_CFG_INI_S *pstComCfgIni = pComCfgCtx;

    SAMPLE_CHECK((!pstMediaCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pComCfgCtx), APP_ERR_POINTER_INVALID);

    /* Reject an ini built for another platform early instead of failing later on a missing SDK module. */
    if (('\0' != pComCfgCtx->szPlatForm[0]) &&
        (0 != strcmp(pComCfgCtx->szPlatForm, SDK_HAL_PLAT_NAME))) {
        APP_LOG_ERR("ini PLAT_FORM=%s does not match this binary (%s), check the ini/platform pair",
                    pComCfgCtx->szPlatForm, SDK_HAL_PLAT_NAME);
        return APP_ERR_INVALID_PARAM;
    }

    /* The front-end scene is selected at build time; reject a backend ini early. */
    if (COM_CFG_PPL_TYPE_FRONTEND != pComCfgCtx->ePplType) {
        APP_LOG_ERR("media_front_ppl requires [ppl_des] ppl_type=0, got %d "
                    "(backend PPL is not implemented yet)", pComCfgCtx->ePplType);
        return APP_ERR_INVALID_PARAM;
    }

    memset(pstMediaCfg, 0, sizeof(MEDIA_CFG_S));

    pstMediaCfg->pstRtspTable = (COM_RTSP_TABLE_S *)calloc(1, sizeof(*pstMediaCfg->pstRtspTable));
    SAMPLE_CHECK_GOTO((!pstMediaCfg->pstRtspTable), APP_ERR_MALLOC_FAILED, EXIT);

    /* The SerDes probe has to run first: the locked links decide how many cameras the rest of the
     * configuration may build.  It is also the only step here that touches hardware. */
    if (pComCfgCtx->bSerdesEnable) {
        s32Ret = media_cfg_serdes_init(pComCfgCtx, pstMediaCfg);
        if (APP_SUCCESS != s32Ret) {
            media_cfg_deinit(pstMediaCfg);
            return s32Ret;
        }
        pstComCfgIni = pstMediaCfg->pstSerdes->pstEffectiveCfg;
    }

    u8CamCnt = (APP_U8)pstComCfgIni->u8CamCnt;
    SAMPLE_CHECK_GOTO((0 == u8CamCnt || u8CamCnt > APP_MAX_CAMERA_NUM), APP_ERR_INVALID_PARAM, EXIT);

    if (u8CamCnt > 0) {
        SAMPLE_CHECK_GOTO((0 == pstComCfgIni->stCamera[0].u32Width || 0 == pstComCfgIni->stCamera[0].u32Height),
                          APP_ERR_INVALID_PARAM, EXIT);
    }

    APP_LOG("media_cfg_init: cam=%u", u8CamCnt);

    /* Initialize each sub-module configuration; any failure rolls back */
    s32Ret = media_cfg_base_init(pComCfgCtx, pstMediaCfg);                            if (s32Ret) goto EXIT;
    /* Multi-camera grid canvas: computed once up front so mem_init / ivps_init / stereo_init / venc_init reuse it. */
    s32Ret = media_cfg_griddisp_init(pstComCfgIni, pstMediaCfg);                      if (s32Ret) goto EXIT;
    s32Ret = media_cfg_mem_init(pstComCfgIni, pstMediaCfg);                           if (s32Ret) goto EXIT;
    s32Ret = media_cfg_sensor_init(pstComCfgIni, pstMediaCfg);                        if (s32Ret) goto EXIT;
    s32Ret = media_cfg_ivps_init(pstComCfgIni, pstMediaCfg);                          if (s32Ret) goto EXIT;
    /* Stereo depth: only the left/right eyes and model/mesh paths are parsed here; the runtime threads are started by media_flow
     * after the sensors start streaming. */
    s32Ret = media_cfg_stereo_init(pstComCfgIni, pstMediaCfg);                        if (s32Ret) goto EXIT;
    s32Ret = media_cfg_venc_init(pstComCfgIni, pstMediaCfg);                          if (s32Ret) goto EXIT;
    /* UVC backend: build the per-channel table in one go; com_uvc_init() is called by media_flow. */
    s32Ret = media_cfg_uvc_init(pstComCfgIni, pstMediaCfg);                           if (s32Ret) goto EXIT;
    /* On-demand JPEG snapshot tap: the table is allocated by venc_init and filled in here from the IVPS channel table built above. */
    s32Ret = media_cfg_jpeg_manual_init(pstComCfgIni, pstMediaCfg);                   if (s32Ret) goto EXIT;
    s32Ret = media_cfg_ives_init(pstComCfgIni, pstMediaCfg);                          if (s32Ret) goto EXIT;
    s32Ret = media_cfg_audio_init(pstMediaCfg);                                       if (s32Ret) goto EXIT;
    s32Ret = media_cfg_rgn_init(pstComCfgIni, pstMediaCfg);
    if (APP_SUCCESS != s32Ret) { goto EXIT; }

    s32Ret = media_cfg_skel_init(pstComCfgIni, pstMediaCfg);                          if (s32Ret) goto EXIT;
    s32Ret = media_cfg_link_init(pstComCfgIni, pstMediaCfg);                          if (s32Ret) goto EXIT;
    s32Ret = media_cfg_rtsp_nt_init(pstComCfgIni, pstMediaCfg);                       if (s32Ret) goto EXIT;

    // Normalize and parse the configuration for external queries
    s32Ret = media_cfg_parse(pstMediaCfg);                                            if (s32Ret) goto EXIT;

    APP_LOG("media_cfg_init done, all config allocated");
    return APP_SUCCESS;

EXIT:
    media_cfg_deinit(pstMediaCfg);
    return s32Ret;
}




/**
 * @brief   Media configuration deinitialization.
 *
 * @param   pstMediaCfg   [in] Media configuration structure pointer
 *
 * @return  APP_SUCCESS(0x00000000)              Success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  NULL input pointer
 *
 * ======================================
 * Design flow:
 * ======================================
 *   Step 1 : Validate the arguments
 *   Step 2 : Free all malloc blocks in reverse allocation order
 *   Step 3 : Clear all pointer fields
 *
 * ======================================
 * Error handling:
 * ======================================
 *   - NULL safety: check each pointer before freeing it
 *   - repeated-call safety: clear each pointer right after freeing it
 */
APP_S32 media_cfg_deinit(MEDIA_CFG_S *pstMediaCfg)
{
    /*============================================================================
     * Step 1 : Validate the arguments
     *============================================================================*/
    SAMPLE_CHECK((!pstMediaCfg), APP_ERR_POINTER_INVALID);

    /*============================================================================
     * Step 2 : Free all malloc blocks in reverse allocation order
     *============================================================================*/
    /* Release the board first: the camera table derived from it is still needed by nothing at this point,
     * but the handle must not outlive the pipeline that used the link configuration. */
    if (pstMediaCfg->pstSerdes && pstMediaCfg->pstSerdes->hSerdes) {
        (void)sdk_hal_serdes_close(&pstMediaCfg->pstSerdes->hSerdes);
    }

    if (pstMediaCfg->pstJpegManual) {
        free(pstMediaCfg->pstJpegManual);
        pstMediaCfg->pstJpegManual = NULL;
    }

    if (pstMediaCfg->pstIvpsArgs) {
        if (pstMediaCfg->pstIvpsArgs->pstSdkHalIvpsGrp) {
            free(pstMediaCfg->pstIvpsArgs->pstSdkHalIvpsGrp);
            pstMediaCfg->pstIvpsArgs->pstSdkHalIvpsGrp = NULL;
        }
        free(pstMediaCfg->pstIvpsArgs);
        pstMediaCfg->pstIvpsArgs = NULL;
    }

    if (pstMediaCfg->pstBaseArgs) {
        free(pstMediaCfg->pstBaseArgs);
        pstMediaCfg->pstBaseArgs = NULL;
    }

    if (pstMediaCfg->pstSensorArgs) {
        if (pstMediaCfg->pstSensorArgs->pstSensorCfg) {
            free((APP_VOID *)pstMediaCfg->pstSensorArgs->pstSensorCfg);
            pstMediaCfg->pstSensorArgs->pstSensorCfg = NULL;
        }
        free(pstMediaCfg->pstSensorArgs);
        pstMediaCfg->pstSensorArgs = NULL;
    }

    if (pstMediaCfg->pstAudioAiArgs) {
        free(pstMediaCfg->pstAudioAiArgs);
        pstMediaCfg->pstAudioAiArgs = NULL;
    }

    if (pstMediaCfg->pstAudioAoArgs) {
        free(pstMediaCfg->pstAudioAoArgs);
        pstMediaCfg->pstAudioAoArgs = NULL;
    }

    if (pstMediaCfg->pstRgnArgs) {
        if (pstMediaCfg->pstRgnArgs->pHandleCfg) {
            free((APP_VOID *)pstMediaCfg->pstRgnArgs->pHandleCfg);
            pstMediaCfg->pstRgnArgs->pHandleCfg = NULL;
        }
        free(pstMediaCfg->pstRgnArgs);
        pstMediaCfg->pstRgnArgs = NULL;
    }


    if (pstMediaCfg->pstIvesMdArgs) {
        if (pstMediaCfg->pstIvesMdArgs->pChnCfg) {
            free((APP_VOID *)pstMediaCfg->pstIvesMdArgs->pChnCfg);
            pstMediaCfg->pstIvesMdArgs->pChnCfg = NULL;
        }
        free(pstMediaCfg->pstIvesMdArgs);
        pstMediaCfg->pstIvesMdArgs = NULL;
    }

    if (pstMediaCfg->pstSkelArgs) {
        if (pstMediaCfg->pstSkelArgs->pChnCfg) {
            SDK_HAL_SKEL_CHN_CFG_S *pSkelChnCfg = (SDK_HAL_SKEL_CHN_CFG_S *)pstMediaCfg->pstSkelArgs->pChnCfg;
            if (pSkelChnCfg[0].pUserData) {
                free(pSkelChnCfg[0].pUserData);
                pSkelChnCfg[0].pUserData = NULL;
            }
            free((APP_VOID *)pstMediaCfg->pstSkelArgs->pChnCfg);
            pstMediaCfg->pstSkelArgs->pChnCfg = NULL;
        }
        free(pstMediaCfg->pstSkelArgs);
        pstMediaCfg->pstSkelArgs = NULL;
    }

    if (pstMediaCfg->pstVencArgs) {
        if (pstMediaCfg->pstVencArgs->pChnCfg) {
            free((APP_VOID *)pstMediaCfg->pstVencArgs->pChnCfg);
            pstMediaCfg->pstVencArgs->pChnCfg = NULL;
        }
        free(pstMediaCfg->pstVencArgs);
        pstMediaCfg->pstVencArgs = NULL;
    }


    if (pstMediaCfg->pstRtspTable) {
        free(pstMediaCfg->pstRtspTable->pstChnCfg);
        pstMediaCfg->pstRtspTable->pstChnCfg = NULL;
        free(pstMediaCfg->pstRtspTable);
        pstMediaCfg->pstRtspTable = NULL;
    }

    if (pstMediaCfg->stUvcTable.pstCfgs) {
        free(pstMediaCfg->stUvcTable.pstCfgs);
        pstMediaCfg->stUvcTable.pstCfgs = NULL;
        pstMediaCfg->stUvcTable.u32ChnCnt = 0;
    }

    if (pstMediaCfg->pstLinkTable) {
        free(pstMediaCfg->pstLinkTable);
        pstMediaCfg->pstLinkTable = NULL;
    }
    if (pstMediaCfg->pIvpsChnCfg) {
        free(pstMediaCfg->pIvpsChnCfg);
        pstMediaCfg->pIvpsChnCfg = NULL;
    }

    if (pstMediaCfg->pstPublicPoolArgs) {
        if (pstMediaCfg->pstPublicPoolArgs->pPoolCfg) {
            free(pstMediaCfg->pstPublicPoolArgs->pPoolCfg);
        }
        free(pstMediaCfg->pstPublicPoolArgs);
        pstMediaCfg->pstPublicPoolArgs = NULL;
    }

    if (pstMediaCfg->pstPrivatePoolArgs) {
        if (pstMediaCfg->pstPrivatePoolArgs->pPoolCfg) {
            free(pstMediaCfg->pstPrivatePoolArgs->pPoolCfg);
        }
        free(pstMediaCfg->pstPrivatePoolArgs);
        pstMediaCfg->pstPrivatePoolArgs = NULL;
    }

    /* NT configuration */
    if (pstMediaCfg->pstNtCfg) {
        free(pstMediaCfg->pstNtCfg);
        pstMediaCfg->pstNtCfg = NULL;
    }

    if (pstMediaCfg->pstStereo) {
        free(pstMediaCfg->pstStereo);
        pstMediaCfg->pstStereo = NULL;
    }

    /* The effective table is only referenced by the camera-derived sub-configurations above. */
    if (pstMediaCfg->pstSerdes) {
        free(pstMediaCfg->pstSerdes->pstEffectiveCfg);
        free(pstMediaCfg->pstSerdes);
        pstMediaCfg->pstSerdes = NULL;
    }

    /*============================================================================
     * Step 3 : Clear the whole structure
     *============================================================================*/
    memset(pstMediaCfg, 0, sizeof(MEDIA_CFG_S));

    APP_LOG("media_cfg_deinit done, all memory freed");

    return APP_SUCCESS;
}
