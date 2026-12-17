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
 * @file    media_thread_base.h
 * @brief   L2 media control layer -- bitstream/frame capture thread interface declarations (IMU excluded, see media_imu.h).
 *
 * This file declares the start and stop interfaces of the capture threads at channel granularity, covering VENC bitstream, JPEG snapshot,
 * IVES motion detection frame fetch, SKEL frame fetch, Audio AI/AO, RGN timestamp refresh, grid composition
 * (multi-grid display) and on-demand JPEG snapshot; IMU capture has been moved to media_imu.h.
 *
 * Key design points:
 *   - one slot per channel: each SDK channel has its own MEDIA_*_CHN_THREAD_S,
 *     bUsed means the slot is taken and bRunning means the thread should keep running; keeping them separate lets
 *     a channel be stopped and rebuilt individually at runtime without affecting the others;
 *   - the start interface only creates the thread and does not create/start the SDK channel; the stop interface
 *     sets the exit flag and joins, and only after the thread exits may the caller destroy the SDK channel;
 *   - threads access IVPS/VENC indirectly through the handles in MEDIA_CONTEXT_S; when a handle is temporarily unavailable
 *     (initialization not finished or a switch in progress) the thread backs off and retries;
 *   - all thread functions return NULL, and their exit condition is decided by their own control flags.
 */
#ifndef _MEDIA_THREAD_BASE_H_
#define _MEDIA_THREAD_BASE_H_

#ifdef __cplusplus
extern "C" {
#endif
#include <pthread.h>
#include "sdk_hal_base.h"
#include "sdk_hal_ivps.h"
#include "sdk_hal_multigridedisp.h"
#include "sdk_hal_venc.h"
#include "sdk_hal_ives.h"
#include "sdk_hal_skel.h"
#include "sdk_hal_rgn.h"
#include "com_rtsp.h"
#include "com_uvc.h"
#include "com_bitmap_gen.h"

/* Forward declaration; the full definition is in media_flow.h. */
typedef struct MEDIA_CONTEXT_S MEDIA_CONTEXT_S;

/* RGN timestamp refresh period (microseconds). */
#define MEDIA_RGN_TIME_UPDATE_INTERVAL_US   (1000 * 1000)

/*==============================================================================
 * Thread context definitions
 *============================================================================*/
#define MEDIA_IVES_CHN_NUM APP_MD_CHN_NUM  /* Upper bound of IVES channels (one independent frame-fetch thread per channel) */
#define MEDIA_SKEL_CHN_NUM APP_SKEL_CHN_NUM  /* Upper bound of SKEL channels (one independent frame-fetch thread per channel) */
#define MEDIA_RGN_TIME_CHN_NUM SDK_HAL_OSD_MAX_REGION_NUM  /* Upper bound of timestamp refresh threads */

/** @brief Multi-camera grid composition (media_front_ppl): one tile input per sensor. */
#define MEDIA_GRIDDISP_MAX_TILE   APP_MAX_CAMERA_NUM

/* Grid tile OSD geometry. The composer burns two label groups into every tile:
 *   - camera id, top-left, rendered once at start-up;
 *   - frame PTS, bottom-left, rewritten per composed frame.
 * One ASCII digit at font size 96 (6x the built-in 8x16 font) is 48x96 px; the
 * 96x128 canvas leaves a margin on every side.
 *
 * "pts=%llu us" can reach 27 glyphs for a full 64-bit value (and 17-20 glyphs
 * over hours/days of uptime). At font size 32 (2x the built-in 8x16 font) one
 * glyph is 16x32 px, so 27 glyphs occupy 432x32 px; the 480x48 canvas leaves
 * 16 px horizontal and 8 px vertical margins and fits any tile cleanly without
 * clipping. */
#define MEDIA_RGN_CAM_ID_CANVAS_W   96
#define MEDIA_RGN_CAM_ID_CANVAS_H   128
#define MEDIA_RGN_CAM_ID_FONT_SIZE  96
#define MEDIA_RGN_CAM_ID_GLYPH_X    16
#define MEDIA_RGN_CAM_ID_GLYPH_Y    16
#define MEDIA_RGN_CAM_ID_POS_X      16
#define MEDIA_RGN_CAM_ID_POS_Y      16

#define MEDIA_RGN_PTS_CANVAS_W      480
#define MEDIA_RGN_PTS_CANVAS_H      48
#define MEDIA_RGN_PTS_FONT_SIZE     32
#define MEDIA_RGN_PTS_GLYPH_X       16
#define MEDIA_RGN_PTS_GLYPH_Y       8
#define MEDIA_RGN_PTS_POS_X         16
#define MEDIA_RGN_PTS_POS_Y         16

/* PTS-match history window (frames per tap) used when [StereoDepth] pts_sync_enable=1: the stereo
 * pipeline runs 2-3 frames behind the solo taps depending on the launch schedule, so four slots
 * (ages 0..3) are needed to cover the worst case; three would only reach 2 frames and still miss
 * by one period. This is also the compile-time depth of the astLag ring below; whether matching
 * runs at all is carried by u32LagCap (0 = off), not by the array size. */
#define MEDIA_GRIDDISP_LAG_WINDOW    4u


/* Maximum allowed input PTS deviation before grid composition (microseconds).
 * Exceeding it means this group of tap frames was not captured at the same moment; drop the round and fetch again to avoid a torn mosaic.
 * Default 100us: suitable for boards with PWM/GPIO hardware sync (measured 3~20us).
 * Without sync (sensors free-running) the phase difference is at ms level, the check keeps failing and dropping, and the grid produces no image;
 * in that case enable multi-camera sync first, or raise this threshold as needed. */
#define MEDIA_GRIDDISP_PTS_TOL_US   100

/* Frame-to-frame PTS jump guard for one tap.
 *
 * MEDIA_GRIDDISP_PTS_TOL_US above compares the taps *within* one composed
 * round; this one compares *successive* frames of the same tap, which catches a
 * stalled or restarted sensor, a duplicated frame, or a PTS discontinuity that
 * the intra-round check cannot see (all taps would stay consistent with each
 * other while the whole group jumps).
 *
 * 50 ms = 1.5 frame periods at 30 fps: normal jitter stays well below it, while
 * a genuinely missed frame (33 ms) plus scheduling noise trips it.  Set to 0 to
 * disable.
 */
#define MEDIA_GRIDDISP_PTS_JUMP_US  50000

/* Default stereo-tile vs tap-group distance (us) used for the mismatch
 * diagnostic in the composer. */
#define MEDIA_GRIDDISP_TILE_PTS_TOL_US  16666

/* Frame-rate evaluation window for the merge inputs and the composed output (microseconds).
 *
 * Every tap and the canvas are sampled over this window and reported as min/avg/max instead of a
 * life-time average, so a short stall cannot be hidden by hours of normal running.  The counters
 * are reset at each window boundary; cmd status shows the last completed window.
 * 10 s keeps the sample count meaningful at 30 fps (about 300 frames per tap). */
#define MEDIA_GRIDDISP_FPS_WINDOW_US  10000000ULL

/**
 * @brief min/avg/max frame-rate snapshot over one statistics window.
 *
 * The rate is derived from inter-frame periods, not from a frame counter over elapsed time:
 * avg is computed by the reader from u32Frames and u64SpanUs, min comes from the longest period
 * and max from the shortest, so a single delayed or duplicated frame is visible.
 */
typedef struct {
    APP_U32 u32Frames  ;          /* Frames counted in the window (period samples) */
    APP_U32 u32DtMinUs ;          /* Shortest inter-frame period in the window (0 = none yet) */
    APP_U32 u32DtMaxUs ;          /* Longest inter-frame period in the window */
    APP_U64 u64SpanUs  ;          /* Wall time covered by the window (filled at the boundary) */
} MEDIA_FPS_WINDOW_S;

/**
 * @brief Common context of the media service worker threads.
 */
typedef struct {
    volatile APP_BOOL bRunning       ;           /* Thread running flag */
    pthread_t        tid            ;           /* Thread handle */
    APP_U64           u64LoopCount   ;           /* Loop count statistics */
    APP_U64           u64FailCount   ;           /* Failure count statistics */
    APP_U64           u64TimeOutCount;           /* Frame fetch timeout count statistics */
} MEDIA_THREAD_CTX_S;

/**
 * @brief VENC single-channel bitstream fetch thread context.
 *
 * Design goals:
 * - one independent thread per H26x stream, channels are decoupled;
 * - switching the resolution of one channel does not affect the others.
 */
typedef struct {
    volatile APP_BOOL       bRunning       ;     /* Thread running flag */
    APP_BOOL                bUsed          ;     /* Whether the slot is in use */
    pthread_t              tid            ;     /* Thread handle */
    APP_S32                 s32VeChn       ;     /* VENC channel number */
    VENC_HANDLE            hVenc          ;     /* VENC handle */
    RTSP_HANDLE            hRtsp          ;     /* RTSP handle (stream_out_mode=RTSP) */
    COM_UVC_HANDLE         hUvc           ;     /* UVC handle (stream_out_mode=UVC) */
    SDK_HAL_VENC_CHN_CFG_S stVencChnCfg   ;     /* VENC channel configuration (copy) */
    volatile APP_U64       *pu64LastPts    ;     /* Points to the media context latest bitstream PTS (for IMU timestamp sync checks) */
    volatile APP_U64       *pu64ScenePts   ;     /* Grid channel only: points to the canvas VIN PTS; overrides the encoder PTS in AXTS */
    volatile APP_U64       *pu64StereoPts  ;     /* Grid channel only: points to the stereo tile VIN PTS carried in AXTS ver=2 */
    APP_U64                 u64LoopCount   ;     /* Loop count statistics */
    APP_U64                 u64FailCount   ;     /* Failure count statistics */
    APP_U64                 u64TimeOutCount;     /* Frame fetch timeout count statistics */
    const struct MEDIA_CONTEXT_S *pMediaCtx;     /* Back-pointer for read-only diagnostic snapshots (TSYNC) */
} MEDIA_VENC_CHN_THREAD_S;

/**
 * @brief IVES single-channel frame fetch thread context.
 *
 * Design goals:
 * - one independent thread per IVES motion detection channel, channels are decoupled;
 * - switching the resolution of one channel does not affect the others.
 */
typedef struct {
    volatile APP_BOOL bRunning       ;           /* Thread running flag */
    APP_BOOL          bUsed          ;           /* Whether the slot is in use */
    pthread_t        tid            ;           /* Thread handle */
    APP_S32 s32IvesChnIdx  ;           /* IVES motion detection channel index (corresponds to pIvesMdChnCfg[]) */
    APP_S32           s32IvpsGrp     ;           /* Associated IVPS group number */
    APP_S32           s32IvpsChn     ;           /* Associated IVPS channel number */
    APP_S32          mdChn          ;           /* IVES motion detection channel number */
    APP_U32           u32MdWidth     ;           /* Motion detection window width */
    APP_U32           u32MdHeight    ;           /* Motion detection window height */
    APP_U32           u32MbSize      ;           /* Motion detection macroblock size (width equals height) */
    IVES_HANDLE      hIves          ;           /* IVES handle */
    IVPS_HANDLE      *pIvps         ;           /* IVPS handle pointer (points to pstMediaCtx->hIvps and follows its value after initialization) */
    APP_U64           u64LoopCount   ;           /* Loop count statistics */
    APP_U64           u64FailCount   ;           /* Failure count statistics */
    APP_U64           u64TimeOutCount;           /* Frame fetch timeout count statistics */
    APP_U64           u64MotionFrames;           /* Number of frames containing at least one motion macroblock */
    APP_BOOL          bMotionActive  ;           /* Last reported motion state (used for log edge detection) */
} MEDIA_IVES_CHN_THREAD_S;

/**
 * @brief SKEL single-channel frame fetch thread context.
 *
 * Design goals:
 * - one independent thread per SKEL channel, channels are decoupled;
 * - switching the resolution of one channel does not affect the others.
 */
typedef struct {
    volatile APP_BOOL bRunning       ;           /* Thread running flag */
    APP_BOOL          bUsed          ;           /* Whether the slot is in use */
    pthread_t        tid            ;           /* Thread handle */
    APP_S32 s32SkelChnIdx  ;           /* SKEL channel index (corresponds to pSkelChnCfg[]) */
    APP_S32           s32IvpsGrp     ;           /* Associated IVPS group number */
    APP_S32           s32IvpsChn     ;           /* Associated IVPS channel number */
    SKEL_HANDLE      hSkel          ;           /* SKEL handle */
    IVPS_HANDLE      *pIvps         ;           /* IVPS handle pointer (points to pstMediaCtx->hIvps and follows its value after initialization) */
    APP_U64           u64LoopCount   ;           /* Loop count statistics */
    APP_U64           u64FailCount   ;           /* Failure count statistics */
    APP_U64           u64TimeOutCount;           /* Frame fetch timeout count statistics */
} MEDIA_SKEL_CHN_THREAD_S;

/**
 * @brief RGN timestamp refresh thread context.
 */
typedef struct {
    volatile APP_BOOL      bRunning       ;           /* Thread running flag */
    APP_BOOL               bUsed          ;           /* Whether the slot is in use */
    pthread_t             tid            ;           /* Thread handle */
    APP_U32                u32HandleId    ;           /* RGN handle ID */
    RGN_HANDLE            hRgn           ;           /* RGN management handle */
    SDK_HAL_PIXEL_FORMAT_E eFormat       ;           /* Timestamp canvas format */
    COM_BITMAP_GEN_ATTR_S stBitmapAttr   ;           /* Timestamp bitmap generation attributes */
    APP_U64                u64LoopCount   ;           /* Loop count statistics */
    APP_U64                u64FailCount   ;           /* Failure count statistics */
} MEDIA_RGN_TIME_THREAD_S;

typedef struct {
    volatile APP_BOOL bRunning     ;                      /* Thread running flag */
    pthread_t        tid          ;                      /* Thread handle */
    APP_VOID         *pstMediaCtx  ;                      /* Owning MEDIA_CONTEXT_S */
    IVPS_HANDLE     *ppIvps       ;                      /* IVPS handle for the input taps (owned by the media context) */
    MULTIGRIDEDISP_HANDLE hGridDisp;                     /* Grid display service handle (owned by the media context) */
    APP_U32           u32TapNum    ;                      /* Number of input taps */
    APP_S32           as32IvpsGrp[MEDIA_GRIDDISP_MAX_TILE];  /* IVPS group number of each tap */
    APP_S32           as32IvpsChn[MEDIA_GRIDDISP_MAX_TILE];  /* IVPS channel number of each tap */
    APP_S32           s32VencChn   ;                      /* VENC channel number the canvas is sent to */
    APP_U64           u64LoopCount ;                      /* Number of successfully composed frames */
    APP_U64           u64FailCount ;                      /* Number of failed compositions */
    APP_U64           u64TimeOutCount;                    /* Input not grouped (missing frames) count */
    APP_U64           u64PtsCheckCount;                   /* Number of completed input PTS check rounds */
    APP_U64           u64PtsDropCount ;                   /* Number of rounds dropped due to PTS deviation */
    APP_U64           u64PtsLastSpreadUs;                 /* RAW input PTS spread in the latest composed round (sensor skew) */
    APP_U64           u64PtsMaxSpreadUs ;                 /* Maximum RAW input PTS spread ever seen in composed rounds */
    APP_U64           u64PickSpreadUs ;                   /* Spread of the frames the match picked (this canvas) */
    APP_U64           u64PickSpreadMaxUs;                 /* Worst picked spread observed */
    APP_U64           u64PtsJumpCount ;                   /* Frame-to-frame PTS jumps over MEDIA_GRIDDISP_PTS_JUMP_US */
    APP_U64           u64PtsJumpMaxUs ;                   /* Largest single-frame PTS jump seen */
    APP_U64           au64PtsPrevUs[MEDIA_GRIDDISP_MAX_TILE]; /* Previous frame PTS per tap, 0 = none yet */
    /* What the DROPPED rounds looked like: u64PtsLast/MaxSpreadUs only track
     * composed rounds, so they stay healthy-looking during a rejection storm.
     * Buckets are round(spread / frame_period): 0=<0.5, 1, 2, 3 frames,
     * 4=4-5, 5=6-9, 6=10-99, 7=>=100. */
    APP_U64           u64DropSpreadMinUs ;                /* Smallest spread among dropped rounds, 0 = none yet */
    APP_U64           u64DropSpreadMaxUs ;                /* Largest spread among dropped rounds */
    APP_U32           au32DropSpreadBucket[8] ;           /* Dropped-round spread histogram (frame periods) */

    /* Tap history window ([StereoDepth] pts_sync_enable): each tap keeps a window of
     * history and the composer stitches the frame whose VIN PTS is nearest to
     * the stereo tile's own VIN PTS.  A fixed ring depth cannot do this: the
     * offset between the stereo pipeline and the taps varies per launch
     * (2 or 3 frames), so a fixed depth aligns only when it happens to match.
     * Ownership: the ring owns every frame it holds.  A picked frame stays in
     * the ring (the same tile may be stitched twice when depth runs slower);
     * one frame enters and the oldest is released per round, so fetch/release
     * stays balanced even while the window is still filling. */
    APP_U32           u32LagCap;                              /* Ring capacity, 0 = match disabled */
    SDK_HAL_VIDEO_FRAME_S astLag[MEDIA_GRIDDISP_MAX_TILE][MEDIA_GRIDDISP_LAG_WINDOW];
    APP_U32           au32LagCount[MEDIA_GRIDDISP_MAX_TILE];/* Filled slots */
    APP_U64           u64LagSkip;                             /* Rounds that could not pick (window not filled yet) */
    APP_U64           u64LagResidualUs;                       /* PTS distance of the latest pick to the tile */
    APP_U64           u64LagResidualMaxUs;                    /* Worst PTS distance observed */
    /* Frame-rate evaluation (MEDIA_GRIDDISP_FPS_WINDOW_US): current accumulators + last snapshot.
     * Tap periods are measured on the VIN PTS of the frames handed to this thread, i.e. the input
     * rate seen right before composition; these counters are independent of the PTS checks above,
     * which stop updating when sync_mode=0. */
    APP_U64              u64FpsWinStartUs ;               /* Start of the current FPS window (global PTS) */
    APP_U64              au64FpsPrevUs[MEDIA_GRIDDISP_MAX_TILE]; /* Previous input PTS per tap (FPS window) */
    MEDIA_FPS_WINDOW_S  astFpsWin[MEDIA_GRIDDISP_MAX_TILE];     /* Current window, per tap */
    MEDIA_FPS_WINDOW_S  astFpsLast[MEDIA_GRIDDISP_MAX_TILE];    /* Last completed window, per tap */
    APP_U64              u64ComposeFpsPrevUs;             /* Previous canvas PTS (FPS window) */
    MEDIA_FPS_WINDOW_S  stComposeFpsWin;                 /* Current window, composed output */
    MEDIA_FPS_WINDOW_S  stComposeFpsLast;                /* Last completed window, composed output */
    APP_U32           u32TileOsdId ;                      /* OSD group id of the static tile numbers (top-left) */
    APP_U32           u32PtsOsdId  ;                      /* OSD group id of the dynamic seq/pts labels (bottom-left) */
    APP_BOOL          bOsdReady    ;                      /* Both groups were registered successfully */
} MEDIA_GRIDDISP_THREAD_S;

/** @brief Maximum number of manual snapshot requests that can be queued before returning busy. */
#define MEDIA_JPEG_MANUAL_REQ_MAX   8

/* Snapshot frames kept on disk per JPEG channel: only the first frames are needed
 * to confirm streaming; writing the whole 1fps bitstream would fill the program
 * working directory. */
#define MEDIA_JPEG_SAVE_FRAMES      4

/**
 * @brief On-demand JPEG snapshot thread context (media_front_ppl).
 *
 * The thread normally sleeps on a condition variable and is woken only when the "capjpeg" command posts a request; it then takes one frame from that camera
 * snapshot IVPS tap and encodes it directly with AX_VENC_JpegEncodeOneFrame() (no VENC channel is created).
 * Requests queue in a ring of slots, so consecutive commands are not lost; the camera index travels with each slot.
 */
typedef struct {
    volatile APP_BOOL bRunning    ;                      /* Thread running flag */
    pthread_t        tid         ;                      /* Thread handle */
    APP_VOID         *pstMediaCtx ;                      /* Owning MEDIA_CONTEXT_S */
    pthread_mutex_t  tLock       ;                      /* Protects the request ring and counters */
    pthread_cond_t   tCond       ;                      /* Wakes up when a snapshot request is queued */
    APP_U8            au8ReqCam[MEDIA_JPEG_MANUAL_REQ_MAX];  /* Queued camera indices */
    APP_U32           u32ReqHead  ;                      /* Ring head (dequeue side) */
    APP_U32           u32ReqTail  ;                      /* Ring tail (enqueue side) */
    APP_U64           u64Done     ;                      /* Number of completed snapshots */
    APP_U64           u64Fail     ;                      /* Number of failed snapshots */
} MEDIA_JPEG_MANUAL_THREAD_S;


/**
 * @brief   Start the bitstream capture threads of all enabled H26x VENC channels.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (empty context/handle, missing configuration,
 *          channel count out of range, or no H26x channel enabled).
 *
 * @note    Threads are created only for channels with bChnEnable and an H264/H265 codec type; JPEG channels
 *          are handled by media_jpeg_getStreamStart(), and the two never overlap.
 */
APP_S32 media_venc_getStreamStart(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief   Start the JPEG snapshot bitstream capture thread.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (no JPEG channel or thread creation failed).
 *
 * @note    Multiple JPEG channels share one thread slot (stJpegThread), so the thread is created only
 *          once here; inside, the thread loops over all JPEG channels to fetch streams.
 */
APP_S32 media_jpeg_getStreamStart(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief   Start the frame fetch threads of all enabled IVES motion detection channels.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note    IVES channels and the IVPS channels they consume correspond in order through eFunc==MEIDA_IVPS_CHN_FUNC_IVES,
 *          and when the two counts differ, threads are created for the smaller one.
 */
APP_S32 media_ives_ivps_getFrameStart(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief   Start the frame fetch threads of all enabled SKEL channels.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note    SKEL channels correspond in order to the IVPS channels with eFunc==MEIDA_IVPS_CHN_FUNC_SKEL.
 */
APP_S32 media_skel_ivps_getFrameStart(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief   Start the multi-camera grid composition thread (media_front_ppl).
 *
 *          The thread fetches one frame from every non-direct tile tap (IVPS channel), scales it into the corresponding
 *          grid cell of the shared canvas, and sends it to VENC as a normal frame (UNLINK mode). The composed bitstream is output
 *          by a dedicated VENC channel; it is multiple pictures tiled into one buffer, not AVS stitching.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (no usable tap and depth visualization disabled).
 *
 * @note    Taps are provided by IVPS channels with eFunc==MEIDA_IVPS_CHN_FUNC_AVS; in pure stereo mode
 *          there is no tap, and the canvas is filled from depth visualization frames instead.
 */
APP_S32 media_griddisp_start(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief   Stop the multi-camera grid composition thread.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (null context).
 *
 * @note    Clears bRunning and joins; the thread returns the tap frames it fetched when it exits.
 */
APP_S32 media_griddisp_stop(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief   Start the on-demand JPEG snapshot thread.
 *
 *          The thread normally blocks on a condition variable and is woken only after media_jpeg_manual_trigger()
 *          posts a request, so it uses almost no CPU while idle.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success (also returned when there is no snapshot tap, but no thread is created);
 *          APP_ERR_* on failure.
 */
APP_S32 media_jpeg_manual_start(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief   Stop the on-demand JPEG snapshot thread.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (null context).
 *
 * @note    Wake the condition variable, then join, then destroy the lock and condition variable; after this call the instance cannot
 *          be triggered again unless it is started again.
 */
APP_S32 media_jpeg_manual_stop(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief   Post one on-demand JPEG snapshot request (used by the "capjpeg" command).
 *
 * @param[in] pstMediaCtx  Media runtime context.
 * @param[in] u32CamIdx    Camera index used for frame fetch, which selects the snapshot tap.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (thread not running / no tap for that camera /
 *          request queue full).
 *
 * @note    This interface may be called from any thread; a mutex protects the ring request queue.
 */
APP_S32 media_jpeg_manual_trigger(MEDIA_CONTEXT_S *pstMediaCtx, APP_U32 u32CamIdx);

/**
 * @brief   Start the Audio AI bitstream capture thread.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success (also returned when audio is not initialized, but no thread is created);
 *          APP_ERR_* on failure.
 */
APP_S32 media_audio_getStreamStart(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief   Start the bitstream capture thread of the specified VENC H26x channel.
 *
 * @param[in] pstMediaCtx   Media runtime context.
 * @param[in] pstChnThread  Pre-allocated thread slot whose lifetime is managed by the caller.
 * @param[in] pChnCfg       VENC configuration of the channel, copied into the slot.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note    The slot is cleared and refilled as a whole, so the same slot must not be started twice;
 *          RTSP mode requires a valid hRtsp, while UVC mode allows a degraded start when no host is present.
 */

APP_S32 media_venc_chn_getStreamStart(MEDIA_CONTEXT_S *pstMediaCtx,
                                      MEDIA_VENC_CHN_THREAD_S *pstChnThread,
                                      const SDK_HAL_VENC_CHN_CFG_S *pChnCfg);

/**
 * @brief   Stop the bitstream capture thread of the specified VENC H26x channel.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 * @param[in] s32VeChn     Target VENC channel number.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (no matching thread slot).
 *
 * @note    Finds the slot by channel number, sets the exit flag and joins, then clears the slot; it must be used to stop
 *          the stream before a resolution switch so no thread is still fetching when the SDK channel is destroyed.
 */
APP_S32 media_venc_chn_getStreamStop(MEDIA_CONTEXT_S *pstMediaCtx, APP_S32 s32VeChn);

/**
 * @brief   Start the frame fetch thread of the specified IVES motion detection channel.
 *
 * @param[in] pstMediaCtx    Media runtime context.
 * @param[in] pstChnThread   Pre-allocated thread slot.
 * @param[in] s32IvesChnIdx  IVES MD channel index (corresponds to pIvesMdChnCfg[]).
 * @param[in] s32IvpsGrp     IVPS group number used for frame fetch.
 * @param[in] s32IvpsChn     IVPS channel number used for frame fetch.
 * @param[in] pMdCfg         MD configuration of the IVES channel.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note    The IVPS handle is kept in the slot as a pointer to pointer (pIvps) and the thread re-dereferences it every round,
 *          so a temporarily NULL handle during a resolution switch does not cause a dangling pointer.
 */
APP_S32 media_ives_ivps_chn_getFrameStart(MEDIA_CONTEXT_S *pstMediaCtx,
                                      MEDIA_IVES_CHN_THREAD_S *pstChnThread,
                                      APP_S32 s32IvesChnIdx,
                                      APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn,
                                      const SDK_HAL_IVES_MD_CHN_CFG_S *pMdCfg);

/**
 * @brief   Stop the frame fetch thread of the specified IVES motion detection channel.
 *
 * @param[in] pstMediaCtx    Media runtime context.
 * @param[in] s32IvesChnIdx  IVES MD channel index.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (no matching thread slot).
 *
 * @note    Finds the slot by channel index, joins and then clears the slot.
 */
APP_S32 media_ives_ivps_chn_getFrameStop(MEDIA_CONTEXT_S *pstMediaCtx, APP_S32 s32IvesChnIdx);

/**
 * @brief   Start the frame fetch thread of the specified SKEL channel.
 *
 * @param[in] pstMediaCtx    Media runtime context.
 * @param[in] pstChnThread   Pre-allocated thread slot.
 * @param[in] s32SkelChnIdx  SKEL channel index.
 * @param[in] s32IvpsGrp     IVPS group number used for frame fetch.
 * @param[in] s32IvpsChn     IVPS channel number used for frame fetch.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note    Fetched frames are sent to NPU inference; when the queue is full frames are dropped instead of raising an error, see the thread implementation.
 */
APP_S32 media_skel_ivps_chn_getFrameStart(MEDIA_CONTEXT_S *pstMediaCtx,
                                      MEDIA_SKEL_CHN_THREAD_S *pstChnThread,
                                      APP_S32 s32SkelChnIdx,
                                      APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn);

/**
 * @brief   Stop the frame fetch thread of the specified SKEL channel.
 *
 * @param[in] pstMediaCtx    Media runtime context.
 * @param[in] s32SkelChnIdx  SKEL channel index.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure (no matching thread slot).
 *
 * @note    Finds the slot by channel index, joins and then clears the slot.
 */
APP_S32 media_skel_ivps_chn_getFrameStop(MEDIA_CONTEXT_S *pstMediaCtx, APP_S32 s32SkelChnIdx);

/**
 * @brief   Retained for compatibility: VENC batch bitstream fetch thread entry.
 *
 * @param[in] pArg  Thread argument (MEDIA_CONTEXT_S pointer).
 *
 * @return  Always returns NULL.
 *
 * @note    The per-channel thread implementation has replaced this batch entry; the declaration is kept only for old callers.
 */
APP_VOID *media_venc_getStreamThread(APP_VOID *pArg);

/**
 * @brief   JPEG bitstream capture thread entry.
 *
 * @param[in] pArg  Thread argument (MEDIA_CONTEXT_S pointer).
 *
 * @return  Always returns NULL; exits when stJpegThread.bRunning is cleared or the VENC stream ends.
 *
 * @note    The thread walks all JPEG channels and fetches streams in turn; fetched frames are written to disk only when
 *          dumpjpeg/snapshot is triggered and are returned immediately otherwise.
 */
APP_VOID *media_jpeg_getStreamThread(APP_VOID *pArg);

/**
 * @brief   Retained for compatibility: IVES batch frame fetch thread entry.
 *
 * @param[in] pArg  Thread argument (MEDIA_CONTEXT_S pointer).
 *
 * @return  Always returns NULL.
 *
 * @note    The per-channel thread implementation has replaced this batch entry; the declaration is kept only for old callers.
 */
APP_VOID *media_ives_ivps_getFrameThread(APP_VOID *pArg);

/**
 * @brief   IVES single-channel frame fetch thread entry.
 *
 * @param[in] pArg  Thread argument (MEDIA_IVES_CHN_THREAD_S pointer).
 *
 * @return  Always returns NULL; after bRunning is cleared it exits when the current round finishes.
 *
 * @note    Frames fetched in the current round must be returned before exit, otherwise VB blocks are exhausted.
 */
APP_VOID *media_ives_ivps_chn_getFrameThread(APP_VOID *pArg);

/**
 * @brief   Retained for compatibility: SKEL batch frame fetch thread entry.
 *
 * @param[in] pArg  Thread argument (MEDIA_CONTEXT_S pointer).
 *
 * @return  Always returns NULL.
 *
 * @note    The per-channel thread implementation has replaced this batch entry; the declaration is kept only for old callers.
 */
APP_VOID *media_skel_ivps_getFrameThread(APP_VOID *pArg);

/**
 * @brief   SKEL single-channel frame fetch thread entry.
 *
 * @param[in] pArg  Thread argument (MEDIA_SKEL_CHN_THREAD_S pointer).
 *
 * @return  Always returns NULL; after bRunning is cleared it exits when the current round finishes.
 *
 * @note    When the inference queue is full the frame is dropped and counted; this is not treated as a fatal error.
 */
APP_VOID *media_skel_ivps_chn_getFrameThread(APP_VOID *pArg);

/**
 * @brief   Audio AI bitstream capture thread entry.
 *
 * @param[in] pArg  Thread argument (MEDIA_CONTEXT_S pointer).
 *
 * @return  Always returns NULL; exits after stAudioThread.bRunning is cleared.
 *
 * @note    Captured PCM is distributed to all RTSP channels; in UVC mode there is no RTSP handle,
 *          so frames are only fetched and returned to keep the AI pipeline running.
 */
APP_VOID *media_audio_getStreamThread(APP_VOID *pArg);

/**
 * @brief   VENC H26x single-channel bitstream capture thread entry.
 *
 * @param[in] pArg  Thread argument (MEDIA_VENC_CHN_THREAD_S pointer).
 *
 * @return  Always returns NULL; exits when bRunning is cleared or the VENC stream ends.
 *
 * @note    After a successful fetch, the stream is dispatched by output backend: RTSP when an RTSP handle exists, otherwise UVC;
 *          the bitstream must be returned with releaseStream regardless of the dispatch result.
 */
APP_VOID *media_venc_chn_getStreamThread(APP_VOID *pArg);

/**
 * @brief   Stop the bitstream capture threads of all H26x VENC channels.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note    Sets the exit flag for each slot and joins; counters are accumulated before the slot is cleared.
 */
APP_S32 media_venc_getStreamStop(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief   Stop the JPEG snapshot bitstream capture thread.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note    The thread may be blocked in a VENC fetch, so join only returns after that call times out.
 */
APP_S32 media_jpeg_getStreamStop(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief   Stop the frame fetch threads of all IVES MD channels.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 */
APP_S32 media_ives_ivps_getFrameStop(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief   Stop the frame fetch threads of all SKEL channels.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 */
APP_S32 media_skel_ivps_getFrameStop(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief   Stop the Audio AI bitstream capture thread.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success (also returned when not running); APP_ERR_* on failure.
 */
APP_S32 media_audio_getStreamStop(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief   Start the Audio AO push/playback thread.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success (also returned when AO is not initialized or the thread is already running);
 *          APP_ERR_* on failure.
 */
APP_S32 media_audio_pushStreamStart(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief   Audio AO push/playback thread entry.
 *
 * @param[in] pArg  Thread argument (MEDIA_CONTEXT_S pointer).
 *
 * @return  Always returns NULL; returns after the prompt tone finishes playing and the exit signal is seen.
 *
 * @note    Reuses the AO handle established by media_flow and does not call ao_setup/teardown here,
 *          avoiding a conflict with the AO lifecycle of the main pipeline.
 */
APP_VOID *media_audio_pushStreamThread(APP_VOID *pArg);

/**
 * @brief   Stop the Audio AO push/playback thread.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 */
APP_S32 media_audio_pushStreamStop(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief   Start the RGN timestamp refresh threads.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success (also returned when no OSD handle needs refreshing);
 *          APP_ERR_* on failure.
 *
 * @note    Threads are created only for handles with bEnable and a TYPE canvas source (built-in bitmap generation);
 *          one thread per handle, and the handle index is the RGN handle id.
 */
APP_S32 media_rgn_timeUpdateStart(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief   RGN timestamp refresh thread entry.
 *
 * @param[in] pArg  Thread argument (MEDIA_RGN_TIME_THREAD_S pointer).
 *
 * @return  Always returns NULL; exits when bRunning is cleared, the canvas is unavailable or the size check fails.
 *
 * @note    On exit it prints the total refresh and failure counts; the thread does not destroy the RGN handle.
 */
APP_VOID *media_rgn_timeUpdateThread(APP_VOID *pArg);

/**
 * @brief   Update the RGN timestamp thread attributes and restart that thread.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 * @param[in] u32HandleId  RGN handle ID.
 * @param[in] pCfg         New configuration of the handle (bitmap attributes and format).
 *
 * @return  APP_SUCCESS on success (does nothing when the slot is unused); APP_ERR_* on failure.
 *
 * @note    Stops the old thread and rebuilds with the new configuration; it must be called after a resolution switch, otherwise the timestamp keeps using
 *          the old font size/canvas size.
 */
APP_S32 media_rgn_updateTimeThreadAttr(MEDIA_CONTEXT_S *pstMediaCtx, APP_U32 u32HandleId, const SDK_HAL_RGN_HANDLE_CFG_S *pCfg);

/**
 * @brief   Stop the RGN timestamp refresh threads.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note    Walks all timestamp thread slots, joining and clearing each one.
 */
APP_S32 media_rgn_timeUpdateStop(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief   Initialize the PIP default configuration.
 *
 * @param[in] pstMediaCtx  Media runtime context.
 *
 * @return  APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note    No matching implementation is exported by this header at present; this comment keeps the original design note.
 */

#ifdef __cplusplus
}
#endif

#endif /* _MEDIA_THREAD_BASE_H_ */
