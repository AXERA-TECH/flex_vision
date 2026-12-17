/**************************************************************************************************
 *
 * Copyright (c) 2019-2024 Axera Semiconductor Co., Ltd. All Rights Reserved.
 *
 * This source file is the property of Axera Semiconductor Co., Ltd. and
 * may not be copied or distributed in any isomorphic form without the prior
 * written consent of Axera Semiconductor Co., Ltd.
 *
 **************************************************************************************************/

/**
 * @file    common_que.h
 * @brief   AX650 sample common layer (local copy in this project): VIN frame ring queue.
 *
 * @details
 * The common_sdk_hal directory is a vendored copy of the AX650 SDK sample common layer, mainly serving
 * the sample-level VIN/ISP initialization and frame fetch flow; it carries no business semantics.
 * Boundary contract with sdk_hal:
 *  - sdk_hal_xxx.h provides the external L3 business interfaces and hides AX_VIN/AX_ISP SDK details;
 *  - common_sdk_hal may only be reused inside sdk_hal; upper-layer business code must not include headers from this directory directly.
 *
 * Design points:
 *  - Ring buffer with fixed capacity QUEUE_SIZE; holds QUEUE_SIZE-1 elements in practice,
 *    always leaving one slot free to distinguish "queue empty" from "queue full", so no extra counter is needed;
 *  - Enqueue/dequeue wait on the not_full / not_empty condition variables, both for 2 seconds only,
 *    avoiding a permanent thread hang when streaming fails;
 *  - The queue only moves AX_IMG_INFO_T structures; the caller is responsible for allocating and releasing frame memory.
 */

#ifndef __COMMON_QUE_H__
#define __COMMON_QUE_H__

#include "ax_vin_api.h"
#include "common_type.h"
#include <stdio.h>
#include <pthread.h>

#define    QUEUE_SIZE      (8)

/**
 * @brief VIN frame queue control block.
 *
 * Classic counterless ring queue using "head/tail index + one free slot", capacity QUEUE_SIZE-1.
 * The structure itself may live in global/static storage; COMMON_QUEUE_Init() must be called before use.
 */
typedef struct {
    AX_IMG_INFO_T imgInfo[QUEUE_SIZE];  /* Queue elements: SDK frame info, shallow-copied only */
    AX_S32 flashFramePipeId;            /* Pipe number of the current element; a single value, not an array, valid only for the latest enqueue */
    AX_S32 head;                        /* Consumer index, points to the next element to dequeue */
    AX_S32 tail;                        /* Producer index, points to the next writable slot */
    pthread_mutex_t lock;               /* Mutex protecting head/tail/imgInfo/flashFramePipeId */
    pthread_cond_t not_empty;           /* Wakes the consumer when the queue turns non-empty */
    pthread_cond_t not_full;            /* Wakes the producer when the queue stops being full */
} Queue;

/**
 * @brief  Initialize the queue control block.
 * @param[out] q Queue to initialize; the caller provides the storage.
 * @return None.
 * @note   Must be called before Push/Pop; re-initializing the same queue leaks mutex/cond resources.
 */
void COMMON_QUEUE_Init(Queue *q);

/**
 * @brief  Push one frame to the queue tail.
 * @param[in,out] q                Queue control block.
 * @param[in]     flashFramePipeId Pipe number of the frame, recorded together with the frame.
 * @param[in]     pImgInfo         Frame info to enqueue; copied by value inside the function.
 * @return 0 on success; ETIMEDOUT means the queue is still full after waiting 2 seconds.
 * @note   Blocks on not_full when the queue is full; returns on timeout without overwriting old frames.
 */
int COMMON_QUEUE_Push(Queue *q, AX_S32 flashFramePipeId, AX_IMG_INFO_T *pImgInfo);

/**
 * @brief  Pop one frame from the queue head.
 * @param[in,out] q                 Queue control block.
 * @param[out]    nFlashFramePipeId Output the Pipe number of the frame.
 * @param[out]    pImgInfo          Output frame info; the caller is responsible for returning the frame memory afterwards.
 * @return 0 on success; ETIMEDOUT means the queue is still empty after waiting 2 seconds.
 * @note   Blocks on not_empty when the queue is empty and returns on timeout; the caller can use this to tell "no frame temporarily" from an error.
 */
int COMMON_QUEUE_Pop(Queue *q, AX_S32 *nFlashFramePipeId, AX_IMG_INFO_T *pImgInfo);

/**
 * @brief  Destroy the queue and release leftover frames.
 * @param[in,out] q Queue control block.
 * @return None.
 * @note   Calls AX_POOL_DecreaseRefCnt() on each frame not yet dequeued to return its VB reference,
 *         otherwise the VB pool leaks on exit; make sure no producer/consumer thread is still accessing the queue before calling.
 */
void COMMON_QUEUE_Destroy(Queue *q);

#endif