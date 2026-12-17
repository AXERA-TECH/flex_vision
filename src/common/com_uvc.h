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
 * @file    com_uvc.h
 * @brief   L4 common support layer - UVC (USB Video Class) output service interface.
 *
 * The board side is a USB gadget: the kernel UVC function is built in-process by `com_uvcg.c` (configfs)
 * and exposed as a V4L2 video OUTPUT device (/dev/videoX). This module owns that device exclusively: it negotiates
 * the format with the host, manages V4L2 buffers, and pushes encoded frames into buffers for transmission over USB.
 *
 * Reference implementation: msp/sample/uvc (uvc-gadget.c).
 *
 * Frame flow (encoded frames are supplied by the caller):
 *   caller (media thread) --com_uvc_sendFrame--> [image cache] --frame thread--> V4L2 QBUF --> USB --> PC
 *
 * The host (PC) may not be connected: all interfaces degrade gracefully, and the rest of the pipeline keeps running without a USB cable.
 */
#ifndef _COM_UVC_H_
#define _COM_UVC_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_define.h"

/* UVC internal implementation types (originally defined in com_uvc.c). They are used only by the com_uvc service itself,
 * but to keep the 'service and module co-located' organization they remain in this header, so the .c file contains only logic. */
#include <pthread.h>
#include <stddef.h>
#include <string.h>
#include <linux/videodev2.h>
#include <linux/usb/ch9.h>
#include <linux/usb/video.h>

/*==============================================================================
 * Macro definitions
 *============================================================================*/
#define COM_UVC_DEV_NAME_LEN        64      /* Length of the UVC device node name (including the trailing '\0'). */
/* Number of encoded frames waiting to be pushed into V4L2. The frame thread continuously drains this cache at the frame rate; 4 slots are enough to absorb jitter;
 * the original value of 10 only added latency and memory usage. */
#define COM_UVC_IMG_CACHE_CNT       4
/* Upper bound of a single encoded frame. H.26x CBR frames are usually only tens of KB; a high-quality
 * MJPEG frame or the YUY2 depth carrier (640x384x2 = 480KB) is much larger, so the limit is raised to
 * 8MB and each channel still allocates only what its own geometry needs. */
#define COM_UVC_CACHE_SLOT_MAX      (8U * 1024U * 1024U)
#define COM_UVC_DEFAULT_BUF_CNT     4       /* Default number of V4L2 buffers. */
#define COM_UVC_POLL_TIMEOUT_MS     100     /* Event thread poll timeout (ms); currently implemented with a fixed usleep and not referenced. */
#define COM_UVC_FRAME_TIMEOUT_MS    200     /* Frame thread DQBUF timeout (ms); currently implemented with a fixed usleep and not referenced. */

/**
 * @brief UVC output pixel format, mapped from the VENC payload type.
 */
typedef enum {
    COM_UVC_FMT_MJPEG = 0,      /* Value 0: PT_JPEG / PT_MJPEG -> V4L2_PIX_FMT_MJPEG */
    COM_UVC_FMT_H264,           /* Value 1: PT_H264            -> V4L2_PIX_FMT_H264  */
    COM_UVC_FMT_H265,           /* Value 2: PT_H265            -> manually build the 'H265' fourcc */
    COM_UVC_FMT_YUY2,           /* Value 3: uncompressed YUY2  -> V4L2_PIX_FMT_YUYV (RVLD depth carrier) */
    COM_UVC_FMT_BUTT
} COM_UVC_FMT_E;

/**
 * @brief UVC service configuration.
 *
 * @note Width and height must match the actual output of the corresponding VENC channel: the UVC side does not rescale, and a geometry mismatch
 *       causes decoding anomalies on the host side. When width or height is 0, that configuration item is skipped in com_uvc_init().
 */
typedef struct {
    APP_CHAR      szDevName[COM_UVC_DEV_NAME_LEN]; /**< V4L2 output device node path, such as /dev/video0,
                                                       at most COM_UVC_DEV_NAME_LEN-1 characters. */
    COM_UVC_FMT_E eFormat      ;                  /**< Output encoding format, values see COM_UVC_FMT_E. */
    APP_U32       u32Width      ;                  /**< Frame width (pixels), must match the VENC output. */
    APP_U32       u32Height     ;                  /**< Frame height (pixels), must match the VENC output. */
    APP_U32       u32Fps        ;                  /**< Actual VENC output frame rate; 0 uses the default frame interval. */
    APP_U32       u32BufCnt     ;                  /**< Number of V4L2 buffers; 0 means the default value 4;
                                                       the effective upper limit is COM_UVC_MAX_BUF_CNT (8). */
    APP_S32       s32VeChn      ;                  /**< Source VENC channel number; the send side matches the channel by this.
                                                       -1 for the depth carrier, which has no VENC channel. */
    APP_BOOL      bBulk         ;                  /**< APP_TRUE: bulk transfer; APP_FALSE: isochronous transfer. */
    APP_U8        u8FormatIndex ;                  /**< bFormatIndex advertised by the gadget (0 -> 1). The gadget
                                                       exposes exactly one format, so this is always 1. */
    APP_U8        u8ControlInterface;              /**< Control interface number of this UVC function (0 for uvc.0,
                                                       2 for uvc.1). */
    APP_U32       u32MaxFrameSize;                 /**< Upper bound of one payload; 0 = derive from geometry
                                                       (W*H/2 for H.26x, W*H*2 for YUY2/MJPEG). */
    APP_U32       u32MaxPayload ;                  /**< dwMaxPayloadTransferSize; 0 = derive from max frame size. */
    APP_BOOL      bStartOnCommit ;                 /**< Bulk mode: start V4L2 on VS_COMMIT (no STREAMON event). */
    APP_BOOL      bIsDepth      ;                  /**< APP_TRUE: YUY2 depth carrier fed by com_uvc_sendDepth(). */
} COM_UVC_CFG_S;

/**
 * @brief UVC channel table: per-channel configurations and their count.
 */
typedef struct {
    APP_U32        u32ChnCnt ;  /* Number of valid entries in pstCfgs */
    COM_UVC_CFG_S *pstCfgs   ;  /* Per-channel configuration array; NULL when the count is 0 */
} COM_UVC_TABLE_S;

/**
 * @brief UVC service handle; one handle manages all opened UVC channels.
 */
typedef APP_VOID *COM_UVC_HANDLE;

/*==============================================================================
 * Internal implementation macros / types
 *============================================================================*/
/*==============================================================================
 * UVC gadget (kernel uvc-gadget) private interface, consistent with the reference sample
 *============================================================================*/
/* The following event numbers lie in the V4L2 private event range; their values must match the kernel uvc-gadget driver convention. */
#define UVC_EVENT_FIRST         (V4L2_EVENT_PRIVATE_START + 0)
#define UVC_EVENT_CONNECT       (V4L2_EVENT_PRIVATE_START + 0)
#define UVC_EVENT_DISCONNECT    (V4L2_EVENT_PRIVATE_START + 1)
#define UVC_EVENT_STREAMON      (V4L2_EVENT_PRIVATE_START + 2)
#define UVC_EVENT_STREAMOFF     (V4L2_EVENT_PRIVATE_START + 3)
#define UVC_EVENT_SETUP         (V4L2_EVENT_PRIVATE_START + 4)
#define UVC_EVENT_DATA          (V4L2_EVENT_PRIVATE_START + 5)

/**
 * @brief Response/data carrier for one control request, sent with UVCIOC_SEND_RESPONSE or taken from an event.
 */
struct uvc_request_data {
    APP_S32 length;          /**< Valid data length; a negative value (such as -EL2HLT) requests a kernel STALL. */
    APP_U8  data[60];        /**< Data buffer; can hold up to a 34-byte uvc_streaming_control. */
};

/**
 * @brief UVC event payload, interpreted as one of three views according to stEvent.type.
 */
struct uvc_event {
    union {
        enum usb_device_speed speed;      /**< CONNECT event: the negotiated USB speed. */
        struct usb_ctrlrequest req;       /**< SETUP event: host control request. */
        struct uvc_request_data data;     /**< DATA event: data submitted by the host / content to reply with. */
    };
};

/* Private ioctl that submits this SETUP response to the kernel; the parameter is struct uvc_request_data. */
#define UVCIOC_SEND_RESPONSE    _IOW('U', 1, struct uvc_request_data)

/* Interface numbers declared in the gadget descriptors: each UVC function occupies a pair (control + streaming). */
#define UVC_INTF_CONTROL        0
#define UVC_INTF_STREAMING      1

/* Private 32-byte frame header agreed with the AX host-side UVC helper: actual encoded data starts at offset 32. */
#define COM_UVC_HEADER_SIZE     32
/* The first 2 bytes of each payload are an identifier: MAGIC for validation, FILTER indicates whether the payload is a real frame. */
#define COM_UVC_PAYLOAD_HDR_LEN 2
#define COM_UVC_MAGIC_NUMBER    123
#define COM_UVC_FILTER_ON       1
#define COM_UVC_FILTER_OFF      0

#define COM_UVC_NO_EVENT        1   /* Return value of VIDIOC_DQEVENT when no event is available (internal use, not an error) */
#define COM_UVC_MAX_BUF_CNT     8
#define COM_UVC_DEFAULT_INTERVAL 333333u   /* Default 30fps, in units of 100ns */

/* Convenience macro to zero a structure by variable name. */
#define CLEAR(x)                memset(&(x), 0, sizeof(x))

/*==============================================================================
 * Internal types
 *============================================================================*/
/**
 * @brief One slot in the image cache, describing one encoded frame.
 */
typedef struct {
    APP_U8  *pu8Data;        /**< Slot memory base address, allocated by com_uvc_cache_init(). */
    APP_U32  u32Len;         /**< Valid bytes of this frame; must not exceed the slot capacity u32MaxSize. */
    APP_U64  u64Pts;         /**< Frame PTS in microseconds, used to fill the V4L2 buffer timestamp. */
    APP_BOOL bIFrame;        /**< Whether this is an I frame. */
} COM_UVC_IMG_S;

/**
 * @brief Encoded-frame ring queue, written by the producer (send side) and read by the consumer (frame thread).
 *
 * @note All members are protected by stCacheMtx; u32Count ranges from 0 to COM_UVC_IMG_CACHE_CNT,
 *       and when the queue is full the oldest frame is overwritten and u64DropCnt is incremented.
 */
typedef struct {
    COM_UVC_IMG_S astImg[COM_UVC_IMG_CACHE_CNT];  /**< Slot array with a fixed length of COM_UVC_IMG_CACHE_CNT. */
    APP_U32 u32Head;         /**< Write pointer (next slot to enqueue), 0~CNT-1, wrapping. */
    APP_U32 u32Tail;         /**< Read pointer (oldest frame), 0~CNT-1, wrapping. */
    APP_U32 u32Count;        /**< Current number of valid frames, 0~COM_UVC_IMG_CACHE_CNT. */
    APP_U32 u32MaxSize;      /**< Per-slot capacity (bytes); an enqueue length exceeding it is dropped. */
    APP_U64 u64DropCnt;      /**< Cumulative count of old frames overwritten because the queue was full. */
} COM_UVC_CACHE_S;

/**
 * @brief One mmap'ed V4L2 buffer.
 */
typedef struct {
    void  *pStart;          /**< Start address returned by mmap; NULL means not mapped. */
    size_t nLength;         /**< Mapped length (bytes), used when munmap is called. */
} COM_UVC_BUF_S;

/**
 * @brief Runtime context of a single UVC channel.
 *
 * @note Initialized by com_uvc_chn_init() and cleared by com_uvc_chn_deinit(). s32Fd and astBuf are released only after
 *       the event/frame threads exit, so both may only be cleaned up after bExit is set and both threads are joined;
 *       cleanup then follows.
 */
typedef struct {
    COM_UVC_CFG_S stCfg;        /**< Copy of this channel's configuration, copied in at initialization. */
    APP_S32        s32Fd;        /**< Device handle of /dev/videoX. */
    APP_BOOL       bStreaming;   /**< Whether the host has started streaming; maintained by the event/frame threads. */
    APP_BOOL       bStreamStarted;/**< V4L2 stream + buffers are already active. Kept across a host preview
                                      close/reopen: tearing the stream down while the gadget still holds
                                      in-flight bulk requests triggers a dwc3/uvcg_video_pump kernel race. */
    APP_BOOL       bWaitKeyFrame;/**< H.26x only: drop frames until the next I frame so a (re)started host
                                     begins at a random-access point instead of mid-GOP. */
    APP_BOOL       bExit;        /**< Thread exit flag; after being set to APP_TRUE both threads end their loops. */
    APP_BOOL       bOpened;      /**< Whether initialization succeeded (basis for de-init and channel lookup). */

    COM_UVC_BUF_S astBuf[COM_UVC_MAX_BUF_CNT];  /**< V4L2 buffer mapping table, fixed-length array. */
    APP_U32        u32BufCnt;    /**< Number of buffers actually requested, 0~COM_UVC_MAX_BUF_CNT. */

    APP_U32 u32MaxPkt;           /**< Maximum bytes per packet at the current USB speed. */
    APP_U32 u32Mult;             /**< Isochronous transfer mult factor, currently fixed at 0. */
    APP_U32 u32Burst;            /**< Isochronous transfer burst factor, currently fixed at 0. */
    APP_U64 u64MaxFrameSize;     /**< Upper bound of a single encoded frame, used for S_FMT sizeimage and flow-control replies. */

    struct uvc_streaming_control stProbe;   /**< Negotiation result of the host PROBE stage. */
    struct uvc_streaming_control stCommit;  /**< Configuration finally adopted in the host COMMIT stage. */
    APP_S32 s32Control;          /**< Current control selector: VS PROBE/COMMIT or CT_* selector. */

    COM_UVC_CACHE_S stCache;    /**< Encoded-frame ring cache. */
    pthread_mutex_t stCacheMtx; /**< Mutex protecting stCache. */
    pthread_mutex_t stIoctlMtx; /**< Serializes V4L2 stream start/stop between the event thread
                                     (COMMIT/STREAMOFF) and the frame thread's idle watchdog. */
    APP_U64          u64Seq;     /**< Reserved field, unused in the current implementation. */

    pthread_t stEventTid;       /**< Event thread tid. */
    pthread_t stFrameTid;       /**< Frame thread tid. */
    APP_BOOL   bEventStarted;    /**< Whether the event thread was created; de-init uses this to decide whether to join. */
    APP_BOOL   bFrameStarted;    /**< Whether the frame thread was created; de-init uses this to decide whether to join. */

    APP_U64 u64SendCnt;          /**< Cumulative frames sent into V4L2 (including placeholder payloads). */
    APP_U64 u64QbufOk;           /**< VIDIOC_QBUF calls that succeeded. */
    APP_U64 u64QbufFail;         /**< VIDIOC_QBUF calls that failed. */
    APP_U64 u64WaitStreaming;    /**< Carrier loops skipped: bStreaming == FALSE. */
    APP_U64 u64WaitNoData;       /**< Carrier loops skipped: no new depth map. */
    APP_U64 u64CarrierLoops;     /**< Carrier loop iterations, for the periodic report. */
    APP_U64 u64DropCnt;          /**< Cumulative dropped frames (dropped when the host is not streaming). */

    /* ---- Depth carrier producer (bIsDepth channels only) ----
     * The stereo worker hands over the latest U16 depth map; this thread packs it into an RVLD frame
     * at a fixed rate and feeds the normal frame cache, so the UVC transport code is shared. */
    APP_U16         *pu16Depth;      /**< Latest U16 depth map copy. */
    APP_U16         *pu16DepthTmp;   /**< Working copy used by the packer thread. */
    APP_U8          *pu8Carrier;     /**< YUY2-sized carrier buffer (W*H*2). */
    APP_U8          *pu8RvlScratch;  /**< Scratch buffer for RVL compression (W*H*4+16). */
    APP_U32          u32DepthPixels; /**< W*H. */
    APP_BOOL         bDepthValid;    /**< At least one depth frame has been received. */
    APP_U64          u64DepthPtsUs;  /**< PTS of the latest depth frame (microseconds). */
    APP_U64          u64DepthSeq;    /**< Sequence counter written into the RVLD header. */
    APP_U64          u64MjpegSeq;    /**< AXTS sequence counter (per channel, so a gap means a drop). */
    APP_U64          u64DepthIn;         /**< com_uvc_sendDepth() calls that carried a frame. */
    APP_U64          u64DepthSeqIn;      /**< Arrival counter: bumped for every accepted depth frame, so the
                                          *   carrier thread can publish each frame exactly once. */
    APP_U64          u64DepthConsumed;   /**< Frames the carrier thread picked up (paired with u64DepthIn). */
    APP_U64          u64DepthOverwritten;/**< Frames overwritten before being sent. */
    pthread_mutex_t stDepthMtx;     /**< Protects pu16Depth / bDepthValid / u64DepthPtsUs. */
    pthread_t       stDepthTid;     /**< Depth packer thread tid. */
    APP_BOOL         bDepthStarted;  /**< Whether the packer thread was created. */
} COM_UVC_CHN_S;

/* Maximum number of UVC channels, reusing the total VENC channel limit (APP_VENC_CHN_NUM). */
#define COM_UVC_MAX_CHN     APP_VENC_CHN_NUM

/**
 * @brief UVC module context, i.e. the actual type of the handle returned by com_uvc_init().
 *
 * @note One module handle manages all UVC channels; each channel holds its own V4L2 fd, buffers, cache, and
 *       event/frame threads.
 */
typedef struct {
    APP_U32        u32ChnCnt;    /**< Number of valid channels; only the first u32ChnCnt entries of astChn are usable. */
    COM_UVC_CHN_S astChn[COM_UVC_MAX_CHN];  /**< Channel array with capacity COM_UVC_MAX_CHN. */
} COM_UVC_CTX_S;

/**
 * @brief   Open the UVC gadget device and start the internal worker threads.
 *
 * @note    When the device node does not exist (no USB cable / gadget not configured), returns APP_ERR_INIT_FAILED and
 *         *phUvc stays NULL; the caller may continue running without UVC output.
 * @note    Configuration items with width or height 0 are skipped; failure of some channels does not affect overall success,
 *         and APP_SUCCESS is returned as long as one channel is usable.
 *
 * @param[in]  pstTable  Channel table: count (1~COM_UVC_MAX_CHN) and per-channel configuration array.
 * @param[out] phUvc     UVC handle (one handle manages all channels).
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 */
APP_S32 com_uvc_init(const COM_UVC_TABLE_S *pstTable, COM_UVC_HANDLE *phUvc);

/**
 * @brief   Hand one encoded frame to UVC for transmission.
 *
 * @note    Non-blocking: the data is copied into the internal cache and pushed into V4L2 by the frame thread. When UVC is not streaming
 *         (host not connected, or streaming has not started), the frame is silently dropped.
 *
 * @param[in] hUvc     UVC handle.
 * @param[in] s32VeChn VENC channel that produced this frame.
 * @param[in] pu8Data  Encoded frame data.
 * @param[in] u32Len   Frame length (bytes).
 * @param[in] u64Pts   Frame PTS in microseconds.
 * @param[in] bIFrame  Whether this is an I frame.
 *
 * @return  APP_SUCCESS, or APP_ERR_INVALID_PARAM / APP_ERR_POINTER_INVALID.
 */
APP_S32 com_uvc_sendFrame(COM_UVC_HANDLE hUvc, APP_S32 s32VeChn,
                         const APP_U8 *pu8Data, APP_U32 u32Len, APP_U64 u64Pts,
                         APP_U64 u64StereoPts, APP_BOOL bIFrame);

/**
 * @brief   Hand the latest stereo depth map to the YUY2 depth UVC channel.
 *
 * @note    The map is copied into the channel context; the packer thread encodes it to an RVLD frame
 *          and pushes it as a fixed-size YUY2 carrier at the channel frame rate. Non-blocking.
 *
 * @param[in] hUvc       UVC handle, may be NULL (no-op).
 * @param[in] pu16Depth  U16 depth map, u32Width * u32Height pixels.
 * @param[in] u32Width   Depth width; must match the depth channel configuration.
 * @param[in] u32Height  Depth height.
 * @param[in] u64Pts     Frame PTS in microseconds.
 *
 * @return  APP_SUCCESS when copied or when no depth channel exists; APP_ERR_* on invalid arguments.
 */
APP_S32 com_uvc_sendDepth(COM_UVC_HANDLE hUvc, const APP_U16 *pu16Depth,
                         APP_U32 u32Width, APP_U32 u32Height, APP_U64 u64Pts);

/**
 * @brief   Query whether the host has started UVC streaming.
 *
 * @param[in] hUvc     UVC handle, may be NULL.
 * @param[in] s32VeChn VENC channel to query.
 *
 * @return  APP_TRUE if streaming; otherwise APP_FALSE (including when the channel does not exist).
 */
APP_BOOL com_uvc_isStreaming(COM_UVC_HANDLE hUvc, APP_S32 s32VeChn);

/**
 * @brief   Stop threads, close the device, and release all resources.
 *
 * @param[in] hUvc UVC handle, may be NULL (a no-op in that case).
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note    Each channel joins its event/frame threads and waits for the last control transfer to complete, so this function may
 *          block for hundreds of milliseconds; the handle becomes invalid immediately after returning.
 */
APP_S32 com_uvc_deinit(COM_UVC_HANDLE hUvc);

#ifdef __cplusplus
}
#endif

#endif /* _COM_UVC_H_ */
