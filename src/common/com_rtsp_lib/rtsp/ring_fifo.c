/**************************************************************************************************
 *
 * Copyright (c) 2019-2025 Axera Semiconductor Co., Ltd. All Rights Reserved.
 *
 * This source file is the property of Axera Semiconductor Co., Ltd. and
 * may not be copied or distributed in any isomorphic form without the prior
 * written consent of Axera Semiconductor Co., Ltd.
 *
 **************************************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include "ring_fifo.h"

#define RING_MIN(x, y)    ((x) < (y) ? (x) : (y))
#define RING_TAIL_SIZE    (4)
#define RING_ALIGN_TO(n, s) ((((n) + (s) - 1) / (s)) * (s))

#define COMM_RING_PRT(fmt, ...)   printf("[RINGEX][%s]:" fmt "\n", __FUNCTION__, ##__VA_ARGS__)

/* Internal element structure */
typedef struct _AX_RING_ELEMENT {
    uint32_t nTotalSize;
    uint32_t nSize;
    uint64_t nPts;
    uint8_t bIFrame;
    uint32_t nHeadSize;
    int32_t nRefCount;
    uint32_t nSize2;
    uint64_t nIndex;
    uint8_t* pBuf;
    uint8_t* pBuf2;
    uint8_t* pHeadBuf;
    struct _AX_RING_BUFFER *pParent;
} RING_ELEMENT_T;

/* Internal ring buffer structure */
typedef struct _AX_RING_BUFFER {
    void* pRingBufExt;
    uint8_t* pRingBuf;
    uint32_t nRingSize;
    volatile uint64_t nHeader;
    volatile uint64_t nPopStart;
    volatile uint64_t nTail;
    uint8_t bHasLost;
    pthread_mutex_t mutex;
    char szName[64];
} RING_BUFFER_T;

#define RING_CHECK_PTR(ctx, p) do {\
    if (ctx->nRingSize > 0 && (p < ctx->pRingBuf || p >= (ctx->pRingBuf + ctx->nRingSize))) {\
        COMM_RING_PRT("[%s] ptr(%p) is overflow [%p, %p)", ctx->szName, p, ctx->pRingBuf, ctx->pRingBuf + ctx->nRingSize);\
    }\
} while(0)

static void Element_Clear(RING_ELEMENT_T *ele)
{
    ele->nTotalSize = 0;
    ele->nSize = 0;
    ele->nSize2 = 0;
    ele->bIFrame = 0;
    ele->nPts = 0;
    ele->nRefCount = 0;
    ele->nHeadSize = 0;
    ele->nIndex = 0;
    ele->pBuf = NULL;
    ele->pBuf2 = NULL;
    ele->pHeadBuf = NULL;
    ele->pParent = NULL;
}

static int32_t Element_IncreaseRefCount(RING_ELEMENT_T *ele)
{
    return ++ele->nRefCount;
}

static int32_t Element_DecreaseRefCount(RING_ELEMENT_T *ele, uint8_t bForceClear)
{
    if (bForceClear) {
        ele->nRefCount = 0;
    } else {
        --ele->nRefCount;
        if (ele->nRefCount < 0) {
            ele->nRefCount = 0;
        }
    }
    return ele->nRefCount;
}

static int32_t Element_GetRefCount(RING_ELEMENT_T *ele)
{
    return ele->nRefCount;
}

static void Element_CopyFrom(RING_ELEMENT_T *dst, RING_ELEMENT_T *src)
{
    if (dst->pBuf) {
        if (src->pHeadBuf && src->nHeadSize > 0) {
            if (dst->nSize >= src->nHeadSize) {
                memcpy(dst->pBuf, src->pHeadBuf, src->nHeadSize);
                memcpy(dst->pBuf + src->nHeadSize, src->pBuf, dst->nSize - src->nHeadSize);
                if (dst->nSize2 > 0) {
                    memcpy(dst->pBuf2, src->pBuf + (dst->nSize - src->nHeadSize), dst->nSize2);
                }
            } else {
                memcpy(dst->pBuf, src->pHeadBuf, dst->nSize);
                memcpy(dst->pBuf2, src->pHeadBuf + dst->nSize, src->nHeadSize - dst->nSize);
                memcpy(dst->pBuf2 + (src->nHeadSize - dst->nSize), src->pBuf, dst->nSize2 - (src->nHeadSize - dst->nSize));
            }
        } else {
            memcpy(dst->pBuf, src->pBuf, dst->nSize);
            if (dst->nSize2 > 0) {
                memcpy(dst->pBuf2, src->pBuf + dst->nSize, dst->nSize2);
            }
        }
    }
    dst->nHeadSize = src->nHeadSize;
    dst->pHeadBuf = NULL;
    dst->nPts = src->nPts;
    dst->bIFrame = src->bIFrame;
}

static uint8_t CheckElement(RING_BUFFER_T *ctx, RING_ELEMENT_T *ele)
{
    if ((uint8_t*)ele < ctx->pRingBuf || (uint8_t*)ele >= (ctx->pRingBuf + ctx->nRingSize)) {
        COMM_RING_PRT("[%s] element ptr(%p) is invalid (ringptr=%p, size=%u)", ctx->szName, ele, ctx->pRingBuf, ctx->nRingSize);
        return 0;
    }

    if (ele->pBuf2 != ctx->pRingBuf) {
        COMM_RING_PRT("[%s] element pBuf2(%p) is not equal ringptr(%p)", ctx->szName, ele->pBuf2, ctx->pRingBuf);
        return 0;
    }

    uint32_t nTailSize = 0;
    if (ele->nSize2 > 0) {
        if (ele->pBuf2 < ctx->pRingBuf || ele->pBuf2 >= (ctx->pRingBuf + ctx->nRingSize)) {
            COMM_RING_PRT("[%s] element pBuf2(%p) is invalid (ringptr=%p, size=%u)", ctx->szName, ele->pBuf2, ctx->pRingBuf, ctx->nRingSize);
            return 0;
        }
        nTailSize = *(uint32_t*)(ele->pBuf2 + (ele->nTotalSize - ele->nSize - sizeof(RING_ELEMENT_T) - 4));
        if (nTailSize != ele->nTotalSize) {
            COMM_RING_PRT("[%s] element nTailSize(%u) != nTotalSize(%u)", ctx->szName, nTailSize, ele->nTotalSize);
            return 0;
        }
    } else {
        if (ele->pBuf < ctx->pRingBuf || ele->pBuf >= (ctx->pRingBuf + ctx->nRingSize)) {
            COMM_RING_PRT("[%s] element pBuf(%p) is invalid (ringptr=%p, size=%u)", ctx->szName, ele->pBuf, ctx->pRingBuf, ctx->nRingSize);
            return 0;
        }
        uint32_t nOffset = ((uint32_t)((uint8_t*)ele - ctx->pRingBuf) + ele->nTotalSize - 4) % ctx->nRingSize;
        nTailSize = *(uint32_t*)(ctx->pRingBuf + nOffset);

        if (nTailSize != ele->nTotalSize) {
            COMM_RING_PRT("[%s] element nTailSize(%u) != nTotalSize(%u)", ctx->szName, nTailSize, ele->nTotalSize);
            return 0;
        }
    }

    return 1;
}

static void SetElementTailSize(RING_BUFFER_T *ctx, RING_ELEMENT_T *ele)
{
    uint32_t nTailOffset = (ctx->nTail + ele->nTotalSize - 4) % ctx->nRingSize;
    *(uint32_t*)(ctx->pRingBuf + nTailOffset) = ele->nTotalSize;
}

int32_t RINGFIFO_Init(RINGFIFO_HANDLE *pHandle, int32_t nSize, const char* pszName, uint8_t* pRingBufExt)
{
    if (!pHandle) {
        return -1;
    }

    RING_BUFFER_T *ctx = (RING_BUFFER_T *)malloc(sizeof(RING_BUFFER_T));
    if (!ctx) {
        return -1;
    }

    memset(ctx, 0, sizeof(RING_BUFFER_T));
    ctx->nRingSize = nSize;
    ctx->nRingSize = RING_ALIGN_TO(ctx->nRingSize, sizeof(RING_ELEMENT_T));
    if (pRingBufExt) {
        ctx->pRingBuf = pRingBufExt;
        ctx->pRingBufExt = pRingBufExt;
    } else {
        ctx->pRingBuf = (uint8_t *)malloc(ctx->nRingSize);
        if (!ctx->pRingBuf) {
            free(ctx);
            return -1;
        }
    }

    memset(ctx->pRingBuf, 0x0, ctx->nRingSize);
    ctx->nHeader = 0;
    ctx->nPopStart = 0;
    ctx->nTail = 0;
    ctx->bHasLost = 0;
    ctx->szName[0] = 0;

    if (pszName && strlen(pszName)) {
        strncpy(ctx->szName, pszName, sizeof(ctx->szName) - 1);
        ctx->szName[sizeof(ctx->szName) - 1] = '\0';
    }

    pthread_mutex_init(&ctx->mutex, NULL);
    *pHandle = (RINGFIFO_HANDLE)ctx;
    return 0;
}

int32_t RINGFIFO_Deinit(RINGFIFO_HANDLE pHandle)
{
    if (pHandle) {
        RING_BUFFER_T *ctx = (RING_BUFFER_T *)pHandle;
        pthread_mutex_lock(&ctx->mutex);
        ctx->nHeader = 0;
        ctx->nTail = 0;
        ctx->nPopStart = 0;
        if (ctx->pRingBuf && !ctx->pRingBufExt) {
            free(ctx->pRingBuf);
            ctx->pRingBuf = NULL;
        }
        ctx->pRingBufExt = NULL;
        pthread_mutex_unlock(&ctx->mutex);
        pthread_mutex_destroy(&ctx->mutex);
        free(ctx);
    }
    return 0;
}

int32_t RINGFIFO_Put(RINGFIFO_HANDLE pHandle, const void *buf, uint32_t len, uint64_t nPts, uint8_t bIFrame, uint8_t* pHeadBuf, uint32_t nHeadSize)
{
    if (!pHandle || !buf || len == 0) {
        return 1;
    }

    RING_BUFFER_T *ctx = (RING_BUFFER_T *)pHandle;
    pthread_mutex_lock(&ctx->mutex);

    uint32_t nSize = len + nHeadSize;
    uint32_t nEleCapacity = nSize + sizeof(RING_ELEMENT_T) + RING_TAIL_SIZE;
    nEleCapacity = RING_ALIGN_TO(nEleCapacity, sizeof(RING_ELEMENT_T));

    if (!ctx->pRingBuf || nEleCapacity > ctx->nRingSize) {
        if (bIFrame) {
            ctx->bHasLost = 1;
        }
        COMM_RING_PRT("[%s] ---, drop one frame for size: %u is bigger than buffer size:%u", ctx->szName, nEleCapacity, ctx->nRingSize);
        pthread_mutex_unlock(&ctx->mutex);
        return 1;
    }

    uint64_t nHead = RING_MIN(ctx->nPopStart, ctx->nHeader);
    if (ctx->nTail < nHead) {
        COMM_RING_PRT("[%s] ---, tail(%llu) must not be smaller than head(%llu)", ctx->szName, (unsigned long long)ctx->nTail, (unsigned long long)nHead);
        pthread_mutex_unlock(&ctx->mutex);
        return 1;
    }

    if ((uint32_t)(ctx->nTail - nHead) > ctx->nRingSize) {
        COMM_RING_PRT("[%s] ---, tail(%llu) - head(%llu) is bigger than ringsize(%u)", ctx->szName, (unsigned long long)ctx->nTail, (unsigned long long)nHead, ctx->nRingSize);
        pthread_mutex_unlock(&ctx->mutex);
        return 1;
    }

    uint32_t nLeft = ctx->nRingSize - (uint32_t)(ctx->nTail - nHead);

    if (nLeft < nEleCapacity) {
        if (bIFrame) {
            do {
                uint32_t nPreEleSize = *(uint32_t*)(ctx->pRingBuf + ((ctx->nTail - 4) % ctx->nRingSize));
                RING_ELEMENT_T *pEle = (RING_ELEMENT_T*)(ctx->pRingBuf + ((ctx->nTail - nPreEleSize) % ctx->nRingSize));
                if (nPreEleSize == 0 || nPreEleSize != pEle->nTotalSize || nPreEleSize > ctx->nRingSize || pEle->pBuf2 != ctx->pRingBuf) {
                    COMM_RING_PRT("[%s] previous element size (%u, %u) is invalid", ctx->szName, nPreEleSize, pEle->nTotalSize);
                    break;
                }

                if (Element_GetRefCount(pEle) == 1 && pEle->nIndex >= ctx->nHeader) {
                    ctx->nTail -= nPreEleSize;
                    nLeft = ctx->nRingSize - (uint32_t)(ctx->nTail - nHead);
                } else {
                    break;
                }
            } while (nLeft < nEleCapacity && ctx->nTail > ctx->nHeader);

            if (nLeft >= nEleCapacity) {
                ctx->bHasLost = 0;
            } else {
                ctx->bHasLost = 1;
                pthread_mutex_unlock(&ctx->mutex);
                return 1;
            }
        } else {
            ctx->bHasLost = 1;
            pthread_mutex_unlock(&ctx->mutex);
            return 1;
        }
    }

    uint32_t offset = ctx->nTail % ctx->nRingSize;
    uint32_t offset2 = (ctx->nTail + sizeof(RING_ELEMENT_T)) % ctx->nRingSize;
    RING_ELEMENT_T *pEle = (RING_ELEMENT_T*)(ctx->pRingBuf + offset);
    RING_CHECK_PTR(ctx, (uint8_t*)(pEle + 1) - 1);
    Element_Clear(pEle);

    pEle->pBuf = (uint8_t*)(ctx->pRingBuf + offset2);
    pEle->nSize = RING_MIN(nSize, (ctx->nRingSize - offset2));
    pEle->pBuf2 = ctx->pRingBuf;
    pEle->nSize2 = nSize - pEle->nSize;

    RING_CHECK_PTR(ctx, pEle->pBuf);
    RING_CHECK_PTR(ctx, pEle->pBuf2);
    RING_CHECK_PTR(ctx, pEle->pBuf + pEle->nSize - 1);
    if (pEle->nSize2 > 0) {
        RING_CHECK_PTR(ctx, pEle->pBuf2 + pEle->nSize2 - 1);
    }

    /* Copy data */
    RING_ELEMENT_T srcEle;
    memset(&srcEle, 0, sizeof(srcEle));
    srcEle.pBuf = (uint8_t*)buf;
    srcEle.nSize = len;
    srcEle.pHeadBuf = pHeadBuf;
    srcEle.nHeadSize = nHeadSize;
    srcEle.nPts = nPts;
    srcEle.bIFrame = bIFrame;

    Element_CopyFrom(pEle, &srcEle);
    Element_IncreaseRefCount(pEle);
    pEle->pParent = ctx;
    pEle->nTotalSize = nEleCapacity;
    pEle->nIndex = ctx->nTail;
    SetElementTailSize(ctx, pEle);
    ctx->nTail += nEleCapacity;

    pthread_mutex_unlock(&ctx->mutex);
    return 0;
}

int32_t RINGFIFO_Get(RINGFIFO_HANDLE pHandle, RINGFIFO_ELEMENT_T* pData)
{
    if (!pHandle || !pData) {
        return 1;
    }

    RING_BUFFER_T *ctx = (RING_BUFFER_T *)pHandle;
    pthread_mutex_lock(&ctx->mutex);

    if (ctx->nHeader >= ctx->nTail) {
        pthread_mutex_unlock(&ctx->mutex);
        return 1;
    }

    RING_ELEMENT_T *pEle = (RING_ELEMENT_T*)(ctx->pRingBuf + (ctx->nHeader % ctx->nRingSize));
    if (!CheckElement(ctx, pEle)) {
        COMM_RING_PRT("[%s] element(%p) is invalid", ctx->szName, pEle);
        pthread_mutex_unlock(&ctx->mutex);
        return 1;
    }

    Element_IncreaseRefCount(pEle);
    RING_CHECK_PTR(ctx, (uint8_t*)(pEle + 1) - 1);

    pData->pRrvData = (void*)pEle;
    pData->nPts = pEle->nPts;
    pData->bIFrame = pEle->bIFrame;
    pData->data[0].buf = pEle->pBuf;
    pData->data[0].len = pEle->nSize;
    pData->data[1].buf = pEle->pBuf2;
    pData->data[1].len = pEle->nSize2;

    pthread_mutex_unlock(&ctx->mutex);
    return 0;
}

int32_t RINGFIFO_Pop(RINGFIFO_HANDLE pHandle, uint8_t bForce)
{
    if (!pHandle) {
        return 1;
    }

    RING_BUFFER_T *ctx = (RING_BUFFER_T *)pHandle;
    pthread_mutex_lock(&ctx->mutex);

    if (ctx->nHeader >= ctx->nTail) {
        pthread_mutex_unlock(&ctx->mutex);
        return 1;
    }

    RING_ELEMENT_T *pEle = (RING_ELEMENT_T*)(ctx->pRingBuf + (ctx->nHeader % ctx->nRingSize));
    if (!CheckElement(ctx, pEle)) {
        COMM_RING_PRT("[%s] element(%p) is invalid", ctx->szName, pEle);
        pthread_mutex_unlock(&ctx->mutex);
        return 1;
    }

    int32_t nRefCount = Element_DecreaseRefCount(pEle, bForce);
    RING_CHECK_PTR(ctx, (uint8_t*)(pEle + 1) - 1);
    if (nRefCount == 0 && ctx->nPopStart == ctx->nHeader) {
        ctx->nPopStart += pEle->nTotalSize;
    }
    ctx->nHeader += pEle->nTotalSize;

    pthread_mutex_unlock(&ctx->mutex);
    return 0;
}

int32_t RINGFIFO_Free(RINGFIFO_HANDLE pHandle, RINGFIFO_ELEMENT_T* pData, uint8_t bForce)
{
    if (!pHandle || !pData || !pData->pRrvData) {
        return 1;
    }

    RING_BUFFER_T *ctx = (RING_BUFFER_T *)pHandle;
    RING_ELEMENT_T *ele = (RING_ELEMENT_T*)pData->pRrvData;

    pthread_mutex_lock(&ctx->mutex);

    if (!ctx->pRingBuf) {
        pthread_mutex_unlock(&ctx->mutex);
        return 1;
    }

    if (!CheckElement(ctx, ele)) {
        COMM_RING_PRT("[%s] element(%p) is invalid", ctx->szName, ele);
        pthread_mutex_unlock(&ctx->mutex);
        return 1;
    }

    if (ele->nIndex < ctx->nPopStart) {
        pthread_mutex_unlock(&ctx->mutex);
        return 0;
    }

    RING_ELEMENT_T *elementPopStart = (RING_ELEMENT_T*)(ctx->pRingBuf + (ctx->nPopStart % ctx->nRingSize));
    int32_t nRefCount = Element_DecreaseRefCount(ele, bForce);
    RING_CHECK_PTR(ctx, (uint8_t*)(ele + 1) - 1);

    if (nRefCount == 0 && ele == elementPopStart) {
        if (ctx->nHeader == ctx->nPopStart) {
            ctx->nHeader += ele->nTotalSize;
        }
        ctx->nPopStart += ele->nTotalSize;
        while (ctx->nPopStart < ctx->nHeader) {
            elementPopStart = (RING_ELEMENT_T*)(ctx->pRingBuf + (ctx->nPopStart % ctx->nRingSize));
            if (Element_GetRefCount(elementPopStart) == 0) {
                if (ctx->nHeader == ctx->nPopStart) {
                    ctx->nHeader += elementPopStart->nTotalSize;
                }
                ctx->nPopStart += elementPopStart->nTotalSize;
            } else {
                break;
            }
        }
    }

    pthread_mutex_unlock(&ctx->mutex);
    return 0;
}

uint32_t RINGFIFO_Size(RINGFIFO_HANDLE pHandle)
{
    if (pHandle) {
        RING_BUFFER_T *ctx = (RING_BUFFER_T *)pHandle;
        pthread_mutex_lock(&ctx->mutex);
        uint32_t size = 0;
        if (ctx->nTail >= ctx->nHeader) {
            size = ctx->nTail - ctx->nHeader;
        }
        pthread_mutex_unlock(&ctx->mutex);
        return size;
    }
    return 0;
}

int32_t RINGFIFO_Clear(RINGFIFO_HANDLE pHandle)
{
    if (pHandle) {
        RING_BUFFER_T *ctx = (RING_BUFFER_T *)pHandle;
        pthread_mutex_lock(&ctx->mutex);
        if (ctx->pRingBuf) {
            ctx->nHeader = 0;
            ctx->nPopStart = 0;
            ctx->nTail = 0;
            ctx->bHasLost = 0;
            RING_ELEMENT_T *pEle = (RING_ELEMENT_T*)(ctx->pRingBuf);
            Element_Clear(pEle);
        }
        pthread_mutex_unlock(&ctx->mutex);
        return 0;
    }
    return 1;
}

uint32_t RINGFIFO_Capacity(RINGFIFO_HANDLE pHandle)
{
    if (pHandle) {
        RING_BUFFER_T *ctx = (RING_BUFFER_T *)pHandle;
        return ctx->nRingSize;
    }
    return 0;
}

RINGFIFO_HANDLE* RINGFIFO_GetHandle(RINGFIFO_ELEMENT_T* pData)
{
    if (!pData || !pData->pRrvData) {
        return NULL;
    }
    RING_ELEMENT_T *ele = (RING_ELEMENT_T*)pData->pRrvData;
    return (RINGFIFO_HANDLE*)&ele->pParent;
}
