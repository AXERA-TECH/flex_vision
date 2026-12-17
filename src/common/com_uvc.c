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
 * @file    com_uvc.c
 * @brief   L4 common support layer - UVC (USB Video Class) output service implementation.
 *
 * This file is responsible for board-side UVC gadget output: the kernel UVC function is built in-process
 * by com_uvcg.c (configfs) as a V4L2 video OUTPUT device (/dev/videoX). This module owns that node exclusively, performs format negotiation
 * with the host, manages V4L2 MMAP buffers, and pushes encoded frames from media_thread into buffers for
 * transmission over USB. When the host is not connected, all interfaces degrade and the rest of the pipeline is unaffected.
 *
 * Key design points: the uvc_event thread polls VIDIOC_DQEVENT to handle SETUP/DATA/STREAMON events
 * and routes them by interface number parity to the control unit or video streaming handler; buffers obtained by
 * REQBUFS + mmap are queued in a batch at STREAMON, and the frame thread fills them via DQBUF then requeues them, forming ring reuse; PROBE/COMMIT
 * only echo the host selection and fill in values this channel can actually produce; in bulk mode the kernel does not generate a STREAMON event,
 * so the V4L2 stream must be started after COMMIT, with a DQBUF idle watchdog covering abnormal host stop of consumption.
 *
 * Reference implementation: msp/sample/uvc/uvc-gadget.c, using the same V4L2 / UVC gadget interaction model,
 * but trimmed to a single output channel where encoded frames are supplied by the caller rather than actively fetched here.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/prctl.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/videodev2.h>
#include <linux/usb/ch9.h>
#include <linux/usb/video.h>

#include "com_uvc.h"
#include "com_rvl.h"

/*==============================================================================
 * Internal helper functions
 *============================================================================*/
/* Forward declaration: com_uvc_events_process_data() needs to start the video stream when it receives COMMIT in bulk mode,
 * while the function body is defined later in the file. */
static APP_S32 com_uvc_handle_streamon(COM_UVC_CHN_S *pCtx);
static APP_VOID com_uvc_stop_stream_locked(COM_UVC_CHN_S *pCtx);
static APP_S32 com_uvc_start_stream_locked(COM_UVC_CHN_S *pCtx);

/* JPEG APP15 "AXTS" metadata parsed by the PC viewer:
 * FF EF | len | "AXTS" | ver=2 | rsv=0 | seq(u32 LE)
 *                          | pts_us(u64 LE) | stereo_pts_us(u64 LE).
 *
 * ver=2 appends the capture time of the stereo eye pair (0 when stereo display
 * is off).  A ver=1 parser ignores the trailing bytes.
 */
#define COM_UVC_APP15_MARKER       0xEF
#define COM_UVC_APP15_VER          2
#define COM_UVC_APP15_PAYLOAD_LEN  26
#define COM_UVC_APP15_INSERT_LEN   (2 + 2 + COM_UVC_APP15_PAYLOAD_LEN)

/**
 * @brief Convert a V4L2 fourcc pixel format code into a printable 4-character string, used only for logging.
 *
 * @param[in] u32Fcc V4L2 fourcc format code (such as V4L2_PIX_FMT_MJPEG).
 *
 * @return A string pointing to a function-internal static buffer, containing 4 characters plus the trailing '\0'.
 *
 * @note The return value points to a static buffer and is not thread-safe; it is overwritten by the next call and must be used
 *       only once as a log argument; do not save the pointer or call concurrently.
 */
static const APP_CHAR *com_uvc_pixfmt_str(APP_U32 u32Fcc)
{
    static APP_CHAR szBuf[5];
    szBuf[0] = (APP_CHAR)(u32Fcc & 0xff);
    szBuf[1] = (APP_CHAR)((u32Fcc >> 8) & 0xff);
    szBuf[2] = (APP_CHAR)((u32Fcc >> 16) & 0xff);
    szBuf[3] = (APP_CHAR)((u32Fcc >> 24) & 0xff);
    szBuf[4] = '\0';
    return szBuf;
}

/**
 * @brief Map this module's COM_UVC_FMT_E enum to a V4L2 fourcc pixel format code.
 *
 * @param[in] eFormat Output encoding format (MJPEG / H.264 / H.265).
 *
 * @return The corresponding V4L2 fourcc; unknown values fall back to MJPEG so the ioctl argument is always valid.
 *
 * @note H.265 uses v4l2_fourcc('H','2','6','5') to build the fourcc manually and must stay consistent with
 *       the descriptor GUID written by com_uvcg.c.
 */
static APP_U32 com_uvc_fmt_to_fourcc(COM_UVC_FMT_E eFormat)
{
    switch (eFormat) {
    case COM_UVC_FMT_MJPEG: return V4L2_PIX_FMT_MJPEG;
    case COM_UVC_FMT_H264:  return V4L2_PIX_FMT_H264;
    case COM_UVC_FMT_H265:  return v4l2_fourcc('H', '2', '6', '5');
    case COM_UVC_FMT_YUY2:  return V4L2_PIX_FMT_YUYV;
    default:                return V4L2_PIX_FMT_MJPEG;
    }
}

/** @brief Whether this channel carries an H.26x stream (needs key-frame gating). */
static APP_BOOL com_uvc_is_encoded(const COM_UVC_CFG_S *pCfg)
{
    return (COM_UVC_FMT_H264 == pCfg->eFormat || COM_UVC_FMT_H265 == pCfg->eFormat)
           ? APP_TRUE : APP_FALSE;
}

/*==============================================================================
 * Image cache: encoded frames waiting to be pushed into a V4L2 buffer
 *============================================================================*/
/**
 * @brief Initialize the channel image cache, allocating one encoded-frame buffer for each ring slot.
 *
 * @param[in,out] pCtx Channel context; uses the width and height in stCfg to compute the slot size.
 *
 * @return APP_SUCCESS when all slots are allocated; APP_ERR_MALLOC_FAILED when memory is insufficient.
 *
 * @note On allocation failure this function does not roll back already allocated slots; the caller decides the cleanup policy;
 *       slot size is computed from the encoded frame rather than the raw image.
 */
static APP_S32 com_uvc_cache_init(COM_UVC_CHN_S *pCtx)
{
    APP_U32 i;

    memset(&pCtx->stCache, 0, sizeof(pCtx->stCache));

    /* Each slot is allocated for 'one payload' rather than the raw image size. The explicit
     * u32MaxFrameSize wins; otherwise derive it from the format: W*H/2 for H.26x, W*H*2 for the
     * YUY2 depth carrier, W*H for MJPEG. The result is capped by COM_UVC_CACHE_SLOT_MAX. */
    {
        APP_U64 u64FrameBound;

        if (pCtx->stCfg.u32MaxFrameSize > 0) {
            u64FrameBound = pCtx->stCfg.u32MaxFrameSize;
        } else if (COM_UVC_FMT_YUY2 == pCtx->stCfg.eFormat) {
            u64FrameBound = (APP_U64)pCtx->stCfg.u32Width * pCtx->stCfg.u32Height * 2;
        } else if (COM_UVC_FMT_MJPEG == pCtx->stCfg.eFormat) {
            u64FrameBound = (APP_U64)pCtx->stCfg.u32Width * pCtx->stCfg.u32Height;
        } else {
            u64FrameBound = (APP_U64)pCtx->stCfg.u32Width * pCtx->stCfg.u32Height / 2
                            + COM_UVC_HEADER_SIZE;
        }

        pCtx->stCache.u32MaxSize = (u64FrameBound > COM_UVC_CACHE_SLOT_MAX)
                                   ? COM_UVC_CACHE_SLOT_MAX : (APP_U32)u64FrameBound;
    }

    for (i = 0; i < COM_UVC_IMG_CACHE_CNT; i++) {
        pCtx->stCache.astImg[i].pu8Data = (APP_U8 *)malloc(pCtx->stCache.u32MaxSize);
        if (!pCtx->stCache.astImg[i].pu8Data) {
            APP_LOG_ERR("UVC: cache alloc failed at slot %u", i);
            return APP_ERR_MALLOC_FAILED;
        }
    }
    APP_LOG("UVC: frame cache %u x %u bytes (%u KB total) for chn%d",
            (APP_U32)COM_UVC_IMG_CACHE_CNT, pCtx->stCache.u32MaxSize,
            (APP_U32)((APP_U64)COM_UVC_IMG_CACHE_CNT * pCtx->stCache.u32MaxSize / 1024),
            pCtx->stCfg.s32VeChn);
    return APP_SUCCESS;
}

/**
 * @brief Release each slot's frame buffer in the image cache.
 *
 * @param[in,out] pCtx Channel context; pointer fields are set to NULL after release, so the call is repeatable.
 *
 * @return None.
 *
 * @note Frees memory only and does not reset the read/write indices or counts; the caller must ensure the frame thread has exited,
 *       otherwise it races with com_uvc_cache_put() memcpy on the same memory.
 */
static APP_VOID com_uvc_cache_deinit(COM_UVC_CHN_S *pCtx)
{
    APP_U32 i;

    for (i = 0; i < COM_UVC_IMG_CACHE_CNT; i++) {
        if (pCtx->stCache.astImg[i].pu8Data) {
            free(pCtx->stCache.astImg[i].pu8Data);
            pCtx->stCache.astImg[i].pu8Data = NULL;
        }
    }
}

/**
 * @brief Clear the image cache: reset read/write indices and counts, discarding all cached frames.
 *
 * @param[in,out] pCtx Channel context.
 *
 * @return None.
 *
 * @note Called whenever STREAMON creates new V4L2 buffers, avoiding frames left over from the previous session being fed into
 *       the new stream. Takes stCacheMtx internally, so it can be called concurrently with the frame thread's enqueue/dequeue.
 */
static APP_VOID com_uvc_cache_clear(COM_UVC_CHN_S *pCtx)
{
    pthread_mutex_lock(&pCtx->stCacheMtx);
    pCtx->stCache.u32Head = 0;
    pCtx->stCache.u32Tail = 0;
    pCtx->stCache.u32Count = 0;
    pthread_mutex_unlock(&pCtx->stCacheMtx);
}

/**
 * @brief Insert the APP15 "AXTS" segment (sequence + PTS) before SOS.
 *
 * @return Wrapped length, or 0 when the frame is not a complete JPEG or does
 *         not fit; the caller then forwards it unwrapped.
 */
static APP_U32 com_uvc_mjpeg_wrap(const APP_U8 *pu8Src, APP_U32 u32SrcLen,
                                 APP_U8 *pu8Dst, APP_U32 u32DstCap, APP_U64 u64Pts,
                                 APP_U64 u64StereoPts, APP_U64 *pu64SeqOut)
{
    APP_U32 u32Insert = 2;
    APP_U32 u32DstLen;
    APP_U64 u64Seq;
    APP_U32 i;

    if (NULL == pu8Src || NULL == pu8Dst || u32SrcLen < 4) {
        return 0;
    }
    if (0xFF != pu8Src[0] || 0xD8 != pu8Src[1] ||
        0xFF != pu8Src[u32SrcLen - 2] || 0xD9 != pu8Src[u32SrcLen - 1]) {
        return 0;
    }
    u32DstLen = u32SrcLen + COM_UVC_APP15_INSERT_LEN;
    if (u32DstLen > u32DstCap) {
        return 0;
    }

    /* Insert before SOS (0xFFDA), after the existing header segments. */
    while (u32Insert + 4 <= u32SrcLen && 0xFF == pu8Src[u32Insert]) {
        APP_U8 u8Marker = pu8Src[u32Insert + 1];
        APP_U16 u16SegLen;

        if (0xDA == u8Marker) {
            break;
        }
        if (0xD9 == u8Marker || 0x00 == u8Marker ||
            (u8Marker >= 0xD0 && u8Marker <= 0xD7)) {
            u32Insert += 2;
            continue;
        }
        u16SegLen = (APP_U16)(((APP_U16)pu8Src[u32Insert + 2] << 8) | pu8Src[u32Insert + 3]);
        if (u16SegLen < 2 || u32Insert + 2 + u16SegLen > u32SrcLen) {
            break;
        }
        u32Insert += 2 + u16SegLen;
    }

    (void)memcpy(pu8Dst, pu8Src, u32Insert);
    pu8Dst[u32Insert]     = 0xFF;
    pu8Dst[u32Insert + 1] = COM_UVC_APP15_MARKER;
    pu8Dst[u32Insert + 2] = 0x00;
    pu8Dst[u32Insert + 3] = (APP_U8)(2 + COM_UVC_APP15_PAYLOAD_LEN);
    pu8Dst[u32Insert + 4] = 'A';
    pu8Dst[u32Insert + 5] = 'X';
    pu8Dst[u32Insert + 6] = 'T';
    pu8Dst[u32Insert + 7] = 'S';
    pu8Dst[u32Insert + 8] = COM_UVC_APP15_VER;
    pu8Dst[u32Insert + 9] = 0;
    /* Per channel, so a sequence gap still means a dropped frame. */
    u64Seq = pu64SeqOut ? __atomic_add_fetch(pu64SeqOut, 1, __ATOMIC_RELAXED) : 0;
    for (i = 0; i < 4; i++) {
        pu8Dst[u32Insert + 10 + i] = (APP_U8)(u64Seq >> (i * 8));
    }
    for (i = 0; i < 8; i++) {
        pu8Dst[u32Insert + 14 + i] = (APP_U8)(u64Pts >> (i * 8));
    }
    /* ver=2: capture time of the stereo eye pair (0 when not displayed). */
    for (i = 0; i < 8; i++) {
        pu8Dst[u32Insert + 22 + i] = (APP_U8)(u64StereoPts >> (i * 8));
    }
    (void)memcpy(pu8Dst + u32Insert + COM_UVC_APP15_INSERT_LEN,
                 pu8Src + u32Insert, u32SrcLen - u32Insert);
    return u32DstLen;
}

/**
 * @brief Copy one encoded frame into the image cache ring queue.
 *
 * @param[in,out] pCtx     Channel context.
 * @param[in]     pu8Data  Start address of the encoded frame data.
 * @param[in]     u32Len   Encoded frame length; must not exceed the slot size u32MaxSize.
 * @param[in]     u64Pts   Frame PTS in microseconds, converted to a V4L2 buffer timestamp on dequeue.
 * @param[in]     bIFrame  Whether this is an I frame, for upper-layer/debug key-frame identification.
 *
 * @return APP_SUCCESS on successful enqueue; APP_ERR_INVALID_PARAM when the frame length exceeds the slot limit
 *         and is dropped (logged, but not counted in u64DropCnt).
 *
 * @note When the cache is full the oldest frame is dropped and u64DropCnt is incremented: in preview scenarios new data is more
 *       valuable than old data, and blocking for a free slot only adds latency. Takes stCacheMtx internally, so it can be called directly
 *       from the encode callback; there is no wait other than the lock, so the calling thread is not blocked for long.
 */
static APP_S32 com_uvc_cache_put(COM_UVC_CHN_S *pCtx, const APP_U8 *pu8Data, APP_U32 u32Len,
                                APP_U64 u64Pts, APP_U64 u64StereoPts, APP_BOOL bIFrame)
{
    COM_UVC_CACHE_S *pCache = &pCtx->stCache;
    COM_UVC_IMG_S *pImg;

    /* Drop directly when it does not fit the slot: an out-of-bounds copy would corrupt heap memory of other channels, far more dangerous than dropping one frame. */
    if (u32Len > pCache->u32MaxSize) {
        APP_LOG_ERR("UVC: frame len %u exceeds cache slot size %u, dropped", u32Len, pCache->u32MaxSize);
        return APP_ERR_INVALID_PARAM;
    }

    pthread_mutex_lock(&pCtx->stCacheMtx);
    /* Queue is full: drop the tail (oldest) frame to free a slot for the new frame. */
    if (pCache->u32Count >= COM_UVC_IMG_CACHE_CNT) {
        pCache->u32Tail = (pCache->u32Tail + 1) % COM_UVC_IMG_CACHE_CNT;
        pCache->u32Count--;
        pCache->u64DropCnt++;
    }
    pImg = &pCache->astImg[pCache->u32Head];
    if (COM_UVC_FMT_MJPEG == pCtx->stCfg.eFormat) {
        APP_U32 u32WrappedLen = com_uvc_mjpeg_wrap(pu8Data, u32Len, pImg->pu8Data,
                                                  pCache->u32MaxSize, u64Pts,
                                                  u64StereoPts, &pCtx->u64MjpegSeq);

        if (u32WrappedLen > 0) {
            pImg->u32Len = u32WrappedLen;
        } else {
            (void)memcpy(pImg->pu8Data, pu8Data, u32Len);
            pImg->u32Len = u32Len;
        }
    } else {
        (void)memcpy(pImg->pu8Data, pu8Data, u32Len);
        pImg->u32Len = u32Len;
    }
    pImg->u64Pts = u64Pts;
    pImg->bIFrame = bIFrame;
    pCache->u32Head = (pCache->u32Head + 1) % COM_UVC_IMG_CACHE_CNT;
    pCache->u32Count++;
    pthread_mutex_unlock(&pCtx->stCacheMtx);

    return APP_SUCCESS;
}

/**
 * @brief Peek at the head (oldest) frame without dequeuing it, for the frame thread to copy data.
 *
 * @param[in,out] pCtx Channel context.
 *
 * @return Pointer to the head frame descriptor; NULL when the queue is empty.
 *
 * @note The returned pointer is used after unlocking; if a producer overwrites the same slot meanwhile, new data is read. This
 *       relies on the convention that the frame thread is the only consumer and producers write only empty slots after the head;
 *       com_uvc_cache_pop() must be called as soon as possible after fetching the data to return the slot.
 */
static COM_UVC_IMG_S *com_uvc_cache_peek(COM_UVC_CHN_S *pCtx)
{
    COM_UVC_CACHE_S *pCache = &pCtx->stCache;
    COM_UVC_IMG_S *pImg = NULL;

    pthread_mutex_lock(&pCtx->stCacheMtx);
    if (pCache->u32Count > 0) {
        pImg = &pCache->astImg[pCache->u32Tail];
    }
    pthread_mutex_unlock(&pCtx->stCacheMtx);

    return pImg;
}

/**
 * @brief Copy the oldest cached frame into a caller buffer under the cache lock.
 *
 * @return Copied length; 0 when the cache is empty or the frame does not fit.
 *
 * @note Used at STREAMON to seed the first V4L2 buffers with a complete frame. Copying under the
 *       lock prevents a concurrent producer from tearing the frame (a torn JPEG makes MJPEG hosts
 *       drop the whole preview).
 */
static APP_U32 com_uvc_cache_copy_head(COM_UVC_CHN_S *pCtx, APP_U8 *pu8Dst, APP_U32 u32Cap)
{
    COM_UVC_CACHE_S *pCache = &pCtx->stCache;
    APP_U32 u32Len = 0;

    pthread_mutex_lock(&pCtx->stCacheMtx);
    if (pCache->u32Count > 0) {
        COM_UVC_IMG_S *pImg = &pCache->astImg[pCache->u32Tail];

        if (pImg->u32Len > 0 && pImg->u32Len <= u32Cap) {
            memcpy(pu8Dst, pImg->pu8Data, pImg->u32Len);
            u32Len = pImg->u32Len;
        }
    }
    pthread_mutex_unlock(&pCtx->stCacheMtx);

    return u32Len;
}

/**
 * @brief Pop the head (oldest) frame, returning that slot to producers.
 *
 * @param[in,out] pCtx Channel context.
 *
 * @return None.
 *
 * @note Does nothing when the queue is empty, so it can be used together with the NULL check of com_uvc_cache_peek().
 *       Must be called after the data has been copied into the V4L2 buffer.
 */
static APP_VOID com_uvc_cache_pop(COM_UVC_CHN_S *pCtx)
{
    COM_UVC_CACHE_S *pCache = &pCtx->stCache;

    pthread_mutex_lock(&pCtx->stCacheMtx);
    if (pCache->u32Count > 0) {
        pCache->u32Tail = (pCache->u32Tail + 1) % COM_UVC_IMG_CACHE_CNT;
        pCache->u32Count--;
    }
    pthread_mutex_unlock(&pCtx->stCacheMtx);
}

/*==============================================================================
 * V4L2 device operations
 *============================================================================*/
/**
 * @brief Open the V4L2 output node corresponding to the UVC gadget and validate its capabilities.
 *
 * @param[in,out] pCtx Channel context; on success s32Fd is filled with the device handle.
 *
 * @return APP_SUCCESS when opened and capability validation passes; APP_ERR_INIT_FAILED when the node does not exist,
 *         is not a video output device, or an ioctl fails.
 *
 * @note Opened with O_NONBLOCK so later DQEVENT/DQBUF return EAGAIN immediately when no data is available,
 *       suitable for the two worker threads' poll + short-sleep model. Any failure is treated as 'this channel has no UVC output'
 *       and degraded, not as a fatal error.
 */
static APP_S32 com_uvc_device_open(COM_UVC_CHN_S *pCtx)
{
    struct v4l2_capability stCap;
    APP_S32 s32Fd;

    s32Fd = open(pCtx->stCfg.szDevName, O_RDWR | O_NONBLOCK);
    if (s32Fd < 0) {
        /* The node exists only when the gadget is configured and the host is connected; WAR is enough, and the caller continues running. */
        APP_LOG_WAR("UVC: cannot open %s (%s). Check the USB cable and the "
                    "UVC gadget built by com_uvcg.", pCtx->stCfg.szDevName, strerror(errno));
        return APP_ERR_INIT_FAILED;
    }

    if (ioctl(s32Fd, VIDIOC_QUERYCAP, &stCap) < 0) {
        APP_LOG_WAR("UVC: VIDIOC_QUERYCAP failed on %s (%s)", pCtx->stCfg.szDevName, strerror(errno));
        close(s32Fd);
        return APP_ERR_INIT_FAILED;
    }

    /* Accept only video OUTPUT capability: the gadget writes encoded frames from user space, the opposite direction of capture. */
    if (!(stCap.capabilities & V4L2_CAP_VIDEO_OUTPUT)) {
        APP_LOG_WAR("UVC: %s is not a video output device", pCtx->stCfg.szDevName);
        close(s32Fd);
        return APP_ERR_INIT_FAILED;
    }

    pCtx->s32Fd = s32Fd;
    APP_LOG("UVC: opened %s (card=%s bus=%s)", pCtx->stCfg.szDevName, stCap.card, stCap.bus_info);

    return APP_SUCCESS;
}

/**
 * @brief Set the pixel format and size of the V4L2 output end through VIDIOC_S_FMT.
 *
 * @param[in,out] pCtx Channel context; the format comes from stCfg.eFormat / u32Width / u32Height.
 *
 * @return APP_SUCCESS when the driver accepts the format; APP_ERR_INIT_FAILED when the ioctl fails.
 *
 * @note sizeimage is filled with the estimated upper bound of 'one encoded frame' u64MaxFrameSize rather than the uncompressed
 *       image size: the latter would make the host construct an incorrect media type and be rejected by players. Must be called after the upper layer
 *       has created the VENC channel and determined the output geometry, and before STREAMON.
 */
static APP_S32 com_uvc_video_set_format(COM_UVC_CHN_S *pCtx)
{
    struct v4l2_format stFmt;
    APP_U32 u32Fcc = com_uvc_fmt_to_fourcc(pCtx->stCfg.eFormat);
    APP_S32 s32Ret;

    CLEAR(stFmt);
    stFmt.type                = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    stFmt.fmt.pix.width       = pCtx->stCfg.u32Width;
    stFmt.fmt.pix.height      = pCtx->stCfg.u32Height;
    stFmt.fmt.pix.pixelformat = u32Fcc;
    stFmt.fmt.pix.field       = V4L2_FIELD_NONE;
    /* USERPTR: sizeimage is the payload bound only; the 32-byte AX header lives in the userspace
     * buffer and is included in the QBUF length instead. */
    stFmt.fmt.pix.sizeimage   = (APP_U32)pCtx->u64MaxFrameSize;

    s32Ret = ioctl(pCtx->s32Fd, VIDIOC_S_FMT, &stFmt);
    if (s32Ret < 0) {
        APP_LOG_ERR("UVC: VIDIOC_S_FMT failed (%s)", strerror(errno));
        return APP_ERR_INIT_FAILED;
    }

    APP_LOG("UVC: format set to %s %ux%u", com_uvc_pixfmt_str(u32Fcc),
            pCtx->stCfg.u32Width, pCtx->stCfg.u32Height);
    return APP_SUCCESS;
}

/**
 * @brief Release the userspace buffers used for V4L2 USERPTR queuing.
 *
 * @param[in,out] pCtx Channel context.
 *
 * @return None.
 *
 * @note Only frees our own buffers and does not release kernel-side buffers (that is done by
 *       VIDIOC_REQBUFS count=0), so after STREAMOFF it usually needs to be followed by
 *       com_uvc_video_reqbufs(pCtx, 0). After pStart is set to NULL this function is repeatable.
 */
static APP_VOID com_uvc_video_uninit_buffers(COM_UVC_CHN_S *pCtx)
{
    APP_U32 i;

    for (i = 0; i < pCtx->u32BufCnt; i++) {
        if (pCtx->astBuf[i].pStart) {
            free(pCtx->astBuf[i].pStart);
            pCtx->astBuf[i].pStart = NULL;
            pCtx->astBuf[i].nLength = 0;
        }
    }
    pCtx->u32BufCnt = 0;
}

/**
 * @brief Allocate the userspace buffers and request a V4L2 USERPTR queue.
 *
 * @param[in,out] pCtx     Channel context; on success fills astBuf[] and u32BufCnt.
 * @param[in]     u32BufCnt Desired number of buffers; 0 means release kernel-side buffers.
 *
 * @return APP_SUCCESS when all buffers are allocated and REQBUFS succeeded; APP_ERR_* on failure.
 *
 * @note USERPTR (not MMAP) is used on purpose: with MMAP the kernel derives the vb2 plane length
 *       from S_FMT sizeimage, and this gadget's bulk/isoc encoder computes
 *       (buf->length - bytesused), which went negative and faulted in uvc_video_encode_bulk when
 *       sizeimage carried the extra 32-byte AX header. With USERPTR the userspace length
 *       (payload + 32-byte header) is authoritative, which is the model multi_cam_uvc uses.
 * @note On failure it actively calls com_uvc_video_uninit_buffers() to roll back established buffers,
 *       avoiding leftover allocations. Before reconfiguring the format or calling STREAMON again,
 *       the caller should pass 0 to release, otherwise the driver may return EBUSY.
 */
static APP_S32 com_uvc_video_reqbufs(COM_UVC_CHN_S *pCtx, APP_U32 u32BufCnt)
{
    struct v4l2_requestbuffers stReq;
    APP_U32 i;

    CLEAR(stReq);
    stReq.count  = u32BufCnt;
    stReq.type   = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    stReq.memory = V4L2_MEMORY_USERPTR;

    if (ioctl(pCtx->s32Fd, VIDIOC_REQBUFS, &stReq) < 0) {
        APP_LOG_ERR("UVC: VIDIOC_REQBUFS failed (%s)", strerror(errno));
        return APP_ERR_INIT_FAILED;
    }

    /* The driver may allocate more than requested, and astBuf[] is a fixed-length array, so it must be clamped to the compile-time limit. */
    if (stReq.count > COM_UVC_MAX_BUF_CNT) {
        stReq.count = COM_UVC_MAX_BUF_CNT;
    }
    if (0 == stReq.count) {
        return APP_SUCCESS;
    }

    for (i = 0; i < stReq.count; i++) {
        size_t nLen = (size_t)pCtx->u64MaxFrameSize + COM_UVC_HEADER_SIZE;

        /* Payload lives at +32; the AX header is reserved at the head of every buffer. */
        pCtx->astBuf[i].pStart = malloc(nLen);
        if (!pCtx->astBuf[i].pStart) {
            APP_LOG_ERR("UVC: buffer alloc failed (%zu bytes)", nLen);
            pCtx->u32BufCnt = i;
            com_uvc_video_uninit_buffers(pCtx);
            return APP_ERR_MALLOC_FAILED;
        }
        memset(pCtx->astBuf[i].pStart, 0, nLen);
        pCtx->astBuf[i].nLength = nLen;
    }
    pCtx->u32BufCnt = stReq.count;

    APP_LOG("UVC: %u userptr buffers (%zu bytes each)", pCtx->u32BufCnt, pCtx->astBuf[0].nLength);
    return APP_SUCCESS;
}

/**
 * @brief Start or stop the V4L2 output stream (VIDIOC_STREAMON / VIDIOC_STREAMOFF).
 *
 * @param[in,out] pCtx    Channel context.
 * @param[in]     bEnable APP_TRUE starts the video stream, APP_FALSE stops it.
 *
 * @return None.
 *
 * @note At least one buffer must already be QUEUE'd before the call, otherwise STREAMON fails and the driver state may be
 *       left inconsistent. STREAMOFF failure only logs WAR and continues: the stream may already be stopped, and reporting an error would hide
 *       the subsequent normal release flow. This function does not modify pCtx->bStreaming; the caller maintains it.
 */
static APP_VOID com_uvc_video_stream(COM_UVC_CHN_S *pCtx, APP_BOOL bEnable)
{
    APP_S32 s32Type = V4L2_BUF_TYPE_VIDEO_OUTPUT;

    if (!bEnable) {
        if (ioctl(pCtx->s32Fd, VIDIOC_STREAMOFF, &s32Type) < 0) {
            APP_LOG_WAR("UVC: VIDIOC_STREAMOFF failed (%s)", strerror(errno));
        }
        APP_LOG("UVC: video stream stopped");
        return;
    }

    if (ioctl(pCtx->s32Fd, VIDIOC_STREAMON, &s32Type) < 0) {
        APP_LOG_ERR("UVC: VIDIOC_STREAMON failed (%s)", strerror(errno));
        return;
    }
    APP_LOG("UVC: video stream started");
}

/*==============================================================================
 * UVC control negotiation
 *============================================================================*/
/* The gadget descriptor is fixed by the flex_vision script:
 *   - os08a20 links only framebased/fb1, so H.265 corresponds to format index 1;
 *   - frame indices are assigned in the creation order of create_frame(); see the function below for the mapping.
 * The VENC pipeline is also fixed for each channel, so UVC control replies must land on a combination the encoder can actually
 * produce. Echoing the host request as-is (for example, asking for 1080p on a 4K channel, or using a stale format index)
 * produces corrupted or black video on the host side. */
/**
 * @brief Return the format index corresponding to this channel in the gadget descriptor.
 *
 * @param[in] pCtx Channel context; unused in the current implementation, kept for a consistent interface.
 *
 * @return Always returns 1, i.e. fb1 (H.265) in the descriptor.
 *
 * @note This constant must stay in sync with the descriptor written by com_uvcg.c; after the descriptor changes,
 *       this must be updated too, otherwise PROBE negotiation gives a wrong format index.
 */
static APP_U8 com_uvc_supported_format_index(const COM_UVC_CHN_S *pCtx)
{
    /* The in-process gadget (com_uvcg.c) links exactly one format per function, whose index is 1. */
    return (pCtx->stCfg.u8FormatIndex > 0) ? pCtx->stCfg.u8FormatIndex : 1;
}

/**
 * @brief Match the channel resolution to a frame index in the gadget descriptor.
 *
 * @param[in] pCtx Channel context; reads stCfg.u32Width / u32Height.
 *
 * @return The corresponding frame index (1~6); unrecognized resolutions fall back to 1 (4K).
 *
 * @note The index order is determined by the creation order of create_frame(): 1=3840x2160, 2=1920x1080,
 *       3=1280x720, 4=960x540, 5=640x360, 6=1920x540 (grid channel). New resolutions
 *       must first be added as frames in the descriptor, then mapped here.
 */
static APP_U8 com_uvc_supported_frame_index(const COM_UVC_CHN_S *pCtx)
{
    (void)pCtx;
    /* The in-process gadget exposes exactly one frame per format, so the index is always 1. */
    return 1;
}

/**
 * @brief Convert the actual VENC output frame rate into the UVC dwFrameInterval.
 *
 * @param[in] pCtx Channel context; reads stCfg.u32Fps.
 *
 * @return Frame interval in units of 100ns; returns the default COM_UVC_DEFAULT_INTERVAL when u32Fps is 0.
 *
 * @note In the UVC specification dwFrameInterval is in 100ns units, so it is converted as 10000000/fps; integer
 *       division rounds down, so the actual frame rate may be slightly higher than configured, which is an acceptable approximation.
 */
static APP_U32 com_uvc_supported_interval(const COM_UVC_CHN_S *pCtx)
{
    const APP_U32 fps = pCtx->stCfg.u32Fps;

    return (fps > 0) ? (10000000U / fps) : COM_UVC_DEFAULT_INTERVAL;
}

/**
 * @brief Fill a uvc_streaming_control structure with this channel's fixed geometry/format/frame rate.
 *
 * @param[in]     pCtx  Channel context, providing size, frame rate, transfer mode, and maximum frame length.
 * @param[in,out] pCtrl Control block to fill; on input the host's bFormatIndex/bFrameIndex/
 *                      dwFrameInterval request values are kept, and the output is fully rewritten.
 *
 * @return None.
 *
 * @note Used in three scenarios: constructing initial stProbe/stCommit values at initialization, refreshing according to USB speed
 *       at CONNECT, and constructing GET_MIN/GET_MAX/GET_DEF replies during SETUP. Does not modify
 *       pCtx->bStreaming and does not touch V4L2 state.
 * @note When host request values differ from this channel's supported values, only a log warning is emitted (at most 10), without forcing
 *       a rewrite: an early implementation forced a rewrite, which made the host abandon sending COMMIT after GET_CUR PROBE.
 */
static APP_VOID com_uvc_fill_streaming_control(COM_UVC_CHN_S *pCtx, struct uvc_streaming_control *pCtrl)
{
    /* Echo the host's PROBE/COMMIT selection (an already verified behavior). The VENC geometry is fixed, but under
     * a single-format gadget the host can only see matching resolutions/encodings, so echoing lets negotiation be accepted.
     * Mismatches are logged as warnings below rather than silently rewritten (a rewrite makes the host stop negotiating after GET_CUR PROBE
     * and never send COMMIT). */
    const APP_U8  u8ReqFormat = pCtrl->bFormatIndex;
    const APP_U8  u8ReqFrame  = pCtrl->bFrameIndex;
    const APP_U32 u32ReqIntv  = pCtrl->dwFrameInterval;
    const APP_U8  u8SupportedFormat = com_uvc_supported_format_index(pCtx);
    const APP_U8  u8SupportedFrame  = com_uvc_supported_frame_index(pCtx);
    const APP_U32 u32SupportedIntv  = com_uvc_supported_interval(pCtx);

    if (u8ReqFormat != u8SupportedFormat || u8ReqFrame != u8SupportedFrame ||
        (u32ReqIntv != 0 && u32ReqIntv != u32SupportedIntv)) {
        /* Rate-limited logging: the host may probe repeatedly during enumeration; avoid flooding other logs. */
        static APP_U32 s_u32MismatchLog = 0;
        if (s_u32MismatchLog < 10) {
            APP_LOG_WAR("UVC: host asks fmt=%u frame=%u interval=%u, channel supports "
                        "fmt=%u frame=%u interval=%u (chn=%d)",
                        u8ReqFormat, u8ReqFrame, u32ReqIntv,
                        u8SupportedFormat, u8SupportedFrame, u32SupportedIntv,
                        pCtx->stCfg.s32VeChn);
            s_u32MismatchLog++;
        }
    }

    memset(pCtrl, 0, sizeof(*pCtrl));

    pCtrl->bmHint                = 1;
    pCtrl->bFormatIndex          = (u8ReqFormat > 0) ? u8ReqFormat : u8SupportedFormat;
    pCtrl->bFrameIndex           = (u8ReqFrame  > 0) ? u8ReqFrame  : u8SupportedFrame;
    pCtrl->dwFrameInterval       = (u32ReqIntv  > 0) ? u32ReqIntv  : u32SupportedIntv;
    pCtrl->dwMaxVideoFrameSize   = (APP_U32)pCtx->u64MaxFrameSize;
    pCtrl->dwClockFrequency      = 48000000;

    if (pCtx->stCfg.u32MaxPayload > 0) {
        /* Explicit payload boundary: the depth YUY2 channel uses 2048 exactly like the reference sample. */
        pCtrl->dwMaxPayloadTransferSize = pCtx->stCfg.u32MaxPayload;
    } else if (pCtx->stCfg.bBulk) {
        /* Following the reference sample: payload_size = frame size - HEADER_SIZE. If it were exactly equal to
         * dwMaxVideoFrameSize, the host would reject PROBE (and thus never send COMMIT). */
        pCtrl->dwMaxPayloadTransferSize =
            ((APP_U32)pCtx->u64MaxFrameSize > COM_UVC_HEADER_SIZE)
                ? (APP_U32)(pCtx->u64MaxFrameSize - COM_UVC_HEADER_SIZE)
                : (APP_U32)pCtx->u64MaxFrameSize;
    } else {
        pCtrl->dwMaxPayloadTransferSize = pCtx->u32MaxPkt * (pCtx->u32Mult + 1) * (pCtx->u32Burst + 1);
    }

    pCtrl->bmFramingInfo   = 3;
    pCtrl->bPreferedVersion = 1;
    pCtrl->bMinVersion      = 1;
    pCtrl->bMaxVersion      = 1;
}

/**
 * @brief Handle USB standard (STANDARD) control requests.
 *
 * @param[in]  pReq  Host control request; unused in the current implementation.
 * @param[out] pResp Response data; unused in the current implementation.
 *
 * @return None.
 *
 * @note Currently a placeholder: standard requests (GET_DESCRIPTOR/SET_CONFIGURATION, etc.) are already handled by the kernel
 *       gadget and configfs descriptors, so user space need not handle them. The function is kept so that the
 *       SETUP dispatch table is structurally complete and logic can be added directly later if needed.
 */
static APP_VOID com_uvc_events_process_standard(struct usb_ctrlrequest *pReq, struct uvc_request_data *pResp)
{
    (void)pReq;
    (void)pResp;
}

/**
 * Control Unit handling policy: implement only the minimal set required for the host to enumerate the device and read/write
 * standard control items - SET_CUR records the selector and echoes the length; GET_CUR/GET_MIN/GET_MAX/GET_DEF/GET_RES
 * return fixed-length zeros; GET_LEN returns the real byte count for that selector; GET_INFO declares GET/SET support.
 * These 'fake' control items are enough for the host to establish and maintain the video stream; the actual control semantics have no effect.
 */
/**
 * @brief Return the byte count required by UVC 1.5 for a control selector.
 *
 * @param[in] u8Entity Entity ID (high byte of wIndex in bRequest); 1 is the Camera Terminal.
 * @param[in] u8Cs     Control selector (high byte of wValue in bRequest), such as 0x04 absolute exposure time.
 *
 * @return Control data length for that selector (1/2/4/8 bytes).
 *
 * @note GET_LEN must report the real selector width. Replying 2 for every Camera
 *       Terminal control (for example exposure is 4 bytes) makes the host abort
 *       negotiation and can hang the dwc3 gadget when the device is closed.
 * @note Windows also probes PU/EU (entities 2/6) with two-byte controls; report 2
 *       outside the Camera Terminal or the depth VS PROBE/COMMIT never starts.
 */
static APP_U16 com_uvc_ct_control_len(APP_U8 u8Entity, APP_U8 u8Cs)
{
    /* Only the Camera Terminal has selector-specific widths; PU/EU controls are two-byte values. */
    if (1 != u8Entity) {
        return 2;
    }

    switch (u8Cs) {
    case 0x04:  /* CT_EXPOSURE_TIME_ABSOLUTE absolute exposure time */
    case 0x05:  /* CT_EXPOSURE_TIME_RELATIVE relative exposure time */
        return 4;
    case 0x06:  /* CT_FOCUS_ABSOLUTE absolute focus */
    case 0x09:  /* CT_ZOOM_ABSOLUTE  absolute zoom */
    case 0x0D:  /* CT_ROLL_ABSOLUTE  absolute roll */
        return 2;
    case 0x0B:  /* CT_PANTILT_ABSOLUTE absolute pan/tilt position */
        return 8;
    default:    /* Controls such as scan mode/AE mode/autofocus are single-byte */
        return 1;
    }
}

/**
 * @brief Handle class control requests sent to a control interface (interface 0/2/...).
 *
 * @param[in,out] pCtx   Channel context; SET_CUR records the current control selector.
 * @param[in]     u8Entity Entity ID (high byte of wIndex), selecting Camera/Processing/Extension Unit.
 * @param[in]     u8Req  Request code bRequest (UVC_SET_CUR / GET_CUR / GET_LEN / GET_INFO, etc.).
 * @param[in]     u8Cs   Control selector (high byte of wValue), such as CT_EXPOSURE_TIME_ABSOLUTE.
 * @param[in]     u16Len Data length wLength declared by the host.
 * @param[out]    pResp  Response buffer; on success it is submitted uniformly by the caller via UVCIOC_SEND_RESPONSE.
 *
 * @return None.
 *
 * @note Called by the uvc_event thread in the UVC_EVENT_SETUP event, in a normal thread context, so memory operations are allowed
 *       but long blocking should be avoided, otherwise replies to subsequent control requests are delayed.
 * @note The value of pResp->length must match the host wLength (see each branch); a length mismatch makes
 *       the host uvcvideo driver treat it as a protocol error.
 * @note Control values are neither parsed nor stored here; this is a 'fake control' implementation that only keeps enumeration and negotiation working.
 */
static APP_VOID com_uvc_events_process_control(COM_UVC_CHN_S *pCtx, APP_U8 u8Entity, APP_U8 u8Req,
                                              APP_U8 u8Cs, APP_U16 u16Len,
                                              struct uvc_request_data *pResp)
{
    switch (u8Req) {
    case UVC_SET_CUR:
        /* Record the selector so the subsequent UVC_EVENT_DATA can tell which control block the data belongs to. */
        pCtx->s32Control = u8Cs;
        pResp->length = u16Len;
        break;

    case UVC_GET_CUR:
    case UVC_GET_MIN:
    case UVC_GET_MAX:
    case UVC_GET_DEF:
    case UVC_GET_RES:
        /* Reply strictly with the byte count requested by the host. Camera terminal controls such as CT_EXPOSURE_TIME_ABSOLUTE are
         * 4-byte values; replying only 1 byte breaks the control transfer length contract: the host uvcvideo driver then rejects
         * the device, no more VS PROBE/COMMIT is sent, and the preview stays black (syslog shows
         * 'dwc3: timed out waiting for SETUP phase'). The value returned here is a fake all-zero value. */
        memset(pResp->data, 0, sizeof(pResp->data));
        if (0 == u16Len) {
            pResp->length = 1;
        } else {
            pResp->length = (u16Len > sizeof(pResp->data)) ? (APP_S32)sizeof(pResp->data) : (APP_S32)u16Len;
        }
        break;

    case UVC_GET_LEN:
    {
        /* Report the real width of this control selector (see com_uvc_ct_control_len), written little-endian. */
        APP_U16 u16Size = com_uvc_ct_control_len(u8Entity, u8Cs);

        pResp->data[0] = (APP_U8)(u16Size & 0xFF);
        pResp->data[1] = (APP_U8)((u16Size >> 8) & 0xFF);
        pResp->length  = 2;
        break;
    }

    case UVC_GET_INFO:
        pResp->data[0] = 0x03;   /* bit0=GET supported, bit1=SET supported */
        pResp->length  = 1;
        break;

    default:
        break;
    }
}

/**
 * @brief Handle class requests sent to the video streaming interface (interface 1/3/...), i.e. PROBE/COMMIT negotiation.
 *
 * @param[in,out] pCtx   Channel context; SET_CUR records whether this is PROBE or COMMIT.
 * @param[in]     u8Req  Request code bRequest.
 * @param[in]     u8Cs   Control selector; only UVC_VS_PROBE_CONTROL / UVC_VS_COMMIT_CONTROL are valid.
 * @param[in]     u16Len Data length wLength declared by the host.
 * @param[out]    pResp  Response buffer, interpreted as struct uvc_streaming_control.
 *
 * @return None.
 *
 * @note Called by the uvc_event thread in UVC_EVENT_SETUP; the actual negotiation result is stored into stProbe/stCommit
 *       by com_uvc_events_process_data() in the subsequent UVC_EVENT_DATA event.
 * @note When the length is less than 34 bytes, pResp->length = -EL2HLT makes the kernel STALL the request, which is
 *       the key means of avoiding EP0 babble.
 */
static APP_VOID com_uvc_events_process_streaming(COM_UVC_CHN_S *pCtx, APP_U8 u8Req, APP_U8 u8Cs,
                                                APP_U16 u16Len, struct uvc_request_data *pResp)
{
    struct uvc_streaming_control *pCtrl;

    /* Handle only the probe/commit selectors; static descriptor requests such as VS_FORMAT/VS_FRAME are satisfied directly by descriptors. */
    if (u8Cs != UVC_VS_PROBE_CONTROL && u8Cs != UVC_VS_COMMIT_CONTROL) {
        return;
    }

    /* The 60-byte data area of pResp is enough for the 34-byte streaming control structure, so it is reused as the response buffer. */
    pCtrl = (struct uvc_streaming_control *)&pResp->data;
    pResp->length = sizeof(*pCtrl);

    switch (u8Req) {
    case UVC_SET_CUR:
        pCtx->s32Control = u8Cs;
        pResp->length = 34;   /* SET_CUR has no response data; only declares the length of the subsequent DATA event */
        break;

    case UVC_GET_CUR:
    case UVC_GET_MIN:
    case UVC_GET_MAX:
    case UVC_GET_DEF:
    case UVC_GET_RES:
        /* A streaming control block shorter than 34 bytes is an invalid parameter. Still replying 34 bytes to a 1-byte GET_CUR causes
         * overlong/short packets on EP0 (dwc3 prints 'No resource for ep0out' /
         * dwc3_ep0_stall_and_restart), hangs the gadget, stops the host from submitting, and blacks out the preview.
         * Therefore STALL is issued actively here. */
        if (u16Len < sizeof(*pCtrl)) {
            /* Rate-limited logging: malformed requests may arrive continuously; avoid flooding. */
            static APP_U32 s_u32ShortLog = 0;
            if (s_u32ShortLog < 10) {
                APP_LOG_WAR("UVC: VS req=0x%02x cs=%u len=%u < %u, STALL",
                            u8Req, u8Cs, u16Len, (APP_U32)sizeof(*pCtrl));
                s_u32ShortLog++;
            }
            pResp->length = -EL2HLT;   /* A negative length requests the kernel to STALL this control transfer */
            break;
        }
        /* GET_CUR echoes the negotiation result stored by the latest SET_CUR; GET_RES means frame interval resolution,
         * all zeros meaning continuously variable; GET_MIN/MAX/DEF are generated on the fly from this channel's fixed parameters. */
        if (UVC_GET_CUR == u8Req) {
            if (u8Cs == UVC_VS_PROBE_CONTROL) {
                memcpy(pCtrl, &pCtx->stProbe, sizeof(*pCtrl));
            } else {
                memcpy(pCtrl, &pCtx->stCommit, sizeof(*pCtrl));
            }
        } else if (UVC_GET_RES == u8Req) {
            memset(pCtrl, 0, sizeof(*pCtrl));
        } else {
            com_uvc_fill_streaming_control(pCtx, pCtrl);
        }
        break;

    case UVC_GET_LEN:
        /* The streaming control structure is fixed at 34 bytes; 0x22 is its little-endian low/high byte. */
        pResp->data[0] = 0x00;
        pResp->data[1] = 0x22;
        pResp->length  = (u16Len >= 2) ? 2 : (APP_S32)u16Len;
        break;

    case UVC_GET_INFO:
        /* bit0/bit1: the selector supports GET and SET; no data is returned when the host wLength is less than 1. */
        pResp->data[0] = 0x03;
        pResp->length  = (u16Len >= 1) ? 1 : 0;
        break;

    default:
        break;
    }
}

/**
 * @brief Dispatch a class request to the control unit handler or video streaming handler according to the interface number.
 *
 * @param[in,out] pCtx  Channel context, passed through to the control/streaming handlers.
 * @param[in]     pReq  Host control request, using bRequestType / wIndex / wValue / wLength.
 * @param[out]    pResp Response buffer, filled by the downstream handler.
 *
 * @return None.
 *
 * @note Called by the uvc_event thread in UVC_EVENT_SETUP. Handles only requests whose recipient is an interface;
 *       class requests to endpoint/device recipients are ignored directly.
 * @note Each UVC function of a composite gadget occupies a pair of interfaces (even=control, odd=streaming), so routing
 *       is by the parity of the low byte of wIndex instead of hardcoding 0/1.
 */
static APP_VOID com_uvc_events_process_class(COM_UVC_CHN_S *pCtx, struct usb_ctrlrequest *pReq,
                                            struct uvc_request_data *pResp)
{
    /* Only interface-level class requests matter (all control items of this module are attached to some interface). */
    if ((pReq->bRequestType & USB_RECIP_MASK) != USB_RECIP_INTERFACE) {
        return;
    }

    /* Rate-limited diagnostics: print the first 200 requests one by one to confirm correct routing. */
    {
        static APP_U32 s_u32ClassLog = 0;
        if (s_u32ClassLog < 200) {
            APP_LOG("UVC: class if=%u entity=%u req=0x%02x cs=0x%02x len=%u",
                    pReq->wIndex & 0xff, pReq->wIndex >> 8, pReq->bRequest,
                    pReq->wValue >> 8, pReq->wLength);
            s_u32ClassLog++;
        }
    }

    /* A composite device assigns a pair of interfaces to each UVC function:
     *   function 0: interface 0 = control interface, 1 = streaming interface
     *   function 1: interface 2 = control interface, 3 = streaming interface
     *   ...
     * An earlier implementation handled only 0/1, so control interface requests of the second camera were silently dropped (STALL),
     * the host never reached its VS PROBE/COMMIT, and neither camera could open. Hence parity routing. */
    {
        const APP_U8 u8Intf = (APP_U8)(pReq->wIndex & 0xff);

        /* Interface numbers beyond the number of registered UVC functions are outside this module's scope. */
        if (u8Intf >= (2 * COM_UVC_MAX_CHN)) {
            return;
        }
        if (0 == (u8Intf & 1)) {
            /* Even interface: control requests; wIndex high byte selects the entity. */
            com_uvc_events_process_control(pCtx, (APP_U8)(pReq->wIndex >> 8), pReq->bRequest,
                                           pReq->wValue >> 8, pReq->wLength, pResp);
        } else {
            /* Odd interface: video streaming interface requests (PROBE/COMMIT, etc.); the selector is the high byte of wValue. */
            com_uvc_events_process_streaming(pCtx, pReq->bRequest, pReq->wValue >> 8,
                                             pReq->wLength, pResp);
        }
    }
}

/**
 * @brief Handle one UVC_EVENT_SETUP: dispatch by request type to the standard or class request handler.
 *
 * @param[in,out] pCtx  Channel context; s32Control is cleared on entry so an unfinished control selector
 *                      from the previous request does not affect the landing point of this DATA event.
 * @param[in]     pReq  Host control request.
 * @param[out]    pResp Response buffer.
 *
 * @return None.
 *
 * @note Called by the uvc_event thread when UVC_EVENT_SETUP is received. The SETUP stage only prepares the response;
 *       the actual response is submitted uniformly at the end of com_uvc_events_process() via UVCIOC_SEND_RESPONSE.
 */
static APP_VOID com_uvc_events_process_setup(COM_UVC_CHN_S *pCtx, struct usb_ctrlrequest *pReq,
                                            struct uvc_request_data *pResp)
{
    pCtx->s32Control = 0;

    /* Dispatch by the type field of bRequestType: standard requests are not handled by this layer, and vendor requests are always ignored. */
    switch (pReq->bRequestType & USB_TYPE_MASK) {
    case USB_TYPE_STANDARD:
        com_uvc_events_process_standard(pReq, pResp);
        break;
    case USB_TYPE_CLASS:
        com_uvc_events_process_class(pCtx, pReq, pResp);
        break;
    default:
        break;
    }
}

/**
 * @brief Handle UVC_EVENT_DATA: save the streaming parameters submitted by the host PROBE/COMMIT and generate a response.
 *
 * @param[in,out] pCtx  Channel context; the negotiation result is written to stProbe or stCommit.
 * @param[in,out] pData Event data block: on input the uvc_streaming_control submitted by the host,
 *                      on output rewritten as the negotiation result to return to the host, with length updated.
 *
 * @return Always returns 0; control data that is not PROBE/COMMIT is ignored.
 *
 * @note Called by the uvc_event thread in the UVC_EVENT_DATA event. If s32Control is not
 *       PROBE/COMMIT, the DATA belongs to the control unit (such as a SET_CUR exposure value) and is returned directly
 *       because this module does not store control values.
 * @note In bulk mode this function starts the V4L2 output stream directly on COMMIT (the kernel does not generate
 *       UVC_EVENT_STREAMON), so side effects include V4L2 state switching and updating bStreaming;
 *       the frame thread sees the flag change immediately.
 */
static APP_S32 com_uvc_events_process_data(COM_UVC_CHN_S *pCtx, struct uvc_request_data *pData)
{
    struct uvc_streaming_control *pTarget;
    struct uvc_streaming_control *pCtrl = (struct uvc_streaming_control *)&pData->data;

    /* Data that is not streaming negotiation (control unit SET_CUR values) need not be saved and is dropped directly. */
    if (pCtx->s32Control != UVC_VS_PROBE_CONTROL && pCtx->s32Control != UVC_VS_COMMIT_CONTROL) {
        return 0;
    }

    /* PROBE is a trial result and COMMIT is the configuration finally adopted by the host; both are stored separately for GET_CUR echo. */
    pTarget = (pCtx->s32Control == UVC_VS_PROBE_CONTROL) ? &pCtx->stProbe : &pCtx->stCommit;

    /* Rate-limited printing of host requests, to distinguish 'the event never arrived' from 'it arrived with wrong parameters'. */
    {
        static APP_U32 s_u32ReqLog = 0;
        if (s_u32ReqLog < 40) {
            APP_LOG("UVC: req %s fmt=%u frame=%u interval=%u maxFrame=%u maxPayload=%u hint=%u len=%d",
                    (pCtx->s32Control == UVC_VS_PROBE_CONTROL) ? "PROBE" : "COMMIT",
                    pCtrl->bFormatIndex, pCtrl->bFrameIndex, pCtrl->dwFrameInterval,
                    pCtrl->dwMaxVideoFrameSize, pCtrl->dwMaxPayloadTransferSize,
                    pCtrl->bmHint, pData->length);
            s_u32ReqLog++;
        }
    }

    memcpy(pTarget, pCtrl, pData->length);

    /* Keep this channel's fixed geometry and format, adopting only the frame interval selected by the host. */
    if (pTarget->dwFrameInterval > 0) {
        pCtrl->dwFrameInterval = pTarget->dwFrameInterval;
    }
    com_uvc_fill_streaming_control(pCtx, pTarget);

    /* Return the negotiated control block as the RESPONSE payload: without this step the host receives no PROBE/COMMIT
     * reply, keeps resending requests, never starts streaming, and the UVC preview stays black. */
    memcpy(pData->data, pTarget, sizeof(struct uvc_streaming_control));
    pData->length = sizeof(struct uvc_streaming_control);

    APP_LOG("UVC: reply %s fmt=%u frame=%u interval=%u maxFrame=%u maxPayload=%u len=%d",
            (pCtx->s32Control == UVC_VS_PROBE_CONTROL) ? "PROBE" : "COMMIT",
            pTarget->bFormatIndex, pTarget->bFrameIndex, pTarget->dwFrameInterval,
            pTarget->dwMaxVideoFrameSize, pTarget->dwMaxPayloadTransferSize, pData->length);

    /* bulk mode: the kernel gadget does not raise UVC_EVENT_STREAMON after VS_COMMIT (bulk has no
     * alternate setting switch), so user space must start the V4L2 output stream itself. See msp/sample/uvc's
     * uvc_events_process_data() -> uvc_handle_streamon_event() handling of UVC_VS_COMMIT_CONTROL.
     * Without this part, the host completes PROBE/COMMIT and waits forever: the preview is black and every encoded frame
     * is dropped as 'host not streaming'. */
    if (UVC_VS_COMMIT_CONTROL == pCtx->s32Control && pCtx->stCfg.bStartOnCommit) {
        /* On a repeated COMMIT (host changed parameters or reconnected), stop the stream and release
         * old buffers completely, then rebuild. Start/stop is serialized with the frame thread's
         * idle watchdog through stIoctlMtx. */
        {
            APP_S32 s32StartRet;

            pthread_mutex_lock(&pCtx->stIoctlMtx);
            /* Only a stream that is not running needs the stop+rebuild dance. If it is still
             * running (host closed the preview without tearing the endpoint down), resume it:
             * rebuilding here makes the kernel dequeue every in-flight bulk request, whose
             * completions reschedule uvcg_video_pump after its requests are freed -> panic. */
            if (!pCtx->bStreamStarted) {
                com_uvc_stop_stream_locked(pCtx);
            }
            s32StartRet = com_uvc_start_stream_locked(pCtx);
            pthread_mutex_unlock(&pCtx->stIoctlMtx);

            if (APP_SUCCESS == s32StartRet) {
                APP_LOG("UVC: COMMIT -> stream started (bulk), bStreaming=1");
            } else {
                APP_LOG_ERR("UVC: COMMIT -> stream start failed");
            }
        }
    }

    return 0;
}

/**
 * @brief Handle one STREAMON: request buffers, queue them all, and start the V4L2 video stream.
 *
 * @param[in,out] pCtx Channel context; u32BufCnt / bStreaming are updated on success.
 *
 * @return APP_SUCCESS when buffers are queued and STREAMON succeeds; APP_ERR_INIT_FAILED when
 *         REQBUFS or QBUF fails.
 *
 * @note Buffers from the previous round are released with count=0 first, avoiding the driver returning EBUSY when STREAMON is called again
 *       or continuing to use old buffers. The image cache is also cleared to prevent old frames from the previous session being pushed into the new stream.
 * @note If QBUF fails it returns directly; requested buffers are released by the caller's stop/de-init path.
 */
/**
 * @brief Stop the V4L2 stream and release all buffers.
 *
 * @note The caller MUST hold stIoctlMtx. Serializing start/stop is what prevents the frame
 *       thread's idle watchdog and the event thread's COMMIT handling from fighting over
 *       REQBUFS/STREAMON when the user closes and immediately reopens the preview.
 */
static APP_VOID com_uvc_stop_stream_locked(COM_UVC_CHN_S *pCtx)
{
    /* bStreaming means "host is consuming", which can be false while the V4L2 stream is still
     * running (we deliberately keep it alive across preview close/reopen). The stream must be
     * stopped whenever it was started, otherwise REQBUFS(0) returns EBUSY. */
    if (pCtx->bStreamStarted || pCtx->bStreaming) {
        com_uvc_video_stream(pCtx, APP_FALSE);
    }
    com_uvc_video_uninit_buffers(pCtx);
    com_uvc_video_reqbufs(pCtx, 0);
    pCtx->bStreaming = APP_FALSE;
    pCtx->bStreamStarted = APP_FALSE;
    if (com_uvc_is_encoded(&pCtx->stCfg)) {
        pCtx->bWaitKeyFrame = APP_TRUE;
    }
}

/**
 * @brief Request buffers, queue the initial placeholders and start the V4L2 stream.
 *
 * @note The caller MUST hold stIoctlMtx.
 * @note If the V4L2 stream is already running (host closed and reopened the preview), only the
 *       cached frames are dropped and feeding resumes. Tearing the stream down in that situation
 *       makes the kernel dequeue all in-flight bulk requests, and their completion callbacks
 *       reschedule uvcg_video_pump after its requests were freed -> kernel panic.
 */
static APP_S32 com_uvc_start_stream_locked(COM_UVC_CHN_S *pCtx)
{
    struct v4l2_buffer stBuf;
    APP_U32 i;
    APP_U32 u32BufCnt = (pCtx->stCfg.u32BufCnt > 0) ? pCtx->stCfg.u32BufCnt : COM_UVC_DEFAULT_BUF_CNT;

    if (pCtx->bStreamStarted) {
        com_uvc_cache_clear(pCtx);
        pCtx->bStreaming = APP_TRUE;
        if (com_uvc_is_encoded(&pCtx->stCfg)) {
            pCtx->bWaitKeyFrame = APP_TRUE;
        }
        APP_LOG("UVC: resume existing stream, chn=%d", pCtx->stCfg.s32VeChn);
        return APP_SUCCESS;
    }

    com_uvc_video_reqbufs(pCtx, 0);

    if (com_uvc_video_reqbufs(pCtx, u32BufCnt) != APP_SUCCESS) {
        return APP_ERR_INIT_FAILED;
    }

    /* Seed the first buffers with the most recent real frame when one is already cached (MJPEG keeps
     * the cache warm while nobody is streaming), so the very first payload a host receives is a
     * decodable JPEG.
     * When the cache is empty - always the case for H.26x, whose frames are never cached before the
     * host starts - keep the AX "duplicate" placeholder (MAGIC + FILTER_ON). Queueing bytesused = 0
     * here makes videobuf2 log "use of bytesused == 0 is deprecated" and, more importantly, the H.264
     * host gives up right after the first empty payload, so the preview never starts. */
    {
        for (i = 0; i < pCtx->u32BufCnt; i++) {
            APP_U8 *pStart = (APP_U8 *)pCtx->astBuf[i].pStart;
            APP_U32 u32SeedLen;

            CLEAR(stBuf);
            stBuf.type    = V4L2_BUF_TYPE_VIDEO_OUTPUT;
            stBuf.memory  = V4L2_MEMORY_USERPTR;
            stBuf.index   = i;
            stBuf.m.userptr = (unsigned long)pStart;
            stBuf.length  = (APP_U32)pCtx->astBuf[i].nLength;

            u32SeedLen = com_uvc_cache_copy_head(pCtx, pStart + COM_UVC_HEADER_SIZE,
                                                 (APP_U32)pCtx->u64MaxFrameSize);
            if (u32SeedLen > 0) {
                pStart[0] = COM_UVC_MAGIC_NUMBER;
                pStart[1] = COM_UVC_FILTER_OFF;
                stBuf.bytesused = u32SeedLen;
            } else {
                pStart[0] = COM_UVC_MAGIC_NUMBER;
                pStart[1] = COM_UVC_FILTER_ON;
                stBuf.bytesused = COM_UVC_PAYLOAD_HDR_LEN;
            }

            if (ioctl(pCtx->s32Fd, VIDIOC_QBUF, &stBuf) < 0) {
                APP_LOG_ERR("UVC: initial VIDIOC_QBUF failed (%s)", strerror(errno));
                return APP_ERR_INIT_FAILED;
            }
        }
    }
    com_uvc_cache_clear(pCtx);

    com_uvc_video_stream(pCtx, APP_TRUE);
    pCtx->bStreaming = APP_TRUE;
    pCtx->bStreamStarted = APP_TRUE;
    if (com_uvc_is_encoded(&pCtx->stCfg)) {
        pCtx->bWaitKeyFrame = APP_TRUE;
    }

    return APP_SUCCESS;
}

/**
 * @brief handle_streamon wrapper used by the STREAMON event path (takes stIoctlMtx).
 */
static APP_S32 com_uvc_handle_streamon(COM_UVC_CHN_S *pCtx)
{
    APP_S32 s32Ret;

    pthread_mutex_lock(&pCtx->stIoctlMtx);
    s32Ret = com_uvc_start_stream_locked(pCtx);
    pthread_mutex_unlock(&pCtx->stIoctlMtx);
    return s32Ret;
}

/**
 * @brief Fetch and handle one UVC gadget event from V4L2, sending a response to the host when necessary.
 *
 * @param[in,out] pCtx Channel context.
 *
 * @return APP_SUCCESS when the event is fully handled; COM_UVC_NO_EVENT when there is currently no pending event
 *         (not an error); APP_ERR_INIT_FAILED when DQEVENT or SEND_RESPONSE fails.
 *
 * @note Called repeatedly by the uvc_event thread; it may also be called synchronously once before de-init to clear pending control
 *       requests. The function uses non-blocking ioctls and does not block the calling thread for long.
 * @note The return value COM_UVC_NO_EVENT is a positive number (1); the caller must check it before checking
 *       'is it equal to APP_SUCCESS', otherwise an empty queue is mistaken for ordinary success.
 */
static APP_S32 com_uvc_events_process(COM_UVC_CHN_S *pCtx)
{
    struct v4l2_event stEvent;
    struct uvc_event *pUvcEvent = (struct uvc_event *)&stEvent.u.data;
    struct uvc_request_data stResp;
    APP_S32 s32Ret;

    s32Ret = ioctl(pCtx->s32Fd, VIDIOC_DQEVENT, &stEvent);
    if (s32Ret < 0) {
        /* Diagnostic: count every failure. An early implementation merged consecutive failures with the same errno into one log,
         * hiding a persistent DQEVENT failure - 'printed 3 times' does not mean 'failed 3 times'. */
        static APP_U64 s_u64DqErr    = 0;
        static APP_S32 s32LastErrno  = 0;

        /* Event queue empty: VIDIOC_DQEVENT reports ENOENT (or EAGAIN in non-blocking mode).
         * This is not a device failure; there is just temporarily no event to handle. */
        if (ENOENT == errno || EAGAIN == errno) {
            return COM_UVC_NO_EVENT;
        }

        s_u64DqErr++;
        /* Print the first 5 times, whenever errno changes, and every 200 times, balancing observability and log volume. */
        if (s_u64DqErr <= 5 || s32LastErrno != errno || 0 == (s_u64DqErr % 200)) {
            APP_LOG_ERR("UVC: VIDIOC_DQEVENT failed #%llu (%s)",
                        (unsigned long long)s_u64DqErr, strerror(errno));
        }
        s32LastErrno = errno;
        return APP_ERR_INIT_FAILED;
    }

    {
        /* Diagnostic: record every event received, to distinguish 'no event at all' from 'the event arrived but our
         * probe/commit reply is wrong'. */
        static APP_U64 s_u64Evt = 0;

        s_u64Evt++;
        if (s_u64Evt <= 40) {
            APP_LOG("UVC: event #%llu type=0x%x (SETUP=%d DATA=%d STREAMON=%d STREAMOFF=%d CONNECT=%d)",
                    (unsigned long long)s_u64Evt, stEvent.type,
                    (APP_S32)UVC_EVENT_SETUP, (APP_S32)UVC_EVENT_DATA,
                    (APP_S32)UVC_EVENT_STREAMON, (APP_S32)UVC_EVENT_STREAMOFF,
                    (APP_S32)UVC_EVENT_CONNECT);
        }
    }

    /* Default negative length means STALL: any branch without a prepared response rejects explicitly rather than sending undefined data. */
    memset(&stResp, 0, sizeof(stResp));
    stResp.length = -EL2HLT;

    switch (stEvent.type) {
    case UVC_EVENT_CONNECT:
        APP_LOG("UVC: host connected, usb speed=%d", pUvcEvent->speed);
        /* Refresh the maximum packet length according to the negotiated USB speed, for isochronous payload calculations. */
        switch (pUvcEvent->speed) {
        /* Bulk endpoints are limited by the USB per-packet maximum, while isochronous endpoints use full packets. */
        case USB_SPEED_FULL:  pCtx->u32MaxPkt = pCtx->stCfg.bBulk ? 64 : 1023;  break;
        case USB_SPEED_HIGH:  pCtx->u32MaxPkt = pCtx->stCfg.bBulk ? 512 : 1024; break;
        case USB_SPEED_SUPER:
        default:              pCtx->u32MaxPkt = 1024;                            break;
        }
        /* Rebuild the initial PROBE/COMMIT values so GET_CUR has valid content even before the host sends SET_CUR. */
        com_uvc_fill_streaming_control(pCtx, &pCtx->stProbe);
        com_uvc_fill_streaming_control(pCtx, &pCtx->stCommit);
        return APP_SUCCESS;

    case UVC_EVENT_DISCONNECT:
        /* Host disconnected: only log; the actual stream stop is done by STREAMOFF or the frame thread's idle watchdog. */
        APP_LOG("UVC: host disconnected");
        return APP_SUCCESS;

    case UVC_EVENT_SETUP:
        /* Diagnostic: the interface number (wIndex) and request fields determine whether a control request is routed to the VS handler. */
        {
            static APP_U32 s_u32SetupLog = 0;
            if (s_u32SetupLog < 200) {
                APP_LOG("UVC: SETUP bmReqType=0x%02x bRequest=0x%02x wValue=0x%04x wIndex=0x%04x wLength=%u",
                        pUvcEvent->req.bRequestType, pUvcEvent->req.bRequest,
                        pUvcEvent->req.wValue, pUvcEvent->req.wIndex, pUvcEvent->req.wLength);
                s_u32SetupLog++;
            }
        }
        com_uvc_events_process_setup(pCtx, &pUvcEvent->req, &stResp);
        break;

    case UVC_EVENT_DATA:
        if (com_uvc_events_process_data(pCtx, &pUvcEvent->data) < 0) {
            return APP_ERR_INIT_FAILED;
        }
        /* IMPORTANT: do not call UVCIOC_SEND_RESPONSE here.
         *
         * The kernel model (f_uvc.c: uvc_function_setup/uvc_function_ep0_complete) is:
         *   SETUP -> userspace SEND_RESPONSE (arms the OUT data stage)
         *   ep0 complete -> UVC_EVENT_DATA (data already received, status stage handled by the UDC)
         * Replying again leaves an extra request queued in the single kernel control_req, which then:
         *   - makes the next SETUP response fail with EBUSY (GET_CUR PROBE lost -> reopen failure);
         *   - keeps EP0 out of SETUP_PHASE, so disconnect waits 500ms, logs
         *     "UVC disconnect failed with -110" and triggers the dwc3 stop_active_transfer WARN.
         * This matches the reference implementations (msp/sample/uvc and multi_cam_uvc). */
        return APP_SUCCESS;

    case UVC_EVENT_STREAMON:
        /* A late STREAMON can arrive while deinit() drains control requests; do not restart the
         * stream on an already-exiting channel. */
        if (pCtx->bExit) {
            return APP_SUCCESS;
        }
        /* Isochronous mode is triggered by the kernel when the host switches to the streaming alternate setting; bulk mode never reaches here. */
        if (com_uvc_handle_streamon(pCtx) != APP_SUCCESS) {
            APP_LOG_ERR("UVC: handle streamon failed");
            return APP_ERR_INIT_FAILED;
        }
        APP_LOG("UVC: host STREAMON received, buffers queued, bStreaming=1");
        return APP_SUCCESS;

    case UVC_EVENT_STREAMOFF:
        /* Host stops streaming: release in the order 'STREAMOFF -> unmap -> REQBUFS(0)' to ensure kernel-side
         * buffer references are dropped before release. */
        pthread_mutex_lock(&pCtx->stIoctlMtx);
        com_uvc_stop_stream_locked(pCtx);
        pthread_mutex_unlock(&pCtx->stIoctlMtx);
        return APP_SUCCESS;

    default:
        break;
    }

    /* Submit the prepared response once. This is only reached for UVC_EVENT_SETUP (and STREAMON);
     * DATA events return early. Do NOT retry on EBUSY: uvc_send_response() copies into the single
     * kernel control_req before queueing, so touching it while the previous transfer is still active
     * corrupts the reply the host is reading. */
    if (ioctl(pCtx->s32Fd, UVCIOC_SEND_RESPONSE, &stResp) < 0) {
        APP_LOG_WAR("UVC: UVCIOC_SEND_RESPONSE failed (%s)", strerror(errno));
        return APP_ERR_INIT_FAILED;
    }
    return APP_SUCCESS;
}

/**
 * @brief Initialize the PROBE/COMMIT control blocks and subscribe to UVC gadget events.
 *
 * @param[in,out] pCtx Channel context; stProbe / stCommit are initialized.
 *
 * @return None.
 *
 * @note Must be called after com_uvc_device_open() succeeds and before creating the event thread, otherwise the event thread
 *       may poll before subscription completes.
 * @note CONNECT/DISCONNECT are not subscribed here; the corresponding handling branches are only fallbacks; the ioctl
 *       return values are not checked one by one, and a failed subscription appears at runtime as 'some events never arrive',
 *       locatable through event count logs.
 */
static APP_VOID com_uvc_events_init(COM_UVC_CHN_S *pCtx)
{
    struct v4l2_event_subscription stSub;

    /* Fill both control blocks with initial values matching the hardware first, so the host does not get all zeros from GET_CUR before SET_CUR. */
    com_uvc_fill_streaming_control(pCtx, &pCtx->stProbe);
    com_uvc_fill_streaming_control(pCtx, &pCtx->stCommit);

    memset(&stSub, 0, sizeof(stSub));
    /* Subscribe category by category: SETUP triggers negotiation preparation, DATA carries host data, STREAMON/OFF controls start/stop. */
    stSub.type = UVC_EVENT_SETUP;
    ioctl(pCtx->s32Fd, VIDIOC_SUBSCRIBE_EVENT, &stSub);
    stSub.type = UVC_EVENT_DATA;
    ioctl(pCtx->s32Fd, VIDIOC_SUBSCRIBE_EVENT, &stSub);
    stSub.type = UVC_EVENT_STREAMON;
    ioctl(pCtx->s32Fd, VIDIOC_SUBSCRIBE_EVENT, &stSub);
    stSub.type = UVC_EVENT_STREAMOFF;
    ioctl(pCtx->s32Fd, VIDIOC_SUBSCRIBE_EVENT, &stSub);
}

/*==============================================================================
 * Worker threads
 *============================================================================*/
/**
 * @brief UVC event thread body: poll gadget events until bExit is set.
 *
 * @param[in] pArg Channel context COM_UVC_CHN_S pointer.
 *
 * @return Always returns NULL.
 *
 * @note Created by com_uvc_chn_init() via pthread, with the thread name 'uvc_event'. Loop exit
 *       depends on pCtx->bExit; deinit waits for it to finish via pthread_join().
 * @note Uses 'polling + short sleep' instead of blocking poll: AX650's uvc_v4l2_poll() only wakes on the video
 *       buffer queue, and control events do not wake poll, so DQEVENT must be polled actively.
 */
static APP_VOID *com_uvc_event_thread(APP_VOID *pArg)
{
    COM_UVC_CHN_S *pCtx = (COM_UVC_CHN_S *)pArg;
    APP_S32 s32Ret;

    prctl(PR_SET_NAME, "uvc_event");

    while (!pCtx->bExit) {
        /* Note: AX650's uvc_v4l2_poll() polls only the video BUFFER queue and does not wake for V4L2 events,
         * so select()/poll() cannot be used to wait for control events (the reference sample polls
         * writefds, but that is always writable and meaningless). Poll VIDIOC_DQEVENT directly and sleep 5ms
         * when idle, balancing latency and CPU usage. */
        s32Ret = com_uvc_events_process(pCtx);
        if (COM_UVC_NO_EVENT == s32Ret) {
            usleep(5 * 1000);
        } else if (APP_SUCCESS != s32Ret) {
            /* Abnormal gadget state: back off 100ms to avoid spinning and maxing out a core. */
            usleep(100 * 1000);
        }
    }

    return NULL;
}

/**
 * @brief Fill a V4L2 buffer with one cached frame and write a 2-byte private header at the beginning.
 *
 * @param[in,out] pCtx Channel context.
 * @param[in,out] pBuf V4L2 buffer already DQBUF'ed; the function rewrites its bytesused and timestamp.
 *
 * @return None.
 *
 * @note Called only in the frame thread (the only consumer); uses com_uvc_cache_peek/pop internally to fetch
 *       and return the slot.
 * @note When the cache is empty, writes a 2-byte placeholder payload (MAGIC + FILTER_ON) and returns immediately, so the buffer
 *       is requeued quickly and the host does not wait for data.
 */
static APP_VOID com_uvc_video_fill_buffer(COM_UVC_CHN_S *pCtx, struct v4l2_buffer *pBuf)
{
    APP_U8 *pStart = (APP_U8 *)pCtx->astBuf[pBuf->index].pStart;
    COM_UVC_IMG_S *pImg;

    pImg = com_uvc_cache_peek(pCtx);
    if (NULL == pImg) {
        /* No new frame: send a placeholder header to keep the buffer cycle and stream alive. */
        pBuf->bytesused = COM_UVC_PAYLOAD_HDR_LEN;
        pStart[0] = COM_UVC_MAGIC_NUMBER;
        pStart[1] = COM_UVC_FILTER_ON;
        return;
    }

    /* Valid frame: tag it with FILTER_OFF and place the encoded data after the 32-byte private header. */
    pStart[0] = COM_UVC_MAGIC_NUMBER;
    pStart[1] = COM_UVC_FILTER_OFF;
    memcpy(pStart + COM_UVC_HEADER_SIZE, pImg->pu8Data, pImg->u32Len);
    /* bytesused is filled with the PAYLOAD length, excluding the preceding 32-byte AX private header: the gadget/host
     * helper strips that header. Adding HEADER_SIZE here would make the host read 32 extra bytes of garbage
     * at the end of every frame, causing H265 stream desynchronization that appears as a black screen.
     * Reference: msp/sample/uvc/uvc-gadget.c 'buf->bytesused = img->imgusedsize'. */
    pBuf->bytesused       = pImg->u32Len;
    pBuf->timestamp.tv_sec  = pImg->u64Pts / 1000000ULL;
    pBuf->timestamp.tv_usec = pImg->u64Pts % 1000000ULL;

    com_uvc_cache_pop(pCtx);
}

#define COM_UVC_HOST_IDLE_MS    1500U   /* If no successful DQBUF occurs for longer than this, the host is considered to have stopped streaming. */

/**
 * @brief Read the monotonic clock and return milliseconds, used for timeout calculation.
 *
 * @return Milliseconds since system boot (CLOCK_MONOTONIC).
 *
 * @note Uses the monotonic clock rather than wall clock, avoiding negative values or jumps in timeout calculations caused by system time adjustment.
 */
static APP_U64 com_uvc_now_ms(APP_VOID)
{
    struct timespec stTs;

    clock_gettime(CLOCK_MONOTONIC, &stTs);
    return (APP_U64)stTs.tv_sec * 1000ULL + (APP_U64)stTs.tv_nsec / 1000000ULL;
}

/**
 * @brief UVC frame thread body: repeatedly DQBUF -> fill frame -> QBUF, sending cached frames over USB.
 *
 * @param[in] pArg Channel context COM_UVC_CHN_S pointer.
 *
 * @return Always returns NULL.
 *
 * @note Created by com_uvc_chn_init() with the thread name 'uvc_frame'. When not streaming, bStreaming is polled
 *       every 10ms, so STREAMON/STREAMOFF take effect with about 10ms latency.
 * @note This function is the only consumer of the image cache and the main clearer of bStreaming (including the idle watchdog
 *       and gadget removal paths); stopping the thread depends on bExit and on the join in deinit
 *       waiting for it to exit.
 */
static APP_VOID *com_uvc_frame_thread(APP_VOID *pArg)
{
    COM_UVC_CHN_S *pCtx = (COM_UVC_CHN_S *)pArg;
    struct v4l2_buffer stBuf;
    APP_U64 u64LastDqMs = com_uvc_now_ms();
    APP_S32 s32Ret;

    prctl(PR_SET_NAME, "uvc_frame");

    while (!pCtx->bExit) {
        /* No buffers to operate on when streaming has not started; only keep a heartbeat and refresh the 'last successful frame' time. */
        if (!pCtx->bStreaming) {
            u64LastDqMs = com_uvc_now_ms();
            usleep(10 * 1000);
            continue;
        }

        CLEAR(stBuf);
        stBuf.type   = V4L2_BUF_TYPE_VIDEO_OUTPUT;
        stBuf.memory = V4L2_MEMORY_USERPTR;

        s32Ret = ioctl(pCtx->s32Fd, VIDIOC_DQBUF, &stBuf);
        if (s32Ret < 0) {
            if (EAGAIN == errno) {
                /* No buffer returns to user space. During normal streaming the host consumes one per frame;
                 * a long stall means the player closed (or paused) the preview.
                 *
                 * IMPORTANT: do NOT call STREAMOFF / REQBUFS(0) here. In bulk mode the endpoint can still
                 * hold all uvc_num_request requests; tearing the stream down dequeues each of them and
                 * their completion callbacks reschedule uvcg_video_pump after uvc_video_free_requests(),
                 * which crashes the kernel (NULL deref in uvcg_video_pump). MJPEG frames are large, so the
                 * request queue is always full when the host stops reading and the crash became frequent.
                 * Keeping the stream alive is safe: the next COMMIT resumes feeding without rebuilding. */
                if ((com_uvc_now_ms() - u64LastDqMs) > COM_UVC_HOST_IDLE_MS) {
                    APP_LOG_WAR("UVC: host stopped consuming (>%ums without DQBUF), "
                                "pause feeding chn=%d (stream kept alive) "
                                "send=%llu drop=%llu qbuf_ok=%llu qbuf_fail=%llu",
                                (APP_U32)COM_UVC_HOST_IDLE_MS, pCtx->stCfg.s32VeChn,
                                (unsigned long long)pCtx->u64SendCnt,
                                (unsigned long long)pCtx->u64DropCnt,
                                (unsigned long long)pCtx->u64QbufOk,
                                (unsigned long long)pCtx->u64QbufFail);
                    pCtx->bStreaming = APP_FALSE;
                    if (com_uvc_is_encoded(&pCtx->stCfg)) {
                        pCtx->bWaitKeyFrame = APP_TRUE;
                    }
                    u64LastDqMs = com_uvc_now_ms();
                } else {
                    usleep(1000);   /* Avoid 100% CPU spinning while waiting */
                }
                continue;
            }
            /* EINVAL immediately after STREAMOFF: the stream was stopped while this DQBUF was still being processed (the host re-COMMITed
             * and triggered our stream restart). This is expected; skip quietly. */
            if (EINVAL == errno && !pCtx->bStreaming) {
                continue;
            }
            /* Gadget removed (torn down, or host disconnected). DQBUF then returns
             * ENODEV; retrying every 10ms only floods the log, so stop the streaming state and stay quiet until the application restarts. */
            if (ENODEV == errno || ENXIO == errno) {
                if (pCtx->bStreaming || pCtx->bStreamStarted) {
                    pCtx->bStreaming = APP_FALSE;
                    /* The device node is gone: the next COMMIT must rebuild the V4L2 stream. */
                    pCtx->bStreamStarted = APP_FALSE;
                    APP_LOG_WAR("UVC: gadget removed (DQBUF: %s), UVC output stopped", strerror(errno));
                }
                usleep(200 * 1000);
                continue;
            }
            APP_LOG_ERR("UVC: VIDIOC_DQBUF failed (%s)", strerror(errno));
            usleep(10 * 1000);
            continue;
        }

        /* Defensive: skip when the index returned by the driver is out of range, avoiding out-of-bounds access to astBuf[]. */
        if (stBuf.index >= pCtx->u32BufCnt) {
            continue;
        }

        u64LastDqMs = com_uvc_now_ms();
        com_uvc_video_fill_buffer(pCtx, &stBuf);
        pCtx->u64SendCnt++;

        /* USERPTR requeue: re-state the userspace address/length explicitly instead of relying on
         * whatever the driver left in the dequeued buffer descriptor. */
        stBuf.m.userptr = (unsigned long)pCtx->astBuf[stBuf.index].pStart;
        stBuf.length    = (APP_U32)pCtx->astBuf[stBuf.index].nLength;

        /* Requeue immediately after filling so the host gets the next frame quickly; enqueue failure is only logged, and the buffer cycle
         * recovers with subsequent frames. */
        if (ioctl(pCtx->s32Fd, VIDIOC_QBUF, &stBuf) < 0) {
            pCtx->u64QbufFail++;
            APP_LOG_ERR("UVC: VIDIOC_QBUF failed (%s)", strerror(errno));
        } else {
            pCtx->u64QbufOk++;
        }
    }

    return NULL;
}

/*==============================================================================
 * Depth carrier producer (bIsDepth channels)
 *============================================================================*/
/**
 * @brief Depth packer thread: at the channel frame rate, encode the latest U16 depth map to an RVLD
 *        frame and push it into the normal frame cache as a fixed-size YUY2 carrier.
 *
 * Repeating at the UVC frame rate (not at the inference rate) keeps the isochronous depth stream
 * continuous even when the NPU produces depth at 10 fps; the same latest-frame policy as the
 * reference sample is used.
 */
/* Monotonic microseconds, for the depth thread's stage timings. */
static APP_U64 com_uvc_now_us(APP_VOID)
{
    struct timespec stTs;

    clock_gettime(CLOCK_MONOTONIC, &stTs);
    return (APP_U64)stTs.tv_sec * 1000000ULL + (APP_U64)stTs.tv_nsec / 1000ULL;
}

static APP_VOID *com_uvc_depth_thread(APP_VOID *pArg)
{
    COM_UVC_CHN_S *pCtx = (COM_UVC_CHN_S *)pArg;
    const APP_U32 u32CarrierSize = pCtx->stCfg.u32MaxFrameSize;
    const APP_U32 u32PeriodUs = (pCtx->stCfg.u32Fps > 0) ? (1000000u / pCtx->stCfg.u32Fps) : 33333u;
    APP_U64 u64Sent = 0;
    APP_U32 u32Dropped = 0;
    /* Stage timings, averaged over the report interval. */
    APP_U64 u64RvlUs = 0;
    APP_U64 u64PutUs = 0;
    APP_U64 u64LoopUs = 0;
    APP_U64 u64LoopCount = 0;
    APP_U64 u64LastSeqIn = 0;    /* Arrival counter of the last published frame */

    prctl(PR_SET_NAME, "uvc_depth");

    while (!pCtx->bExit) {
        APP_U64 u64PtsUs = 0;
        APP_BOOL bValid = APP_FALSE;
        APP_U32 u32Len;
        APP_U64 u64T0 = com_uvc_now_us();
        APP_U64 u64TRvl;

        pCtx->u64CarrierLoops++;
        if (!pCtx->bStreaming) {
            pCtx->u64WaitStreaming++;
            usleep(10 * 1000);
            continue;
        }

        /* Event driven: publish only when a NEW depth map has arrived.  The old
         * fixed-period repack made the rate a property of the sleep timer and
         * burnt an RVLD compress (~33ms) per repetition for identical pixels.
         * The UVC frame thread fills a 2-byte placeholder when the cache is
         * empty, so the host still sees a continuous stream. */
        pthread_mutex_lock(&pCtx->stDepthMtx);
        if (pCtx->bDepthValid && pCtx->u64DepthSeqIn != u64LastSeqIn) {
            memcpy(pCtx->pu16DepthTmp, pCtx->pu16Depth,
                   (size_t)pCtx->u32DepthPixels * sizeof(APP_U16));
            u64PtsUs = pCtx->u64DepthPtsUs;
            u64LastSeqIn = pCtx->u64DepthSeqIn;
            /* Cleared on consumption so overwr only counts real overwrites. */
            pCtx->u64DepthConsumed++;
            pCtx->bDepthValid = APP_FALSE;
            bValid = APP_TRUE;
        }
        pthread_mutex_unlock(&pCtx->stDepthMtx);
        if (!bValid) {
            pCtx->u64WaitNoData++;
            /* A new frame arrives every ~38ms; 5ms bounds latency without
             * spinning a core. */
            usleep(5 * 1000);
            continue;
        }

        COM_RVL_DEPTH_ARGS_S stRvlArgs;

        stRvlArgs.pu8Out     = pCtx->pu8Carrier;
        stRvlArgs.u32OutCap  = u32CarrierSize;
        stRvlArgs.pu8Scratch = pCtx->pu8RvlScratch;
        stRvlArgs.pu16Depth  = pCtx->pu16DepthTmp;
        stRvlArgs.u32Width   = pCtx->stCfg.u32Width;
        stRvlArgs.u32Height  = pCtx->stCfg.u32Height;
        stRvlArgs.u32Seq     = (APP_U32)pCtx->u64DepthSeq;
        stRvlArgs.u64TsUs    = u64PtsUs;
        u32Len = com_rvl_build_depth(&stRvlArgs);
        u64TRvl = com_uvc_now_us();
        u64RvlUs += u64TRvl - u64T0;
        if (0 == u32Len) {
            u32Dropped++;
            if (0 == (u32Dropped % 100)) {
                APP_LOG_WAR("UVC depth: RVL frame does not fit the %u-byte carrier (dropped=%u)",
                            u32CarrierSize, u32Dropped);
            }
            continue;
        }
        /* Keep the fixed YUY2 carrier deterministic: payload at the head, zero padding behind it. */
        if (u32Len < u32CarrierSize) {
            memset(pCtx->pu8Carrier + u32Len, 0, u32CarrierSize - u32Len);
        }

        if (APP_SUCCESS == com_uvc_cache_put(pCtx, pCtx->pu8Carrier, u32CarrierSize,
                                             u64PtsUs, 0, APP_TRUE)) {
            APP_U64 u64TPut = com_uvc_now_us();

            u64PutUs  += u64TPut - u64TRvl;
            u64LoopUs += u64TPut - u64T0;
            u64LoopCount++;
            pCtx->u64DepthSeq++;
            u64Sent++;
            /* in/sent shows the loss at this stage; overwr pinpoints the
             * single-buffer hand-off in sendDepth(). */
            if (1 == u64Sent || 0 == (u64Sent % 300)) {
                APP_U64 u64DroppedFromCarrier = u32Dropped;
                /* avg_* are the per-iteration costs inside this thread, measured
                 * from wake-up to cache_put.  The loop is now driven by arrival,
                 * so avg_total is pure work; u32PeriodUs only stays in the report
                 * as the nominal depth rate the configuration asks for. */
                double fAvgRvl  = u64LoopCount ? (double)u64RvlUs  / (double)u64LoopCount : 0.0;
                double fAvgPut  = u64LoopCount ? (double)u64PutUs  / (double)u64LoopCount : 0.0;
                double fAvgLoop = u64LoopCount ? (double)u64LoopUs / (double)u64LoopCount : 0.0;
                /* With deadline scheduling the cycle is max(period, work), not
                 * period + work: the sleep only fills whatever the work left of
                 * the period.  Reporting the sum understated the rate by half. */
                double fCycle   = (fAvgLoop > (double)u32PeriodUs)
                                  ? fAvgLoop : (double)u32PeriodUs;
                double fRate    = (fCycle > 0.0) ? 1000000.0 / fCycle : 0.0;

                APP_LOG("UVC depth: sent=%llu in=%llu consumed=%llu overwr=%llu "
                        "cache_drop=%llu rvl_drop=%llu carrier_used=%u/%u seq=%llu "
                        "loops=%llu wait_stream=%llu wait_nodata=%llu",
                        (unsigned long long)u64Sent,
                        (unsigned long long)pCtx->u64DepthIn,
                        (unsigned long long)pCtx->u64DepthConsumed,
                        (unsigned long long)pCtx->u64DepthOverwritten,
                        (unsigned long long)pCtx->stCache.u64DropCnt,
                        (unsigned long long)u64DroppedFromCarrier,
                        u32Len, u32CarrierSize,
                        (unsigned long long)pCtx->u64DepthSeq,
                        (unsigned long long)pCtx->u64CarrierLoops,
                        (unsigned long long)pCtx->u64WaitStreaming,
                        (unsigned long long)pCtx->u64WaitNoData);
                APP_LOG("UVC depth timing: period=%uus avg_rvl=%.1fus avg_put=%.1fus "
                        "avg_total=%.1fus est_rate=%.1ffps",
                        u32PeriodUs, fAvgRvl, fAvgPut, fAvgLoop, fRate);

                u64RvlUs = 0;
                u64PutUs = 0;
                u64LoopUs = 0;
                u64LoopCount = 0;
            }
        }
    }

    return NULL;
}

/*==============================================================================
 * Public interfaces
 *============================================================================*/
/*==============================================================================
 * Single-channel init / de-init
 *============================================================================*/
/**
 * @brief Initialize a single UVC channel: open the device, allocate cache, configure the format, and start two threads.
 *
 * @param[out] pCtx   Channel context to initialize; cleared as a whole at function entry.
 * @param[in]  pstCfg Channel configuration (device node, format, resolution, frame rate, transfer mode, etc.).
 *
 * @return APP_SUCCESS when initialization completes; APP_ERR_POINTER_INVALID / APP_ERR_INVALID_PARAM
 *         for invalid arguments; APP_ERR_MALLOC_FAILED / APP_ERR_INIT_FAILED for later step failures.
 *
 * @note Failure paths close the fd, destroy the mutex, and reclaim created event threads; the caller only checks the return value
 *       and need not repeat cleanup.
 * @note After a successful return both event/frame threads are running, so this function should be called after the upper-layer VENC channel
 *       is ready; de-init must go through com_uvc_chn_deinit() to ensure the threads are joined.
 */
static APP_S32 com_uvc_chn_init(COM_UVC_CHN_S *pCtx, const COM_UVC_CFG_S *pstCfg)
{
    APP_S32 s32Ret;

    SAMPLE_CHECK((!pCtx || !pstCfg), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((0 == pstCfg->u32Width || 0 == pstCfg->u32Height), APP_ERR_INVALID_PARAM);

    memset(pCtx, 0, sizeof(*pCtx));
    pCtx->stCfg = *pstCfg;
    /* Use the default value when the buffer count is not explicitly configured, ensuring REQBUFS does not receive 0. */
    if (0 == pCtx->stCfg.u32BufCnt) {
        pCtx->stCfg.u32BufCnt = COM_UVC_DEFAULT_BUF_CNT;
    }
    /* Defensive truncation: an externally supplied string may lack a terminator, and using it directly with open() would read out of bounds. */
    pCtx->stCfg.szDevName[COM_UVC_DEV_NAME_LEN - 1] = '\0';

    pCtx->u32Mult   = 0;
    pCtx->u32Burst  = 0;
    pCtx->u32MaxPkt = 1024;
    /* Upper bound of a single 'payload'. H.26x: W*H/2 is ample; YUY2: exact W*H*2; an explicit
     * u32MaxFrameSize from the caller always wins (used by the grid canvas and the depth carrier). */
    if (pCtx->stCfg.u32MaxFrameSize > 0) {
        pCtx->u64MaxFrameSize = pCtx->stCfg.u32MaxFrameSize;
    } else if (COM_UVC_FMT_YUY2 == pCtx->stCfg.eFormat) {
        pCtx->u64MaxFrameSize = (APP_U64)pCtx->stCfg.u32Width * pCtx->stCfg.u32Height * 2;
    } else if (COM_UVC_FMT_MJPEG == pCtx->stCfg.eFormat) {
        pCtx->u64MaxFrameSize = (APP_U64)pCtx->stCfg.u32Width * pCtx->stCfg.u32Height;
    } else {
        pCtx->u64MaxFrameSize = (APP_U64)pCtx->stCfg.u32Width * pCtx->stCfg.u32Height / 2
                                + COM_UVC_HEADER_SIZE;
    }

    /* H.26x starts in "wait for key frame" state: the first frames of a fresh session must not be
     * P frames that reference pictures the host has never seen. */
    pCtx->bWaitKeyFrame = com_uvc_is_encoded(&pCtx->stCfg);

    pthread_mutex_init(&pCtx->stCacheMtx, NULL);
    pthread_mutex_init(&pCtx->stIoctlMtx, NULL);

    /* The device node exists only when the gadget is configured and the host is connected; open failure means this channel has no UVC
     * output endpoint, a degradable case. */
    if (com_uvc_device_open(pCtx) != APP_SUCCESS) {
        pthread_mutex_destroy(&pCtx->stIoctlMtx);
    pthread_mutex_destroy(&pCtx->stCacheMtx);
        return APP_ERR_INIT_FAILED;
    }
    pCtx->bOpened = APP_TRUE;

    if (com_uvc_cache_init(pCtx) != APP_SUCCESS) {
        close(pCtx->s32Fd);
        pthread_mutex_destroy(&pCtx->stIoctlMtx);
    pthread_mutex_destroy(&pCtx->stCacheMtx);
        return APP_ERR_MALLOC_FAILED;
    }

    if (com_uvc_video_set_format(pCtx) != APP_SUCCESS) {
        com_uvc_cache_deinit(pCtx);
        close(pCtx->s32Fd);
        pthread_mutex_destroy(&pCtx->stIoctlMtx);
    pthread_mutex_destroy(&pCtx->stCacheMtx);
        return APP_ERR_INIT_FAILED;
    }

    com_uvc_events_init(pCtx);

    /* Depth carrier working buffers. The packer thread owns pu16DepthTmp/pu8RvlScratch/pu8Carrier;
     * only pu16Depth is shared with com_uvc_sendDepth() under stDepthMtx. */
    if (pCtx->stCfg.bIsDepth) {
        if (0 == pCtx->stCfg.u32MaxFrameSize) {
            APP_LOG_ERR("UVC depth: u32MaxFrameSize must be set for a depth carrier");
            com_uvc_cache_deinit(pCtx);
            close(pCtx->s32Fd);
            pthread_mutex_destroy(&pCtx->stIoctlMtx);
    pthread_mutex_destroy(&pCtx->stCacheMtx);
            return APP_ERR_INVALID_PARAM;
        }

        pCtx->u32DepthPixels = pCtx->stCfg.u32Width * pCtx->stCfg.u32Height;
        pCtx->pu16Depth    = (APP_U16 *)calloc(pCtx->u32DepthPixels, sizeof(APP_U16));
        pCtx->pu16DepthTmp = (APP_U16 *)malloc((size_t)pCtx->u32DepthPixels * sizeof(APP_U16));
        pCtx->pu8RvlScratch = (APP_U8 *)malloc(com_rvl_max_compressed(pCtx->stCfg.u32Width,
                                                                    pCtx->stCfg.u32Height));
        pCtx->pu8Carrier   = (APP_U8 *)malloc(pCtx->stCfg.u32MaxFrameSize);
        if (!pCtx->pu16Depth || !pCtx->pu16DepthTmp || !pCtx->pu8RvlScratch || !pCtx->pu8Carrier) {
            APP_LOG_ERR("UVC depth: buffer allocation failed");
            free(pCtx->pu16Depth);
            free(pCtx->pu16DepthTmp);
            free(pCtx->pu8RvlScratch);
            free(pCtx->pu8Carrier);
            pCtx->pu16Depth = NULL;
            pCtx->pu16DepthTmp = NULL;
            pCtx->pu8RvlScratch = NULL;
            pCtx->pu8Carrier = NULL;
            com_uvc_cache_deinit(pCtx);
            close(pCtx->s32Fd);
            pthread_mutex_destroy(&pCtx->stIoctlMtx);
    pthread_mutex_destroy(&pCtx->stCacheMtx);
            return APP_ERR_MALLOC_FAILED;
        }
        pthread_mutex_init(&pCtx->stDepthMtx, NULL);
    }

    /* Reset the exit flag first: the context may be reused, and a leftover bExit=1 would make the new thread exit immediately. */
    pCtx->bExit = APP_FALSE;
    s32Ret = pthread_create(&pCtx->stEventTid, NULL, com_uvc_event_thread, pCtx);
    if (0 != s32Ret) {
        APP_LOG_ERR("UVC: create event thread failed, chn=%d", pCtx->stCfg.s32VeChn);
        com_uvc_cache_deinit(pCtx);
        close(pCtx->s32Fd);
        pthread_mutex_destroy(&pCtx->stIoctlMtx);
    pthread_mutex_destroy(&pCtx->stCacheMtx);
        return APP_ERR_INIT_FAILED;
    }
    pCtx->bEventStarted = APP_TRUE;

    s32Ret = pthread_create(&pCtx->stFrameTid, NULL, com_uvc_frame_thread, pCtx);
    if (0 != s32Ret) {
        APP_LOG_ERR("UVC: create frame thread failed, chn=%d", pCtx->stCfg.s32VeChn);
        /* The frame thread did not start; set bExit first, then join the event thread, otherwise it keeps polling. */
        pCtx->bExit = APP_TRUE;
        pthread_join(pCtx->stEventTid, NULL);
        com_uvc_cache_deinit(pCtx);
        close(pCtx->s32Fd);
        pthread_mutex_destroy(&pCtx->stIoctlMtx);
    pthread_mutex_destroy(&pCtx->stCacheMtx);
        return APP_ERR_INIT_FAILED;
    }
    pCtx->bFrameStarted = APP_TRUE;

    if (pCtx->stCfg.bIsDepth) {
        s32Ret = pthread_create(&pCtx->stDepthTid, NULL, com_uvc_depth_thread, pCtx);
        if (0 != s32Ret) {
            APP_LOG_ERR("UVC: create depth thread failed, chn=%d", pCtx->stCfg.s32VeChn);
            pCtx->bExit = APP_TRUE;
            pthread_join(pCtx->stEventTid, NULL);
            pthread_join(pCtx->stFrameTid, NULL);
            free(pCtx->pu16Depth);
            free(pCtx->pu16DepthTmp);
            free(pCtx->pu8RvlScratch);
            free(pCtx->pu8Carrier);
            pCtx->pu16Depth = NULL;
            pCtx->pu16DepthTmp = NULL;
            pCtx->pu8RvlScratch = NULL;
            pCtx->pu8Carrier = NULL;
            pthread_mutex_destroy(&pCtx->stDepthMtx);
            com_uvc_cache_deinit(pCtx);
            close(pCtx->s32Fd);
            pthread_mutex_destroy(&pCtx->stIoctlMtx);
    pthread_mutex_destroy(&pCtx->stCacheMtx);
            return APP_ERR_INIT_FAILED;
        }
        pCtx->bDepthStarted = APP_TRUE;
    }

    APP_LOG("UVC: init done, chn=%d fmt=%d %ux%u@%ufps dev=%s bulk=%d "
            "(force format idx=%u frame idx=%u interval=%u)",
            pCtx->stCfg.s32VeChn, pCtx->stCfg.eFormat, pCtx->stCfg.u32Width,
            pCtx->stCfg.u32Height, pCtx->stCfg.u32Fps, pCtx->stCfg.szDevName,
            pCtx->stCfg.bBulk, com_uvc_supported_format_index(pCtx),
            com_uvc_supported_frame_index(pCtx), com_uvc_supported_interval(pCtx));

    return APP_SUCCESS;
}

/**
 * @brief De-initialize a single UVC channel: stop threads and streaming, release buffers, and close the device node.
 *
 * @param[in,out] pCtx Channel context; cleared as a whole on exit.
 *
 * @return None.
 *
 * @note Channels that were not opened (bOpened is APP_FALSE) return directly, so it is safe to call on channels that failed initialization.
 *       The execution order is fixed: set bExit -> join threads -> STREAMOFF -> unmap ->
 *       REQBUFS(0) -> drain pending control requests -> close -> release cache and mutex.
 * @note The join relies on the threads exiting according to bExit, and no new stream may be started before the call; after this function returns pCtx is cleared,
 *       and external code holding its pointer must invalidate it in sync.
 */
static APP_VOID com_uvc_chn_deinit(COM_UVC_CHN_S *pCtx)
{
    if (!pCtx || !pCtx->bOpened) {
        return;
    }

    /* Make both threads see the exit flag and join them first, ensuring later release is not accessed concurrently. */
    pCtx->bExit = APP_TRUE;

    if (pCtx->bEventStarted) {
        pthread_join(pCtx->stEventTid, NULL);
    }
    if (pCtx->bFrameStarted) {
        pthread_join(pCtx->stFrameTid, NULL);
    }
    if (pCtx->bDepthStarted) {
        pthread_join(pCtx->stDepthTid, NULL);
    }

    /* The threads are joined, so stopping the stream and releasing buffers no longer races with DQBUF. */
    pthread_mutex_lock(&pCtx->stIoctlMtx);
    com_uvc_stop_stream_locked(pCtx);
    pthread_mutex_unlock(&pCtx->stIoctlMtx);

    /* Before closing the node, keep answering host control requests until the bus has been quiet for a
     * while. close(/dev/videoX) triggers uvc_v4l2_release -> uvc_function_disconnect ->
     * usb_gadget_disconnect; if an EP0 SETUP is in flight at that moment, dwc3_stop_active_transfer
     * times out ("UVC disconnect failed with -110") and can reboot the board.
     * The old code stopped answering after 8 events and then slept 100ms, leaving exactly this window. */
    {
        const APP_U64 u64DrainStart = com_uvc_now_ms();
        APP_U64 u64LastEvt = u64DrainStart;

        while ((com_uvc_now_ms() - u64DrainStart) < 2000U) {
            APP_S32 s32Evt = com_uvc_events_process(pCtx);
            APP_U64 u64Now = com_uvc_now_ms();

            if (COM_UVC_NO_EVENT == s32Evt) {
                /* 300ms without any host request: EP0 is idle, so closing is safe. */
                if ((u64Now - u64LastEvt) >= 300U) {
                    break;
                }
                usleep(5 * 1000);
            } else {
                u64LastEvt = u64Now;
                if (APP_SUCCESS != s32Evt) {
                    usleep(5 * 1000);
                }
            }
        }
    }
    /* Small settle time for the last answered transfer to complete on the wire. */
    usleep(20 * 1000);
    close(pCtx->s32Fd);

    APP_LOG("UVC: deinit done, chn=%d sent=%llu dropped=%llu qbuf_ok=%llu qbuf_fail=%llu",
            pCtx->stCfg.s32VeChn,
            (unsigned long long)pCtx->u64SendCnt, (unsigned long long)pCtx->u64DropCnt,
            (unsigned long long)pCtx->u64QbufOk, (unsigned long long)pCtx->u64QbufFail);

    /* All threads have exited, so releasing the cache and mutex is safe; the final clear also resets bOpened,
     * preventing accidental operations on the released channel. */
    com_uvc_cache_deinit(pCtx);
    if (pCtx->stCfg.bIsDepth) {
        free(pCtx->pu16Depth);
        free(pCtx->pu16DepthTmp);
        free(pCtx->pu8RvlScratch);
        free(pCtx->pu8Carrier);
        pCtx->pu16Depth = NULL;
        pCtx->pu16DepthTmp = NULL;
        pCtx->pu8RvlScratch = NULL;
        pCtx->pu8Carrier = NULL;
        pthread_mutex_destroy(&pCtx->stDepthMtx);
    }
    pthread_mutex_destroy(&pCtx->stIoctlMtx);
    pthread_mutex_destroy(&pCtx->stCacheMtx);
    memset(pCtx, 0, sizeof(*pCtx));
}

/**
 * @brief Find an opened UVC channel in the module context by VENC channel number.
 *
 * @param[in] pUvc     UVC module context, may be NULL.
 * @param[in] s32VeChn Source VENC channel number.
 *
 * @return The matching channel pointer; NULL when not found or pUvc is NULL.
 *
 * @note Returns only channels whose bOpened is true, so channels that failed initialization (for example, no USB host) are never
 *       matched, and the send side degrades to 'no UVC output' automatically. The caller must not free the returned pointer; it points into
 *       the module context's internal array.
 */
static COM_UVC_CHN_S *com_uvc_find_chn(COM_UVC_CTX_S *pUvc, APP_S32 s32VeChn)
{
    APP_U32 i;

    if (!pUvc) {
        return NULL;
    }
    for (i = 0; i < pUvc->u32ChnCnt; i++) {
        if (pUvc->astChn[i].bOpened && pUvc->astChn[i].stCfg.s32VeChn == s32VeChn) {
            return &pUvc->astChn[i];
        }
    }
    return NULL;
}

/*==============================================================================
 * Public interfaces
 *============================================================================*/
/**
 * @brief Initialize the UVC output service: create one UVC channel for each valid configuration item.
 *
 * @param[in]  pstTable  Channel table: count (1~COM_UVC_MAX_CHN) and per-channel configuration array,
 *                       given in VENC channel order.
 * @param[out] phUvc     Returned module handle; one handle manages all channels; set to NULL on failure.
 *
 * @return APP_SUCCESS when at least one channel is usable; APP_ERR_POINTER_INVALID /
 *         APP_ERR_INVALID_PARAM for invalid arguments; APP_ERR_MALLOC_FAILED when context allocation fails;
 *         APP_ERR_INIT_FAILED when all channels fail to initialize.
 *
 * @note Failure of some channels does not affect overall success: items with width or height 0 are skipped directly, and channels that cannot open
 *       the device node only log a warning while the remaining channels keep working. This ensures the whole pipeline runs even without a USB cable.
 * @note The returned handle must be released by com_uvc_deinit(), and this function should not be called again before de-initialization.
 */
APP_S32 com_uvc_init(const COM_UVC_TABLE_S *pstTable, COM_UVC_HANDLE *phUvc)
{
    COM_UVC_CTX_S *pUvc = NULL;
    APP_U32 i;
    APP_U32 u32Opened = 0;

    SAMPLE_CHECK((!pstTable || !pstTable->pstCfgs), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!phUvc), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((0 == pstTable->u32ChnCnt || pstTable->u32ChnCnt > COM_UVC_MAX_CHN),
                 APP_ERR_INVALID_PARAM);
    *phUvc = NULL;

    pUvc = (COM_UVC_CTX_S *)calloc(1, sizeof(*pUvc));
    SAMPLE_CHECK((!pUvc), APP_ERR_MALLOC_FAILED);

    for (i = 0; i < pstTable->u32ChnCnt; i++) {
        COM_UVC_CHN_S *pChn = &pUvc->astChn[pUvc->u32ChnCnt];

        /* Width or height 0 means 'UVC is not enabled for this channel'; skip it and do not occupy a channel slot. */
        if (0 == pstTable->pstCfgs[i].u32Width || 0 == pstTable->pstCfgs[i].u32Height) {
            continue;
        }
        if (APP_SUCCESS != com_uvc_chn_init(pChn, &pstTable->pstCfgs[i])) {
            /* Single-channel failure (no USB host / gadget not configured) is not fatal; continue initializing the remaining channels. */
            APP_LOG_WAR("UVC: chn%d unavailable on %s (no USB host / gadget)",
                        pstTable->pstCfgs[i].s32VeChn, pstTable->pstCfgs[i].szDevName);
            continue;
        }
        /* Increment the channel count only on successful initialization, ensuring the first u32ChnCnt entries of astChn[] are all valid. */
        pUvc->u32ChnCnt++;
        u32Opened++;
    }

    /* No channel started: reclaim the context and return failure; the caller decides whether to run degraded. */
    if (0 == u32Opened) {
        free(pUvc);
        return APP_ERR_INIT_FAILED;
    }

    *phUvc = (COM_UVC_HANDLE)pUvc;
    APP_LOG("UVC: initialized %u channel(s)", u32Opened);
    return APP_SUCCESS;
}

/**
 * @brief Hand one encoded frame to UVC output, asynchronously placed in the cache for the frame thread to push to the host.
 *
 * @param[in] hUvc     UVC module handle.
 * @param[in] s32VeChn VENC channel number that produced the frame, used to locate the target UVC channel.
 * @param[in] pu8Data  Encoded frame data.
 * @param[in] u32Len   Encoded frame length (bytes).
 * @param[in] u64Pts   Frame PTS in microseconds, written into the V4L2 buffer timestamp.
 * @param[in] bIFrame  Whether this is an I frame.
 *
 * @return APP_SUCCESS when enqueued or dropped by policy; APP_ERR_POINTER_INVALID /
 *         APP_ERR_INVALID_PARAM for invalid arguments; APP_ERR_INVALID_PARAM may also come from a frame length
 *         exceeding the cache slot.
 *
 * @note Called by the upper media thread in the encode callback and must remain non-blocking: only one memcpy into the
 *       cache, with no USB/V4L2 ioctl.
 * @note Cases such as channel not found, host not streaming, and frame length over limit are handled best-effort with success returned,
 *       avoiding amplifying preview pipeline jitter into a business error.
 */
APP_S32 com_uvc_sendFrame(COM_UVC_HANDLE hUvc, APP_S32 s32VeChn,
                         const APP_U8 *pu8Data, APP_U32 u32Len,
                         APP_U64 u64Pts, APP_U64 u64StereoPts, APP_BOOL bIFrame)
{
    COM_UVC_CTX_S *pUvc = (COM_UVC_CTX_S *)hUvc;
    COM_UVC_CHN_S *pCtx = NULL;

    SAMPLE_CHECK((!pUvc), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pu8Data || 0 == u32Len), APP_ERR_INVALID_PARAM);

    pCtx = com_uvc_find_chn(pUvc, s32VeChn);
    if (!pCtx) {
        /* This VENC channel has no corresponding UVC node (fewer gadget functions than encode channels). */
        return APP_SUCCESS;
    }

    /* Diagnostic only: when FLEX_UVC_DUMP=1 is set, save the first 30 encoded frames of each channel to
     * /tmp/uvc_dump_chn<N>.bin, making it easy to check NAL/start-code format without a USB host. This block has no effect when the environment
     * variable is not set. */
    if (getenv("FLEX_UVC_DUMP") && s32VeChn >= 0 && s32VeChn < COM_UVC_MAX_CHN) {
        static FILE   *s_apDumpFp[COM_UVC_MAX_CHN];
        static APP_U32  s_au32DumpCnt[COM_UVC_MAX_CHN];

        if (s_au32DumpCnt[s32VeChn] < 30) {
            if (!s_apDumpFp[s32VeChn]) {
                APP_CHAR szPath[64];
                snprintf(szPath, sizeof(szPath), "/tmp/uvc_dump_chn%d.bin", s32VeChn);
                s_apDumpFp[s32VeChn] = fopen(szPath, "wb");
            }
            if (s_apDumpFp[s32VeChn]) {
                (void)fwrite(pu8Data, 1, u32Len, s_apDumpFp[s32VeChn]);
                s_au32DumpCnt[s32VeChn]++;
                if (30 == s_au32DumpCnt[s32VeChn]) {
                    fclose(s_apDumpFp[s32VeChn]);
                    s_apDumpFp[s32VeChn] = NULL;
                    APP_LOG("UVC: debug dump done, chn=%d -> /tmp/uvc_dump_chn%d.bin",
                            s32VeChn, s32VeChn);
                }
            }
        }
    }

    if (!pCtx->bStreaming) {
        /* The host has not started streaming yet: the frame is not sent, but MJPEG frames are kept in
         * the cache so that STREAMON can seed the first V4L2 buffers with a real, decodable JPEG.
         * (H.26x is gated on a key frame, so its cache stays empty here.) */
        static APP_U32 s_u32NoStreamLog = 0;
        pCtx->u64DropCnt++;
        if (!com_uvc_is_encoded(&pCtx->stCfg)) {
            (void)com_uvc_cache_put(pCtx, pu8Data, u32Len, u64Pts, u64StereoPts, bIFrame);
        }
        /* Rate-limited logging: always print the first 3, then one every 300 frames, avoiding flooding when the host does not consume for a long time. */
        if (s_u32NoStreamLog < 3 || 0 == (pCtx->u64DropCnt % 300)) {
            APP_LOG_WAR("UVC: drop frame (host not streaming) chn=%d cnt=%llu",
                        pCtx->stCfg.s32VeChn, (unsigned long long)pCtx->u64DropCnt);
            s_u32NoStreamLog++;
        }
        return APP_SUCCESS;
    }

    /* H.26x: hold frames until the first I frame after (re)start. The VENC thread requests an IDR as
     * soon as it observes bStreaming, so this gate typically lasts only one frame period. */
    if (com_uvc_is_encoded(&pCtx->stCfg) && pCtx->bWaitKeyFrame) {
        if (!bIFrame) {
            return APP_SUCCESS;
        }
        pCtx->bWaitKeyFrame = APP_FALSE;
        APP_LOG("UVC: first key frame after stream start, chn=%d", s32VeChn);
    }

    {
        /* Print enqueue information for the first 3 frames to confirm 'encoded frames really reach the UVC layer'.
         * The leading bytes are printed as well: a valid MJPEG frame must start with FF D8. */
        static APP_U32 s_u32PushLog = 0;
        if (s_u32PushLog < 3) {
            APP_LOG("UVC: push frame chn=%d fmt=%d len=%u pts=%llu head=%02x%02x%02x%02x",
                    s32VeChn, pCtx->stCfg.eFormat, u32Len, (unsigned long long)u64Pts,
                    (u32Len > 0) ? pu8Data[0] : 0u, (u32Len > 1) ? pu8Data[1] : 0u,
                    (u32Len > 2) ? pu8Data[2] : 0u, (u32Len > 3) ? pu8Data[3] : 0u);
            s_u32PushLog++;
        }
    }

    return com_uvc_cache_put(pCtx, pu8Data, u32Len, u64Pts, u64StereoPts, bIFrame);
}

/**
 * @brief Hand the latest stereo depth map to the YUY2 depth channel.
 *
 * The map is copied under stDepthMtx; the packer thread converts it to RVLD and pushes the fixed-size
 * carrier into the normal cache. Called from the stereo output thread, so it stays non-blocking.
 */
APP_S32 com_uvc_sendDepth(COM_UVC_HANDLE hUvc, const APP_U16 *pu16Depth,
                         APP_U32 u32Width, APP_U32 u32Height, APP_U64 u64Pts)
{
    COM_UVC_CTX_S *pUvc = (COM_UVC_CTX_S *)hUvc;
    COM_UVC_CHN_S *pCtx = NULL;
    APP_U32 i;

    if (!pUvc) {
        return APP_SUCCESS;     /* UVC disabled / not opened: silently degrade. */
    }
    if (!pu16Depth) {
        return APP_ERR_POINTER_INVALID;
    }

    for (i = 0; i < pUvc->u32ChnCnt; i++) {
        if (pUvc->astChn[i].bOpened && pUvc->astChn[i].stCfg.bIsDepth) {
            pCtx = &pUvc->astChn[i];
            break;
        }
    }
    if (!pCtx) {
        return APP_SUCCESS;     /* No depth UVC output configured. */
    }
    if (u32Width != pCtx->stCfg.u32Width || u32Height != pCtx->stCfg.u32Height) {
        static APP_U32 s_u32SizeWarn = 0;
        if (s_u32SizeWarn < 3) {
            APP_LOG_WAR("UVC depth: %ux%u does not match channel %ux%u, frame dropped",
                        u32Width, u32Height, pCtx->stCfg.u32Width, pCtx->stCfg.u32Height);
            s_u32SizeWarn++;
        }
        return APP_ERR_INVALID_PARAM;
    }

    pthread_mutex_lock(&pCtx->stDepthMtx);
    /* This channel has a single buffer, not a queue: if the carrier thread has
     * not consumed the previous frame yet, that frame is about to be lost.  Count
     * it so the loss can be attributed to this stage.  bDepthValid is cleared on
     * consumption, so this only fires for genuine overwrites. */
    if (pCtx->bDepthValid) {
        pCtx->u64DepthOverwritten++;
    }
    pCtx->u64DepthIn++;
    memcpy(pCtx->pu16Depth, pu16Depth, (size_t)pCtx->u32DepthPixels * sizeof(APP_U16));
    pCtx->u64DepthPtsUs = u64Pts;
    pCtx->u64DepthSeqIn++;      /* tells the carrier thread this is a new frame */
    pCtx->bDepthValid = APP_TRUE;
    pthread_mutex_unlock(&pCtx->stDepthMtx);

    return APP_SUCCESS;
}

/**
 * @brief Query whether the UVC output corresponding to the specified VENC channel is currently streaming.
 *
 * @param[in] hUvc     UVC module handle, may be NULL (returns APP_FALSE directly in that case).
 * @param[in] s32VeChn VENC channel number to query.
 *
 * @return APP_TRUE if that channel is streaming; APP_FALSE if the channel does not exist, the handle is NULL, or it is not streaming.
 *
 * @note Reads bStreaming without locking: the flag is set to FALSE only by the event/frame threads and set to TRUE by
 *       the STREAMON path; reading a momentarily stale value has no impact on the caller's use (deciding whether to skip sending).
 */
APP_BOOL com_uvc_isStreaming(COM_UVC_HANDLE hUvc, APP_S32 s32VeChn)
{
    COM_UVC_CTX_S *pUvc = (COM_UVC_CTX_S *)hUvc;
    COM_UVC_CHN_S *pCtx = com_uvc_find_chn(pUvc, s32VeChn);

    return (pCtx && pCtx->bStreaming) ? APP_TRUE : APP_FALSE;
}

/**
 * @brief De-initialize the UVC output service: stop all channel threads and release the module context.
 *
 * @param[in] hUvc UVC module handle, may be NULL.
 *
 * @return Always returns APP_SUCCESS.
 *
 * @note Each channel's de-init internally joins the event/frame threads, stops the stream, and closes the device node, so this function
 *       may take time (at least one usleep(100ms) per channel).
 * @note The handle becomes invalid immediately after the call; calling with a NULL handle is a safe no-op.
 */
APP_S32 com_uvc_deinit(COM_UVC_HANDLE hUvc)
{
    COM_UVC_CTX_S *pUvc = (COM_UVC_CTX_S *)hUvc;
    APP_U32 i;

    if (NULL == pUvc) {
        return APP_SUCCESS;
    }

    /* De-initialize channel by channel (internally joins threads and closes the fd), then release the module context itself. */
    for (i = 0; i < pUvc->u32ChnCnt; i++) {
        com_uvc_chn_deinit(&pUvc->astChn[i]);
    }

    free(pUvc);
    return APP_SUCCESS;
}
