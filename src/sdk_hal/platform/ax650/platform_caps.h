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
 * @brief   AX650 capability macros: compile-time resource limits and feature switches.
 *
 * The shared L1/L2/L4 code only reads these macros; anything that differs between
 * AX615 and AX650 at build time belongs here, including macros that alias a
 * differently spelled SDK API.
 */
#ifndef _PLATFORM_CAPS_H_
#define _PLATFORM_CAPS_H_

#define SDK_HAL_PLAT_NAME           "ax650"

/* Resource limits */
/* ALSA card-0 device numbers used by the audio AI/AO setup. */
#define SDK_HAL_AUDIO_AI_CHN_CNT        1
#define SDK_HAL_AUDIO_AO_CHN_CNT        2
#define SDK_HAL_AUDIO_AO_STEREO         0
#define SDK_HAL_AUDIO_AI_DEVICE        2
#define SDK_HAL_AUDIO_AO_DEVICE        3

/* RGN overlays: AX650's ppl only carries the timestamp OSD; the logo bitmap and the privacy
 * mosaic are AX615 vendor-layout stages (see the AX615 caps for the full set). */
#define PLAT_RGN_OSD_LOGO              0
#define PLAT_RGN_OSD_MOSAIC            0
#define PLAT_RGN_LOGO_FILE             ""
/* A compressed in-place overlay stage is not something AX650's ppl ever used; keep the pair
 * mutually exclusive so an accidental inplace=1 cannot corrupt a compressed frame. */
#define PLAT_IVPS_FBC_WITH_INPLACE     0
/* Runtime VIN rotation is not available here: this platform's COMMON_SYS_POOL_CFG_T has no
 * nVinLowMemMode field (only width/height/stride/fmt/blkCnt), so the source pool cannot be
 * allocated in AX_VIN_BUF_MODE_ROTATION, and AX_VIN_SetChnRotation then records the angle while
 * the hardware keeps writing untransposed frames. Measured on AX650 with 8x og02c10: after
 * switch_rot 90 the geometry swapped in the config table but pipe0 chn0 stopped delivering
 * (OutFrmCnt frozen, OutFps 0) while the other 7 pipes kept running. switch_rot therefore fails
 * fast before tearing anything down instead of leaving the pipeline dead. */
#define PLAT_VIN_ROTATION              0
#define PLAT_MAX_CAMERA_NUM         8
#define PLAT_MAX_VIN_CHN_NUM        16
#define PLAT_MD_CHN_NUM             PLAT_MAX_CAMERA_NUM
/* Data-driven [pathN] IVPS topology limits. AX650 SDK: AX_IVPS_MAX_GRP_NUM=256,
 * AX_IVPS_MAX_OUTCHN_NUM=5. VPP hardware limit is 3840x4096 (AX IVPS API 文档 表1-2);
 * VPP fans out 1-in/5-out with 5 scalers and has no per-channel width reduction, so every
 * channel tops out at the VPP max width 3840. flex_vision creates one group per camera, so the
 * practical group ceiling is the camera count (SDK nominal 256 is never reached). */
#define PLAT_IVPS_MAX_GRP_NUM          PLAT_MAX_CAMERA_NUM
#define PLAT_IVPS_MAX_CHN_PER_GRP      5
#define PLAT_IVPS_MAX_GRP_WIDTH        3840
#define PLAT_IVPS_MAX_GRP_HEIGHT       4096
#define PLAT_IVPS_CHN_MAX_W0           3840
#define PLAT_IVPS_CHN_MAX_W1           3840
#define PLAT_IVPS_CHN_MAX_W2           3840
#define PLAT_IVPS_CHN_MAX_W3           3840
#define PLAT_IVPS_CHN_MAX_W4           3840
#define PLAT_IVPS_CHN_MAX_W5           0   /* unused: PLAT_IVPS_MAX_CHN_PER_GRP == 5 */
/* AX650's AX_IVPS_FILTER_T has neither eSclType nor the tVppCfg union (only tTdpCfg/tGdcCfg), so
 * neither the multi-phase scaler nor the cascade-from-previous-channel stage can be requested. */
#define PLAT_IVPS_PHASE_CHN_MASK       0
#define PLAT_MAX_SKEL_PATH             1
#define PLAT_MAX_IVES_PATH             1

/* Default VB pool plan per camera. CMM is not the constraint on AX650, so keep the
 * generous plan that covers the SKEL / IVES taps and a deep RAW queue at 4K. */
#define SDK_HAL_VB_SRC_BLK_PER_CAM   10
#define SDK_HAL_VB_RAW_BLK_PER_CAM   8
/* AX650 always allocates its unpacked RAW16 private pool. */
#define PLAT_VIN_ONLINE_SDR_RAW_SKIP 0
/* RAW queue depth for the triggered (sync_mode=2/3) and SerDes topologies. Behind a deserializer
 * the link rate is fixed and several links share one CSI port, so the queue stays deep enough to
 * absorb the burst; sync mode hands every frame through the DispatchThread, which needs several
 * blocks in flight. The plain default above is used otherwise. */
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
#define SDK_HAL_HAS_STEREO             1   /* AX_IVPS_GdcWork* distortion correction */
#define PLAT_HAS_GDC_WORK           1
#define PLAT_HAS_TCM_SYNC           1   /* AX_TCM_SetSyncPowerAttr (ax_ftc.ko) */
#define PLAT_HAS_VSYNC_CTRL         1   /* ax_vsync_ctrl.ko PWM sync source */
/* Only AX650 ships libax_serdes + ax_serdes.h (deserializer board profiles). */
#define PLAT_HAS_SERDES             1
#define PLAT_HAS_TSF_SYNC           0   /* cross-board TSF frame trigger currently active on AX637 only */
#define PLAT_VENC_MULTICORE         1   /* AX_VENC_CHN_ENABLE_MULTICORE */
/* AX650's MJPEG encoder does not accept an FBC-compressed IVPS output: the JPEG channel never
 * receives a frame (GetStream times out) while an H.26x channel on the same platform works with
 * fbc=1. media_cfg therefore forces fbc=0 on JPEG paths here. */
#define SDK_HAL_VENC_JPEG_FBC_MODE     SDK_HAL_FBC_REJECTED   /* whether MJPEG accepts FBC input */
#define SDK_HAL_VIN_CHN_NUM            3   /* VIN channels per pipe (main + optional SUB) */
#define SDK_HAL_VIN_RAW_PACKING        SDK_HAL_RAW_PACKING_UNPACKED   /* RAW formats accepted by the ISP */

/* VIN channel frame-queue depth. A channel that is Linked to IVPS must not queue: the frame is
 * handed over as it is produced, so a queued one has no popper and ties up a source pool block.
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
#define SDK_HAL_VIN_COMPRESS_MODE      SDK_HAL_COMPRESS_MODE_NONE   /* VIN/ISP source compression policy */
#define SDK_HAL_VIN_COMPRESS_LEVEL     0   /* FBC level when the mode is LOSSY */
/* Luma stride alignment, in bytes, of an FBC-compressed frame of the given bit depth. Every
 * FBC producer/consumer in the stack reads this one macro - the VIN channel stride, the IVPS
 * channel filter stride and the VB pool block size - so a frame written by one stage is always
 * sized and aligned for the next one.
 *
 * 256 / 512 are not derived from the DMA: the VIN DMA and the IVPS input are happy with 128.
 * They come from the encoder, which validates the stride of every FBC input frame in
 * VencFrameAttrCheck() (AX_VENC_SendFrame and AX_VENC_JpegEncodeOnce) against
 * VENC_FBDC_8BIT_MIN_ALIGNMENT = 256 / VENC_FBDC_10BIT_MIN_ALIGNMENT = 512, defined in
 * msp/component/codec/video_encoder/common/axvenc_config.h, and returns
 * AX_ERR_VENC_ILLEGAL_PARAM otherwise - the channel then never emits a stream and the library
 * logs nothing at the default level. Measured on-board 2026-12-11 with os08a20: an IVPS output
 * at 1920x1080 with fbc=1 (1920 % 256 != 0) fails while 3840x2160 (3840 % 256 == 0) and 1920
 * with fbc=0 pass. So VENC is the strictest consumer and the macro must satisfy it, including
 * for a future VIN -> VENC link that hands the compressed frame over without an IVPS stage.
 *
 * Cost today: none. SDK_HAL_VIN_COMPRESS_MODE is NONE here, so the VIN channel emits plain
 * NV12 and takes the 16-byte branch of sdk_hal_sensor.c; only FBC paths (fbc=1 IVPS outputs)
 * are affected, and for them this is the value already verified on-board.
 *
 * Trade-off: VIN channel rotation only takes effect while the stride equals the picture width,
 * so a rotated channel must stay uncompressed - it can never be the FBC frame of such a link. */
#define SDK_HAL_FBC_STRIDE_ALIGN(bit_depth)  (((bit_depth) >= 10) ? 512 : 256)
#define SDK_HAL_IVPS_FBC_LEVEL         4   /* IVPS output FBC lossy level */
/* Data-driven [pathN] fbc=1 is verified on-board (4x IMX678 4K@30): AX650's VPP FBC works over
 * the uncompressed source pools, so data-driven INIs may keep fbc=1 on AX650. */
#define SDK_HAL_LINK_MEMORY_MODE       SDK_HAL_LINK_MEMORY_FULL   /* full-frame vs low-memory slice link */
#define SDK_HAL_LINK_RING_LINES        0   /* low-memory link ring height (lines) */
#define SDK_HAL_LINK_RING_BLK_PER_CAM  0   /* low-memory link ring blocks per camera */
#define PLAT_IVPS_IN_FIFO_DEPTH     1   /* SDK-recommended depth; AX650 has enough CMM without extra input slack */
#define PLAT_LINK_BEFORE_MODULES    0   /* AX_SYS_Link needs both modules: links are registered late */
/* IVPS channel output queue depth: linked channels hold no extra frame, unlinked taps hold one. */
#define SDK_HAL_IVPS_FIFO_DEPTH_LINKED   0
#define SDK_HAL_IVPS_FIFO_DEPTH_UNLINKED 1
/* VENC chn attr link mode polarity: AX650 uses AX_VENC_LINK_MODE_E (LINK == 0). */
#define PLAT_VENC_LINK_MODE_SWAPPED 1
/* The VENC stream carries one inline pack (AX_VENC_STREAM_T::stPack), no pack array. */
#define PLAT_VENC_STREAM_PACK_ARRAY 0
/* No sub-LVDS capture path: the VIN Dev/Pipe formats never diverge. */
#define PLAT_VIN_SUBLVDS_RAW16      0

/* SKEL analysis: AX650 ships the HVCFP pipeline, with one model directory per input size
 * (<root>/<W>x<H>/full). The pipeline id is a neutral caps value; sdk_hal_skel.c maps it
 * to the SDK enum so caps stays free of AX constants. */
#define SDK_HAL_SKEL_PPL_NONE       0
#define SDK_HAL_SKEL_PPL_PCD        1
#define SDK_HAL_SKEL_PPL_HVCFP      2
#define PLAT_HAS_SKEL               1
#define PLAT_HAS_IVES               1
#define SDK_HAL_SKEL_PPL               SDK_HAL_SKEL_PPL_HVCFP
#define SDK_HAL_SKEL_MODEL_PATH_BUF(buf, size, root, w, h) \
    snprintf((buf), (size), "%s/%ux%u/full", (root), (APP_U32)(w), (APP_U32)(h))

#endif /* _PLATFORM_CAPS_H_ */
