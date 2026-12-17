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
 * @file    sdk_hal_venc.c
 * @brief   L3 SDK adaptation layer - VENC (video encoding) module implementation.
 *
 * Responsibility: translate L2 business layer channel configuration into AX_VENC_* API calls and hide SDK struct differences,
 *       exposing three capabilities upward: "create/destroy pipeline, fetch/release stream, single-frame JPEG snapshot".
 *
 * Key design points:
 * - Channel attributes are generated only by sdk_hal_venc_build_chn_attr to avoid configuration drift from repeated assembly;
 * - Rate control mode is tightly bound to the encoding protocol and mapped per H.264/H.265/MJPEG/JPEG; JPEG reuses the MJPEG modes;
 * - u32BufSize is always 0 so the SDK computes the bitstream buffer itself; a manual value is rejected as an illegal parameter;
 * - Channel creation and destruction are strictly paired; failure paths roll back in reverse order to avoid leftover channels breaking the next creation.
 *
 * Main flows:
 * - sdk_hal_venc_setup: create channels + configure attributes + start streaming
 * - sdk_hal_venc_teardown: stop streaming + destroy channels
 * - sdk_hal_venc_getchnattr: derive channel attributes from channel configuration
 * - sdk_hal_venc_setallfunc: configure the various VENC feature switches
 * - sdk_hal_venc_start/stop: start/stop channel streaming
 * - sdk_hal_venc_getStream/releaseStream: fetch stream/release stream
 */

#include "sdk_hal_venc.h"
#include "platform.h"
#include "sdk_hal_internal.h"
#include "ax_venc_api.h"
#include "ax_sys_api.h"
#include "ax_pool_type.h"
#include "com_file_opt.h"

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

/**
 * @brief VENC runtime handle (L3 internal structure).
 */
typedef struct {
    APP_BOOL                bInited                      ;  /* Whether it is initialized. */
    APP_U32                 u32ChnCnt                    ;  /* Channel count. */
    APP_BOOL                bChnCreated[APP_VENC_CHN_NUM];  /* Creation state of each channel. */
    APP_BOOL                bChnStarted[APP_VENC_CHN_NUM];  /* Streaming state of each channel (started by sdk_hal_venc_start). */
    SDK_HAL_VENC_CHN_CFG_S stChnCfg[APP_VENC_CHN_NUM]   ;  /* Channel configuration cache (used by teardown and dynamic operations). */
    APP_U32                 u32CurW[APP_VENC_CHN_NUM]    ;  /* Current width. */
    APP_U32                 u32CurH[APP_VENC_CHN_NUM]    ;  /* Current height. */

    /* Bitstream buffer dedicated to single-frame snapshot (AX_VENC_JpegEncodeOneFrame): allocated once at setup,
     * reused by every snapshot and freed at teardown. The SDK requires the caller to own this buffer,
     * and the SDK fills in the bitstream content and actual length after encoding. */
    APP_U64                 u64JpegStrmPhy               ;  /* Bitstream buffer physical address. */
    APP_VOID               *pJpegStrmVir                 ;  /* Bitstream buffer virtual address. */
    APP_U32                 u32JpegStrmSize              ;  /* Bitstream buffer capacity (bytes). */

    /* Last bitstream fetched per channel. The raw SDK stream is kept here because
     * AX_VENC_ReleaseStream needs the exact stream that was returned; on the platforms
     * whose stream carries a packet array, the array passed to GetStream lives here too.
     * A channel is fetched and released by one thread, so one slot per channel suffices. */
    AX_VENC_STREAM_T        stLastAxStream[APP_VENC_CHN_NUM];
    AX_VENC_PACK_T          astLastAxPacks[APP_VENC_CHN_NUM][SDK_HAL_VENC_MAX_PACK_NUM];
    APP_U8                 *pJoinBuf[APP_VENC_CHN_NUM];    /* multi-packet join buffer */
    APP_U32                 u32JoinBufCap[APP_VENC_CHN_NUM];
    }                      SDK_HAL_VENC_HANDLE_S        ;

/**
 * @brief  Map the neutral payload type onto the SDK payload enum.
 *
 * @param[in] eType  Neutral encoding type.
 *
 * @return AX_PAYLOAD_TYPE_E  Matching SDK payload type.
 */
static AX_PAYLOAD_TYPE_E sdk_hal_venc_payload_toAx(SDK_HAL_VENC_PAYLOAD_E eType)
{
    switch (eType) {
        case SDK_HAL_VENC_PAYLOAD_H264:  return PT_H264;
        case SDK_HAL_VENC_PAYLOAD_H265:  return PT_H265;
        case SDK_HAL_VENC_PAYLOAD_JPEG:  return PT_JPEG;
        case SDK_HAL_VENC_PAYLOAD_MJPEG: return PT_MJPEG;
        default:                         return PT_BUTT;
    }
}

/* Helper to allocate/release the bitstream buffer used for single-frame JPEG snapshot (implemented at the end of this file). */
static APP_S32 sdk_hal_venc_allocJpegStrmBuf(SDK_HAL_VENC_HANDLE_S *pHandle, APP_U32 u32Size);

/**
 * @brief   Convert a HAL layer rate control mode into the protocol-specific AX_VENC_RC_MODE_E.
 *
 * @param   eRcType     [in] HAL layer rate control mode
 * @param   eType       [in] encoding type (PT_H264/PT_H265/PT_JPEG/PT_MJPEG)
 *
 * @return  AX_VENC_RC_MODE_E  matching SDK rate control mode
 * @return  AX_VENC_RC_MODE_BUTT  unknown or unsupported mode
 *
 * @note    SDK RC modes are bound to the encoding protocol (there is no protocol-agnostic generic CBR), so lookup must use eType;
 *          JPEG has no dedicated mode and reuses the three MJPEG RC modes.
 */
static AX_VENC_RC_MODE_E sdk_hal_venc_convert_rc_mode(SDK_HAL_VENC_RC_E eRcType,  SDK_HAL_VENC_PAYLOAD_E eType)
{
    /* H.264 rate control mode mapping */
    if (SDK_HAL_VENC_PAYLOAD_H264 == eType) {
        switch (eRcType) {
            case SDK_HAL_VENC_RC_CBR:    return AX_VENC_RC_MODE_H264CBR;
            case SDK_HAL_VENC_RC_VBR:    return AX_VENC_RC_MODE_H264VBR;
            case SDK_HAL_VENC_RC_FIXQP:   return AX_VENC_RC_MODE_H264FIXQP;
            case SDK_HAL_VENC_RC_AVBR:   return AX_VENC_RC_MODE_H264AVBR;
            case SDK_HAL_VENC_RC_QVBR:   return AX_VENC_RC_MODE_H264QVBR;
            case SDK_HAL_VENC_RC_CVBR:   return AX_VENC_RC_MODE_H264CVBR;
            case SDK_HAL_VENC_RC_QPMAP:  return AX_VENC_RC_MODE_H264QPMAP;
            default:                      return AX_VENC_RC_MODE_BUTT;
        }
    }
    /* H.265 rate control mode mapping */
    else if (SDK_HAL_VENC_PAYLOAD_H265 == eType) {
        switch (eRcType) {
            case SDK_HAL_VENC_RC_CBR:    return AX_VENC_RC_MODE_H265CBR;
            case SDK_HAL_VENC_RC_VBR:    return AX_VENC_RC_MODE_H265VBR;
            case SDK_HAL_VENC_RC_FIXQP:   return AX_VENC_RC_MODE_H265FIXQP;
            case SDK_HAL_VENC_RC_AVBR:   return AX_VENC_RC_MODE_H265AVBR;
            case SDK_HAL_VENC_RC_QVBR:   return AX_VENC_RC_MODE_H265QVBR;
            case SDK_HAL_VENC_RC_CVBR:   return AX_VENC_RC_MODE_H265CVBR;
            case SDK_HAL_VENC_RC_QPMAP:  return AX_VENC_RC_MODE_H265QPMAP;
            default:                      return AX_VENC_RC_MODE_BUTT;
        }
    }
    /* MJPEG rate control mode mapping */
    else if (SDK_HAL_VENC_PAYLOAD_MJPEG == eType) {
        switch (eRcType) {
            case SDK_HAL_VENC_RC_CBR:    return AX_VENC_RC_MODE_MJPEGCBR;
            case SDK_HAL_VENC_RC_VBR:    return AX_VENC_RC_MODE_MJPEGVBR;
            case SDK_HAL_VENC_RC_FIXQP:  return AX_VENC_RC_MODE_MJPEGFIXQP;
            default:                     return AX_VENC_RC_MODE_BUTT;
        }
    }
    /* JPEG rate control mode mapping (reuses MJPEG modes; the SDK provides no dedicated JPEG RC mode) */
    else if (SDK_HAL_VENC_PAYLOAD_JPEG == eType) {
        switch (eRcType) {
            case SDK_HAL_VENC_RC_CBR:    return AX_VENC_RC_MODE_MJPEGCBR;
            case SDK_HAL_VENC_RC_VBR:    return AX_VENC_RC_MODE_MJPEGVBR;
            case SDK_HAL_VENC_RC_FIXQP:  return AX_VENC_RC_MODE_MJPEGFIXQP;
            default:                     return AX_VENC_RC_MODE_BUTT;
        }
    }

    return AX_VENC_RC_MODE_BUTT;
}

/**
 * @brief   Build VENC channel attributes from channel configuration.
 *
 * @note    Fill the encoder attributes, rate control attributes and GOP attributes of AX_VENC_CHN_ATTR_T in one pass.
 *          Rate control parameter values follow the recommended values in Appendix 1 of the "AX Rate Control User Guide".
 *
 * @param   pChnCfg     [in] channel configuration pointer
 * @param   pAttr       [out] output channel attribute pointer
 *
 * @return  APP_SUCCESS(0)                       success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  input pointer is NULL
 *
 * @note    This function only performs pure computation and allocates no resources or SDK calls, so it can return error codes directly;
 *          pAttr is provided by the caller and fully cleared inside the function, so the caller need not pre-initialize it.
 *
 * Processing flow:
 *   Step 1 : validate input parameters
 *   Step 2 : clear the attribute struct
 *   Step 3 : configure encoder attributes
 *   Step 4 : configure rate control attributes
 *   Step 5 : configure GOP attributes
 */
static APP_S32 sdk_hal_venc_build_chn_attr(const SDK_HAL_VENC_CHN_CFG_S *pChnCfg,
                                           AX_VENC_CHN_ATTR_T *pAttr)
{
    /*============================================================================
     * Step 1 : validate input parameters (no resources allocated at this stage, return directly)
     *============================================================================*/
    SAMPLE_CHECK((!pChnCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pAttr), APP_ERR_POINTER_INVALID);

    /*============================================================================
     * Local variable definitions (uniformly initialized and aligned on =)
     *============================================================================*/
    AX_VENC_RC_MODE_E eRcMode = AX_VENC_RC_MODE_BUTT;   /* rate control mode */
    APP_U32            u32Fps  = 0;                      /* output frame rate used to derive GOP */
    APP_U32            u32Gop  = 0;                      /* GOP = 2 x output frame rate */

    /*============================================================================
     * Step 2 : clear the attribute struct
     *============================================================================*/
    memset(pAttr, 0, sizeof(AX_VENC_CHN_ATTR_T));

    /*============================================================================
     * Step 3 : configure encoder attributes
     *============================================================================*/
    AX_VENC_ATTR_T *pVencAttr = &pAttr->stVencAttr;

    /* 3.1 basic encoding parameters */
    pVencAttr->enType            = sdk_hal_venc_payload_toAx(pChnCfg->eType);
    pVencAttr->u32MaxPicWidth    = pChnCfg->u32Width;
    pVencAttr->u32MaxPicHeight   = pChnCfg->u32Height;
    pVencAttr->u32PicWidthSrc    = pChnCfg->u32Width;
    pVencAttr->u32PicHeightSrc   = pChnCfg->u32Height;
    /* AX650 requires u32BufSize = 0; the SDK computes the bitstream buffer size as w*h*1.5;
     * a manually computed value is rejected with AX_ERR_ILLEGAL_PARAM. AX615 has no such
     * auto sizing and expects the caller to size it: follow the vendor tuning used by the
     * working media_ctrl build (4K: w*h/4, else w*h*3/4). A raw-frame sized buffer
     * (w*h*1.5) costs ~10MB extra CMM per 4K channel on the 86MB AX615 partition. */
#if defined(PLATFORM_AX615)
    if (SDK_HAL_VENC_PAYLOAD_JPEG == pChnCfg->eType || SDK_HAL_VENC_PAYLOAD_MJPEG == pChnCfg->eType) {
        pVencAttr->u32BufSize    = pChnCfg->u32Width * pChnCfg->u32Height * 3 / 4;
    } else if (pChnCfg->u32Width >= 2560) {
        pVencAttr->u32BufSize    = pChnCfg->u32Width * pChnCfg->u32Height / 4;
    } else {
        pVencAttr->u32BufSize    = pChnCfg->u32Width * pChnCfg->u32Height * 3 / 4;
    }
#else
    pVencAttr->u32BufSize        = 0;
#endif
    pVencAttr->enMemSource       = AX_MEMORY_SOURCE_CMM;
#if !defined(PLATFORM_AX615) && !defined(PLATFORM_AX637)
    pVencAttr->enStrmBitDepth    = AX_VENC_STREAM_BIT_8;
#endif
    /* SDK link-mode enums differ in polarity: AX650 uses AX_VENC_LINK_MODE_E (LINK == 0),
     * AX615/AX637 use AX_LINK_MODE_E (LINK == 1). */
#if PLAT_VENC_LINK_MODE_SWAPPED
    pVencAttr->enLinkMode        = (SDK_HAL_VENC_LINK_MODE == pChnCfg->eLinkMode) ?
                                   AX_VENC_LINK_MODE : AX_VENC_UNLINK_MODE;
#else
    pVencAttr->enLinkMode        = (SDK_HAL_VENC_LINK_MODE == pChnCfg->eLinkMode) ?
                                   AX_LINK_MODE : AX_UNLINK_MODE;
#endif
    pVencAttr->s32StopWaitTime   = 0;
    pVencAttr->u8InFifoDepth     = 4;
    pVencAttr->u8OutFifoDepth    = 4;
    /* Enable multi-core cooperation (mandatory for 4K/high-resolution encoding on AX650) and make the bitstream buffer cacheable.
     * AX615 has no multi-core VENC flag; both flags are platform capabilities. */
#if PLAT_VENC_MULTICORE
    pVencAttr->flag              = AX_VENC_CHN_ENABLE_MULTICORE | AX_VENC_STREAM_CACHED;
#endif

    /* 3.2 Encoder advanced features: AX_VENC_ATTR_T on AX650 has no bDeBreathEffect /
     *     bRefRingbuf / bRefCompress members, so they are only assigned on AX615.
     *     AX615 compresses the reference ring buffer as the working media_ctrl build does;
     *     leaving bRefCompress off makes the 4K encoder allocate ~11MB more CMM. */
#if defined(PLATFORM_AX615)
    pVencAttr->bDeBreathEffect   = APP_FALSE;
    pVencAttr->bRefRingbuf       = APP_TRUE;
    pVencAttr->bRefCompress      = APP_TRUE;
#endif

    /* 3.3 set Profile and Level by encoding type */
    if (SDK_HAL_VENC_PAYLOAD_H264 == pChnCfg->eType) {
        pVencAttr->enProfile = AX_VENC_H264_HIGH_PROFILE;
        pVencAttr->enLevel   = AX_VENC_H264_LEVEL_5_1;
    } else if (SDK_HAL_VENC_PAYLOAD_H265 == pChnCfg->eType) {
        pVencAttr->enProfile = AX_VENC_HEVC_MAIN_PROFILE;
        pVencAttr->enLevel   = AX_VENC_HEVC_LEVEL_5_1;
        pVencAttr->enTier     = AX_VENC_HEVC_MAIN_TIER;
    } else {
        /* JPEG/MJPEG have no dedicated Profile definition and reuse the H.264 values by default */
        pVencAttr->enProfile = AX_VENC_H264_HIGH_PROFILE;
        pVencAttr->enLevel   = AX_VENC_H264_LEVEL_5_1;
    }

    /*============================================================================
     * Step 4 : configure rate control attributes
     *============================================================================*/
    AX_VENC_RC_ATTR_T *pRcAttr = &pAttr->stRcAttr;

    /* 4.1 convert the rate control mode */
    eRcMode = sdk_hal_venc_convert_rc_mode(pChnCfg->stRcInfo.eRcType, pChnCfg->eType);
    pRcAttr->enRcMode = eRcMode;

    /* 4.2 global frame rate configuration */
#if defined(PLATFORM_AX637)
    /* AX637's kernel driver casts this field to u32 and validates it against [0, 51],
     * so -1 (the AX650/AX615 convention for "driver default") is rejected as 0xFFFFFFFF.
     * Use the vendor sample default of 30 instead. */
    pRcAttr->s32FirstFrameStartQp    = 30;
#else
    pRcAttr->s32FirstFrameStartQp    = -1;                                  /* let the driver use its default start QP policy */
#endif
    pRcAttr->stFrameRate.fSrcFrameRate = (APP_F32)pChnCfg->u32SrcFrameRate;
    pRcAttr->stFrameRate.fDstFrameRate = (APP_F32)pChnCfg->u32DstFrameRate;

    /* 4.3 GOP: 2 x the output frame rate (Appendix 1 of the AX Rate Control User Guide: N = 2*fps
     *     or 4*fps; this project uses the 2*fps form). A non-multiple of the frame rate makes the
     *     I-frame spacing uneven, which shows up as bitrate jitter. */
    u32Fps = pChnCfg->u32DstFrameRate ? pChnCfg->u32DstFrameRate : pChnCfg->u32SrcFrameRate;
    if (0 == u32Fps) {
        u32Fps = 30;
    }
    u32Gop = 2U * u32Fps;

    /*==============================================================================
     * H.264 rate control parameter configuration
     *============================================================================*/
    if (SDK_HAL_VENC_PAYLOAD_H264 == pChnCfg->eType) {
        if (AX_VENC_RC_MODE_H264CBR == eRcMode) {
            /*----------------- H.264 CBR -----------------*/
            /* Recommended values: AX Rate Control User Guide, Appendix 1 (H.264 channel, CBR row).
             * CBR keeps a constant bitrate regardless of scene complexity; static scenes waste bits,
             * motion scenes get no extra budget. QP is bounded so the bitrate can still be enforced. */
            /* GOP: I-frame interval; 2 x fps (~2 s at 30 fps). */
            pRcAttr->stH264Cbr.u32Gop = u32Gop;
            /* StatTime: bitrate statistics window (s); 2 s gives a steadier bitrate than 1 s. */
            pRcAttr->stH264Cbr.u32StatTime = 2;
            /* BitRate: target average bitrate (kbps), from [Encode]/[multiGrideDisplay]. */
            pRcAttr->stH264Cbr.u32BitRate = pChnCfg->u32Bitrate;
            /* QP range: max=48 caps the worst quality (bitrate control), min=10 protects quality. */
            pRcAttr->stH264Cbr.u32MaxQp = 48;
            pRcAttr->stH264Cbr.u32MinQp = 10;
            pRcAttr->stH264Cbr.u32MaxIQp = 48;
            pRcAttr->stH264Cbr.u32MinIQp = 10;
            /* Iprop: allowed I-frame/P-frame size ratio; 1/100 keeps I-frames from starving P-frames. */
            pRcAttr->stH264Cbr.u32MaxIprop = 100;
            pRcAttr->stH264Cbr.u32MinIprop = 1;
            /* IntraQpDelta: I-frame QP relative to the target QP (0 = no bias; the guide keeps this at 0). */
            pRcAttr->stH264Cbr.s32IntraQpDelta = 0;
            /* IdrQpDeltaRange: CU-level QP may deviate from the I-frame QP by this range. */
            pRcAttr->stH264Cbr.u32IdrQpDeltaRange = 10;
#if defined(PLATFORM_AX615)
            /* The AX615 backend validates the block-level RC and frame-level QP fields even in CBR:
             * BlockRcSize must be 1 or 2 (0 means 64x64 and is rejected) and MaxFrameQp/MaxIFrameQp
             * must be non-zero, otherwise AX_VENC_CreateChn returns AX_ERR_ILLEGAL_PARAM.
             * The AX650 SDK has no such struct members. */
            pRcAttr->stH264Cbr.u32BlockRcSize = 2;
            pRcAttr->stH264Cbr.s32MinFrameQp  = pChnCfg->stRcInfo.s32MinFrameQp;
            pRcAttr->stH264Cbr.s32MaxFrameQp  = pChnCfg->stRcInfo.s32MaxFrameQp;
            pRcAttr->stH264Cbr.s32MinIFrameQp = pChnCfg->stRcInfo.s32MinIFrameQp;
            pRcAttr->stH264Cbr.s32MaxIFrameQp = pChnCfg->stRcInfo.s32MaxIFrameQp;
#endif

        } else if (AX_VENC_RC_MODE_H264VBR == eRcMode) {
            /*----------------- H.264 VBR -----------------*/
            /* Recommended values: Appendix 1 (H.264 channel, VBR row).
             * VBR is quality-first: it spends more bits on motion and drops back in static scenes,
             * but never exceeds MaxBitRate. The average settles near MaxBitRate*ChangePos/100. */
            /* GOP = 2 x fps. */
            pRcAttr->stH264Vbr.u32Gop = u32Gop;
            /* StatTime: 1 s window reacts faster than CBR's 2 s. */
            pRcAttr->stH264Vbr.u32StatTime = 1;
            pRcAttr->stH264Vbr.u32MaxBitRate = pChnCfg->u32Bitrate;
            /* enVQ=INV: use the explicit QP range below instead of a quality preset. */
            pRcAttr->stH264Vbr.enVQ = AX_VENC_VBR_QUALITY_LEVEL_INV;
            /* QP range recommended for VBR: 28/48 for both P and I frames. */
            pRcAttr->stH264Vbr.u32MaxQp = 48;
            pRcAttr->stH264Vbr.u32MinQp = 28;
            pRcAttr->stH264Vbr.u32MaxIQp = 48;
            pRcAttr->stH264Vbr.u32MinIQp = 28;
            pRcAttr->stH264Vbr.s32IntraQpDelta = 0;
            pRcAttr->stH264Vbr.u32IdrQpDeltaRange = 10;
#if !defined(PLATFORM_AX637)
            /* ChangePos: bitrate change trigger point in percent; QP adjustment starts at 75% of the target bitrate
             * (AX637's VBR struct has no such field). */

            pRcAttr->stH264Vbr.u32ChangePos = 75;
#endif

        } else if (AX_VENC_RC_MODE_H264AVBR == eRcMode) {
            /*----------------- H.264 AVBR -----------------*/
            /* Recommended values: Appendix 1 (H.264 channel, AVBR row).
             * AVBR adds motion detection on top of VBR: it raises the target bitrate while moving and
             * lowers it when static, so motion quality is preferred over a strict bitrate cap. */
            /* GOP = 2 x fps. */
            pRcAttr->stH264AVbr.u32Gop = u32Gop;
            pRcAttr->stH264AVbr.u32StatTime = 1;
            pRcAttr->stH264AVbr.u32MaxBitRate = pChnCfg->u32Bitrate;
            /* QP range recommended for AVBR: 23/48 for both P and I frames. */
            pRcAttr->stH264AVbr.u32MaxQp = 48;
            pRcAttr->stH264AVbr.u32MinQp = 23;
            pRcAttr->stH264AVbr.u32MaxIQp = 48;
            pRcAttr->stH264AVbr.u32MinIQp = 23;
            pRcAttr->stH264AVbr.s32IntraQpDelta = 0;
            pRcAttr->stH264AVbr.u32IdrQpDeltaRange = 10;
#if !defined(PLATFORM_AX637)
            /* ChangePos: adjustment starts at 85% of the target bitrate, later than VBR for a steadier bitrate */

            pRcAttr->stH264AVbr.u32ChangePos = 85;
            /* Static-scene handling: keep at least 25% of the target bitrate and cap the static QP at 48. */
            pRcAttr->stH264AVbr.u32MinStillPercent = 25;
            pRcAttr->stH264AVbr.u32MaxStillQp = 48;
#endif

        } else if (AX_VENC_RC_MODE_H264CVBR == eRcMode) {
            /*----------------- H.264 CVBR -----------------*/
            /* Recommended values: Appendix 1 (H.264 channel, CVBR row).
             * CVBR allows short-term fluctuation for stable quality but constrains the long-term
             * average inside [LongTermMinBitrate, LongTermMaxBitrate]. */
            /* GOP = 2 x fps. */
            pRcAttr->stH264CVbr.u32Gop = u32Gop;
            pRcAttr->stH264CVbr.u32StatTime = 1;
            /* QP range recommended for CVBR: 10/51. */
            pRcAttr->stH264CVbr.u32MaxQp = 51;
            pRcAttr->stH264CVbr.u32MinQp = 10;
            pRcAttr->stH264CVbr.u32MaxIQp = 51;
            pRcAttr->stH264CVbr.u32MinIQp = 10;
            pRcAttr->stH264CVbr.u32IdrQpDeltaRange = 10;
            pRcAttr->stH264CVbr.u32MaxIprop = 100;
            pRcAttr->stH264CVbr.u32MinIprop = 1;
            pRcAttr->stH264CVbr.u32MaxBitRate = pChnCfg->u32Bitrate;
            /* Short-term / long-term statistics windows: 1 s each. */
            pRcAttr->stH264CVbr.u32ShortTermStatTime = 1;
            pRcAttr->stH264CVbr.u32LongTermStatTime = 1;
            /* Long-term bitrate band: the guide's 4Mbps row is 3072/1024, i.e. 3/4 and 1/4 of the
             * target; scale the same ratio so other bitrates keep an equivalent 3:1 band. */
            pRcAttr->stH264CVbr.u32LongTermMaxBitrate = pChnCfg->u32Bitrate * 3U / 4U;
            pRcAttr->stH264CVbr.u32LongTermMinBitrate = pChnCfg->u32Bitrate / 4U;
            /* ExtraBitPercent: motion scenes may exceed MaxBitRate by 10%. */
            pRcAttr->stH264CVbr.u32ExtraBitPercent = 10;
            pRcAttr->stH264CVbr.u32LongTermStatTimeUnit = 60;
            pRcAttr->stH264CVbr.s32IntraQpDelta = 0;

        } else if (AX_VENC_RC_MODE_H264FIXQP == eRcMode) {
            /*----------------- H.264 FIXQP -----------------*/
            /* FIXQP has no rate control (no guidance in Appendix 1 for it); GOP still follows 2 x fps.
             * IQp/PQp stay user-driven, taken from the configured QP range midpoint. */
            pRcAttr->stH264FixQp.u32Gop = u32Gop;
            /* IQp/PQp: fixed QP values in range [1, 51]
             * - IQp: I frame QP; PQp: P frame QP
             * - smaller values give better quality but higher bitrate
             */
            pRcAttr->stH264FixQp.u32IQp = (pChnCfg->stRcInfo.u32MinIQp + pChnCfg->stRcInfo.u32MaxIQp) / 2;
            pRcAttr->stH264FixQp.u32PQp = (pChnCfg->stRcInfo.u32MinQp + pChnCfg->stRcInfo.u32MaxQp) / 2;
        }

    /*==============================================================================
     * H.265 rate control parameter configuration
     *============================================================================*/
    } else if (SDK_HAL_VENC_PAYLOAD_H265 == pChnCfg->eType) {
        if (AX_VENC_RC_MODE_H265CBR == eRcMode) {
            /*----------------- H.265 CBR -----------------*/
            /* Recommended values: Appendix 1 (H.265 channel, CBR row). H.265 is ~30% more efficient
             * than H.264 at the same quality, but the RC parameters follow the same philosophy. */
            /* GOP = 2 x fps. */
            pRcAttr->stH265Cbr.u32Gop = u32Gop;
            /* StatTime: 2 s statistics window, same as H.264 CBR. */
            pRcAttr->stH265Cbr.u32StatTime = 2;
            pRcAttr->stH265Cbr.u32BitRate = pChnCfg->u32Bitrate;
            /* QP range recommended for H.265 CBR: 10/48. */
            pRcAttr->stH265Cbr.u32MaxQp = 48;
            pRcAttr->stH265Cbr.u32MinQp = 10;
            pRcAttr->stH265Cbr.u32MaxIQp = 48;
            pRcAttr->stH265Cbr.u32MinIQp = 10;
            pRcAttr->stH265Cbr.u32MaxIprop = 100;
            pRcAttr->stH265Cbr.u32MinIprop = 1;
            pRcAttr->stH265Cbr.s32IntraQpDelta = 0;
            pRcAttr->stH265Cbr.u32IdrQpDeltaRange = 10;
#if defined(PLATFORM_AX615)
            /* Same AX615 backend requirement as H.264 CBR above: BlockRcSize and the frame-level
             * QP limits must be populated or AX_VENC_CreateChn fails with AX_ERR_ILLEGAL_PARAM. */
            pRcAttr->stH265Cbr.u32BlockRcSize = 2;
            pRcAttr->stH265Cbr.s32MinFrameQp  = pChnCfg->stRcInfo.s32MinFrameQp;
            pRcAttr->stH265Cbr.s32MaxFrameQp  = pChnCfg->stRcInfo.s32MaxFrameQp;
            pRcAttr->stH265Cbr.s32MinIFrameQp = pChnCfg->stRcInfo.s32MinIFrameQp;
            pRcAttr->stH265Cbr.s32MaxIFrameQp = pChnCfg->stRcInfo.s32MaxIFrameQp;
#endif

        } else if (AX_VENC_RC_MODE_H265VBR == eRcMode) {
            /*----------------- H.265 VBR -----------------*/
            /* Recommended values: Appendix 1 (H.265 channel, VBR row): QP 26/48. */
            /* GOP = 2 x fps. */
            pRcAttr->stH265Vbr.u32Gop = u32Gop;
            pRcAttr->stH265Vbr.u32StatTime = 1;
            pRcAttr->stH265Vbr.u32MaxBitRate = pChnCfg->u32Bitrate;
            pRcAttr->stH265Vbr.enVQ = AX_VENC_VBR_QUALITY_LEVEL_INV;
            pRcAttr->stH265Vbr.u32MaxQp = 48;
            pRcAttr->stH265Vbr.u32MinQp = 26;
            pRcAttr->stH265Vbr.u32MaxIQp = 48;
            pRcAttr->stH265Vbr.u32MinIQp = 26;
            pRcAttr->stH265Vbr.s32IntraQpDelta = 0;
            pRcAttr->stH265Vbr.u32IdrQpDeltaRange = 10;
#if !defined(PLATFORM_AX637)
            pRcAttr->stH265Vbr.u32ChangePos = 75;
#endif

        } else if (AX_VENC_RC_MODE_H265AVBR == eRcMode) {
            /*----------------- H.265 AVBR -----------------*/
            /* Recommended values: Appendix 1 (H.265 channel, AVBR row): QP 23/48, MinStillPercent 40. */
            /* GOP = 2 x fps. */
            pRcAttr->stH265AVbr.u32Gop = u32Gop;
            pRcAttr->stH265AVbr.u32StatTime = 1;
            pRcAttr->stH265AVbr.u32MaxBitRate = pChnCfg->u32Bitrate;
            pRcAttr->stH265AVbr.u32MaxQp = 48;
            pRcAttr->stH265AVbr.u32MinQp = 23;
            pRcAttr->stH265AVbr.u32MaxIQp = 48;
            pRcAttr->stH265AVbr.u32MinIQp = 23;
            pRcAttr->stH265AVbr.s32IntraQpDelta = 0;
            pRcAttr->stH265AVbr.u32IdrQpDeltaRange = 10;
#if !defined(PLATFORM_AX637)
            pRcAttr->stH265AVbr.u32ChangePos = 85;
            /* H.265 keeps a higher bitrate share (40%) in static scenes. */
            pRcAttr->stH265AVbr.u32MinStillPercent = 40;
            pRcAttr->stH265AVbr.u32MaxStillQp = 48;
#endif

        } else if (AX_VENC_RC_MODE_H265CVBR == eRcMode) {
            /*----------------- H.265 CVBR -----------------*/
            /* Recommended values: Appendix 1 (H.265 channel, CVBR row): QP 10/51. */
            /* GOP = 2 x fps. */
            pRcAttr->stH265CVbr.u32Gop = u32Gop;
            pRcAttr->stH265CVbr.u32StatTime = 1;
            pRcAttr->stH265CVbr.u32MaxQp = 51;
            pRcAttr->stH265CVbr.u32MinQp = 10;
            pRcAttr->stH265CVbr.u32MaxIQp = 51;
            pRcAttr->stH265CVbr.u32MinIQp = 10;
            pRcAttr->stH265CVbr.u32IdrQpDeltaRange = 10;
            pRcAttr->stH265CVbr.u32MaxIprop = 100;
            pRcAttr->stH265CVbr.u32MinIprop = 1;
            pRcAttr->stH265CVbr.u32MaxBitRate = pChnCfg->u32Bitrate;
            pRcAttr->stH265CVbr.u32ShortTermStatTime = 1;
            pRcAttr->stH265CVbr.u32LongTermStatTime = 1;
            /* Long-term band: the guide's 4Mbps row is 2048/1024, i.e. 1/2 and 1/4 of the target. */
            pRcAttr->stH265CVbr.u32LongTermMaxBitrate = pChnCfg->u32Bitrate / 2U;
            pRcAttr->stH265CVbr.u32LongTermMinBitrate = pChnCfg->u32Bitrate / 4U;
            pRcAttr->stH265CVbr.u32ExtraBitPercent = 10;
            pRcAttr->stH265CVbr.u32LongTermStatTimeUnit = 60;
            pRcAttr->stH265CVbr.s32IntraQpDelta = 0;

        } else if (AX_VENC_RC_MODE_H265FIXQP == eRcMode) {
            /*----------------- H.265 FIXQP -----------------*/
            /* FIXQP has no rate control (no guidance in Appendix 1 for it); GOP still follows 2 x fps.
             * IQp/PQp stay user-driven, taken from the configured QP range midpoint. */
            pRcAttr->stH265FixQp.u32Gop = u32Gop;
            pRcAttr->stH265FixQp.u32IQp = (pChnCfg->stRcInfo.u32MinIQp + pChnCfg->stRcInfo.u32MaxIQp) / 2;
            pRcAttr->stH265FixQp.u32PQp = (pChnCfg->stRcInfo.u32MinQp + pChnCfg->stRcInfo.u32MaxQp) / 2;
        }

    /*============================================================================
     * JPEG/MJPEG rate control parameter configuration
     *============================================================================*/
    } else if (SDK_HAL_VENC_PAYLOAD_JPEG == pChnCfg->eType || SDK_HAL_VENC_PAYLOAD_MJPEG == pChnCfg->eType) {
        /* JPEG/MJPEG are not covered by Appendix 1 (it only lists the H.264/H.265 RC profiles).
         * They have no GOP concept (every frame is intra), so only the bitrate/QP limits are set;
         * FIXQP (grid canvas) takes its fixed value from the configured QP range. */

        if (AX_VENC_RC_MODE_MJPEGCBR == eRcMode) {
            /*----------------- MJPEG CBR -----------------*/
            pRcAttr->stMjpegCbr.u32StatTime = 1;
            pRcAttr->stMjpegCbr.u32BitRate  = pChnCfg->u32Bitrate;
            pRcAttr->stMjpegCbr.u32MaxQp    = pChnCfg->stRcInfo.u32MaxQp;
            pRcAttr->stMjpegCbr.u32MinQp    = pChnCfg->stRcInfo.u32MinQp;
        } else if (AX_VENC_RC_MODE_MJPEGVBR == eRcMode) {
            /*----------------- MJPEG VBR -----------------*/
            pRcAttr->stMjpegVbr.u32StatTime     = 1;
            pRcAttr->stMjpegVbr.u32MaxBitRate   = pChnCfg->u32Bitrate;
            pRcAttr->stMjpegVbr.u32MaxQp        = pChnCfg->stRcInfo.u32MaxQp;
            pRcAttr->stMjpegVbr.u32MinQp        = pChnCfg->stRcInfo.u32MinQp;
        } else if (AX_VENC_RC_MODE_MJPEGFIXQP == eRcMode) {
            /*----------------- MJPEG FIXQP -----------------*/
            pRcAttr->stMjpegFixQp.s32FixedQp = (pChnCfg->stRcInfo.u32MinQp + pChnCfg->stRcInfo.u32MaxQp) / 2;
        }
    }

    /*============================================================================
     * Step 5 : configure GOP attributes
     *============================================================================*/
    AX_VENC_GOP_ATTR_T *pGopAttr = &pAttr->stGopAttr;
    /* Always use normal P frame mode (NORMALP): the encoder structures references as "I frame followed by P frames only",
     * with no B frames, keeping fetch order consistent with capture order and reducing end-to-end latency. */
    pGopAttr->enGopMode                    = AX_VENC_GOPMODE_NORMALP;
    pGopAttr->stNormalP.stPicConfig.s32QpOffset = pChnCfg->stRcInfo.s32IntraQpDelta;

    return APP_SUCCESS;
}

/**
 * @brief   Full VENC initialization (create, configure and start streaming for multiple channels).
 *
 * @note    Create VENC/JPEG channels one by one from pArgs passed by the L2 layer, apply attributes and start streaming.
 *          Iterates over all channel configurations doing "create pipeline -> start streaming -> record state" for each.
 *
 * @param   pArgs           [in] full VENC configuration parameters
 * @param   venc_handle     [out] VENC management handle pointer
 *
 * @return  APP_SUCCESS(0)                       success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  input pointer is NULL
 * @return  APP_ERR_INVALID_PARAM(0x80000001)    input value is invalid
 * @return  APP_ERR_MALLOC_FAILED(0x80000003)    memory allocation failed
 * @return  APP_ERR_INIT_FAILED(0x80000004)      sub-module initialization failed
 *
 * @note    After this function returns successfully, the handle holds a copy of each channel configuration that teardown relies on for reverse-order rollback;
 *          therefore callers must not modify the configuration table pointed to by pArgs after setup returns and expect it to take effect.
 *          Also, the VENC hardware groups channels in pairs (grp = chn/2) and one group cannot hold both H26x and JPEG;
 *          the configuration layer (media_cfg) enforces this when planning channel numbers; this function only creates pipelines for the given channel numbers.
 *
 * Processing flow:
 *   Step 1 : validate input parameters
 *   Step 2 : allocate VENC management handle memory
 *   Step 3 : iterate over the configuration and create each channel
 *   Step 4 : save the configuration parameters into the handle
 *   Step 5 : return the handle
 *
 * Error handling:
 *   - malloc failure: return the error code directly
 *   - channel creation/streaming start failure: destroy the successfully created channels and free the handle memory
 */
APP_S32 sdk_hal_venc_setup(const SDK_HAL_VENC_SETUP_ARGS_S *pArgs, VENC_HANDLE *venc_handle)
{
    /*============================================================================
     * Step 1 : validate input parameters (no resources allocated at this stage, return directly)
     *============================================================================*/

    /* 1.1 pointer validation */
    SAMPLE_CHECK((!pArgs), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!venc_handle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pArgs->pChnCfg), APP_ERR_POINTER_INVALID);

    /* 1.2 channel count range validation */
    if ((0 == pArgs->u32ChnCnt) || (pArgs->u32ChnCnt > APP_VENC_CHN_NUM)) {
        APP_LOG_ERR("venc chn cnt %u exceeds valid range [1, %u]", pArgs->u32ChnCnt, APP_VENC_CHN_NUM);
        SAMPLE_CHECK((APP_TRUE), APP_ERR_INVALID_PARAM);
    }

    /*============================================================================
     * Local variable definitions (uniformly initialized and aligned on =)
     *============================================================================*/
    APP_S32  s32Ret            = -1;                      /* SDK API return value */
    APP_U32  i                 = 0;                     /* loop counter */

    /* VENC management handle */
    SDK_HAL_VENC_HANDLE_S *ptSdkHalVencHandle = NULL;
    /* channel attribute struct */
    AX_VENC_CHN_ATTR_T stChnAttr = {0};

    /* 1.3 VENC module global initialization */
    {
        AX_VENC_MOD_ATTR_T stVencModAttr = {0};

        stVencModAttr.enVencType = AX_VENC_MULTI_ENCODER;
        stVencModAttr.stModThdAttr.u32TotalThreadNum = 3;
        stVencModAttr.stModThdAttr.bExplicitSched = APP_FALSE;
        s32Ret = AX_VENC_Init(&stVencModAttr);
        SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), (s32Ret = APP_ERR_INIT_FAILED), EXIT_FUNC);

        /* Raise the VENC clock: at 2x4K + 2x1080p + 1x960p @30fps the bottleneck is encoder throughput
         * (with the default clock the 4K channel on the second core reaches only about 28.7fps).
         * 624MHz is the highest gear exposed by this module. AX615/AX637 have no SetModParam clock knob. */
#if !defined(PLATFORM_AX615) && !defined(PLATFORM_AX637)
        {
            AX_VENC_MOD_PARAM_T stModParam;

            memset(&stModParam, 0, sizeof(stModParam));
            stModParam.enVencHwClk = AX_VENC_CLK_FREQUENCY_624M;
            s32Ret = AX_VENC_SetModParam(AX_VENC_VIDEO_ENCODER, &stModParam);
            if (APP_SUCCESS != s32Ret) {
                APP_LOG_WAR("AX_VENC_SetModParam(624MHz) failed, ret=0x%x (using default clock)", s32Ret);
            } else {
                APP_LOG("VENC hw clock set to 624MHz");
            }
        }
#endif
    }

    /*============================================================================
     * Step 2 : allocate VENC management handle memory
     *============================================================================*/
    ptSdkHalVencHandle = (SDK_HAL_VENC_HANDLE_S*)malloc(sizeof(SDK_HAL_VENC_HANDLE_S));
    SAMPLE_CHECK_GOTO((!ptSdkHalVencHandle), APP_ERR_MALLOC_FAILED, EXIT_FUNC);

    /* 2.1 clear the handle memory */
    memset(ptSdkHalVencHandle, 0, sizeof(SDK_HAL_VENC_HANDLE_S));

    /*============================================================================
     * Step 3 : iterate over the configuration and create each channel
     *============================================================================*/
    for (i = 0; i < pArgs->u32ChnCnt; i++) {
        /* 3.1 get the current channel configuration */
        const SDK_HAL_VENC_CHN_CFG_S *pChnCfg = &pArgs->pChnCfg[i];

        if (!pChnCfg->bChnEnable) {
            continue;
        }

        /* 3.2 build channel attributes */
        s32Ret = sdk_hal_venc_build_chn_attr(pChnCfg, &stChnAttr);
        SAMPLE_CHECK_GOTO((0 != s32Ret), s32Ret, EXIT_FREE_HANDLE);

        /* 3.3 create the channel */
        s32Ret = AX_VENC_CreateChn(pChnCfg->s32VeChn, &stChnAttr);
        if (0 != s32Ret) {
            APP_LOG_ERR("AX_VENC_CreateChn failed, chn=%d ret=0x%x (type=%d %ux%u bitrate=%u rc=%d link=%d)",
                        pChnCfg->s32VeChn, s32Ret, pChnCfg->eType,
                        pChnCfg->u32Width, pChnCfg->u32Height, pChnCfg->u32Bitrate,
                        pChnCfg->stRcInfo.eRcType, pChnCfg->eLinkMode);
        }
        SAMPLE_CHECK_GOTO((0 != s32Ret), APP_ERR_INIT_FAILED, EXIT_FREE_HANDLE);

        /* 3.4 mark the slot's channel as created (later failure rollback relies on this flag) */
        ptSdkHalVencHandle->bChnCreated[i] = APP_TRUE;

        /* 3.5 streaming is NOT started here: an AX615 link-mode channel rejects AX_VENC_StartRecvFrame
         *     with AX_ERR_ILLEGAL_PARAM until its source link is registered (H26xEncCalGetLinkStatus ->
         *     VencGetLinkSrcInfo), while AX650 can only create the link after both channels exist.
         *     L2 therefore starts every channel through sdk_hal_venc_start() right after linkInit. */

        /* 3.5b set the Qfactor quality parameter for JPEG channels (only meaningful for JPEG; H.26x channels have no such parameter) */
        if (SDK_HAL_VENC_PAYLOAD_JPEG == pChnCfg->eType && pChnCfg->u32Qfactor > 0) {
            AX_VENC_JPEG_PARAM_T stJpegParam;
            s32Ret = AX_VENC_GetJpegParam(pChnCfg->s32VeChn, &stJpegParam);
            if (0 == s32Ret) {
                stJpegParam.u32Qfactor = pChnCfg->u32Qfactor;
                s32Ret = AX_VENC_SetJpegParam(pChnCfg->s32VeChn, &stJpegParam);
            }
        }

        /* 3.6 save the channel configuration (teardown and dynamic operations read it from here) */
        ptSdkHalVencHandle->stChnCfg[i] = *pChnCfg;
        ptSdkHalVencHandle->u32CurW[i]    = pChnCfg->u32Width;
        ptSdkHalVencHandle->u32CurH[i]    = pChnCfg->u32Height;
    }

    /*============================================================================
     * Step 4 : save the configuration parameters into the handle
     *============================================================================*/
    /* This stores the "number of configuration table entries", not the "number actually created": bChnCreated[] maps one-to-one to configuration indexes,
     * and disabled channels are simply not created, so the index relation is preserved and teardown can roll back with the same indexes. */
    ptSdkHalVencHandle->u32ChnCnt = pArgs->u32ChnCnt;
    ptSdkHalVencHandle->bInited = APP_TRUE;

    /* 4.1 Allocate the bitstream buffer when single-frame snapshot is enabled. Size is the largest w*h among all enabled channels
     *     (JPEG output is always smaller than a raw frame of that size, so w*h is sufficient). */
    if (pArgs->bJpegOneShotEnable) {
        APP_U32 u32MaxNeed = 0;

        for (i = 0; i < pArgs->u32ChnCnt; i++) {
            const SDK_HAL_VENC_CHN_CFG_S *pCfg = &pArgs->pChnCfg[i];

            if (pCfg->bChnEnable && (pCfg->u32Width * pCfg->u32Height > u32MaxNeed)) {
                u32MaxNeed = pCfg->u32Width * pCfg->u32Height;
            }
        }
        s32Ret = sdk_hal_venc_allocJpegStrmBuf(ptSdkHalVencHandle, u32MaxNeed);
        SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), s32Ret, EXIT_FREE_HANDLE);
    }

    /*============================================================================
     * Step 5 : return the handle
     *============================================================================*/
    *venc_handle = ptSdkHalVencHandle;


    return APP_SUCCESS;

    /*============================================================================
     * Error handling
     *============================================================================*/
EXIT_FREE_HANDLE:
    /* Error path: channel creation/start failed; destroy the successfully created channels first, then free the handle memory */

    /* 4.1 release the allocated single-frame snapshot bitstream buffer */
    if (ptSdkHalVencHandle->pJpegStrmVir) {
        (void)AX_SYS_MemFree(ptSdkHalVencHandle->u64JpegStrmPhy, ptSdkHalVencHandle->pJpegStrmVir);
        ptSdkHalVencHandle->u64JpegStrmPhy  = 0;
        ptSdkHalVencHandle->pJpegStrmVir    = NULL;
        ptSdkHalVencHandle->u32JpegStrmSize = 0;
    }

    /* 4.2 Destroy the successfully created channels in the reverse order of creation.
     * The snapshot buffer failure above happens after the loop ends, when i == u32ChnCnt,
     * so clamp the start index to the last valid slot to avoid out-of-bounds access. */
    for (APP_S32 s32Idx = ((i < ptSdkHalVencHandle->u32ChnCnt) ? (APP_S32)i
                                                              : (APP_S32)ptSdkHalVencHandle->u32ChnCnt - 1);
         s32Idx >= 0; s32Idx--) {
        if (ptSdkHalVencHandle->bChnCreated[s32Idx]) {
            /* stop streaming (ignore the return value) */
            (void)AX_VENC_StopRecvFrame(ptSdkHalVencHandle->stChnCfg[s32Idx].s32VeChn);
            /* destroy the channel (ignore the return value) */
            (void)AX_VENC_DestroyChn(ptSdkHalVencHandle->stChnCfg[s32Idx].s32VeChn);
            ptSdkHalVencHandle->bChnCreated[s32Idx] = APP_FALSE;
        }
    }

    /* 4.3 free the per-channel multi-packet join buffers and the handle memory */
    for (APP_U32 u32Idx = 0; u32Idx < APP_VENC_CHN_NUM; u32Idx++) {
        free(ptSdkHalVencHandle->pJoinBuf[u32Idx]);
    }
    free(ptSdkHalVencHandle);
    ptSdkHalVencHandle = NULL;

EXIT_FUNC:
    if (APP_SUCCESS != s32Ret) {
        AX_VENC_Deinit();
    }
    return s32Ret;
}

/**
 * @brief   Full VENC deinitialization (stop and destroy all channels).
 *
 * @note    Stop streaming and destroy all created VENC channels in reverse order, clear the handle state, then deinitialize the VENC module.
 *          Idempotent: returns success directly when not initialized or when the handle is NULL.
 *
 * @param   venc_handle     [in] VENC management handle
 *
 * @return  APP_SUCCESS(0)                       success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  input pointer is NULL
 * @return  APP_ERR_INIT_FAILED(0x80000004)      a channel stop/destroy or module deinitialization failed
 *
 * @note    This function frees the handle memory; venc_handle becomes invalid immediately after return and the caller must set it to NULL;
 *          per-channel failures use a "record first error, keep cleaning up" policy to avoid a full leak from one abnormal channel.
 *
 * Processing flow:
 *   Step 1 : validate input parameters
 *   Step 2 : traverse all channels in reverse order, stop and destroy them
 *   Step 3 : clear the handle state
 *
 * Error handling:
 *   - StopRecvFrame/DestroyChn failure: log the error and continue with the other channels
 *   - return the first error code encountered at the end
 */
APP_S32 sdk_hal_venc_teardown(VENC_HANDLE venc_handle)
{
    /*============================================================================
     * Step 1 : validate input parameters (no resources allocated at this stage, return directly)
     *============================================================================*/

    /* 1.1 handle pointer validation: NULL means not initialized, return success directly for idempotency */
    if (!venc_handle) {
        return APP_SUCCESS;
    }

    /*============================================================================
     * Local variable definitions (uniformly initialized and aligned on =)
     *============================================================================*/
    APP_S32  s32Ret    = -1;                      /* SDK API return value */
    APP_S32  nFirstRet = APP_SUCCESS;             /* record the first error code */

    /* handle and configuration pointers */
    SDK_HAL_VENC_HANDLE_S *ptSdkHalVencHandle = NULL;

    /*============================================================================
     * Step 2 : traverse all channels in reverse order, stop and destroy them
     *============================================================================*/

    /* 2.1 get the handle pointer */
    ptSdkHalVencHandle = (SDK_HAL_VENC_HANDLE_S*)venc_handle;

    /* 2.2 traverse in reverse order (from u32ChnCnt-1 down to 0, opposite to creation order) */
    for (APP_S32 i = ptSdkHalVencHandle->u32ChnCnt - 1; i >= 0; i--) {
        /* 2.3 check whether the channel was created */
        if (!ptSdkHalVencHandle->bChnCreated[i]) {
            continue;
        }

        /* 2.4 get the channel number */
        APP_S32 s32VeChn = ptSdkHalVencHandle->stChnCfg[i].s32VeChn;

        /* 2.5 stop streaming (still attempt destroy on failure to avoid leftover channels);
         *     a channel that was never started (setup failed before linkInit) must not be stopped */
        if (ptSdkHalVencHandle->bChnStarted[i]) {
            s32Ret = AX_VENC_StopRecvFrame(s32VeChn);
            if (0 != s32Ret) {
                APP_LOG_ERR("AX_VENC_StopRecvFrame failed, chn=%d ret=0x%x", s32VeChn, s32Ret);
                if (APP_SUCCESS == nFirstRet) {
                    nFirstRet = APP_ERR_INIT_FAILED;
                }
            }
            ptSdkHalVencHandle->bChnStarted[i] = APP_FALSE;
        }

        /* 2.6 destroy the channel (only record failure and continue with other channels) */
        s32Ret = AX_VENC_DestroyChn(s32VeChn);
        if (0 != s32Ret) {
            APP_LOG_ERR("AX_VENC_DestroyChn failed, chn=%d ret=0x%x", s32VeChn, s32Ret);
            if (APP_SUCCESS == nFirstRet) {
                nFirstRet = APP_ERR_INIT_FAILED;
            }
        }

        /* 2.7 clear the channel-created flag */
        ptSdkHalVencHandle->bChnCreated[i] = APP_FALSE;
    }

    /*============================================================================
     * Step 3 : release the single-frame snapshot bitstream buffer and clear the handle state
     *============================================================================*/
    for (APP_U32 u32Idx = 0; u32Idx < APP_VENC_CHN_NUM; u32Idx++) {
        free(ptSdkHalVencHandle->pJoinBuf[u32Idx]);
        ptSdkHalVencHandle->pJoinBuf[u32Idx] = NULL;
    }
    if (ptSdkHalVencHandle->pJpegStrmVir) {
        (void)AX_SYS_MemFree(ptSdkHalVencHandle->u64JpegStrmPhy, ptSdkHalVencHandle->pJpegStrmVir);
        ptSdkHalVencHandle->u64JpegStrmPhy  = 0;
        ptSdkHalVencHandle->pJpegStrmVir    = NULL;
        ptSdkHalVencHandle->u32JpegStrmSize = 0;
    }

    memset(ptSdkHalVencHandle, 0, sizeof(SDK_HAL_VENC_HANDLE_S));

    /* 4. VENC module global deinitialization */
    {
        APP_S32 s32DeinitRet = AX_VENC_Deinit();
        if (0 != s32DeinitRet) {
            APP_LOG_ERR("AX_VENC_Deinit failed, ret=0x%x", s32DeinitRet);
            if (APP_SUCCESS == nFirstRet) {
                nFirstRet = APP_ERR_INIT_FAILED;
            }
        }
    }


    return nFirstRet;
}

/**
 * @brief   Get VENC channel attributes.
 *
 * @note    The design intent is to look up the configuration by channel number, build channel attributes and output them;
 *          currently a framework placeholder that only validates parameters and returns success without modifying pAttr.
 *
 * @param   venc_handle     [in] VENC management handle
 * @param   s32VeChn        [in] VENC channel number
 * @param   pAttr           [out] output channel attributes
 *
 * @return  APP_SUCCESS(0)                       success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  input pointer is NULL
 * @return  APP_ERR_INVALID_PARAM(0x80000001)    input value is invalid
 *
 * @note    Callers must not rely on the content of pAttr; it keeps its pre-call state until the implementation is completed.
 *
 * Processing flow:
 *   Step 1 : validate input parameters
 *   Step 2 : (reserved) get channel attributes
 */
APP_S32 sdk_hal_venc_getchnattr(VENC_HANDLE venc_handle, APP_S32 s32VeChn, SDK_HAL_VENC_CHN_ATTR_S *pAttr)
{
    /*============================================================================
     * Step 1 : validate input parameters (no resources allocated at this stage, return directly)
     *============================================================================*/

    /* 1.1 handle pointer validation */
    SAMPLE_CHECK((!venc_handle), APP_ERR_POINTER_INVALID);

    /* 1.2 attribute struct pointer validation */
    SAMPLE_CHECK((!pAttr), APP_ERR_POINTER_INVALID);

    /* 1.3 channel number range validation (VENC channel range: 0~APP_VENC_CHN_NUM) */
    SAMPLE_CHECK(((s32VeChn < 0) || (s32VeChn >= APP_VENC_CHN_NUM)),
                 APP_ERR_INVALID_PARAM);

    /*============================================================================
     * Step 2 : (reserved) get channel attributes
     *============================================================================*/
    /* TODO: look up the configuration by channel number, build channel attributes and output them */

    return APP_SUCCESS;
}

/**
 * @brief   Update the source/destination frame rate of a running VENC channel.
 *
 * @return  APP_SUCCESS on success, APP_ERR_* on failure.
 */
APP_S32 sdk_hal_venc_update_fps(VENC_HANDLE venc_handle, APP_S32 s32VeChn, APP_F32 fSrcFps, APP_F32 fDstFps)
{
    SDK_HAL_VENC_HANDLE_S *ptSdkHalVencHandle = (SDK_HAL_VENC_HANDLE_S *)venc_handle;
    AX_VENC_RC_PARAM_T     stRcParam          = {0};
    APP_S32                s32Ret             = 0;
    APP_U32                u32Idx             = 0;
    APP_BOOL               bFound             = APP_FALSE;

    SAMPLE_CHECK((!ptSdkHalVencHandle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK(((s32VeChn < 0) || (s32VeChn >= APP_VENC_CHN_NUM)), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((fSrcFps <= 0.0f || fDstFps <= 0.0f || fDstFps > fSrcFps), APP_ERR_INVALID_PARAM);

    for (u32Idx = 0; u32Idx < ptSdkHalVencHandle->u32ChnCnt; u32Idx++) {
        if (ptSdkHalVencHandle->stChnCfg[u32Idx].s32VeChn == s32VeChn) {
            bFound = APP_TRUE;
            break;
        }
    }
    SAMPLE_CHECK((!bFound || !ptSdkHalVencHandle->bChnCreated[u32Idx]), APP_ERR_INVALID_PARAM);

    /* JPEG/MJPEG have no rate control: only keep the cached configuration in sync. */
    if (SDK_HAL_VENC_PAYLOAD_JPEG != ptSdkHalVencHandle->stChnCfg[u32Idx].eType &&
        SDK_HAL_VENC_PAYLOAD_MJPEG != ptSdkHalVencHandle->stChnCfg[u32Idx].eType) {
        s32Ret = AX_VENC_GetRcParam(s32VeChn, &stRcParam);
        if (0 != s32Ret) {
            APP_LOG_ERR("AX_VENC_GetRcParam failed, chn=%d ret=0x%x", s32VeChn, s32Ret);
            return APP_ERR_INIT_FAILED;
        }

        stRcParam.stFrameRate.fSrcFrameRate = fSrcFps;
        stRcParam.stFrameRate.fDstFrameRate = fDstFps;

        s32Ret = AX_VENC_SetRcParam(s32VeChn, &stRcParam);
        if (0 != s32Ret) {
            APP_LOG_ERR("AX_VENC_SetRcParam failed, chn=%d ret=0x%x", s32VeChn, s32Ret);
            return APP_ERR_INIT_FAILED;
        }
    }

    ptSdkHalVencHandle->stChnCfg[u32Idx].u32SrcFrameRate = (APP_U32)fSrcFps;
    ptSdkHalVencHandle->stChnCfg[u32Idx].u32DstFrameRate = (APP_U32)fDstFps;

    APP_LOG("VENC chn%d fps updated: src=%.3f dst=%.3f", s32VeChn, fSrcFps, fDstFps);
    return APP_SUCCESS;
}

/**
 * @brief   Configure the various features of a VENC channel.
 *
 * @note    Apply VENC feature configurations item by item according to the switches in stFuncCfg.
 *          Currently a framework placeholder; specific features are added by the L2 layer as needed.
 *
 * @param   handle          [in] VENC management handle
 * @param   s32VeChn        [in] VENC channel number
 *
 * @return  APP_SUCCESS(0)                       success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  input pointer is NULL
 * @return  APP_ERR_INVALID_PARAM(0x80000001)    input value is invalid
 *
 * @note    This function currently calls no SDK API and therefore has no side effect on channel state;
 *          when completing the implementation, ensure "create pipeline first, then configure", otherwise the SDK returns an illegal state.
 *
 * Processing flow:
 *   Step 1 : validate input parameters
 *   Step 2 : (reserved) configure channel features
 *
 * Typical API mapping for the reserved features:
 *   - bRoi:       AX_VENC_SetRoiAttr
 *   - bOsd:       AX_VENC_SetOsdAttr
 *   - bRcParam:   AX_VENC_SetRcParam
 *   - bVuiParam:  AX_VENC_SetVuiParam
 *   - bJpegParam: AX_VENC_SetJpegParam
 *   etc...
 */
APP_S32 sdk_hal_venc_setallfunc(VENC_HANDLE handle, APP_S32 s32VeChn)
{
    /*============================================================================
     * Step 1 : validate input parameters (no resources allocated at this stage, return directly)
     *============================================================================*/

    /* 1.1 handle pointer validation */
    SAMPLE_CHECK((!handle), APP_ERR_POINTER_INVALID);

    /* 1.2 channel number range validation (VENC channel range: 0~APP_VENC_CHN_NUM) */
    SAMPLE_CHECK(((s32VeChn < 0) || (s32VeChn >= APP_VENC_CHN_NUM)),
                 APP_ERR_INVALID_PARAM);

    /*============================================================================
     * Step 2 : (reserved) configure channel features
     *============================================================================*/
    /* TODO: call the corresponding SDK APIs to apply feature configurations according to the switches in pFuncCfg */

    return APP_SUCCESS;
}

/**
 * @brief   Start VENC channel streaming.
 *
 * @note    Let the specified channel start receiving images and encoding; the receive frame count is -1 (unlimited).
 *
 * @param   venc_handle     [in] VENC management handle
 * @param   s32VeChn        [in] VENC channel number
 *
 * @return  APP_SUCCESS(0)                       success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  input pointer is NULL
 * @return  APP_ERR_INVALID_PARAM(0x80000001)    invalid channel number
 * @return  APP_ERR_INIT_FAILED(0x80000004)      SDK API call failed
 *
 * @note    The channel must have been created by setup/creat_start, otherwise the SDK returns an illegal state.
 *          On AX615 a link-mode channel can only start after its source link has been registered, so setup
 *          deliberately leaves the channels unstarted and L2 calls this function after linkInit.
 *          Repeated calls for an already started channel return success.
 *
 * Processing flow:
 *   Step 1 : validate input parameters
 *   Step 2 : call the SDK to start channel streaming
 */
APP_S32 sdk_hal_venc_start(VENC_HANDLE venc_handle, APP_S32 s32VeChn)
{
    /*============================================================================
     * Step 1 : validate input parameters (no resources allocated at this stage, return directly)
     *============================================================================*/

    /* 1.1 handle pointer validation */
    SAMPLE_CHECK((!venc_handle), APP_ERR_POINTER_INVALID);

    /* 1.2 channel number range validation (VENC channel range: 0~APP_VENC_CHN_NUM) */
    SAMPLE_CHECK(((s32VeChn < 0) || (s32VeChn >= APP_VENC_CHN_NUM)),
                 APP_ERR_INVALID_PARAM);

    /*============================================================================
     * Local variable definitions (uniformly initialized and aligned on =)
     *============================================================================*/
    APP_S32 s32Ret = -1;                                 /* SDK API return value */
    SDK_HAL_VENC_HANDLE_S *ptSdkHalVencHandle = (SDK_HAL_VENC_HANDLE_S *)venc_handle;
    APP_S32 s32CfgIdx = -1;                              /* configuration slot of this channel, -1 if unknown */
    APP_U32 u32Idx    = 0;

    /* 1.3 look up the configuration slot; when it is already started, return success (idempotent) */
    for (u32Idx = 0; u32Idx < ptSdkHalVencHandle->u32ChnCnt; u32Idx++) {
        if (ptSdkHalVencHandle->bChnCreated[u32Idx] &&
            ptSdkHalVencHandle->stChnCfg[u32Idx].s32VeChn == s32VeChn) {
            s32CfgIdx = (APP_S32)u32Idx;
            break;
        }
    }
    if ((s32CfgIdx >= 0) && ptSdkHalVencHandle->bChnStarted[s32CfgIdx]) {
        return APP_SUCCESS;
    }

    /*============================================================================
     * Step 2 : call the SDK to start channel streaming
     *============================================================================*/
    {
        AX_VENC_RECV_PIC_PARAM_T stRecvParam = {
            .s32RecvPicNum = -1,                            /* do not limit the number of received frames */
        };

        s32Ret = AX_VENC_StartRecvFrame(s32VeChn, &stRecvParam);
        SAMPLE_CHECK((0 != s32Ret), APP_ERR_INIT_FAILED);
    }

    if (s32CfgIdx >= 0) {
        ptSdkHalVencHandle->bChnStarted[s32CfgIdx] = APP_TRUE;
    }

    return APP_SUCCESS;
}

/**
 * @brief   Stop VENC channel streaming.
 *
 * @note    Stops the streaming of the specified VENC channel; the channel itself is kept and can be started again.
 *
 * @param   venc_handle     [in] VENC management handle
 * @param   s32VeChn        [in] VENC channel number
 *
 * @return  APP_SUCCESS(0)                       success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  input pointer is NULL
 * @return  APP_ERR_INVALID_PARAM(0x80000001)    invalid channel number
 * @return  APP_ERR_INIT_FAILED(0x80000004)      SDK API call failed
 *
 * @note    After stopping streaming the channel may still hold bitstreams not yet fetched; keep calling getStream to drain them or destroy the channel directly.
 *
 * Processing flow:
 *   Step 1 : validate input parameters
 *   Step 2 : call the SDK to stop channel streaming
 */
APP_S32 sdk_hal_venc_stop(VENC_HANDLE venc_handle, APP_S32 s32VeChn)
{
    /*============================================================================
     * Step 1 : validate input parameters (no resources allocated at this stage, return directly)
     *============================================================================*/

    /* 1.1 handle pointer validation */
    SAMPLE_CHECK((!venc_handle), APP_ERR_POINTER_INVALID);

    /* 1.2 channel number range validation (VENC channel range: 0~APP_VENC_CHN_NUM) */
    SAMPLE_CHECK(((s32VeChn < 0) || (s32VeChn >= APP_VENC_CHN_NUM)),
                 APP_ERR_INVALID_PARAM);

    /*============================================================================
     * Local variable definitions (uniformly initialized and aligned on =)
     *============================================================================*/
    APP_S32 s32Ret = -1;                                 /* SDK API return value */
    SDK_HAL_VENC_HANDLE_S *ptSdkHalVencHandle = (SDK_HAL_VENC_HANDLE_S *)venc_handle;
    APP_U32 u32Idx = 0;

    /*============================================================================
     * Step 2 : call the SDK to stop channel streaming
     *============================================================================*/
    s32Ret = AX_VENC_StopRecvFrame(s32VeChn);
    SAMPLE_CHECK((0 != s32Ret), APP_ERR_INIT_FAILED);

    /* 2.1 clear the streaming state so teardown does not stop this channel again */
    for (u32Idx = 0; u32Idx < ptSdkHalVencHandle->u32ChnCnt; u32Idx++) {
        if (ptSdkHalVencHandle->stChnCfg[u32Idx].s32VeChn == s32VeChn) {
            ptSdkHalVencHandle->bChnStarted[u32Idx] = APP_FALSE;
            break;
        }
    }

    return APP_SUCCESS;
}

/**
 * @brief   Stop and destroy a single VENC channel.
 *
 * @note    Performs "stop streaming -> reset channel -> destroy channel" in order; suitable for dynamic channel switching and other cases needing individual release.
 *
 * @param   venc_handle     [in] VENC management handle
 * @param   s32VeChn        [in] VENC channel number
 *
 * @return  APP_SUCCESS(0)                       success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  input pointer is NULL
 * @return  APP_ERR_INVALID_PARAM(0x80000001)    invalid channel number
 * @return  APP_ERR_INIT_FAILED(0x80000004)      SDK API call failed
 *
 * @note    This function does not update bChnCreated[] in the handle; if the channel was created via setup, the caller must sync the state after destroying it;
 *          the reset precedes destroy so the SDK releases the frame queue cached inside the channel.
 *
 * Processing flow:
 *   Step 1 : validate input parameters
 *   Step 2 : stop channel streaming
 *   Step 3 : reset the channel
 *   Step 4 : destroy the channel
 */
APP_S32 sdk_hal_venc_stop_destroy(VENC_HANDLE venc_handle, APP_S32 s32VeChn)
{
    /*============================================================================
     * Step 1 : validate input parameters (no resources allocated at this stage, return directly)
     *============================================================================*/

    /* 1.1 handle pointer validation */
    SAMPLE_CHECK((!venc_handle), APP_ERR_POINTER_INVALID);

    /* 1.2 channel number range validation (VENC channel range: 0~APP_VENC_CHN_NUM) */
    SAMPLE_CHECK(((s32VeChn < 0) || (s32VeChn >= APP_VENC_CHN_NUM)),
                 APP_ERR_INVALID_PARAM);

    /*============================================================================
     * Local variable definitions (uniformly initialized and aligned on =)
     *============================================================================*/
    APP_S32 s32Ret = -1;                                 /* SDK API return value */

    /*============================================================================
     * Step 2 : stop channel streaming
     *============================================================================*/
    s32Ret = AX_VENC_StopRecvFrame(s32VeChn);
    if (0 != s32Ret) {
        APP_LOG_ERR("AX_VENC_StopRecvFrame failed, chn=%d ret=0x%x", s32VeChn, s32Ret);
        return APP_ERR_INIT_FAILED;
    }

    /*============================================================================
     * Step 3 : reset the channel
     *============================================================================*/
    s32Ret = AX_VENC_ResetChn(s32VeChn);
    if (0 != s32Ret) {
        APP_LOG_ERR("AX_VENC_ResetChn failed, chn=%d ret=0x%x", s32VeChn, s32Ret);
        return APP_ERR_INIT_FAILED;
    }

    /*============================================================================
     * Step 4 : destroy the channel
     *============================================================================*/
    s32Ret = AX_VENC_DestroyChn(s32VeChn);
    if (0 != s32Ret) {
        APP_LOG_ERR("AX_VENC_DestroyChn failed, chn=%d ret=0x%x", s32VeChn, s32Ret);
        return APP_ERR_INIT_FAILED;
    }


    return APP_SUCCESS;
}

/**
 * @brief   Create and start a single VENC channel.
 *
 * @note    Build attributes from the given channel configuration and start streaming right after creating the channel.
 *          The caller may first index into the configuration memory, modify some fields and then pass it in;
 *          suitable for cases needing an individual pipeline (for example adding an encoding stream at runtime).
 *
 * @param   venc_handle     [in] VENC management handle
 * @param   s32VeChn        [in] VENC channel number
 * @param   pChnCfg         [in] VENC channel configuration pointer
 *
 * @return  APP_SUCCESS(0)                       success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  input pointer is NULL
 * @return  APP_ERR_INVALID_PARAM(0x80000001)    input value is invalid
 * @return  APP_ERR_INIT_FAILED(0x80000004)      SDK API call failed
 *
 * @note    This function does not modify bChnCreated[] or stChnCfg[] in the handle (only sdk_hal_venc_setup maintains them),
 *          so do not rely on teardown to reclaim dynamically created pipelines; call sdk_hal_venc_stop_destroy explicitly.
 *
 * Processing flow:
 *   Step 1 : validate input parameters
 *   Step 2 : build channel attributes
 *   Step 3 : create the channel
 *   Step 4 : start channel streaming
 *
 * Error handling:
 *   - streaming start failure: destroy the channel just created to avoid a resource leak
 */
APP_S32 sdk_hal_venc_creat_start(VENC_HANDLE venc_handle, APP_S32 s32VeChn,
                                const SDK_HAL_VENC_CHN_CFG_S *pChnCfg)
{
    /*============================================================================
     * Step 1 : validate input parameters (no resources allocated at this stage, return directly)
     *============================================================================*/

    /* 1.1 handle pointer validation */
    SAMPLE_CHECK((!venc_handle), APP_ERR_POINTER_INVALID);

    /* 1.2 channel configuration pointer validation */
    SAMPLE_CHECK((!pChnCfg), APP_ERR_POINTER_INVALID);

    /* 1.3 channel number range validation (VENC channel range: 0~APP_VENC_CHN_NUM) */
    SAMPLE_CHECK(((s32VeChn < 0) || (s32VeChn >= APP_VENC_CHN_NUM)),
                 APP_ERR_INVALID_PARAM);

    /*============================================================================
     * Local variable definitions (uniformly initialized and aligned on =)
     *============================================================================*/
    APP_S32             s32Ret    = -1;                   /* SDK API return value */
    AX_VENC_CHN_ATTR_T stChnAttr = {0};                  /* channel attribute struct */

    /*============================================================================
     * Step 2 : build channel attributes
     *============================================================================*/
    s32Ret = sdk_hal_venc_build_chn_attr(pChnCfg, &stChnAttr);
    SAMPLE_CHECK((0 != s32Ret), s32Ret);

    /*============================================================================
     * Step 3 : create the channel
     *============================================================================*/
    s32Ret = AX_VENC_CreateChn(s32VeChn, &stChnAttr);
    if (0 != s32Ret) {
        APP_LOG_ERR("AX_VENC_CreateChn failed, chn=%d ret=0x%x", s32VeChn, s32Ret);
        return APP_ERR_INIT_FAILED;
    }

    /*============================================================================
     * Step 4 : start channel streaming
     *============================================================================*/
    {
        AX_VENC_RECV_PIC_PARAM_T stRecvParam = {
            .s32RecvPicNum = -1,                             /* do not limit the number of received frames */
        };
        s32Ret = AX_VENC_StartRecvFrame(s32VeChn, &stRecvParam);
        if (0 != s32Ret) {
            APP_LOG_ERR("AX_VENC_StartRecvFrame failed, chn=%d ret=0x%x", s32VeChn, s32Ret);
            /* On start failure, roll back the channel just created; otherwise the channel slot stays occupied with no one to release it */
            (void)AX_VENC_DestroyChn(s32VeChn);
            return APP_ERR_INIT_FAILED;
        }
    }

    /* Step 4b set Qfactor for JPEG channels (not applicable to H.26x channels) */
    if (SDK_HAL_VENC_PAYLOAD_JPEG == pChnCfg->eType && pChnCfg->u32Qfactor > 0) {
        AX_VENC_JPEG_PARAM_T stJpegParam;
        s32Ret = AX_VENC_GetJpegParam(s32VeChn, &stJpegParam);
        if (0 == s32Ret) {
            stJpegParam.u32Qfactor = pChnCfg->u32Qfactor;
            s32Ret = AX_VENC_SetJpegParam(s32VeChn, &stJpegParam);
        }
    }


    return APP_SUCCESS;
}

/**
 * @brief   Send one image frame to a VENC channel working in UNLINK mode.
 *
 * @note    A channel created with AX_UNLINK_MODE does not fetch frames from AX_SYS_Link automatically;
 *          user space must push frames (NV12) to the encoder, for example grid stitch workloads
 *          where "frames are produced in user memory".
 *
 * @param   venc_handle     [in] VENC management handle
 * @param   s32VeChn        [in] VENC channel number
 * @param   pstFrame        [in] frame information to encode (NV12)
 * @param   nMilliSec       [in] timeout in milliseconds; -1 means wait forever
 *
 * @return  APP_SUCCESS(0)                       frame accepted by the encoder
 * @return  APP_ERR_BUF_FULL(0x80000008)         encoder queue full (normal backpressure, drop the frame)
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  input pointer is NULL
 * @return  APP_ERR_INVALID_PARAM(0x80000001)    invalid channel number
 * @return  APP_ERR_INIT_FAILED(0x80000004)      SDK API call failed
 *
 * @note    This function does not take ownership of pstFrame; the caller still releases the frame memory.
 */
APP_S32 sdk_hal_venc_sendFrame(VENC_HANDLE venc_handle, APP_S32 s32VeChn,
                              const SDK_HAL_VIDEO_FRAME_INFO_S *pstFrame, APP_S32 nMilliSec)
{
    APP_S32                 s32Ret = APP_SUCCESS;
    AX_VIDEO_FRAME_INFO_T   stAxFrame;

    SAMPLE_CHECK((!venc_handle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstFrame), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK(((s32VeChn < 0) || (s32VeChn >= APP_VENC_CHN_NUM)), APP_ERR_INVALID_PARAM);

    memset(&stAxFrame, 0, sizeof(stAxFrame));
    sdk_hal_frame_toAx(&pstFrame->stVFrame, &stAxFrame.stVFrame);
    stAxFrame.bEndOfStream = pstFrame->bEndOfStream;

    s32Ret = AX_VENC_SendFrame(s32VeChn, &stAxFrame, nMilliSec);
    if (APP_SUCCESS != s32Ret) {
        /* Queue full means the encoder has not drained the previous frame yet (normal backpressure) */
        if (AX_ERR_VENC_QUEUE_FULL == s32Ret) {
            return APP_ERR_BUF_FULL;
        }
        APP_LOG_ERR("AX_VENC_SendFrame(chn=%d) failed, ret=0x%x", s32VeChn, s32Ret);
        return APP_ERR_INIT_FAILED;
    }

    return APP_SUCCESS;
}

/**
 * @brief   Fetch one bitstream from a VENC channel.
 *
 * @note    When the stream buffer is empty or the wait times out, the function returns APP_ERR_TIMEOUT,
 *          and a torn-down channel returns APP_ERR_FLOW_END; the caller decides whether to keep waiting or stop.
 *
 * @param   venc_handle     [in] VENC management handle
 * @param   s32VeChn        [in] VENC channel number
 * @param   pStream         [out] output bitstream information
 * @param   nMilliSec       [in] timeout in milliseconds; -1 means block and wait
 *
 * @return  APP_SUCCESS(0)                       stream fetched successfully
 * @return  APP_ERR_TIMEOUT(0x80000006)          no bitstream yet (queue empty or timeout)
 * @return  APP_ERR_FLOW_END(0x80000009)         the channel stream has ended
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  input pointer is NULL
 * @return  APP_ERR_INVALID_PARAM(0x80000001)    input value is invalid
 * @return  APP_ERR_INIT_FAILED(0x80000004)      SDK API call failed
 *
 * Processing flow:
 *   Step 1 : validate input parameters
 *   Step 2 : call AX_VENC_GetStream to fetch the stream
 *   Step 3 : distinguish normal return from queue-empty/timeout states
 *
 * Notes:
 *   - When APP_ERR_TIMEOUT or APP_ERR_FLOW_END is returned,
 *     the data in pStream is invalid and must not be used further
 *   - A fetched bitstream must be returned via sdk_hal_venc_releaseStream, otherwise the buffers are exhausted quickly
 */

APP_S32 sdk_hal_venc_getStream(VENC_HANDLE venc_handle, APP_S32 s32VeChn,
                               SDK_HAL_VENC_STREAM_S *pStream, APP_S32 nMilliSec)
{
    /*============================================================================
     * Step 1 : validate input parameters (no resources allocated at this stage, return directly)
     *============================================================================*/

    /* 1.1 handle pointer validation */
    SAMPLE_CHECK((!venc_handle), APP_ERR_POINTER_INVALID);

    /* 1.2 bitstream struct pointer validation */
    SAMPLE_CHECK((!pStream), APP_ERR_POINTER_INVALID);

    /* 1.3 channel number range validation (VENC channel range: 0~APP_VENC_CHN_NUM) */
    SAMPLE_CHECK(((s32VeChn < 0) || (s32VeChn >= APP_VENC_CHN_NUM)),
                 APP_ERR_INVALID_PARAM);

    /*============================================================================
     * Local variable definitions (uniformly initialized and aligned on =)
     *============================================================================*/
    SDK_HAL_VENC_HANDLE_S *pHandle   = (SDK_HAL_VENC_HANDLE_S *)venc_handle;
    AX_VENC_STREAM_T      *pAxStream = &pHandle->stLastAxStream[s32VeChn];  /* kept for releaseStream */
    const AX_VENC_PACK_T  *pPack     = NULL;
    APP_S32                s32Ret    = -1;                                 /* SDK API return value */

    memset(pStream, 0, sizeof(*pStream));
    memset(pAxStream, 0, sizeof(*pAxStream));
#if PLAT_VENC_STREAM_PACK_ARRAY
    /* This SDK layout requires the caller to supply the packet array and its capacity. */
    pAxStream->pstPack   = pHandle->astLastAxPacks[s32VeChn];
    pAxStream->u8PackNum = SDK_HAL_VENC_MAX_PACK_NUM;
#endif

    /*============================================================================
     * Step 2 : call AX_VENC_GetStream to fetch the stream
     *============================================================================*/
    s32Ret = AX_VENC_GetStream(s32VeChn, pAxStream, nMilliSec);

    /*============================================================================
     * Step 3 : distinguish normal return from queue-empty/timeout states
     *============================================================================*/

    /* 3.1 queue empty or timeout: report the neutral "no data yet" status (L2 never sees SDK codes) */
    if ((AX_ERR_VENC_BUF_EMPTY == s32Ret) ||
        (AX_ERR_VENC_QUEUE_EMPTY == s32Ret) ||
        (AX_ERR_VENC_TIMEOUT == s32Ret)) {
        return APP_ERR_TIMEOUT;
    }

    /* 3.2 flow end: the channel is torn down; L2 ends its fetch thread on this status */
    if (AX_ERR_VENC_FLOW_END == s32Ret) {
        return APP_ERR_FLOW_END;
    }

    /* 3.3 other errors: log the raw SDK code (platform-specific) and convert to APP error codes */
    if (0 != s32Ret) {
        APP_LOG_ERR("AX_VENC_GetStream(chn=%d) failed, ret=0x%x", s32VeChn, s32Ret);
        return APP_ERR_INIT_FAILED;
    }

    /*============================================================================
     * Step 4 : build the neutral one-buffer stream view
     *============================================================================*/
#if PLAT_VENC_STREAM_PACK_ARRAY
    pPack = &pAxStream->pstPack[0];
    pStream->u64SeqNum = pAxStream->u64SeqNum;
    /* A frame that wraps the stream ring is returned as several packets (packet 0 ends at
     * the ring end, packet 1 continues from the ring start). RTSP/UVC take one contiguous
     * buffer, so join them into the per-channel buffer; this only happens on a ring wrap. */
    if (pAxStream->u8PackNum > 1) {
        APP_U32 u32PackIdx = 0;
        APP_U32 u32TotalLen = 0;
        APP_U32 u32Offset = 0;

        for (u32PackIdx = 0; u32PackIdx < pAxStream->u8PackNum; u32PackIdx++) {
            u32TotalLen += pAxStream->pstPack[u32PackIdx].u32Len;
        }
        if (u32TotalLen > pHandle->u32JoinBufCap[s32VeChn]) {
            APP_U8 *pNewBuf = (APP_U8 *)realloc(pHandle->pJoinBuf[s32VeChn], u32TotalLen);

            if (!pNewBuf) {
                APP_LOG_ERR("chn=%d: join %u packs (%u bytes) failed, sending the first pack only",
                            s32VeChn, pAxStream->u8PackNum, u32TotalLen);
                u32TotalLen = 0;
            } else {
                pHandle->pJoinBuf[s32VeChn]    = pNewBuf;
                pHandle->u32JoinBufCap[s32VeChn] = u32TotalLen;
            }
        }
        if (u32TotalLen) {
            for (u32PackIdx = 0; u32PackIdx < pAxStream->u8PackNum; u32PackIdx++) {
                memcpy(pHandle->pJoinBuf[s32VeChn] + u32Offset, pAxStream->pstPack[u32PackIdx].pu8Addr,
                       pAxStream->pstPack[u32PackIdx].u32Len);
                u32Offset += pAxStream->pstPack[u32PackIdx].u32Len;
            }
            pStream->pu8Addr = pHandle->pJoinBuf[s32VeChn];
            pStream->u32Len  = u32Offset;
        }
    }
#else
    pPack = &pAxStream->stPack;
    pStream->u64SeqNum = pPack->u64SeqNum;
#endif
    if (!pStream->pu8Addr) {
        pStream->pu8Addr    = pPack->pu8Addr;
        pStream->u32Len     = pPack->u32Len;
    }
    pStream->u64PhyAddr = pPack->ulPhyAddr;
    pStream->u64PTS     = pPack->u64PTS;
    pStream->bIntra     = (AX_VENC_INTRA_FRAME == pPack->enCodingType) ? APP_TRUE : APP_FALSE;

    return APP_SUCCESS;
}

/**
 * @brief   Release a VENC channel bitstream.
 *
 * @note    Returns a bitstream fetched by sdk_hal_venc_getStream to the channel so the bitstream buffer can be reused.
 *          Must be paired with getStream and called only with a valid bitstream.
 *
 * @param   venc_handle     [in] VENC management handle
 * @param   s32VeChn        [in] VENC channel number
 * @param   pStream         [in] bitstream information to release
 *
 * @return  APP_SUCCESS(0)                       success
 * @return  APP_ERR_POINTER_INVALID(0x80000002)  input pointer is NULL
 * @return  APP_ERR_INVALID_PARAM(0x80000001)    input value is invalid
 * @return  APP_ERR_INIT_FAILED(0x80000004)      SDK API call failed
 *
 * @note    Missing a release gradually fills the VENC internal output buffers until no stream can be fetched;
 *          releasing the same bitstream twice also corrupts the reference count.
 *
 * Processing flow:
 *   Step 1 : validate input parameters
 *   Step 2 : call AX_VENC_ReleaseStream to release the bitstream
 *
 * Notes:
 *   - pStream must be a valid bitstream struct
 *   - do not access the bitstream data after release
 */
APP_S32 sdk_hal_venc_releaseStream(VENC_HANDLE venc_handle, APP_S32 s32VeChn,
                                   SDK_HAL_VENC_STREAM_S *pStream)
{
    /*============================================================================
     * Step 1 : validate input parameters (no resources allocated at this stage, return directly)
     *============================================================================*/

    /* 1.1 handle pointer validation */
    SAMPLE_CHECK((!venc_handle), APP_ERR_POINTER_INVALID);

    /* 1.2 bitstream struct pointer validation */
    SAMPLE_CHECK((!pStream), APP_ERR_POINTER_INVALID);

    /* 1.3 channel number range validation (VENC channel range: 0~APP_VENC_CHN_NUM) */
    SAMPLE_CHECK(((s32VeChn < 0) || (s32VeChn >= APP_VENC_CHN_NUM)),
                 APP_ERR_INVALID_PARAM);

    /*============================================================================
     * Local variable definitions (uniformly initialized and aligned on =)
     *============================================================================*/
    SDK_HAL_VENC_HANDLE_S *pHandle = (SDK_HAL_VENC_HANDLE_S *)venc_handle;
    APP_S32                s32Ret  = -1;                                 /* SDK API return value */

    /*============================================================================
     * Step 2 : call AX_VENC_ReleaseStream to release the bitstream
     *
     * The SDK needs the exact stream returned by GetStream (including the packet array
     * on the pointer-layout platforms), so the copy cached by getStream is used here.
     *============================================================================*/
    s32Ret = AX_VENC_ReleaseStream(s32VeChn, &pHandle->stLastAxStream[s32VeChn]);
    SAMPLE_CHECK((0 != s32Ret), APP_ERR_INIT_FAILED);

    return APP_SUCCESS;
}

/**
 * @brief   Ask the encoder for an IDR frame on the next encode.
 *
 * @param[in] s32VeChn  VENC channel number.
 * @param[in] bInstant  APP_TRUE: insert the IDR as soon as possible.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note Used when a UVC host (re)starts streaming so a fresh viewer begins at an IDR instead of
 *       mid-GOP. AX_VENC_RequestIDR is a hint; a failure is logged by the caller as a warning.
 */
APP_S32 sdk_hal_venc_requestIdr(APP_S32 s32VeChn, APP_BOOL bInstant)
{
    APP_S32 s32Ret;

    SAMPLE_CHECK(((s32VeChn < 0) || (s32VeChn >= APP_VENC_CHN_NUM)),
                 APP_ERR_INVALID_PARAM);

    s32Ret = AX_VENC_RequestIDR(s32VeChn, bInstant ? APP_TRUE : APP_FALSE);
    SAMPLE_CHECK((0 != s32Ret), APP_ERR_INIT_FAILED);

    return APP_SUCCESS;
}

/*==============================================================================
 * Manual single-frame JPEG snapshot (does not occupy a VENC channel)
 *============================================================================*/

/**
 * @brief Allocate the bitstream buffer used by the single-frame snapshot encoder.
 *
 * @note  AX_VENC_JpegEncodeOneFrame() writes the bitstream into a buffer "owned by the caller".
 *        The buffer is allocated once during setup (when SDK_HAL_VENC_SETUP_ARGS_S::bJpegOneShotEnable is set),
 *        reused by every later snapshot and released during teardown. JPEG output is always smaller than a raw NV12 frame,
 *        so allocating w*h already leaves ample margin.
 *
 * @param[in]  pHandle   VENC management handle (stores the buffer address and capacity)
 * @param[in]  u32Size   buffer size in bytes
 *
 * @return APP_SUCCESS(0)                       success
 * @return APP_ERR_POINTER_INVALID(0x80000002)  handle pointer is NULL
 * @return APP_ERR_INVALID_PARAM(0x80000001)    buffer size is 0
 * @return APP_ERR_MALLOC_FAILED(0x80000003)    CMM memory allocation failed
 *
 * @note  Allocates CMM contiguous physical memory; on failure the related handle fields are already cleared, so the caller need not clean up again.
 */
static APP_S32 sdk_hal_venc_allocJpegStrmBuf(SDK_HAL_VENC_HANDLE_S *pHandle, APP_U32 u32Size)
{
    SAMPLE_CHECK((!pHandle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((0 == u32Size), APP_ERR_INVALID_PARAM);

    if (APP_SUCCESS != AX_SYS_MemAlloc(&pHandle->u64JpegStrmPhy, &pHandle->pJpegStrmVir, (APP_U64)u32Size,
                                      4096, (const APP_S8 *)"flex_vision_jpeg_once")) {
        APP_LOG_ERR("jpeg-once: AX_SYS_MemAlloc %u bytes failed", u32Size);
        pHandle->u64JpegStrmPhy  = 0;
        pHandle->pJpegStrmVir    = NULL;
        pHandle->u32JpegStrmSize = 0;
        return APP_ERR_MALLOC_FAILED;
    }

    pHandle->u32JpegStrmSize = u32Size;
    APP_LOG("jpeg-once: stream buffer %u bytes allocated", u32Size);
    return APP_SUCCESS;
}

/**
 * @brief Encode one image frame to JPEG and write it to a file on demand (single-frame snapshot).
 *
 * @note  Uses AX_VENC_JpegEncodeOneFrame() and needs no VENC channel; the output bitstream buffer
 *        is allocated once during setup by this HAL layer and reused (see sdk_hal_venc_allocJpegStrmBuf).
 *        The typical caller is the snapshot thread triggered by the "capjpeg" command.
 *
 * @param[in]  venc_handle  VENC management handle
 * @param[in]  pstSrc       source frame (NV12), usually from an IVPS channel
 * @param[in]  pstReq       snapshot request (optional). NULL means full frame with default quality
 * @param[in]  pszOutPath   output file path
 * @param[out] pu32Written  bytes actually written (optional, may be NULL)
 *
 * @return APP_SUCCESS(0)                       success
 * @return APP_ERR_POINTER_INVALID(0x80000002)  input pointer is NULL, or the handle is not initialized
 * @return APP_ERR_INVALID_PARAM(0x80000001)    invalid frame size/physical address, or insufficient buffer
 * @return APP_ERR_INIT_FAILED(0x80000004)      encoding or file write failed
 *
 * @note  This function is blocking and internally does "resolve virtual address -> encode -> write to disk"; do not call it
 *        directly from the stream fetch thread, to avoid blocking the real-time path.
 *        The output buffer is shared globally, so this function is not reentrant: only one snapshot request at a time.
 */
APP_S32 sdk_hal_venc_jpegEncodeOneFrame(VENC_HANDLE venc_handle, const SDK_HAL_VIDEO_FRAME_S *pstSrc,
                                       const SDK_HAL_VENC_JPEG_ONCE_S *pstReq,
                                       APP_CHAR *pszOutPath, APP_U32 *pu32Written)
{
    SDK_HAL_VENC_HANDLE_S       *pHandle = (SDK_HAL_VENC_HANDLE_S *)venc_handle;
    AX_JPEG_ENCODE_ONCE_PARAMS_T stParam;
    AX_VIDEO_FRAME_T             stSrc;
    APP_U32                       u32Need;
    APP_U32                       u32Written = 0;
    APP_S32                       s32Ret;
    FILE                        *fp = NULL;

    SAMPLE_CHECK((!pHandle || !pHandle->bInited), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pstSrc), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pszOutPath), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((0 == pstSrc->u32Width || 0 == pstSrc->u32Height), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((0 == pstSrc->u64PhyAddr[0]), APP_ERR_INVALID_PARAM);

    sdk_hal_frame_toAx(pstSrc, &stSrc);

    /* Frames output by IVPS only carry a block id, and the SDK may not fill in the virtual address, so fill it here
     * (the SKEL path does the same conversion; otherwise accessing frame data dereferences a NULL pointer). */
    if (0 == stSrc.u64VirAddr[0] && AX_INVALID_BLOCKID != stSrc.u32BlkId[0]) {
        stSrc.u64VirAddr[0] = (APP_U64)(uintptr_t)AX_POOL_GetBlockVirAddr(stSrc.u32BlkId[0]);
        if (stSrc.u64VirAddr[0] && 0 == stSrc.u64VirAddr[1]) {
            stSrc.u64VirAddr[1] = stSrc.u64VirAddr[0] + (APP_U64)stSrc.u32PicStride[0] * stSrc.u32Height;
        }
    }

    /* The bitstream buffer was allocated once during setup; here only check whether it can hold the current frame. */
    u32Need = stSrc.u32Width * stSrc.u32Height;
    if (!pHandle->pJpegStrmVir) {
        APP_LOG_ERR("jpeg-once: snapshot path not enabled (bJpegOneShotEnable)");
        return APP_ERR_INVALID_PARAM;
    }
    if (pHandle->u32JpegStrmSize < u32Need) {
        APP_LOG_ERR("jpeg-once: frame %ux%u needs %u bytes, buffer is %u",
                    stSrc.u32Width, stSrc.u32Height, u32Need, pHandle->u32JpegStrmSize);
        return APP_ERR_INVALID_PARAM;
    }

    memset(&stParam, 0, sizeof(stParam));

    /* Source frame description (all input parameters). */
    stParam.u32Width        = stSrc.u32Width;
    stParam.u32Height       = stSrc.u32Height;
    stParam.enImgFormat     = stSrc.enImgFormat;
    stParam.u32PicStride[0] = stSrc.u32PicStride[0];
    stParam.u32PicStride[1] = stSrc.u32PicStride[1];
    stParam.u64PhyAddr[0]   = stSrc.u64PhyAddr[0];
    stParam.u64PhyAddr[1]   = stSrc.u64PhyAddr[1];
    stParam.u64VirAddr[0]   = stSrc.u64VirAddr[0];
    stParam.u64VirAddr[1]   = stSrc.u64VirAddr[1];
    stParam.stCompressInfo  = stSrc.stCompressInfo;
#if defined(PLATFORM_AX615) || defined(PLATFORM_AX637)
    /* AX615/AX637 take the output buffer size up front and have no frame header fields. */
    stParam.u32OutBufSize = pHandle->u32JpegStrmSize;
#else
    stParam.u32HeaderSize[0] = stSrc.u32HeaderSize[0];
    stParam.u32HeaderSize[1] = stSrc.u32HeaderSize[1];
#endif

    /* Optional ROI: hook reserved for intelligent analysis flows, encoding only the detection box region.
     * The current business flow always sends the full frame, so this logic is inactive by default. */
    if (pstReq && pstReq->bCropEnable && pstReq->u16CropW > 0 && pstReq->u16CropH > 0) {
        stParam.s16CropX      = pstReq->s16CropX;
        stParam.s16CropY      = pstReq->s16CropY;
        stParam.s16CropWidth  = (APP_S16)pstReq->u16CropW;
        stParam.s16CropHeight = (APP_S16)pstReq->u16CropH;
    }

    stParam.stJpegParam.u32Qfactor = (pstReq && pstReq->u32Qfactor > 0) ? pstReq->u32Qfactor : 90;

    /* Output bitstream buffer (owned by this HAL layer; the SDK only writes to it and does not release it). */
    stParam.ulPhyAddr     = pHandle->u64JpegStrmPhy;
    stParam.pu8Addr       = (APP_U8 *)pHandle->pJpegStrmVir;
#if defined(PLATFORM_AX615)
    /* u32Len is an output field on AX615; the buffer size was passed in u32OutBufSize. */
#else
    stParam.u32Len        = pHandle->u32JpegStrmSize;
#endif
    stParam.enStrmBufType = AX_STREAM_BUF_NON_CACHE;

    s32Ret = AX_VENC_JpegEncodeOneFrame(&stParam);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_VENC_JpegEncodeOneFrame failed, ret=0x%x (%ux%u)",
                    s32Ret, stSrc.u32Width, stSrc.u32Height);
        return APP_ERR_INIT_FAILED;
    }
    if (0 == stParam.u32Len) {
        APP_LOG_ERR("jpeg-once: encoder produced an empty stream");
        return APP_ERR_INIT_FAILED;
    }

    fp = com_file_open(pszOutPath, "wb");
    if (!fp) {
        APP_LOG_ERR("jpeg-once: open %s failed", pszOutPath);
        return APP_ERR_INIT_FAILED;
    }
    s32Ret = com_file_write(fp, stParam.pu8Addr, stParam.u32Len, &u32Written);
    (void)com_file_close(fp);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("jpeg-once: write %s failed, ret=0x%x", pszOutPath, s32Ret);
        return s32Ret;
    }

    if (pu32Written) {
        *pu32Written = u32Written;
    }
    APP_LOG("jpeg-once: %s (%u bytes, %ux%u q=%u)", pszOutPath, u32Written,
            stSrc.u32Width, stSrc.u32Height, stParam.stJpegParam.u32Qfactor);
    return APP_SUCCESS;
}