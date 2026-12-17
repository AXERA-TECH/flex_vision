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
 * @file    com_rvl.c
 * @brief   RVLD depth frame packer (ported from msp/sample/multi_cam_uvc/rvl.c and depth_frame.c).
 *
 * The bitstream must stay byte-compatible with pc_python_rcv/rvl_decoder.c:
 *   nibble VLE of (zero-run, nonzero-run, zigzag delta), packed MSB-first into 32-bit words.
 */
#include <stdlib.h>
#include <string.h>
#include "com_rvl.h"

typedef struct {
    APP_U8  *out;
    APP_U32  cap;
    APP_U32  pos;
    APP_U32  word;
    APP_S32  nibbles;
    APP_S32  overflow;
} COM_RVL_ENC_S;

static APP_VOID com_rvl_put(COM_RVL_ENC_S *e)
{
    if (e->pos + 4 > e->cap) {
        e->overflow = 1;
        e->word = 0;
        e->nibbles = 0;
        return;
    }
    e->out[e->pos++] = (APP_U8)(e->word & 0xff);
    e->out[e->pos++] = (APP_U8)((e->word >> 8) & 0xff);
    e->out[e->pos++] = (APP_U8)((e->word >> 16) & 0xff);
    e->out[e->pos++] = (APP_U8)((e->word >> 24) & 0xff);
    e->word = 0;
    e->nibbles = 0;
}

static APP_VOID com_rvl_vle(COM_RVL_ENC_S *e, APP_U32 value)
{
    do {
        APP_U32 nibble = value & 0x7u;

        value >>= 3;
        if (value) {
            nibble |= 0x8u;
        }
        e->word = (e->word << 4) | nibble;
        if (++e->nibbles == 8) {
            com_rvl_put(e);
        }
    } while (value);
}

APP_U32 com_rvl_max_compressed(APP_U32 u32Width, APP_U32 u32Height)
{
    return ((APP_U32)(u32Width * u32Height) << 2) + 16;
}

static APP_U32 com_rvl_count_zeros(const APP_U16 *src, APP_U32 count)
{
    APP_U32 n = 0;

    while (n < count && src[n] == 0) {
        n++;
    }
    return n;
}

static APP_U32 com_rvl_count_nonzeros(const APP_U16 *src, APP_U32 count)
{
    APP_U32 n = 0;

    while (n < count && src[n] != 0) {
        n++;
    }
    return n;
}

/**
 * @brief Raw RVLD compression (same algorithm as the reference sample).
 *
 * @return Compressed length, 0 on overflow or bad arguments.
 */
static APP_U32 com_rvl_compress(const APP_U16 *src, APP_U8 *dst, APP_U32 numPixels)
{
    COM_RVL_ENC_S e;
    APP_U32 i = 0;
    APP_S32 previous = 0;

    if (!src || !dst) {
        return 0;
    }
    e.out      = dst;
    e.cap      = (numPixels << 2) + 16;      /* Same bound as com_rvl_max_compressed(), in pixels. */
    e.pos      = 0;
    e.word     = 0;
    e.nibbles  = 0;
    e.overflow = 0;

    while (i < numPixels) {
        APP_U32 zeros = com_rvl_count_zeros(src + i, numPixels - i);
        APP_U32 nonzeros;

        i += zeros;
        com_rvl_vle(&e, zeros);
        nonzeros = com_rvl_count_nonzeros(src + i, numPixels - i);
        com_rvl_vle(&e, nonzeros);
        {
            APP_U32 j;
            for (j = 0; j < nonzeros; j++) {
                APP_S32 current = (APP_S32)src[i++];
                APP_S32 delta   = current - previous;
                APP_U32 zigzag  = ((APP_U32)delta << 1) ^ (APP_U32)(delta >> 31);

                com_rvl_vle(&e, zigzag);
                previous = current;
            }
        }
    }
    if (e.nibbles) {
        e.word <<= 4 * (8 - e.nibbles);
        com_rvl_put(&e);
    }
    return e.overflow ? 0 : e.pos;
}

static APP_VOID com_rvl_wr16(APP_U8 *p, APP_U32 v)
{
    p[0] = (APP_U8)(v & 0xff);
    p[1] = (APP_U8)((v >> 8) & 0xff);
}

static APP_VOID com_rvl_wr32(APP_U8 *p, APP_U32 v)
{
    p[0] = (APP_U8)(v & 0xff);
    p[1] = (APP_U8)((v >> 8) & 0xff);
    p[2] = (APP_U8)((v >> 16) & 0xff);
    p[3] = (APP_U8)((v >> 24) & 0xff);
}

static APP_VOID com_rvl_wr64(APP_U8 *p, APP_U64 v)
{
    APP_U32 i;

    for (i = 0; i < 8; i++) {
        p[i] = (APP_U8)((v >> (i * 8)) & 0xff);
    }
}

APP_U32 com_rvl_build_depth(const COM_RVL_DEPTH_ARGS_S *pstArgs)
{
    APP_U32 pixels;
    APP_U32 rvlLen;

    if (!pstArgs || !pstArgs->pu8Out || !pstArgs->pu8Scratch || !pstArgs->pu16Depth ||
        0 == pstArgs->u32Width || 0 == pstArgs->u32Height ||
        pstArgs->u32OutCap <= COM_RVL_HEADER_SIZE) {
        return 0;
    }
    pixels = pstArgs->u32Width * pstArgs->u32Height;
    rvlLen = com_rvl_compress(pstArgs->pu16Depth, pstArgs->pu8Scratch, pixels);
    if (0 == rvlLen || (COM_RVL_HEADER_SIZE + rvlLen) > pstArgs->u32OutCap) {
        return 0;
    }

    pstArgs->pu8Out[0] = 'R';
    pstArgs->pu8Out[1] = 'V';
    pstArgs->pu8Out[2] = 'L';
    pstArgs->pu8Out[3] = 'D';
    pstArgs->pu8Out[4] = COM_RVL_VERSION;
    pstArgs->pu8Out[5] = 16;
    com_rvl_wr16(pstArgs->pu8Out + 6, pstArgs->u32Width);
    com_rvl_wr16(pstArgs->pu8Out + 8, pstArgs->u32Height);
    com_rvl_wr32(pstArgs->pu8Out + 10, pixels * (APP_U32)sizeof(APP_U16));
    com_rvl_wr32(pstArgs->pu8Out + 14, rvlLen);
    com_rvl_wr32(pstArgs->pu8Out + 18, pstArgs->u32Seq);
    com_rvl_wr64(pstArgs->pu8Out + 22, pstArgs->u64TsUs);
    memcpy(pstArgs->pu8Out + COM_RVL_HEADER_SIZE, pstArgs->pu8Scratch, rvlLen);

    return COM_RVL_HEADER_SIZE + rvlLen;
}
