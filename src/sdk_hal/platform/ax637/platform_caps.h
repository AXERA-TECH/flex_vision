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
 * @file    platform_caps.h
 * @brief   AX637 capability macros: compile-time resource limits and feature switches.
 *
 * AX637 (M57 family) has 6 VIN pipes / 9 VIN devs with one channel per pipe, one VENC group
 * of 8 channels, and no SKEL / IVES / stereo / TCM / PWM-sync components. It does ship the
 * IVPS, VENC, MIPI RX and proton (ISP + 3A) libraries, so the shared VIN -> IVPS -> VENC
 * pipeline is used unchanged; the analysis taps are compiled out.
 */
#ifndef _PLATFORM_CAPS_H_
#define _PLATFORM_CAPS_H_

#define SDK_HAL_PLAT_NAME           "ax637"

/* Resource limits */
/* ALSA card-0 device numbers used by the audio AI/AO setup. */
#define SDK_HAL_AUDIO_AI_CHN_CNT        2
#define SDK_HAL_AUDIO_AO_CHN_CNT        2
#define SDK_HAL_AUDIO_AO_STEREO         1
#define SDK_HAL_AUDIO_AI_DEVICE        0
#define SDK_HAL_AUDIO_AO_DEVICE        0

/* RGN overlays: timestamp OSD only, same as AX650. The logo bitmap and the privacy mosaic are
 * AX615 vendor-layout stages (see the AX615 caps for the full set). */
#define PLAT_RGN_OSD_LOGO              0
#define PLAT_RGN_OSD_MOSAIC            0
#define PLAT_RGN_LOGO_FILE             ""
/* Compressed in-place overlay is untested here; keep FBC and inplace mutually exclusive. */
#define PLAT_IVPS_FBC_WITH_INPLACE     0
/* Runtime VIN rotation: this platform's COMMON_SYS_POOL_CFG_T has no nVinLowMemMode field, so
 * the source pool cannot request the AX_VIN_BUF_MODE_ROTATION layout. Kept enabled because the
 * AX637 VIN driver of this SDK version applies the angle without it; verified on-board (see
 * pitfalls P-50 for the AX615 contrast). */
#define PLAT_VIN_ROTATION              1

#define PLAT_MAX_CAMERA_NUM         4
/* AX_VIN_MAX_CHN_NUM == 1 and there are 6 pipes, so at most 6 VIN channels exist. */
#define PLAT_MAX_VIN_CHN_NUM        6
/* No IVES on AX637; the value only sizes the (compiled-out) MD tables. */
#define PLAT_MD_CHN_NUM             2
/* Data-driven [pathN] IVPS topology limits. AX637 SDK: AX_IVPS_MAX_GRP_NUM=16,
 * AX_IVPS_MAX_OUTCHN_NUM=6. VPP hardware limit is 3840x4096 (AX IVPS API 文档 表1-2); no
 * per-channel width reduction, so every channel tops out at 3840. flex_vision creates one group
 * per camera (SDK nominal 16 is never reached). No SKEL/IVES on AX637.
 * The sdk_hal_ivps.c / media_cfg.c argument checks accept ivpsChn 0..4, and the binding limit
 * in practice is the common VB pool: with 20 blocks only 3 linked channels per group run. */
#define PLAT_IVPS_MAX_GRP_NUM          PLAT_MAX_CAMERA_NUM
#define PLAT_IVPS_MAX_CHN_PER_GRP      6
#define PLAT_IVPS_MAX_GRP_WIDTH        3840
#define PLAT_IVPS_MAX_GRP_HEIGHT       4096
#define PLAT_IVPS_CHN_MAX_W0           3840
#define PLAT_IVPS_CHN_MAX_W1           3840
#define PLAT_IVPS_CHN_MAX_W2           3840
#define PLAT_IVPS_CHN_MAX_W3           3840
#define PLAT_IVPS_CHN_MAX_W4           3840
#define PLAT_IVPS_CHN_MAX_W5           3840
/* AX637's AX_IVPS_FILTER_T does carry eSclType and tVppCfg.bCascadePrevChn, but the AX637 IVPS
 * API documents eSclType as "暂不支持" (not yet effective) and no AX637 topology feeds the cascade
 * chain, so sdk_hal_ivps.c only programs the two fields on AX615 and leaves the SDK defaults here. */
#define PLAT_IVPS_PHASE_CHN_MASK       0
#define PLAT_MAX_SKEL_PATH             0   /* no SKEL on AX637 */
#define PLAT_MAX_IVES_PATH             0   /* no IVES on AX637 */

/* Default VB pool plan per camera. The board runs Linux from DDR with a CMM region that is
 * shared by VIN RAW frames, the ISP reference frames and the public YUV pools; media_cfg raises
 * the RAW count to the VIN lower bound when the sensor height or HDR mode requires it.
 *
 * The public source pool is the only frame source for both VIN chn output and every IVPS stage
 * on AX637 (IVPS is ADV-based and its legacy pipeline-attr path leaves the group/channel pool
 * source at COMMON). One 1440x1080 path keeps in flight: up to 2 VIN frames queued in the
 * IVPS group in-fifo, 1 group-filter output, up to 4 channel outputs in the out-fifo, plus the
 * VENC input. With the old 2-block (AX615) plan the IVPS group task failed to allocate its
 * output block on the first frame and VENC saw FrmRecv 0, so the pool needs block margin.
 *
 * 2026-11-20 on-board result (IMX273 8-lane, clean boot) for data-driven multi-link groups:
 * 10 blocks cover a single VENC-linked channel, but a group with two linked channels stalls
 * after exactly 3 frames on each channel (IVPS FILTER STATE: chn0 Fail1 climbs, both OutCnt=3;
 * VENC both FrmRecv=3, OutFps=0) - every channel can keep up to 4 out-fifo blocks, so the
 * blocks run out before any channel can refill. With 20 blocks the same dual config runs both
 * channels at 29.9fps (FrmRecv/FrmEnc=432 in 15s, EncFail=0), H.264+H.264 and H.264+MJPEG
 * alike.
 *
 * Channel-count cap measured the same day with this 20-block pool: 3 linked channels
 * (H.264 1440x1080@30 + H.264 720x540@30 + MJPEG 640x360@15) run at 29.9/29.9/15fps with
 * Fail1/Fail2=0 and EncFail=0. 4 linked channels already starve - the two JPEG channels hold
 * only 4/3 blocks, chn0 fails every other frame (Fail1=309/633) and VENC settles at 6.6fps -
 * and 5 channels stall after exactly 4 frames each. So 20 blocks support 3 channels (4 blocks
 * per channel FIFO + refill margin); raising this define would raise the cap at ~2.3MB per
 * block, but the board CMM budget is the real limit.
 *
 * Upscaled IVPS output also allocates from these sensor-sized blocks: an output larger than
 * 1440x1080 only works when FBC compresses it into the 2328KB block. Measured 2026-11-23 with
 * the same pool (IMX273 1440x1080): 1920x1440 fbc=1 -> OutCnt=940/Fail1=0, the same geometry
 * fbc=0 -> OutCnt=0/Fail1=951; 1920x1080, 1920x1440 and 2176x1440 pass with fbc=1, 2304x1440
 * fails; fbc=0 already fails at 1920x1080. This is a VB pool-block limit, not a VPP limit
 * (AX IVPS API: VPP 3840x4096, scale [1/16,16]). media_cfg_mem_init() therefore registers an
 * extra uncompressed pool per distinct [pathN] output geometry that exceeds the sensor
 * geometry, so upscaled paths no longer depend on FBC: re-measured on-board the same day with
 * that pool, 1920x1080 fbc=0 (3037KB block), 2560x1440 fbc=0 (5400KB) and 3840x2160 fbc=0
 * (12150KB, H.264 and JPEG) all run at 29.9fps with Fail1=0. */
/* Per-camera base YUV source pool blocks (VIN offline YUV_PST holds 4 blocks + 2 blocks
 * IVPS input/transient margin). media_cfg_mem_init() adds (SDK_HAL_IVPS_FIFO_DEPTH_LINKED + 1)
 * blocks for each same-size/downscaled linked [pathN] channel sharing this pool, so 1-path
 * OG05B10 allocates 9 blocks instead of a fixed 20 while 2/3/4-path topologies scale automatically. */
#define SDK_HAL_VB_SRC_BLK_PER_CAM   6
#define SDK_HAL_VB_RAW_BLK_PER_CAM   3
/* AX637 online single-partition SDR (IFE_PST_NODE_MODE_1, loop_num = sns_mode - 1 == 0) never
 * acquires a block from AX_POOL_TYPE_PRIV_FRAME; skip allocating the unused RAW private pool when
 * online SDR has no HDR/AI-ISP/offline requirement. */
#define PLAT_VIN_ONLINE_SDR_RAW_SKIP 1
/* RAW queue depth for the triggered (sync_mode=2/3) and SerDes topologies of the unpacked-RAW
 * path. Only AX650 builds its RAW pools through that path; the symbols are defined on every
 * platform so the caps name set stays identical (check_platform_consistency.sh). */
#define SDK_HAL_VB_RAW_BLK_PER_CAM_SYNC     8
#define SDK_HAL_VB_RAW_BLK_PER_CAM_SERDES  25
#define SDK_HAL_VB_SKEL_BLK_PER_CAM  2
#define SDK_HAL_VB_IVES_BLK_PER_CAM  2

/* Pool cache mode written into the SDK pool configuration. The two SDK generations spell the
 * enumerators differently (AX615/AX637 prefix them with AX_, AX650 does not), so the shared
 * HAL code uses these neutral values; 0/1 match the SDK enum on every platform. */
#define SDK_HAL_POOL_CACHE_NONCACHE 0
#define SDK_HAL_POOL_CACHE_CACHED   1

/* Feature switches */
#define SDK_HAL_HAS_STEREO             0   /* no AX_IVPS_GdcWork* on AX637 */
#define PLAT_HAS_GDC_WORK           0
#define PLAT_HAS_TCM_SYNC           0   /* no AX_TCM_SetSyncPowerAttr / ax_ftc.ko */
#define PLAT_HAS_VSYNC_CTRL         0   /* no ax_vsync_ctrl.ko component */
#define PLAT_HAS_SERDES             0   /* no libax_serdes / ax_serdes.h on this platform */
#define PLAT_HAS_TSF_SYNC           1   /* cross-board TSF frame trigger (ax_frame_pulse.ko + libax_tsf_sync) */
#define PLAT_VENC_MULTICORE         0   /* no AX_VENC_CHN_ENABLE_MULTICORE */
/* MJPEG consumes FBC-compressed IVPS output on AX637: verified on-board 2026-11-20 with
 * path fbc=1 at 1440x1080@60 (300 frames in 5s, IVPS filter Fbc LOSSY level 4). */
#define SDK_HAL_VENC_JPEG_FBC_MODE     SDK_HAL_FBC_ALLOWED   /* whether MJPEG accepts FBC input */
#define SDK_HAL_VIN_CHN_NUM            1   /* VIN channels per pipe (main + optional SUB) */
#define SDK_HAL_VIN_RAW_PACKING        SDK_HAL_RAW_PACKING_PACKED   /* RAW formats accepted by the ISP */

/* VIN channel frame-queue depth. A channel that is Linked to IVPS must not queue: the frame is
 * handed over as it is produced, so a queued one has no popper and ties up a source pool block.
 * A channel with no Link is pulled by userspace with AX_VIN_GetYuvFrame and needs a queue,
 * otherwise every fetch returns AX_ERR_VIN_RES_EMPTY (0x80110127). */
#define SDK_HAL_VIN_CHN_DEPTH_LINKED   0   /* linked to IVPS: hand over, never queue */
#define SDK_HAL_VIN_CHN_DEPTH_USER     2   /* fetched by userspace: one in flight + one being consumed */

/* VIN frame-layout values written into the SDK pool configuration. The field exists only on
 * platforms whose pool config carries a low-memory layout; the numbers match the SDK enum, so a
 * platform without the field simply ignores them. */
#define SDK_HAL_VIN_YUV_LAYOUT_NORMAL   0
#define SDK_HAL_VIN_YUV_LAYOUT_ROT      1
#define SDK_HAL_VIN_RAW_LAYOUT_SLICE    0
#define SDK_HAL_VIN_RAW_LAYOUT_BASE     2

/* The IMX273 sub-LVDS template (and the verified sample_vin case 28) runs every VIN
 * Dev/Pipe/Chn stage uncompressed, so the RAW / public pools must stay uncompressed too. */
#define SDK_HAL_VIN_COMPRESS_MODE      SDK_HAL_COMPRESS_MODE_NONE   /* VIN/ISP source compression policy */
#define SDK_HAL_VIN_COMPRESS_LEVEL     0   /* FBC level when the mode is LOSSY */
#define SDK_HAL_IVPS_FBC_LEVEL         4   /* IVPS output FBC lossy level */
/* Luma stride alignment, in bytes, of an FBC-compressed frame of the given bit depth; every FBC
 * producer/consumer reads this one macro (VIN channel stride, IVPS filter stride, pool block).
 * 128 here, independent of the bit depth: it is the granularity the SDK itself applies, and
 * AX637's encoder does not validate FBC strides (its axvenc_params_check.c has no compress-mode
 * branch). The parameter is deliberately unused so call sites can pass a bit depth everywhere. */
#define SDK_HAL_FBC_STRIDE_ALIGN(bit_depth)  128
/* Data-driven [pathN] fbc: re-verified on-board 2026-11-20 (IMX273 8-lane sub-LVDS slave) that
 * fbc=1 runs at 1440x1080@60 on top of the uncompressed VIN source pools above - H.264 and MJPEG
 * both deliver 59.97fps and the IVPS filter reports Fbc LOSSY level 4. An earlier fbc=1 run that
 * stayed at 0 frames (AX_VENC_GetStream 0x80070282) did not reproduce on a clean start and is
 * attributed to leftover VENC/pool state, so fbc stays fully INI-controlled here.
 * AX650 is also LOSSY=0 yet its VPP FBC works over the uncompressed pools (4x IMX678 4K@30 with
 * fbc=1), so LOSSY=0 alone does not forbid per-path FBC. */
#define SDK_HAL_LINK_MEMORY_MODE       SDK_HAL_LINK_MEMORY_FULL   /* full-frame vs low-memory slice link */
#define SDK_HAL_LINK_RING_LINES        0   /* low-memory link ring height (lines) */
#define SDK_HAL_LINK_RING_BLK_PER_CAM  0   /* low-memory link ring blocks per camera */
#define PLAT_IVPS_IN_FIFO_DEPTH     2
#define PLAT_LINK_BEFORE_MODULES    0   /* AX_SYS_Link needs both modules: links are registered late */
/* AX637's ADV-based IVPS pipeline stalls after the first couple of frames when the channel
 * output fifo is 0, even for a VENC-linked channel: the SCL task never completes and VENC
 * receives nothing. Depth 2 (matching msp/sample/vin_ivps/sample_vin_ivps.c) avoids stalling
 * while cutting per-channel YUV holding from 4 blocks to 2. */
#define SDK_HAL_IVPS_FIFO_DEPTH_LINKED   2
#define SDK_HAL_IVPS_FIFO_DEPTH_UNLINKED 2
/* VENC chn attr link mode polarity: AX_LINK_MODE_E has LINK == 1. */
#define PLAT_VENC_LINK_MODE_SWAPPED 0
/* AX637's AX_VENC_STREAM_T carries a caller-supplied pack array (pstPack/u8PackNum);
 * a frame that wraps the ring is returned as several packs that must be joined. */
#define PLAT_VENC_STREAM_PACK_ARRAY 1
/* sub-LVDS capture (IMX273): the vendor template receives packed RAW10 at the Dev and
 * unpacks it into a RAW16 Pipe, so the private RAW pool must be RAW16 (sample_vin case 28). */
#define PLAT_VIN_SUBLVDS_RAW16      1

/* The AX637 SDK has no AX_SKEL / AX_IVES headers or libraries. */
#define PLAT_HAS_SKEL               0
#define PLAT_HAS_IVES               0
#define SDK_HAL_SKEL_PPL_PCD        1
#define SDK_HAL_SKEL_PPL_HVCFP      2
#define SDK_HAL_SKEL_PPL_NONE       0
#define SDK_HAL_SKEL_PPL               SDK_HAL_SKEL_PPL_NONE
#define SDK_HAL_SKEL_MODEL_PATH_BUF(buf, size, root, w, h)  snprintf((buf), (size), "%s", (root))

#endif /* _PLATFORM_CAPS_H_ */
