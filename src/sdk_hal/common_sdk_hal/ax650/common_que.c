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
 * @file    common_que.c
 * @brief   AX650 sample common layer (local copy in this project): VIN frame ring queue implementation.
 * @details The queue passes AX_IMG_INFO_T between the VIN fetch-frame thread and business threads.
 *          The implementation is deliberately simple: fixed capacity, condition variable + 2 second timeout, shallow copy only,
 *          no memory management and no priority/frame-drop policy; the caller decides the frame-drop policy.
 */

#include "common_que.h"
#include "common_cam.h"
#include <pthread.h>
#include <string.h>
#include <errno.h>
#include "ax_sys_api.h"

/*
 * Wait timeout timestamps. Note: these two variables are file-level statics shared by all Queue instances,
 * so concurrent Push/Pop on multiple queues in the same process overwrite each other's timeout baseline.
 * The current project uses only one queue, so this is not fixed; change them to local variables if multi-queue is added later.
 */
static struct timespec pop_outtime;
static struct timespec push_outtime;

/**
 * @brief  Initialize the queue control block (clear head/tail and create synchronization primitives).
 * @param[out] q Queue to initialize.
 * @return None.
 * @note   Only initializes the synchronization objects and does not clear the imgInfo array; the tail/head
 *         consistency invariant guarantees stale data is never read.
 */
void COMMON_QUEUE_Init(Queue *q)
{
    q->head = 0;
    q->tail = 0;
    pthread_mutex_init(&q->lock, NULL);
    pthread_cond_init(&q->not_empty, NULL);
    pthread_cond_init(&q->not_full, NULL);
}

/**
 * @brief  Push one frame to the queue tail; wait at most 2 seconds when the queue is full.
 * @param[in,out] q                Queue control block.
 * @param[in]     flashFramePipeId Pipe number that owns the frame.
 * @param[in]     pImgInfo         Frame info to enqueue (copied by value).
 * @return 0 on success; ETIMEDOUT on wait timeout.
 * @note   Nothing is written when the call times out; the caller must return the frame's VB reference itself.
 */
int COMMON_QUEUE_Push(Queue *q, AX_S32 flashFramePipeId,  AX_IMG_INFO_T *pImgInfo)
{
    int ret = 0;
    /* Timeout baseline is now + 2s, recomputed on every call to avoid accumulation across waits */
    clock_gettime(CLOCK_REALTIME, &push_outtime);
    push_outtime.tv_sec += 2;

    pthread_mutex_lock(&q->lock);
    /* Keep one slot free: tail+1 reaching head means queue full */
    while ((q->tail + 1) % QUEUE_SIZE == q->head) {
        ret = pthread_cond_timedwait(&q->not_full, &q->lock, &push_outtime);
        if (ret) {
            if (ETIMEDOUT == ret) {
                /* Return immediately on timeout so the fetch-frame thread is not blocked */
                pthread_mutex_unlock(&q->lock);
                return ret;
            }
        }
    }

    memcpy(&(q->imgInfo[q->tail]), pImgInfo, sizeof(AX_IMG_INFO_T));
    /* Note: flashFramePipeId is stored as a single value, not per element; with mixed Pipes, pop returns the latest value */
    q->flashFramePipeId = flashFramePipeId;
    q->tail = (q->tail + 1) % QUEUE_SIZE;
    pthread_cond_signal(&q->not_empty);
    pthread_mutex_unlock(&q->lock);

    return ret;
}

/**
 * @brief  Pop one frame from the queue head; wait at most 2 seconds when the queue is empty.
 * @param[in,out] q                 Queue control block.
 * @param[out]    nFlashFramePipeId Output the frame's Pipe number.
 * @param[out]    pImgInfo          Output frame info.
 * @return 0 on success; ETIMEDOUT on wait timeout.
 * @note   After a successful return the frame reference count is still held by the caller; return it to the pool when done.
 */
int COMMON_QUEUE_Pop(Queue *q, AX_S32 *nFlashFramePipeId, AX_IMG_INFO_T *pImgInfo)
{
    int ret = 0;
    clock_gettime(CLOCK_REALTIME, &pop_outtime);
    pop_outtime.tv_sec += 2;

    pthread_mutex_lock(&q->lock);
    /* Queue empty: head reached tail, wait on not_empty */
    while (q->head == q->tail) {
        ret = pthread_cond_timedwait(&q->not_empty, &q->lock, &pop_outtime);
        if (ret) {
            if (ETIMEDOUT == ret) {
                pthread_mutex_unlock(&q->lock);
                return ret;
            }
        }
    }

    memcpy(pImgInfo, &(q->imgInfo[q->head]), sizeof(AX_IMG_INFO_T));
    *nFlashFramePipeId = q->flashFramePipeId;
    q->head = (q->head + 1) % QUEUE_SIZE;
    pthread_cond_signal(&q->not_full);
    pthread_mutex_unlock(&q->lock);

    return ret;
}

/**
 * @brief  Destroy the queue: return leftover frames and release synchronization primitives.
 * @param[in,out] q Queue control block.
 * @return None.
 * @note   No other thread may Push/Pop before Destroy, otherwise the behavior is undefined;
 *         leftover frames are released in dequeue order by decreasing the reference count of u32BlkId[0] only, matching sample single-plane usage.
 */
void COMMON_QUEUE_Destroy(Queue *q)
{
    AX_IMG_INFO_T pImgInfo={0};
    while (q->head != q->tail) {
        memcpy(&pImgInfo, &(q->imgInfo[q->head]), sizeof(AX_IMG_INFO_T));
        AX_POOL_DecreaseRefCnt(pImgInfo.tFrameInfo.stVFrame.u32BlkId[0]);
        q->head = (q->head + 1) % QUEUE_SIZE;
    }
    pthread_mutex_destroy(&q->lock);
    pthread_cond_destroy(&q->not_empty);
    pthread_cond_destroy(&q->not_full);
}

