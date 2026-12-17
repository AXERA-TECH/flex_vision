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
 * @file    sdk_hal_venc.h
 * @brief   L3 SDK adaptation layer - VENC module public interface and data structure declarations.
 *
 * Responsibility: expose VENC create/destroy pipeline, start/stop, fetch stream/release stream, and single-frame JPEG snapshot APIs to the L2 business layer,
 *       and define the data structures passed across layers: channel configuration, rate control parameters, feature switches, etc.
 *
 * Key design points:
 * - the L2 layer only uses the SDK_HAL_* enums and structures in this file and does not depend on AX_VENC_* internal layout;
 * - protocol differences in channel attributes (separate RC structures for H.264/H.265/JPEG) are all confined to the .c file, keeping the header encoding-agnostic;
 * - single-frame JPEG snapshot (bJpegOneShotEnable) reuses one bitstream buffer owned by HAL,
 *   so this path is not reentrant and is not bound to any VENC channel.
 */
#ifndef _SDK_HAL_VENC_H_
#define _SDK_HAL_VENC_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_define.h"
#include "sdk_hal_base.h"

/** Whether the encoder accepts FBC-compressed input. */
typedef enum {
    SDK_HAL_FBC_REJECTED = 0,
    SDK_HAL_FBC_ALLOWED,
} SDK_HAL_FBC_MODE_E;

/*==============================================================================
 * Constant definitions
 *============================================================================*/

/* VENC channel count limit: 3 encoder channels are reserved per camera and 1 extra channel is left for common channels such as the stitch canvas.
 * Note: VENC internally groups channels in pairs (grp = chn/2) and one group cannot host both H26x and JPEG,
 * so channel numbering must be planned centrally by the configuration layer (media_cfg); this layer only creates a pipeline for the given channel number and does not validate grouping. */
#ifndef APP_VENC_CHN_NUM
#define APP_VENC_CHN_NUM                (3 * APP_MAX_CAMERA_NUM + 1)
#endif

/* Capacity of the packet array handed to AX_VENC_GetStream on platforms that use the
 * pointer layout; the SDK's own MAX_STRM_BUF_NUM is 3 on AX637. */
#define SDK_HAL_VENC_MAX_PACK_NUM       4

/*==============================================================================
 * Data structures visible to L2
 *============================================================================*/

/**
 * @brief Channel link mode (neutral; mapped to the SDK enum by the HAL).
 */
typedef enum {
    SDK_HAL_VENC_LINK_MODE = 0,   /* frames arrive over the hardware link */
    SDK_HAL_VENC_UNLINK_MODE,     /* frames are fed from user space */
} SDK_HAL_VENC_LINK_MODE_E;

/**
 * @brief Encoding type (payload), in SDK-neutral terms.
 *
 * Only the codecs the flex_vision pipeline encodes are listed; the mapping to the platform
 * SDK enum (AX_PAYLOAD_TYPE_E / PT_*) stays inside sdk_hal_venc.c.
 */
typedef enum {
    SDK_HAL_VENC_PAYLOAD_H264 = 0,
    SDK_HAL_VENC_PAYLOAD_H265,
    SDK_HAL_VENC_PAYLOAD_JPEG,
    SDK_HAL_VENC_PAYLOAD_MJPEG,
} SDK_HAL_VENC_PAYLOAD_E;

/**
 * @brief One encoded bitstream frame.
 *
 * The bitstream is always presented as one contiguous buffer, even on platforms whose
 * AX_VENC_STREAM_T returns a packet array that wraps around the ring; the HAL joins the
 * packets before returning. The data stays valid until sdk_hal_venc_releaseStream().
 */
typedef struct {
    APP_U8  *pu8Addr   ;  /* Virtual address of the contiguous bitstream. */
    APP_U32  u32Len    ;  /* Bitstream length in bytes. */
    APP_U64  u64PhyAddr;  /* Physical address of the first packet. */
    APP_U64  u64PTS    ;  /* Frame timestamp (microseconds). */
    APP_U64  u64SeqNum ;  /* Sequence number of the input frame. */
    APP_BOOL bIntra    ;  /* APP_TRUE for an I frame. */
} SDK_HAL_VENC_STREAM_S;

/**
 * @brief VENC rate control mode.
 */
typedef enum {
    SDK_HAL_VENC_RC_CBR = 0,
    SDK_HAL_VENC_RC_VBR,
    SDK_HAL_VENC_RC_FIXQP,
    SDK_HAL_VENC_RC_AVBR,
    SDK_HAL_VENC_RC_QVBR,
    SDK_HAL_VENC_RC_CVBR,
    SDK_HAL_VENC_RC_QPMAP,
    SDK_HAL_VENC_RC_BUTT
} SDK_HAL_VENC_RC_E;

/**
 * @brief VENC rate control parameters.
 *
 * @note CBR/VBR/AVBR/CVBR use the recommended parameter set from Appendix 1 of the AX Rate Control
 *       User Guide, so only eRcType (and the bitrate in SDK_HAL_VENC_CHN_CFG_S) is consumed for them.
 *       The QP fields below are used by FIXQP, whose fixed QP is taken from the range midpoint.
 */
typedef struct {
    SDK_HAL_VENC_RC_E eRcType               ;  /* Rate control mode. */
    APP_U32            u32MinQp              ;  /* Minimum macroblock-level QP. */
    APP_U32            u32MaxQp              ;  /* Maximum macroblock-level QP. */
    APP_U32            u32MinIQp             ;  /* Minimum macroblock-level QP for I frames. */
    APP_U32            u32MaxIQp             ;  /* Maximum macroblock-level QP for I frames. */
    APP_S32            s32MinFrameQp         ;  /* Minimum frame-level QP. */
    APP_S32            s32MaxFrameQp         ;  /* Maximum frame-level QP. */
    APP_S32            s32MinIFrameQp        ;  /* Minimum frame-level QP for I frames. */
    APP_S32            s32MaxIFrameQp        ;  /* Maximum frame-level QP for I frames. */
    APP_S32            s32IntraQpDelta       ;  /* I frame QP offset. */

    }                 SDK_HAL_VENC_RC_INFO_S;

/**
 * @brief VENC feature switch set (each member corresponds to one optional feature).
 */
typedef struct {
    APP_BOOL bCrop                  ;        /* Crop. */
    APP_BOOL bRotation              ;        /* Rotation. */
    APP_BOOL bDeBreathAttr          ;        /* Breathing effect suppression. */
    APP_BOOL bRefRingbuf            ;        /* Reference frame ring buffer. */
    APP_BOOL bRefCompress           ;        /* Reference frame compression. */
    APP_BOOL bSendFrame             ;        /* Send frame. */
    APP_BOOL bSendFrameEx           ;        /* Extended send frame. */
    APP_BOOL bSelectGrp             ;        /* Select encoding group. */
    APP_BOOL bSelectClearGrp        ;        /* Clear encoding group. */
    APP_BOOL bSelectGrpAddChn       ;        /* Add channel to encoding group. */
    APP_BOOL bSelectGrpDeleteChn    ;        /* Delete channel from encoding group. */
    APP_BOOL bSelectGrpQuery        ;        /* Query encoding group. */
    APP_BOOL bChnFd                 ;        /* Channel file descriptor. */
    APP_BOOL bStreamBufInfo         ;        /* Bitstream buffer info. */
    APP_BOOL bResetChn              ;        /* Reset channel. */
    APP_BOOL bRoi                   ;        /* ROI (region of interest). */
    APP_BOOL bRoiMv                 ;        /* ROI motion vector. */
    APP_BOOL bNRoiLowFrameRate      ;        /* Low frame rate ROI. */
    APP_BOOL bOsd                   ;        /* OSD overlay. */
    APP_BOOL bRcParam               ;        /* Rate control parameters. */
    APP_BOOL bVuiParam              ;        /* VUI parameters. */
    APP_BOOL bChnAttr               ;        /* Channel attribute. */
    APP_BOOL bRateJam               ;        /* Bitrate congestion control. */
    APP_BOOL bSuperFrame            ;        /* Super frame mode. */
    APP_BOOL bIntraRefresh          ;        /* Intra refresh. */
    APP_BOOL bUsrData               ;        /* User data. */
    APP_BOOL bSliceSplit            ;        /* Slice split. */
    APP_BOOL bRequestIdr            ;        /* Request IDR frame. */
    APP_BOOL bQueryStatus           ;        /* Query encoder status. */
    APP_BOOL bJpegParam             ;        /* JPEG parameters. */
    APP_BOOL bJpegEncodeOneFrame    ;        /* JPEG single-frame encode. */
    APP_BOOL bJpegThumbnail         ;        /* JPEG thumbnail. */
    APP_BOOL bSvc                   ;        /* SVC (scalable video coding). */
    APP_BOOL bSvcParam              ;        /* SVC parameters. */
    APP_BOOL bSvcRegion             ;        /* SVC region. */
    APP_BOOL bWakeUpWithIdr         ;        /* Wake up with IDR. */
    APP_BOOL bStreamCheck           ;        /* Bitstream check. */
    APP_BOOL bFakeMonochr           ;        /* Pseudo monochrome (color to grayscale). */
    APP_BOOL bDblk                  ;        /* Deblocking filter. */
    APP_BOOL bCir                   ;        /* CIR intra refresh cycle. */
    APP_BOOL bH265Sao               ;        /* H.265 SAO (sample adaptive offset). */
    APP_BOOL bIntraArea             ;        /* I frame area. */
    APP_BOOL bCuInfoOutput          ;        /* CU info output. */
    APP_BOOL bDeBreathEffect        ;        /* Breathing effect suppression. */
    APP_BOOL bDeBlurringEffect      ;        /* Deblurring. */
    APP_BOOL bFgProtect             ;        /* Foreground protection. */
    APP_BOOL bRdo                   ;        /* RDO (rate-distortion optimization). */
    APP_BOOL bSkinDetect            ;        /* Skin detection. */
    APP_BOOL bChromaProtect         ;        /* Chroma protection. */
    APP_BOOL bSubjQualRec           ;        /* Subject quality recovery. */
    APP_BOOL bPmCtrl                ;        /* PM control. */
    APP_BOOL bSceneDetect           ;        /* Scene detection. */
    APP_BOOL bSubjSplit             ;        /* Subject segmentation. */
    APP_BOOL bInterStat             ;        /* Inter-frame statistics. */
    APP_BOOL bLowPowerLevel         ;        /* Low power level. */
    APP_BOOL bLocalMap              ;        /* Local map. */
    APP_BOOL bHvsGain               ;        /* HVS gain. */
    APP_BOOL bModParam              ;        /* Module parameters. */
    APP_BOOL bStrmHead              ;        /* Stream header. */
    APP_BOOL bSkipBias              ;        /* Skip bias. */
    APP_BOOL bQpMap                 ;        /* QP map table. */
    APP_BOOL bCtbRc                 ;        /* CTB-level rate control. */
    APP_BOOL bBpsAutoAdapt          ;        /* Bitrate auto adapt. */
    APP_BOOL bFpsAutoAdapt          ;        /* Frame rate auto adapt. */
    APP_BOOL bSceneChangeDetect     ;        /* Scene change detection. */
    }       SDK_HAL_VENC_FUNC_CFG_S;

/**
 * @brief VENC channel configuration.
 */
typedef struct {
    APP_S32                  s32VeChn              ;  /* Channel number. */
    APP_BOOL                 bChnEnable            ;  /* Whether the channel is enabled. */
    SDK_HAL_VENC_PAYLOAD_E  eType                 ;  /* Encoding type. */
    APP_U32                  u32Gop                ;  /* GOP length. */
    APP_U32                  u32SrcFrameRate       ;  /* Source frame rate. */
    APP_U32                  u32DstFrameRate       ;  /* Destination frame rate. */
    APP_U32                  u32Width              ;  /* Width. */
    APP_U32                  u32Height             ;  /* Height. */

    SDK_HAL_VENC_RC_INFO_S  stRcInfo              ;  /* Rate control parameters. */
    APP_U32                  u32Bitrate            ;  /* Bitrate (kbps). */
    APP_U32                  u32Qfactor            ;  /* JPEG Qfactor (1-99). */
    SDK_HAL_VENC_FUNC_CFG_S stFuncCfg             ;  /* Feature configuration. */
    SDK_HAL_VENC_LINK_MODE_E eLinkMode            ;  /* Link mode: LINK fetches frames automatically over the hardware link, UNLINK feeds frames from user space. */
    }                       SDK_HAL_VENC_CHN_CFG_S;

/**
 * @brief VENC setup parameters.
 */
typedef struct {
    APP_U32 u32ChnCnt                ;       /* Channel count. */
    const SDK_HAL_VENC_CHN_CFG_S *pChnCfg ;    /* Channel configuration table. */
    /* Enable the manual single-frame JPEG snapshot path (AX_VENC_JpegEncodeOneFrame).
     * When set, setup allocates the bitstream buffer dedicated to this path once and teardown frees it;
     * when cleared, sdk_hal_venc_jpegEncodeOneFrame() returns an error directly and allocates no memory.
     * The buffer size is the largest resolution among all enabled channels. */
    APP_BOOL bJpegOneShotEnable      ;
    }      SDK_HAL_VENC_SETUP_ARGS_S;

/**
 * @brief On-demand (manual) single-frame JPEG snapshot request.
 *
 * @note  AX_VENC_JpegEncodeOneFrame() needs no VENC channel: the caller provides both the source frame and the output bitstream buffer.
 *        bCropEnable is a switch reserved for intelligent analysis (encode only the detected target region);
 *        the current flex_vision flow always passes a full IVPS frame.
 */
typedef struct {
    APP_BOOL bCropEnable ;  /* APP_TRUE encodes only the ROI below; APP_FALSE encodes the whole frame. */
    APP_S16  s16CropX    ;  /* ROI start X coordinate (source image pixels). */
    APP_S16  s16CropY    ;  /* ROI start Y coordinate (source image pixels). */
    APP_U16  u16CropW    ;  /* ROI width. */
    APP_U16  u16CropH    ;  /* ROI height. */
    APP_U32  u32Qfactor  ;  /* JPEG quality, 1..99; 0 means the caller's scene default. */
} SDK_HAL_VENC_JPEG_ONCE_S;

/**
 * @brief VENC channel attributes.
 *
 * Reserved placeholder: sdk_hal_venc_getchnattr() does not fill it yet, and its final layout
 * is defined by the HAL implementation. Keeping the type SDK-neutral stops L2 from depending
 * on AX_VENC_CHN_ATTR_T.
 */
typedef struct {
    APP_U32 u32Reserved;
} SDK_HAL_VENC_CHN_ATTR_S;

/*==============================================================================
 * L3 internal data structures
 *============================================================================*/

/**
 * @brief VENC management handle (opaque pointer allocated and freed by the HAL layer).
 */
typedef APP_VOID *VENC_HANDLE;

/*==============================================================================
 * Interfaces visible to L2
 *============================================================================*/

/**
 * @brief   Initialize and configure VENC channels.
 *
 * @note    Creates a pipeline per channel from the pArgs configuration and starts streaming; the management handle is returned only after all succeed.
 *
 * @param[in]  pArgs        VENC setup configuration.
 * @param[out] venc_handle  output VENC management handle.
 *
 * @return APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note    On failure the internal state is rolled back, no half-initialized handle is returned, and *venc_handle stays NULL.
 */
APP_S32 sdk_hal_venc_setup(const SDK_HAL_VENC_SETUP_ARGS_S *pArgs, VENC_HANDLE *venc_handle);

/**
 * @brief   Deinitialize VENC channels.
 *
 * @note    Stops streaming and destroys all channels in reverse order, frees the snapshot buffer and handle memory; may be called repeatedly.
 *
 * @param[in] venc_handle  VENC management handle.
 *
 * @return APP_SUCCESS on success, APP_ERR_* on failure (returns the first error code if some channel cleanup fails).
 *
 * @note    Handle memory is freed on return and the caller must clear it; a single channel failure does not stop cleanup of the others.
 */
APP_S32 sdk_hal_venc_teardown(VENC_HANDLE venc_handle);

/**
 * @brief   Get VENC channel attributes.
 *
 * @param[in]  venc_handle  VENC management handle.
 * @param[in]  s32VeChn     VENC channel number.
 * @param[out] pAttr        output channel attributes.
 *
 * @return APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note    Currently a framework placeholder: it only validates parameters and does not modify the contents of pAttr.
 */
APP_S32 sdk_hal_venc_getchnattr(VENC_HANDLE venc_handle, APP_S32 s32VeChn, SDK_HAL_VENC_CHN_ATTR_S *pAttr);

/**
 * @brief Update the source/destination frame rate of a running VENC channel.
 *
 * The destination rate must not exceed the source rate; the caller is responsible for clamping it to the
 * current sensor frame rate before calling. JPEG/MJPEG channels have no rate control, so only the cached
 * configuration is updated for them.
 *
 * @param[in] venc_handle  VENC management handle.
 * @param[in] s32VeChn     VENC channel number.
 * @param[in] fSrcFps      Current input frame rate.
 * @param[in] fDstFps      Target output frame rate.
 *
 * @return APP_SUCCESS on success, APP_ERR_* on failure.
 */
APP_S32 sdk_hal_venc_update_fps(VENC_HANDLE venc_handle, APP_S32 s32VeChn, APP_F32 fSrcFps, APP_F32 fDstFps);

/**
 * @brief   Configure the various feature switches of a VENC channel.
 *
 * @param[in] venc_handle  VENC management handle.
 * @param[in] s32VeChn     VENC channel number.
 *
 * @return APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note    Currently a framework placeholder that calls no SDK API; a full implementation must ensure the channel is created.
 */
APP_S32 sdk_hal_venc_setallfunc(VENC_HANDLE venc_handle, APP_S32 s32VeChn);

/**
 * @brief   Start streaming on the specified VENC channel.
 *
 * @param[in] venc_handle  VENC management handle.
 * @param[in] s32VeChn     VENC channel number.
 *
 * @return APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note    The channel must already be created and must not be in the started state.
 */
APP_S32 sdk_hal_venc_start(VENC_HANDLE venc_handle, APP_S32 s32VeChn);

/**
 * @brief   Stop streaming on the specified VENC channel.
 *
 * @param[in] venc_handle  VENC management handle.
 * @param[in] s32VeChn     VENC channel number.
 *
 * @return APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note    Only streaming is stopped; the channel still exists and can be started again; streams already fetched must still be released.
 */
APP_S32 sdk_hal_venc_stop(VENC_HANDLE venc_handle, APP_S32 s32VeChn);

/**
 * @brief   Stop and destroy a single VENC channel.
 *
 * @param[in] venc_handle  VENC management handle.
 * @param[in] s32VeChn     VENC channel number.
 *
 * @return APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note    Executes in the order "stop streaming -> reset -> destroy"; it does not update the creation state flag in the handle.
 */
APP_S32 sdk_hal_venc_stop_destroy(VENC_HANDLE venc_handle, APP_S32 s32VeChn);

/**
 * @brief   Create and start a single VENC channel.
 *
 * @param[in] venc_handle  VENC management handle.
 * @param[in] s32VeChn     VENC channel number.
 * @param[in] pChnCfg      VENC channel configuration pointer.
 *
 * @return APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note    Used for dynamic pipeline creation at runtime; this path is not recorded in the handle creation state table,
 *          so its release requires an explicit call to sdk_hal_venc_stop_destroy.
 */
APP_S32 sdk_hal_venc_creat_start(VENC_HANDLE venc_handle, APP_S32 s32VeChn,
                                const SDK_HAL_VENC_CHN_CFG_S *pChnCfg);

/**
 * @brief   Send one frame to a VENC channel operating in UNLINK mode.
 *
 * @note    Used when frame data is produced in user-space memory instead of being fed to the encoder automatically via AX_SYS_Link
 *          (for example, the canvas after multi-camera grid stitching).
 *
 * @param   venc_handle [in] VENC management handle.
 * @param   s32VeChn    [in] VENC channel number.
 * @param   pstFrame    [in] frame to encode (NV12), in SDK-neutral form.
 * @param   nMilliSec   [in] timeout in milliseconds; -1 means wait indefinitely.
 *
 * @return  APP_SUCCESS on success; APP_ERR_BUF_FULL when the encoder queue is full (normal
 *          backpressure, the caller can simply drop the frame); other failures return APP_ERR_*.
 */
APP_S32 sdk_hal_venc_sendFrame(VENC_HANDLE venc_handle, APP_S32 s32VeChn,
                              const SDK_HAL_VIDEO_FRAME_INFO_S *pstFrame, APP_S32 nMilliSec);

/**
 * @brief   Fetch one bitstream frame from a VENC channel.
 *
 * @note    A successful fetch must be returned via sdk_hal_venc_releaseStream, otherwise the output buffers fill up.
 *
 * @param[in]  venc_handle  VENC management handle.
 * @param[in]  s32VeChn     VENC channel number.
 * @param[out] pStream      output bitstream info.
 * @param[in]  nMilliSec    fetch timeout in milliseconds; -1 means block indefinitely.
 *
 * @return APP_SUCCESS on successful fetch; APP_ERR_TIMEOUT when the queue is empty or the wait
 *         times out, APP_ERR_FLOW_END when the channel stream has ended (in both cases pStream
 *         contents are invalid); other failures return APP_ERR_*.
 */
APP_S32 sdk_hal_venc_getStream(VENC_HANDLE venc_handle, APP_S32 s32VeChn, SDK_HAL_VENC_STREAM_S *pStream,
                              APP_S32 nMilliSec);

/**
 * @brief   Release a VENC channel bitstream.
 *
 * @param[in] venc_handle  VENC management handle.
 * @param[in] s32VeChn     VENC channel number.
 * @param[in] pStream      bitstream to release.
 *
 * @return APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note    Must be paired with sdk_hal_venc_getStream; the bitstream data must not be accessed after release.
 */
APP_S32 sdk_hal_venc_releaseStream(VENC_HANDLE venc_handle, APP_S32 s32VeChn, SDK_HAL_VENC_STREAM_S *pStream);

/**
 * @brief   Ask the encoder for an IDR frame on the next encode.
 *
 * @param[in] s32VeChn  VENC channel number.
 * @param[in] bInstant  APP_TRUE: insert the IDR as soon as possible.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note Used when a UVC host (re)starts streaming: a fresh viewer must begin at an IDR,
 *       otherwise it starts mid-GOP and only shows artifacts until the next natural IDR.
 */
APP_S32 sdk_hal_venc_requestIdr(APP_S32 s32VeChn, APP_BOOL bInstant);

/**
 * @brief   On demand, encode one frame to JPEG and write it to a file.
 *
 * @note  Uses AX_VENC_JpegEncodeOneFrame() and needs no VENC channel. The output bitstream buffer is owned by this HAL layer
 *        (allocated once at setup and reused afterwards). Expected caller: the manual snapshot thread triggered by the "capjpeg" command.
 *
 * @param[in]  venc_handle  VENC management handle.
 * @param[in]  pstSrc       source frame (NV12), usually taken from an IVPS channel.
 * @param[in]  pstReq       snapshot request (optional). Passing NULL means full frame with default quality.
 * @param[in]  pszOutPath   destination file path.
 * @param[out] pu32Written  actual bytes written (optional, can be NULL).
 *
 * @return APP_SUCCESS on success; on failure returns APP_ERR_* or an SDK error code.
 *
 * @note  The output buffer is shared globally, so this API is not reentrant and only one snapshot request is allowed at a time.
 */
APP_S32 sdk_hal_venc_jpegEncodeOneFrame(VENC_HANDLE venc_handle, const SDK_HAL_VIDEO_FRAME_S *pstSrc,
                                       const SDK_HAL_VENC_JPEG_ONCE_S *pstReq,
                                       APP_CHAR *pszOutPath, APP_U32 *pu32Written);

#ifdef __cplusplus
}
#endif

#endif /* _SDK_HAL_VENC_H_ */
