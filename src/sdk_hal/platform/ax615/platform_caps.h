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
 * @brief   AX615 capability macros: compile-time resource limits and feature switches.
 *
 * AX615 has fewer VIN/IVPS/VENC resources than AX650, no GDC Work API, and no
 * TCM/PWM sync source. The shared pipeline reads these limits the same way on
 * both chips; the platform layer supplies the missing pieces.
 */
#ifndef _PLATFORM_CAPS_H_
#define _PLATFORM_CAPS_H_

#define SDK_HAL_PLAT_NAME           "ax615"

/* Resource limits */
/* ALSA card-0 device numbers used by the audio AI/AO setup. */
#define SDK_HAL_AUDIO_AI_CHN_CNT        2
#define SDK_HAL_AUDIO_AO_CHN_CNT        2
#define SDK_HAL_AUDIO_AO_STEREO         1
#define SDK_HAL_AUDIO_AI_DEVICE        0
#define SDK_HAL_AUDIO_AO_DEVICE        0

#define PLAT_MAX_CAMERA_NUM         4
#define PLAT_MAX_VIN_CHN_NUM        16
/* AX615 IVES exposes 2 MD channels. */
#define PLAT_MD_CHN_NUM             2
/* Data-driven [pathN] IVPS topology limits (authoritative: doc/hardware_limits.md + SDK).
 * The SDK nominal AX_IVPS_MAX_GRP_NUM is 16, but flex_vision caps AX615 at 3 groups x 5
 * channels because VPP/GDC share 5 scalers with a per-channel max output width that drops
 * from 4K on chn0/1 down to 720 on chn4. */
#define PLAT_IVPS_MAX_GRP_NUM          3
#define PLAT_IVPS_MAX_CHN_PER_GRP      5
#define PLAT_IVPS_MAX_GRP_WIDTH        3840
#define PLAT_IVPS_MAX_GRP_HEIGHT       2160
#define PLAT_IVPS_CHN_MAX_W0           3840
#define PLAT_IVPS_CHN_MAX_W1           3840
#define PLAT_IVPS_CHN_MAX_W2           1280
#define PLAT_IVPS_CHN_MAX_W3           1920
#define PLAT_IVPS_CHN_MAX_W4           720
#define PLAT_IVPS_CHN_MAX_W5           0   /* unused: PLAT_IVPS_MAX_CHN_PER_GRP == 5 */
/* IVPS output channels whose scaler supports PHASE_FILTER (multi-phase) interpolation.
 * chn0/chn2 have the multi-phase scaler, chn1/3/4 are bilinear-only. */
#define PLAT_IVPS_PHASE_CHN_MASK       ((1u << 0) | (1u << 2))
#define PLAT_MAX_SKEL_PATH             1
#define PLAT_MAX_IVES_PATH             1

/* Default VB pool plan per camera. The 128MB boards share 86MB CMM between the VIN
 * RAW frames, the AI-ISP reference frames and the public YUV pools, so the AX650-sized
 * defaults (src x10/cam, RAW x8/cam, SKEL/IVES x2/cam) do not fit a dual 1080p pipeline:
 * the grid canvas VENC then fails with AX_ERR_NOMEM. These values follow the original
 * media_ctrl app; media_cfg raises the RAW count to the VIN low-memory lower bound when
 * the sensor height or HDR mode requires it. */
#define SDK_HAL_VB_SRC_BLK_PER_CAM   2
/* 7 matches the vendor app (MEDIA_PRIVATE_POOL_BLK_CNT_DEFAULT). The count is not just a frame
 * queue: the VIN driver also carves the pipe's pattern/tiny blocks out of the same "pipe<N>"
 * node pool, and those consume roughly twice the registered block count. With 3 the first
 * AX_VIN_StartPipe only just fits and a runtime sensor reopen (switch_hdr) fails inside
 * __common_cam_open with AX_VIN_StartPipe 0x80110180 - measured on a test board, where the vendor build
 * with 7 blocks switches SDR<->HDR freely. */
#define SDK_HAL_VB_RAW_BLK_PER_CAM   7
/* AX615 VIN driver carves internal pipe blocks out of the named "pipe<N>" RAW pool, so it
 * must always be allocated even in online SDR mode. */
#define PLAT_VIN_ONLINE_SDR_RAW_SKIP 0
/* RAW queue depth for the triggered (sync_mode=2/3) and SerDes topologies of the unpacked-RAW
 * path. Only AX650 builds its RAW pools through that path; the symbols are defined on every
 * platform so the caps name set stays identical (check_platform_consistency.sh). */
#define SDK_HAL_VB_RAW_BLK_PER_CAM_SYNC     8
#define SDK_HAL_VB_RAW_BLK_PER_CAM_SERDES  25
/* One frame waits in the tap FIFO while the previous one is being processed. */
#define SDK_HAL_VB_SKEL_BLK_PER_CAM  2
#define SDK_HAL_VB_IVES_BLK_PER_CAM  2

/* Pool cache mode written into the SDK pool configuration. The two SDK generations spell the
 * enumerators differently (AX615/AX637 prefix them with AX_, AX650 does not), so the shared
 * HAL code uses these neutral values; 0/1 match the SDK enum on every platform. */
#define SDK_HAL_POOL_CACHE_NONCACHE 0
#define SDK_HAL_POOL_CACHE_CACHED   1

/* Feature switches */
#define SDK_HAL_HAS_STEREO             0   /* no AX_IVPS_GdcWork* on AX615 */
#define PLAT_HAS_GDC_WORK           0
#define PLAT_HAS_TCM_SYNC           0   /* no AX_TCM_SetSyncPowerAttr / ax_ftc.ko */
#define PLAT_HAS_VSYNC_CTRL         0   /* no ax_vsync_ctrl.ko component */
#define PLAT_HAS_SERDES             0   /* no libax_serdes / ax_serdes.h on this platform */
#define PLAT_HAS_TSF_SYNC           0   /* no TSF library/ko on AX615 */
#define PLAT_VENC_MULTICORE         0   /* no AX_VENC_CHN_ENABLE_MULTICORE */
/* The AX615 MJPEG encoder consumes FBC-compressed IVPS output (verified with a dual MJPEG
 * topology at 1920x1080@30), so JPEG paths keep the fbc value from the ini. */
#define SDK_HAL_VENC_JPEG_FBC_MODE     SDK_HAL_FBC_ALLOWED   /* whether MJPEG accepts FBC input */
#define SDK_HAL_VIN_CHN_NUM            1   /* VIN channels per pipe (main + optional SUB) */
#define SDK_HAL_VIN_RAW_PACKING        SDK_HAL_RAW_PACKING_PACKED   /* RAW formats accepted by the ISP */

/* VIN channel frame-queue depth. A channel that is Linked to IVPS must not queue: the frame is
 * handed over as it is produced, so a queued one has no popper and ties up a source pool block
 * (measured on a test board: depth 1 gave OutFrmDrop=N-1 and a growing YUV-node LostCnt, depth 0 gave 0/0).
 * A channel with no Link is pulled by userspace with AX_VIN_GetYuvFrame - a stereo eye is exactly
 * that - and needs a queue, otherwise every fetch returns AX_ERR_VIN_RES_EMPTY (0x80110127). */
#define SDK_HAL_VIN_CHN_DEPTH_LINKED   0   /* linked to IVPS: hand over, never queue */
#define SDK_HAL_VIN_CHN_DEPTH_USER     2   /* fetched by userspace: one in flight + one being consumed */

/* VIN frame-layout values written into the SDK pool configuration. The field exists only on
 * platforms whose pool config carries a low-memory layout; the numbers match the SDK enum, so a
 * platform without the field simply ignores them. */
#define SDK_HAL_VIN_YUV_LAYOUT_NORMAL   0
#define SDK_HAL_VIN_YUV_LAYOUT_ROT      1
#define SDK_HAL_VIN_RAW_LAYOUT_SLICE    0
#define SDK_HAL_VIN_RAW_LAYOUT_BASE     2

/* VIN lossy compression. The 128MB AX615 board shares 86MB CMM between the VIN RAW frames,
 * the AI-ISP reference frames and the public YUV pools. Without FBC lossy compression
 * (RAW pool level 4, AINR/3DNR lossy, VIN chn and public YUV level 4) the VIN fake pool
 * allocation at AX_VIN_StartPipe needs ~77MB and fails with VIN_FAILED (CMM out of memory).
 * This matches the compression setup of the original AX615 flex_vision app. */
#define SDK_HAL_VIN_COMPRESS_MODE      SDK_HAL_COMPRESS_MODE_LOSSY   /* VIN/ISP source compression policy */
/* FBC level of the VIN chn0 YUV output and of the source pool that backs it. With level 10
 * (Y75_UV50) the store leaves the bottom 20% of the chroma rows unwritten and the consumer
 * shows garbage there; level 4 (Y50_UV50, the level the vendor link-mode path uses) keeps
 * the full plane. Both are lossy FBC, and level 4 needs less CMM than level 10. */
#define SDK_HAL_VIN_COMPRESS_LEVEL     4   /* FBC level when the mode is LOSSY */
/* RGN overlays baked into the pipeline. The vendor AX615 app overlaid a timestamp + logo on
 * every encoder channel (main, timed JPEG, sub) plus a mosaic rectangle on the group, which is
 * what field users expect from this board; AX650 keeps the lighter default (timestamp only)
 * because its ppl never carried the logo/mosaic stages. */
#define PLAT_RGN_OSD_LOGO              1   /* static logo bitmap on each OSD-enabled channel */
#define PLAT_RGN_OSD_MOSAIC            1   /* privacy mosaic on the IVPS group */
#define PLAT_RGN_LOGO_FILE             "/opt/bin/FlexVision/res/axera_logo_256x64.i4"
/* The vendor pipeline performed in-place VGP overlays on FBC-compressed IVPS output for every
 * encoder channel and streamed 30 fps, so compressed in-place output is supported here. Without
 * it the overlay stage needs a second full-size buffer, which costs one extra DDR round trip per
 * frame and drops the group to ~15 fps on this DDR-limited board. */
#define PLAT_IVPS_FBC_WITH_INPLACE     1
/* Runtime VIN rotation (AX_VIN_SetChnRotation). This platform's COMMON_SYS_POOL_CFG_T carries
 * nVinLowMemMode, so the source pool can be allocated with AX_VIN_BUF_MODE_ROTATION, which is
 * what makes the hardware transpose. Measured on a test board: 0/180 deliver 2688x1520, 90/270 deliver
 * 1520x2688, 28.8-29.8 fps, 0 errors. Without the ROT layout the driver records the angle and
 * keeps writing untransposed frames. */
#define PLAT_VIN_ROTATION              1
/* Luma stride alignment, in bytes, of an FBC-compressed frame of the given bit depth; every FBC
 * producer/consumer reads this one macro (VIN channel stride, IVPS filter stride, pool block).
 * 128 here, independent of the bit depth: it is the granularity the SDK itself applies
 * (AX_VIN_CalImgSize rounds every YUV stride up to 128), and AX615's encoder does not validate
 * FBC strides at all - the VENC_FBDC_*_MIN_ALIGNMENT check is AX650-only. Staying at 128 keeps
 * 2688x1520 at stride 2688 instead of padding it to 2816, which would waste 142KB per pool block
 * and, more importantly, stop VIN channel rotation (it only works while stride == width).
 * The parameter is deliberately unused, so call sites can pass a bit depth unconditionally. */
#define SDK_HAL_FBC_STRIDE_ALIGN(bit_depth)  128
/* IVPS output FBC level. Level 4 is the vendor link-mode value: level 10 leaves the
 * bottom chroma rows of the output frame unwritten; AX615's VPP accepts up to 10. */
#define SDK_HAL_IVPS_FBC_LEVEL         4
/* AX615 only: the IVPS->VENC main stream uses the low-memory hardware-slice link
 * (AX_SYS_Link_V2 + AX_MOD_DATA_FLOW_SW_LOW_MEM + nRingLineCnt=128). The encoder then
 * consumes 128-line slices from a dedicated Wx128 pool instead of whole 4K frames,
 * so the 4K source pool only serves VIN->IVPS and does not starve: with plain links the
 * shared 4K pool drops about two thirds of the frames at 30fps on this board.
 * AX650 has no AX_SYS_Link_V2 / AX_MOD_LINK_ATTR_T and uses full-frame links. */
#define SDK_HAL_LINK_MEMORY_MODE       SDK_HAL_LINK_MEMORY_LOW   /* full-frame vs low-memory slice link */
/* Encoder input ring height in lines and block count per camera for the low-memory link.
 * The original media_ctrl application uses 4 ring blocks for cam0 and 2 for the extra camera. */
#define SDK_HAL_LINK_RING_LINES        128   /* low-memory link ring height (lines) */
#define SDK_HAL_LINK_RING_BLK_PER_CAM  2   /* low-memory link ring blocks per camera */
/* IVPS group input queue depth. With 1 the group has no slack for the 4K VPP
 * processing time and VIN drops about a fifth of the frames at 30fps; the
 * original media_ctrl application uses 2 and runs at a clean 30fps. */
#define PLAT_IVPS_IN_FIFO_DEPTH     2
/* Link registration order. AX615 uses AX_SYS_Link_V2 and, as in the vendor low-memory sample and the
 * original media_ctrl app, the link table is registered before the VENC channels are created and
 * before the IVPS groups start: the IVPS channel picks its low-memory slice output path when the
 * group starts, so an IVPS->VENC link created afterwards never feeds the encoder HSK ring.
 * AX650's AX_SYS_Link requires both end modules to exist and links late instead. */
#define PLAT_LINK_BEFORE_MODULES    1
/* IVPS channel output queue depth: linked channels hold no extra frame, unlinked taps hold one. */
#define SDK_HAL_IVPS_FIFO_DEPTH_LINKED   0
#define SDK_HAL_IVPS_FIFO_DEPTH_UNLINKED 1
/* VENC chn attr link mode polarity: AX_LINK_MODE_E has LINK == 1. */
#define PLAT_VENC_LINK_MODE_SWAPPED 0
/* The VENC stream carries one inline pack (AX_VENC_STREAM_T::stPack), no pack array. */
#define PLAT_VENC_STREAM_PACK_ARRAY 0
/* No sub-LVDS capture path: the VIN Dev/Pipe formats never diverge. */
#define PLAT_VIN_SUBLVDS_RAW16      0

/* SKEL analysis: AX615 ships the PCD pipeline and one flat model directory; the library
 * selects its model file from that directory itself (no <W>x<H>/full subdirectory).
 * The pipeline id is a neutral caps value; sdk_hal_skel.c maps it to the SDK enum. */
#define SDK_HAL_SKEL_PPL_NONE       0
#define SDK_HAL_SKEL_PPL_PCD        1
#define SDK_HAL_SKEL_PPL_HVCFP      2
#define PLAT_HAS_SKEL               1
#define PLAT_HAS_IVES               1
#define SDK_HAL_SKEL_PPL               SDK_HAL_SKEL_PPL_PCD
#define SDK_HAL_SKEL_MODEL_PATH_BUF(buf, size, root, w, h)  snprintf((buf), (size), "%s", (root))

#endif /* _PLATFORM_CAPS_H_ */
