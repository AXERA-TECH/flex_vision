/**************************************************************************************************
 *
 * Copyright (c) 2019-2025 Axera Semiconductor Co., Ltd. All Rights Reserved.
 *
 * This source file is the property of Axera Semiconductor Co., Ltd. and
 * may not be copied or distributed in any isomorphic form without the prior
 * written consent of Axera Semiconductor Co., Ltd.
 *
 **************************************************************************************************/

#ifndef __RING_FIFO_H__
#define __RING_FIFO_H__

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct _ringfifo_data {
    void  *buf;
    uint32_t    len;
} RINGFIFO_DATA_T;

typedef struct _ringfifo_data_info {
    RINGFIFO_DATA_T data[2];
    uint8_t bIFrame;
    uint64_t  nPts;
    void* pRrvData;  // reserve data for internal use
} RINGFIFO_ELEMENT_T;


typedef void* RINGFIFO_HANDLE;

int32_t RINGFIFO_Init(RINGFIFO_HANDLE *pHandle, int32_t nSize, const char* pszName, uint8_t* pRingBufExt);
int32_t RINGFIFO_Deinit(RINGFIFO_HANDLE pHandle);

int32_t RINGFIFO_Put(RINGFIFO_HANDLE pHandle, const void *buf, uint32_t len, uint64_t nPts, uint8_t bIFrame, uint8_t* pHeadBuf, uint32_t nHeadSize);
int32_t RINGFIFO_Get(RINGFIFO_HANDLE pHandle, RINGFIFO_ELEMENT_T* pData);
int32_t RINGFIFO_Pop(RINGFIFO_HANDLE pHandle, uint8_t bForce);
int32_t RINGFIFO_Free(RINGFIFO_HANDLE pHandle, RINGFIFO_ELEMENT_T* pData, uint8_t bForce);
uint32_t RINGFIFO_Size(RINGFIFO_HANDLE pHandle);
int32_t RINGFIFO_Clear(RINGFIFO_HANDLE pHandle);
uint32_t RINGFIFO_Capacity(RINGFIFO_HANDLE pHandle);
RINGFIFO_HANDLE * RINGFIFO_GetHandle(RINGFIFO_ELEMENT_T* pData);

#ifdef __cplusplus
}
#endif

#endif  // __RING_FIFO_H__
