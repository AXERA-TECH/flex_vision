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
 * @file    media_cmd.h
 * @brief   L2 media control layer -- TCP command control flow interface declarations.
 *
 * This file declares the start/stop and dispatch interfaces of the local command service (listening on APP_CMD_PORT by default) and provides
 * online debugging capabilities such as resolution switching, HDR mode switching, image rotation, JPEG snapshot and status query.
 *
 * Key design points:
 *   - the command service uses a single-connection serial model: only one client is served at a time, commands are parsed line by line
 *     and executed synchronously, and the result is written straight back to the socket;
 *   - switch commands (resolution/rotation) stop the threads first, then change the configuration, rebuild the SDK channels and finally
 *     resume the threads, so the caller must ensure only one switch runs at a time;
 *   - RGN refresh scales by the resolution ratio and tolerates errors per handle, so one failing handle does not affect
 *     the refresh of the remaining handles.
 */
#ifndef _MEDIA_CMD_H_
#define _MEDIA_CMD_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_rtsp.h"
#include "sdk_hal_nt.h"
#include "sdk_hal_ivps.h"
#include "sdk_hal_venc.h"
#include "sdk_hal_ives.h"
#include "sdk_hal_skel.h"
#include "sdk_hal_audio.h"
#include "sdk_hal_base.h"
#include "sdk_hal_sensor.h"
#include <pthread.h>

/* Forward declaration; the full definition is in media_flow.h. */
typedef struct MEDIA_CONTEXT_S MEDIA_CONTEXT_S;

/**
 * @brief CMD command service thread context.
 */
typedef struct {
    APP_BOOL   bRunning;                         /* Thread running flag */
    pthread_t tid     ;                         /* Thread handle */
    APP_S32    listenFd;                         /* Listening socket */
    APP_S32    clientFd;                         /* Current client socket */
    volatile APP_BOOL bDumpJpeg;                 /* dumpjpeg capture command flag: APP_TRUE = capture the next frame */
} MEDIA_CMD_CTX_S;



/**
 * @brief RGN refresh trigger scenario.
 *
 * Different scenarios need different RGN types scaled: a resolution-only change can refresh the OSD alone, while a rotation change
 * swaps width and height, so OSD/POLYGON/MOSAIC must all be scaled as well.
 */
typedef enum {
    MEDIA_CMD_RGN_REFRESH_SCENE_RESOLUTION = 0,  /* Resolution switch: refresh the OSD only. */
    MEDIA_CMD_RGN_REFRESH_SCENE_ROTATION,        /* Rotation switch: refresh OSD/POLYGON/MOSAIC. */
    MEDIA_CMD_RGN_REFRESH_SCENE_BUTT
} MEDIA_CMD_RGN_REFRESH_SCENE_E;

/**
 * @brief RGN resolution-linked scaling parameters.
 */
typedef struct {
    APP_U32 u32SrcWidth;     /* Width before the switch. */
    APP_U32 u32SrcHeight;    /* Height before the switch. */
    APP_U32 u32DstWidth;     /* Width after the switch. */
    APP_U32 u32DstHeight;    /* Height after the switch. */
    MEDIA_CMD_RGN_REFRESH_SCENE_E enScene; /* Refresh trigger scenario. */
} MEDIA_CMD_RGN_REFRESH_SIZE_S;


/**
 * @brief Start the CMD command service thread.
 *
 * @param[in] pMediaCtx  Media context.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note Repeated calls are idempotent (returns success directly when bRunning is already set).
 */
APP_S32 media_cmd_start(MEDIA_CONTEXT_S *pMediaCtx);
/**
 * @brief Stop the CMD command service thread.
 *
 * @param[in] pMediaCtx  Media context.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note Set the exit flag first, then shutdown/close the listening and client sockets so that accept/recv
 *       return immediately, and join last; returns success directly when not started.
 */
APP_S32 media_cmd_stop(MEDIA_CONTEXT_S *pMediaCtx);

/**
 * @brief CMD command service thread entry.
 *
 * @param[in] pArg  Thread argument (MEDIA_CONTEXT_S pointer).
 *
 * @return Always returns NULL; exits when socket create/bind/listen fails or bRunning is cleared.
 *
 * @note Serves one client connection at a time; after the client disconnects it returns to accept and waits for a new connection.
 */
APP_VOID *media_cmd_thread(APP_VOID *pArg);

/**
 * @brief Parse and execute one CMD command.
 *
 * @param[in] pMediaCtx  Media context.
 * @param[in] nClientFd  Client socket descriptor used to write the result back.
 * @param[in] pCmdLine   Command string (without the newline).
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure; APP_ERR_FATAL means an exit command was received and
 *         the caller should end the command loop.
 *
 * @note The input is copied before splitting so the caller read-only buffer is not modified; an unknown command only gets a
 *       hint and does not return an error.
 */
APP_S32 media_cmd_process(MEDIA_CONTEXT_S *pMediaCtx, APP_S32 nClientFd, const APP_CHAR *pCmdLine);

/**
 * @brief Execute the resolution switch command.
 *
 * @param[in] pMediaCtx    Media context.
 * @param[in] u8StreamChn  Media-layer bitstream channel number (the channel seen by the user, not the SDK channel number).
 * @param[in] u32Width     Target width.
 * @param[in] u32Height    Target height.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note Returns success directly when the target resolution equals the current one; the switch briefly interrupts stream fetching on that channel,
 *       and only one switch should run at a time.
 */
APP_S32 media_cmd_switchResolution(MEDIA_CONTEXT_S *pMediaCtx, APP_U8 u8StreamChn, APP_U32 u32Width, APP_U32 u32Height);



/**
 * @brief Refresh the RGN on the specified IVPS target by the resolution ratio.
 *
 * @param[in] pMediaCtx    Media context.
 * @param[in] s32IvpsGrp   IVPS group number.
 * @param[in] s32IvpsChn   IVPS channel number; only RGNs bound to this channel are refreshed.
 * @param[in] pSize        Resolution parameters before and after the switch.
 *
 * @return APP_SUCCESS when all succeed; APP_ERR_* returns the first failure code.
 *
 * @note A single handle refresh failure only logs and continues with the remaining handles, and the first
 *       error code is returned at the end, so one abnormal RGN does not interrupt the whole refresh.
 */
APP_S32 media_cmd_rgn_refresh(MEDIA_CONTEXT_S *pMediaCtx, APP_S32 s32IvpsGrp, APP_S32 s32IvpsChn,
                             const MEDIA_CMD_RGN_REFRESH_SIZE_S *pSize);

/**
 * @brief Execute the HDR mode switch command.
 *
 * @param[in] pMediaCtx  Media context.
 * @param[in] u8CamIdx   Camera index.
 * @param[in] u8Mode     HDR mode (1=SDR, 2=HDR).
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note Returns directly when the target mode equals the current one; the actual rebuild is done by the HAL layer, and during the switch
 *       the bitstream of that sensor is interrupted.
 */
APP_S32 media_cmd_switchSHdr(MEDIA_CONTEXT_S *pMediaCtx, APP_U8 u8CamIdx, APP_U8 u8Mode);

/**
 * @brief Execute the VIN rotation switch command.
 *
 * @param[in] pMediaCtx  Media context.
 * @param[in] eRotation  HAL layer VIN rotation angle.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note When switching between the 0/180 and 90/270 groups, the VIN output width and height swap, so all downstream
 *       IVPS/VENC/SKEL/IVES channels must swap their width and height too, which makes it noticeably slower than the other commands.
 */
APP_S32 media_cmd_switchRot(MEDIA_CONTEXT_S *pMediaCtx, SDK_HAL_VIN_ROTATION_E eRotation);

/**
 * @brief Print the running status.
 *
 * @param[in] pMediaCtx  Media context.
 * @param[in] nClientFd  Client socket descriptor.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note The status text is assembled in a stack buffer (about 8KB), truncated when too long, and sent in one shot at the end.
 */
APP_S32 media_cmd_printStatus(MEDIA_CONTEXT_S *pMediaCtx, APP_S32 nClientFd);

#ifdef __cplusplus
}
#endif

#endif /* _MEDIA_CMD_H_ */
