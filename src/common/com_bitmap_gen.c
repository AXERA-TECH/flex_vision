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
 * @file    com_bitmap_gen.c
 * @brief   L4 common support layer - bitmap generation and bitmap file loading implementation.
 *
 * Built-in 8x16 ASCII dot-matrix font (g_fontEnBitmap, 96 glyphs, covering 0x20~0x7F),
 * scaled by an integer font-size multiple and rendered into a 1bpp bitmap for direct use by IVPS OSD areas.
 * The timestamp bitmap uses localtime_r to read and format the current system time, avoiding the thread-safety issues of stat/localtime.
 * Bitmap file loading only moves raw bytes and does not parse the BMP/i4 header; the caller guarantees the file format.
 * All bitmaps are written into caller-allocated memory; this layer performs no dynamic allocation, so there is no resource reclaim burden.
 */

#include "com_bitmap_gen.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

/* Font base size 8x16 and canvas size upper bound; the upper bound rejects obviously abnormal configurations
 * to avoid computing buffer size and clear range with an incorrect size. */
#define COM_BITMAP_GEN_FONT_BASE_W       8
#define COM_BITMAP_GEN_FONT_BASE_H       16
#define COM_BITMAP_GEN_MAX_OSD_WIDTH     3840
#define COM_BITMAP_GEN_MAX_OSD_HEIGHT    2160

/* 8x16 ASCII dot-matrix font: arranged in character code order starting at 0x20, 96 glyphs in total.
 * Each glyph has 16 bytes for 16 rows; the low 8 bits of each row are valid with the MSB on the left (drawn with 0x80 >> col). */
static const APP_U8 g_fontEnBitmap[96][16] = {
    // Space
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    // !
    {0x00, 0x00, 0x18, 0x3C, 0x3C, 0x3C, 0x18, 0x18, 0x18, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00},
    // "
    {0x00, 0x66, 0x66, 0x66, 0x24, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    // #
    {0x00, 0x00, 0x00, 0x6C, 0x6C, 0xFE, 0x6C, 0x6C, 0x6C, 0xFE, 0x6C, 0x6C, 0x00, 0x00, 0x00, 0x00},
    // $
    {0x00, 0x18, 0x18, 0x7C, 0xC6, 0xC2, 0xC0, 0x7C, 0x06, 0x86, 0xC6, 0x7C, 0x18, 0x18, 0x00, 0x00},
    // %
    {0x00, 0x00, 0x00, 0x66, 0x66, 0x6C, 0x38, 0x18, 0x34, 0x66, 0x66, 0x00, 0x00, 0x00, 0x00, 0x00},
    // &
    {0x00, 0x00, 0x78, 0xCC, 0xCC, 0xCC, 0xD8, 0x60, 0x60, 0x66, 0xCC, 0x9E, 0x00, 0x00, 0x00, 0x00},
    // '
    {0x00, 0x18, 0x18, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    // (
    {0x00, 0x00, 0x0C, 0x18, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x18, 0x0C, 0x00, 0x00, 0x00, 0x00},
    // )
    {0x00, 0x00, 0x30, 0x18, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x18, 0x30, 0x00, 0x00, 0x00, 0x00},
    // *
    {0x00, 0x00, 0x00, 0x00, 0x66, 0x3C, 0xFF, 0x3C, 0x66, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    // +
    {0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x18, 0xFF, 0x18, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00},
    // ,
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x18, 0x30, 0x00, 0x00, 0x00},
    // -
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    // .
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00},
    // /
    {0x00, 0x00, 0x00, 0x06, 0x06, 0x0C, 0x0C, 0x18, 0x18, 0x30, 0x30, 0x60, 0x60, 0x00, 0x00, 0x00},
    // 0
    {0x00, 0x00, 0x7C, 0xC6, 0xCE, 0xDE, 0xF6, 0xE6, 0xC6, 0xC6, 0xC6, 0x7C, 0x00, 0x00, 0x00, 0x00},
    // 1
    {0x00, 0x00, 0x30, 0x70, 0xF0, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0xFC, 0x00, 0x00, 0x00, 0x00},
    // 2
    {0x00, 0x00, 0x78, 0xCC, 0xCC, 0x0C, 0x18, 0x30, 0x60, 0xC0, 0xCC, 0xFC, 0x00, 0x00, 0x00, 0x00},
    // 3
    {0x00, 0x00, 0x78, 0xCC, 0x0C, 0x0C, 0x38, 0x0C, 0x0C, 0x0C, 0xCC, 0x78, 0x00, 0x00, 0x00, 0x00},
    // 4
    {0x00, 0x00, 0x0C, 0x1C, 0x3C, 0x6C, 0xCC, 0xCC, 0xFE, 0x0C, 0x0C, 0x1E, 0x00, 0x00, 0x00, 0x00},
    // 5
    {0x00, 0x00, 0xFC, 0xC0, 0xC0, 0xC0, 0xF8, 0x0C, 0x0C, 0x0C, 0xCC, 0x78, 0x00, 0x00, 0x00, 0x00},
    // 6
    {0x00, 0x00, 0x38, 0x60, 0xC0, 0xC0, 0xF8, 0xCC, 0xCC, 0xCC, 0xCC, 0x78, 0x00, 0x00, 0x00, 0x00},
    // 7
    {0x00, 0x00, 0xFC, 0xCC, 0x0C, 0x18, 0x30, 0x30, 0x60, 0x60, 0xC0, 0xC0, 0x00, 0x00, 0x00, 0x00},
    // 8
    {0x00, 0x00, 0x78, 0xCC, 0xCC, 0xCC, 0x78, 0xCC, 0xCC, 0xCC, 0xCC, 0x78, 0x00, 0x00, 0x00, 0x00},
    // 9
    {0x00, 0x00, 0x78, 0xCC, 0xCC, 0xCC, 0xCC, 0x7C, 0x0C, 0x0C, 0x18, 0x70, 0x00, 0x00, 0x00, 0x00},
    // :
    {0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00},
    // ;
    {0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00, 0x18, 0x18, 0x30, 0x00, 0x00, 0x00, 0x00},
    // <
    {0x00, 0x00, 0x00, 0x06, 0x0C, 0x18, 0x30, 0x60, 0x30, 0x18, 0x0C, 0x06, 0x00, 0x00, 0x00, 0x00},
    // =
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x7E, 0x00, 0x00, 0x7E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    // >
    {0x00, 0x00, 0x00, 0x60, 0x30, 0x18, 0x0C, 0x06, 0x0C, 0x18, 0x30, 0x60, 0x00, 0x00, 0x00, 0x00},
    // ?
    {0x00, 0x00, 0x78, 0xCC, 0x0C, 0x18, 0x30, 0x30, 0x30, 0x00, 0x30, 0x30, 0x00, 0x00, 0x00, 0x00},
    // @
    {0x00, 0x00, 0x7C, 0xC6, 0xC6, 0xDE, 0xDE, 0xDE, 0xDC, 0xC0, 0xC6, 0x7C, 0x00, 0x00, 0x00, 0x00},
    // A
    {0x00, 0x00, 0x30, 0x78, 0x78, 0x78, 0xCC, 0xCC, 0xCC, 0xFC, 0xCC, 0xCC, 0x00, 0x00, 0x00, 0x00},
    // B
    {0x00, 0x00, 0xF8, 0xCC, 0xCC, 0xCC, 0xF8, 0xCC, 0xCC, 0xCC, 0xCC, 0xF8, 0x00, 0x00, 0x00, 0x00},
    // C
    {0x00, 0x00, 0x78, 0xCC, 0xCC, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0xCC, 0x78, 0x00, 0x00, 0x00, 0x00},
    // D
    {0x00, 0x00, 0xF8, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xF8, 0x00, 0x00, 0x00, 0x00},
    // E
    {0x00, 0x00, 0xFC, 0xC0, 0xC0, 0xC0, 0xF8, 0xC0, 0xC0, 0xC0, 0xC0, 0xFC, 0x00, 0x00, 0x00, 0x00},
    // F
    {0x00, 0x00, 0xFC, 0xC0, 0xC0, 0xC0, 0xF8, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0x00, 0x00, 0x00, 0x00},
    // G
    {0x00, 0x00, 0x78, 0xCC, 0xCC, 0xC0, 0xC0, 0xCE, 0xCC, 0xCC, 0xCC, 0x7E, 0x00, 0x00, 0x00, 0x00},
    // H
    {0x00, 0x00, 0xCC, 0xCC, 0xCC, 0xCC, 0xFC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0x00, 0x00, 0x00, 0x00},
    // I
    {0x00, 0x00, 0x78, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x78, 0x00, 0x00, 0x00, 0x00},
    // J
    {0x00, 0x00, 0x7C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0xCC, 0x78, 0x00, 0x00, 0x00, 0x00},
    // K
    {0x00, 0x00, 0xE6, 0x66, 0x66, 0x6C, 0x78, 0x78, 0x6C, 0x66, 0x66, 0xE6, 0x00, 0x00, 0x00, 0x00},
    // L
    {0x00, 0x00, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0xC0, 0xFC, 0x00, 0x00, 0x00, 0x00},
    // M
    {0x00, 0x00, 0xC6, 0xEE, 0xFE, 0xFE, 0xD6, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0x00, 0x00, 0x00, 0x00},
    // N
    {0x00, 0x00, 0xC6, 0xE6, 0xF6, 0xFE, 0xDE, 0xCE, 0xC6, 0xC6, 0xC6, 0xC6, 0x00, 0x00, 0x00, 0x00},
    // O
    {0x00, 0x00, 0x7C, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0x7C, 0x00, 0x00, 0x00, 0x00},
    // P
    {0x00, 0x00, 0xF8, 0xCC, 0xCC, 0xCC, 0xCC, 0xF8, 0xC0, 0xC0, 0xC0, 0xC0, 0x00, 0x00, 0x00, 0x00},
    // Q
    {0x00, 0x00, 0x7C, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0xD6, 0xDE, 0x7C, 0x0C, 0x0E, 0x00, 0x00},
    // R
    {0x00, 0x00, 0xF8, 0xCC, 0xCC, 0xCC, 0xF8, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0x00, 0x00, 0x00, 0x00},
    // S
    {0x00, 0x00, 0x7C, 0xC6, 0xC6, 0x60, 0x38, 0x0C, 0x06, 0xC6, 0xC6, 0x7C, 0x00, 0x00, 0x00, 0x00},
    // T
    {0x00, 0x00, 0xFC, 0xB4, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x00, 0x00, 0x00, 0x00},
    // U
    {0x00, 0x00, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0x78, 0x00, 0x00, 0x00, 0x00},
    // V
    {0x00, 0x00, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0x78, 0x78, 0x30, 0x00, 0x00, 0x00, 0x00},
    // W
    {0x00, 0x00, 0xC6, 0xC6, 0xC6, 0xC6, 0xC6, 0xD6, 0xD6, 0xFE, 0x6C, 0x6C, 0x00, 0x00, 0x00, 0x00},
    // X
    {0x00, 0x00, 0xC6, 0xC6, 0x6C, 0x6C, 0x38, 0x38, 0x6C, 0x6C, 0xC6, 0xC6, 0x00, 0x00, 0x00, 0x00},
    // Y
    {0x00, 0x00, 0xCC, 0xCC, 0xCC, 0xCC, 0x78, 0x78, 0x30, 0x30, 0x30, 0x30, 0x00, 0x00, 0x00, 0x00},
    // Z
    {0x00, 0x00, 0xFE, 0xC6, 0x86, 0x0C, 0x18, 0x30, 0x60, 0xC2, 0xC6, 0xFE, 0x00, 0x00, 0x00, 0x00},
    // [
    {0x00, 0x00, 0x3C, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x3C, 0x00, 0x00, 0x00, 0x00},
    // Backslash
    {0x00, 0x00, 0x00, 0x60, 0x60, 0x30, 0x30, 0x18, 0x18, 0x0C, 0x0C, 0x06, 0x06, 0x00, 0x00, 0x00},
    // ]
    {0x00, 0x00, 0x3C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x0C, 0x3C, 0x00, 0x00, 0x00, 0x00},
    // ^
    {0x00, 0x10, 0x38, 0x6C, 0xC6, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    // _
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00},
    // `
    {0x00, 0x30, 0x30, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    // a
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0x0C, 0x7C, 0xCC, 0xCC, 0xCC, 0x76, 0x00, 0x00, 0x00, 0x00},
    // b
    {0x00, 0x00, 0xE0, 0x60, 0x60, 0x78, 0x6C, 0x66, 0x66, 0x66, 0x66, 0xDC, 0x00, 0x00, 0x00, 0x00},
    // c
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0xCC, 0xC0, 0xC0, 0xC0, 0xCC, 0x78, 0x00, 0x00, 0x00, 0x00},
    // d
    {0x00, 0x00, 0x1C, 0x0C, 0x0C, 0x7C, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0x76, 0x00, 0x00, 0x00, 0x00},
    // e
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0xCC, 0xFC, 0xC0, 0xC0, 0xCC, 0x78, 0x00, 0x00, 0x00, 0x00},
    // f
    {0x00, 0x00, 0x38, 0x6C, 0x64, 0x60, 0xF0, 0x60, 0x60, 0x60, 0x60, 0xF0, 0x00, 0x00, 0x00, 0x00},
    // g
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x76, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0x7C, 0x0C, 0xCC, 0x78, 0x00},
    // h
    {0x00, 0x00, 0xE0, 0x60, 0x60, 0x6C, 0x76, 0x66, 0x66, 0x66, 0x66, 0xE6, 0x00, 0x00, 0x00, 0x00},
    // i
    {0x00, 0x00, 0x18, 0x18, 0x00, 0x38, 0x18, 0x18, 0x18, 0x18, 0x18, 0x3C, 0x00, 0x00, 0x00, 0x00},
    // j
    {0x00, 0x00, 0x06, 0x06, 0x00, 0x0E, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x66, 0x66, 0x3C, 0x00},
    // k
    {0x00, 0x00, 0xE0, 0x60, 0x60, 0x66, 0x6C, 0x78, 0x78, 0x6C, 0x66, 0xE6, 0x00, 0x00, 0x00, 0x00},
    // l
    {0x00, 0x00, 0x38, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x3C, 0x00, 0x00, 0x00, 0x00},
    // m
    {0x00, 0x00, 0x00, 0x00, 0x00, 0xEC, 0xFE, 0xD6, 0xD6, 0xD6, 0xD6, 0xD6, 0x00, 0x00, 0x00, 0x00},
    // n
    {0x00, 0x00, 0x00, 0x00, 0x00, 0xDC, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x00, 0x00, 0x00, 0x00},
    // o
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0x78, 0x00, 0x00, 0x00, 0x00},
    // p
    {0x00, 0x00, 0x00, 0x00, 0x00, 0xDC, 0x66, 0x66, 0x66, 0x66, 0x66, 0x7C, 0x60, 0x60, 0xF0, 0x00},
    // q
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x76, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0x7C, 0x0C, 0x0C, 0x1E, 0x00},
    // r
    {0x00, 0x00, 0x00, 0x00, 0x00, 0xDC, 0x76, 0x62, 0x60, 0x60, 0x60, 0xF0, 0x00, 0x00, 0x00, 0x00},
    // s
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x7C, 0xC6, 0x60, 0x38, 0x0C, 0xC6, 0x7C, 0x00, 0x00, 0x00, 0x00},
    // t
    {0x00, 0x00, 0x10, 0x30, 0x30, 0x78, 0x30, 0x30, 0x30, 0x30, 0x30, 0x1C, 0x00, 0x00, 0x00, 0x00},
    // u
    {0x00, 0x00, 0x00, 0x00, 0x00, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0x76, 0x00, 0x00, 0x00, 0x00},
    // v
    {0x00, 0x00, 0x00, 0x00, 0x00, 0xCC, 0xCC, 0xCC, 0xCC, 0x78, 0x78, 0x30, 0x00, 0x00, 0x00, 0x00},
    // w
    {0x00, 0x00, 0x00, 0x00, 0x00, 0xC6, 0xC6, 0xD6, 0xD6, 0xFE, 0x6C, 0x6C, 0x00, 0x00, 0x00, 0x00},
    // x
    {0x00, 0x00, 0x00, 0x00, 0x00, 0xC6, 0x6C, 0x38, 0x38, 0x6C, 0xC6, 0xC6, 0x00, 0x00, 0x00, 0x00},
    // y
    {0x00, 0x00, 0x00, 0x00, 0x00, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0x7C, 0x0C, 0xCC, 0x78, 0x00},
    // z
    {0x00, 0x00, 0x00, 0x00, 0x00, 0xFC, 0xCC, 0x18, 0x30, 0x60, 0xC0, 0xFC, 0x00, 0x00, 0x00, 0x00},
    // {
    {0x00, 0x00, 0x1C, 0x30, 0x30, 0x30, 0x30, 0x18, 0x30, 0x30, 0x30, 0x1C, 0x00, 0x00, 0x00, 0x00},
    // |
    {0x00, 0x00, 0x18, 0x18, 0x18, 0x18, 0x18, 0x00, 0x18, 0x18, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00},
    // }
    {0x00, 0x00, 0x70, 0x18, 0x18, 0x18, 0x18, 0x30, 0x18, 0x18, 0x18, 0x70, 0x00, 0x00, 0x00, 0x00},
    // ~
    {0x00, 0x76, 0xDC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}
};

/**
 * @brief  Calculate the number of bytes needed for a 1bpp bitmap.
 *
 * @param[in] u32Width   Bitmap width (pixels).
 * @param[in] u32Height  Bitmap height (pixels).
 *
 * @return Required bytes, rounded up at 8 pixels per byte.
 *
 * @note Bitmaps are packed tightly by row without extra byte alignment; the last byte is zero-padded in the high bits when fewer than 8 pixels remain.
 */
static APP_U32 com_bitmap_gen_calc_1bpp_size(APP_U32 u32Width, APP_U32 u32Height)
{
    return (u32Width * u32Height + 7) / 8;
}

/**
 * @brief  Calculate the dot-matrix scale factor from the font size.
 *
 * @param[in] u32FontSize  Font size (pixel height).
 *
 * @return Scale factor relative to the 16-pixel base font, at least 1.
 *
 * @note Only integer scaling is supported: font sizes below 16 are treated as 1x; the font is never shrunk.
 */
static APP_U32 com_bitmap_gen_get_scale(APP_U32 u32FontSize)
{
    APP_U32 u32Scale = (u32FontSize + COM_BITMAP_GEN_FONT_BASE_H - 1) / COM_BITMAP_GEN_FONT_BASE_H;

    /* Abnormal inputs such as font size 0 degrade to 1x to avoid multiplying by 0 and producing empty glyphs. */
    return (0 == u32Scale) ? 1 : u32Scale;
}

/**
 * @brief  Set a pixel in a 1bpp bitmap.
 *
 * @param[in,out] pBitmapBuf    Bitmap buffer.
 * @param[in]     s32X          X coordinate.
 * @param[in]     s32Y          Y coordinate.
 * @param[in]     u32OsdWidth   Canvas width, which determines the bit offset in the bitmap.
 * @param[in]     u32OsdHeight  Canvas height, used for bounds checking.
 *
 * @return APP_SUCCESS on success (out-of-bounds points are clipped and still return success).
 * @return APP_ERR_POINTER_INVALID when the bitmap buffer is NULL.
 *
 * @note Bit order is row-major with the low bit first: bit idx maps to bit (idx % 8) of pBitmapBuf[idx / 8].
 * @note Out-of-bounds points are silently dropped instead of returning an error, so an alignment/margin miscalculation only loses pixels and does not abort the whole frame rendering.
 */
static APP_S32 com_bitmap_gen_draw_point(APP_U8 *pBitmapBuf,
                                        APP_S32 s32X,
                                        APP_S32 s32Y,
                                        APP_U32 u32OsdWidth,
                                        APP_U32 u32OsdHeight)
{
    APP_U32 u32BitIdx = 0;

    SAMPLE_CHECK((!pBitmapBuf), APP_ERR_POINTER_INVALID);

    /* Points outside the canvas are clipped directly and are not treated as a generation failure. */
    if (s32X < 0 || s32Y < 0 || s32X >= (APP_S32)u32OsdWidth || s32Y >= (APP_S32)u32OsdHeight) {
        return APP_SUCCESS;
    }

    u32BitIdx = (APP_U32)s32Y * u32OsdWidth + (APP_U32)s32X;
    pBitmapBuf[u32BitIdx / 8] |= (1 << (u32BitIdx % 8));

    return APP_SUCCESS;
}

/**
 * @brief  Calculate the actual pixel size after text rendering.
 *
 * @param[in]  pText       Text to render, length measured in bytes, only single-byte ASCII is supported.
 * @param[in]  u32FontSize Font size (pixel height), which determines the scale factor.
 * @param[out] pWidth      Text width = character count x 8 x scale factor.
 * @param[out] pHeight     Text height = 16 x scale factor (always a single line).
 *
 * @note Whitespace also occupies one character width, so the alignment position is independent of the character content, keeping the OSD position stable.
 * @note The caller must ensure pText/pWidth/pHeight are non-NULL; this function performs no parameter validation.
 */
static APP_VOID com_bitmap_gen_calc_text_size(const APP_CHAR *pText,
                                             APP_U32 u32FontSize,
                                             APP_U32 *pWidth,
                                             APP_U32 *pHeight)
{
    APP_U32 u32Scale = com_bitmap_gen_get_scale(u32FontSize);

    *pWidth  = (APP_U32)strlen(pText) * COM_BITMAP_GEN_FONT_BASE_W * u32Scale;
    *pHeight = COM_BITMAP_GEN_FONT_BASE_H * u32Scale;
}

/**
 * @brief  Calculate the starting coordinate of text drawing (top-left corner of the text) according to the alignment.
 *
 * @param[in]  pAttr          Bitmap generation attributes (canvas size, margin, and alignment).
 * @param[in]  u32TextWidth   Actual text width.
 * @param[in]  u32TextHeight  Actual text height.
 * @param[out] pStartX        Calculated drawing start X coordinate, possibly negative (indicating clipping on the left).
 * @param[out] pStartY        Calculated drawing start Y coordinate, possibly negative (indicating clipping at the top).
 *
 * @return APP_SUCCESS on success.
 * @return APP_ERR_POINTER_INVALID when an input pointer is NULL.
 * @return APP_ERR_INVALID_PARAM when the alignment is out of range or the default branch is taken.
 *
 * @note For right/bottom alignment, s32StartX/s32StartY represent the margin from the right/bottom edge, not the origin coordinate.
 * @note The start point may fall outside the canvas; out-of-bounds parts are clipped by com_bitmap_gen_draw_point.
 */
static APP_S32 com_bitmap_gen_calc_origin(const COM_BITMAP_GEN_ATTR_S *pAttr,
                                         APP_U32 u32TextWidth,
                                         APP_U32 u32TextHeight,
                                         APP_S32 *pStartX,
                                         APP_S32 *pStartY)
{
    SAMPLE_CHECK((!pAttr), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pStartX || !pStartY), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((pAttr->eAlign >= COM_BITMAP_GEN_ALIGN_MAX), APP_ERR_INVALID_PARAM);

    /* Convert the margin/offset into absolute coordinates of the text top-left corner; right/bottom alignment needs the canvas size to back off. */
    switch (pAttr->eAlign) {
        case COM_BITMAP_GEN_ALIGN_LEFT_TOP:
            *pStartX = pAttr->s32StartX;
            *pStartY = pAttr->s32StartY;
            break;
        case COM_BITMAP_GEN_ALIGN_RIGHT_TOP:
            *pStartX = (APP_S32)pAttr->u32OsdWidth - pAttr->s32StartX - (APP_S32)u32TextWidth;
            *pStartY = pAttr->s32StartY;
            break;
        case COM_BITMAP_GEN_ALIGN_LEFT_BOTTOM:
            *pStartX = pAttr->s32StartX;
            *pStartY = (APP_S32)pAttr->u32OsdHeight - pAttr->s32StartY - (APP_S32)u32TextHeight;
            break;
        case COM_BITMAP_GEN_ALIGN_RIGHT_BOTTOM:
            *pStartX = (APP_S32)pAttr->u32OsdWidth - pAttr->s32StartX - (APP_S32)u32TextWidth;
            *pStartY = (APP_S32)pAttr->u32OsdHeight - pAttr->s32StartY - (APP_S32)u32TextHeight;
            break;
        default:
            return APP_ERR_INVALID_PARAM;
    }

    return APP_SUCCESS;
}

/**
 * @brief  Render ASCII text into a 1bpp bitmap.
 *
 * @param[in]  pText       Text to render; only visible ASCII 0x21~0x7E is supported, other characters are skipped.
 * @param[in]  pAttr       Bitmap generation attributes (canvas size, font size, alignment, margin).
 * @param[out] pBitmapBuf  Target bitmap memory, at least u32BufSize bytes.
 * @param[in]  u32BufSize  Target memory size in bytes.
 * @param[out] pResult     Generation result, may be NULL.
 *
 * @return APP_SUCCESS on success.
 * @return APP_ERR_POINTER_INVALID when an input pointer is NULL.
 * @return APP_ERR_INVALID_PARAM when the canvas size is out of range, the text is empty, or the target memory is insufficient.
 *
 * @note The target memory is cleared as a whole canvas first, so the caller can submit the whole block to IVPS without residual pixels.
 * @note Out-of-bounds glyphs are silently clipped by per-point drawing, so text exceeding the canvas still returns success.
 * @note Pure computation internally, no locks and no system calls; can be called every frame in the OSD refresh thread.
 */
static APP_S32 com_bitmap_gen_text_to_bitmap(const APP_CHAR *pText,
                                            const COM_BITMAP_GEN_ATTR_S *pAttr,
                                            APP_U8 *pBitmapBuf,
                                            APP_U32 u32BufSize,
                                            COM_BITMAP_GEN_RESULT_S *pResult)
{
    APP_S32 s32Ret = APP_SUCCESS;
    APP_S32 s32StartX = 0;
    APP_S32 s32StartY = 0;
    APP_U32 u32Idx = 0;
    APP_U32 u32TextWidth = 0;
    APP_U32 u32TextHeight = 0;
    APP_U32 u32NeedSize = 0;
    APP_U32 u32Scale = 0;

    SAMPLE_CHECK((!pText), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pAttr), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pBitmapBuf), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((0 == pAttr->u32OsdWidth || pAttr->u32OsdWidth > COM_BITMAP_GEN_MAX_OSD_WIDTH), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((0 == pAttr->u32OsdHeight || pAttr->u32OsdHeight > COM_BITMAP_GEN_MAX_OSD_HEIGHT), APP_ERR_INVALID_PARAM);
    SAMPLE_CHECK((0 == pText[0]), APP_ERR_INVALID_PARAM);

    /*==== Step 1: verify that the target buffer can hold the whole 1bpp canvas ==== */
    u32NeedSize = com_bitmap_gen_calc_1bpp_size(pAttr->u32OsdWidth, pAttr->u32OsdHeight);
    SAMPLE_CHECK((u32BufSize < u32NeedSize), APP_ERR_INVALID_PARAM);

    /*==== Step 2: clear the whole block to avoid residual pixels from the previous frame appearing on the OSD ==== */
    memset(pBitmapBuf, 0, u32NeedSize);

    /*==== Step 3: calculate the text size and convert the drawing start point according to the alignment ==== */
    u32Scale = com_bitmap_gen_get_scale(pAttr->u32FontSize);
    com_bitmap_gen_calc_text_size(pText, pAttr->u32FontSize, &u32TextWidth, &u32TextHeight);
    s32Ret = com_bitmap_gen_calc_origin(pAttr, u32TextWidth, u32TextHeight, &s32StartX, &s32StartY);
    SAMPLE_CHECK((APP_SUCCESS != s32Ret), s32Ret);

    /*==== Step 4: fetch the dot matrix per character and expand each dot-matrix pixel into a scale x scale block ==== */
    for (u32Idx = 0; u32Idx < strlen(pText); u32Idx++) {
        APP_U8 u8Char = (APP_U8)pText[u32Idx];
        APP_S32 s32CharX = s32StartX + (APP_S32)(u32Idx * COM_BITMAP_GEN_FONT_BASE_W * u32Scale);
        APP_U32 u32Row = 0;

        /* Control characters and spaces have no ink: skip drawing but still occupy character width so later characters do not shift left. */
        if (u8Char < 0x21 || u8Char > 0x7E) {
            continue;
        }

        for (u32Row = 0; u32Row < COM_BITMAP_GEN_FONT_BASE_H; u32Row++) {
            APP_U32 u32Col = 0;
            /* Font indices are based at 0x20; fetch 8-bit dot-matrix data row by row, with the MSB corresponding to the leftmost pixel. */
            APP_U8 u8Dot = g_fontEnBitmap[u8Char - 0x20][u32Row];

            for (u32Col = 0; u32Col < COM_BITMAP_GEN_FONT_BASE_W; u32Col++) {
                APP_U32 u32ScaleY = 0;

                if (0 == (u8Dot & (0x80 >> u32Col))) {
                    continue;
                }

                for (u32ScaleY = 0; u32ScaleY < u32Scale; u32ScaleY++) {
                    APP_U32 u32ScaleX = 0;

                    for (u32ScaleX = 0; u32ScaleX < u32Scale; u32ScaleX++) {
                        (APP_VOID)com_bitmap_gen_draw_point(pBitmapBuf,
                                                           s32CharX + (APP_S32)(u32Col * u32Scale + u32ScaleX),
                                                           s32StartY + (APP_S32)(u32Row * u32Scale + u32ScaleY),
                                                           pAttr->u32OsdWidth,
                                                           pAttr->u32OsdHeight);
                    }
                }
            }
        }
    }

    /*==== Step 5: fill in the generation result so the caller can record the actual text size ==== */
    if (pResult) {
        pResult->u32ActualWidth  = u32TextWidth;
        pResult->u32ActualHeight = u32TextHeight;
        pResult->u32BytesWritten = u32NeedSize;
    }

    return APP_SUCCESS;
}

/**
 * @brief  Format the current system time into a string according to the specified format.
 *
 * @param[in]  eDateFmt    Timestamp format (date+time / date only / time only).
 * @param[out] pText       Output buffer, receives a '\0'-terminated time string.
 * @param[in]  u32TextLen  Output buffer size in bytes; the longest time string is 19 characters + terminator.
 *
 * @return APP_SUCCESS on success.
 * @return APP_ERR_POINTER_INVALID when the output buffer is NULL.
 * @return APP_ERR_INVALID_PARAM when the buffer length is 0, the format is invalid, or the buffer cannot hold the result.
 * @return APP_ERR_INIT_FAILED when the localtime_r call fails.
 *
 * @note Uses localtime_r instead of localtime, ensuring no shared static tm structure across threads.
 * @note Depends on the system time being synchronized; otherwise the time shown on the OSD may be inaccurate.
 */
static APP_S32 com_bitmap_gen_make_timestamp(COM_BITMAP_GEN_DATE_FMT_E eDateFmt,
                                            APP_CHAR *pText,
                                            APP_U32 u32TextLen)
{
    time_t tCurTime = 0;
    struct tm stTm;
    APP_S32 s32Len = 0;

    SAMPLE_CHECK((!pText), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((0 == u32TextLen), APP_ERR_INVALID_PARAM);

    memset(&stTm, 0, sizeof(stTm));
    tCurTime = time(NULL);
    SAMPLE_CHECK((!localtime_r(&tCurTime, &stTm)), APP_ERR_INIT_FAILED);

    /* tm_year is based at 1900 and tm_mon starts at 0; convert to natural year/month before formatting. */
    switch (eDateFmt) {
        case COM_BITMAP_GEN_DATE_YYMMDD_HHmmSS:
            s32Len = snprintf(pText, u32TextLen, "%04d/%02d/%02d %02d:%02d:%02d",
                              stTm.tm_year + 1900, stTm.tm_mon + 1, stTm.tm_mday,
                              stTm.tm_hour, stTm.tm_min, stTm.tm_sec);
            break;
        case COM_BITMAP_GEN_DATE_YYMMDD:
            s32Len = snprintf(pText, u32TextLen, "%04d/%02d/%02d",
                              stTm.tm_year + 1900, stTm.tm_mon + 1, stTm.tm_mday);
            break;
        case COM_BITMAP_GEN_DATE_HHmmSS:
            s32Len = snprintf(pText, u32TextLen, "%02d:%02d:%02d",
                              stTm.tm_hour, stTm.tm_min, stTm.tm_sec);
            break;
        default:
            return APP_ERR_INVALID_PARAM;
    }

    SAMPLE_CHECK((s32Len <= 0 || (APP_U32)s32Len >= u32TextLen), APP_ERR_INVALID_PARAM);

    return APP_SUCCESS;
}

/**
 * @brief Generate a 1bpp bitmap by type and write it into caller-allocated memory.
 *
 * @param[in]  pAttr       Bitmap generation attributes (type, alignment, canvas size, font size, text).
 * @param[out] pBitmapBuf  Caller-allocated target memory of u32BufSize bytes.
 * @param[in]  u32BufSize  Target memory size in bytes, must be no smaller than the canvas 1bpp size.
 * @param[out] pResult     Generation result, may be NULL.
 *
 * @return APP_SUCCESS on success.
 * @return APP_ERR_POINTER_INVALID when an input pointer is NULL.
 * @return APP_ERR_INVALID_PARAM when the generation type is out of range, the text is empty, or internal parameter validation fails.
 *
 * @note The timestamp type ignores pAttr->szText, and the text type ignores pAttr->eDateFmt.
 * @note Generate the text string by type first, then go through the same text rendering path; both types share the same dot-matrix drawing logic.
 */
APP_S32 com_bitmap_gen_fromtype(const COM_BITMAP_GEN_ATTR_S *pAttr,
                               APP_VOID *pBitmapBuf,
                               APP_U32 u32BufSize,
                               COM_BITMAP_GEN_RESULT_S *pResult)
{
    APP_S32 s32Ret = APP_SUCCESS;
    APP_CHAR szText[COM_BITMAP_GEN_TEXT_MAX_LEN] = {0};

    SAMPLE_CHECK((!pAttr), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pBitmapBuf), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((pAttr->eType >= COM_BITMAP_GEN_TYPE_MAX), APP_ERR_INVALID_PARAM);

    /*==== Step 1: prepare the text string to render according to the generation type ==== */
    switch (pAttr->eType) {
        case COM_BITMAP_GEN_TYPE_TIME_STAMP:
            s32Ret = com_bitmap_gen_make_timestamp(pAttr->eDateFmt, szText, sizeof(szText));
            SAMPLE_CHECK((APP_SUCCESS != s32Ret), s32Ret);
            break;
        case COM_BITMAP_GEN_TYPE_TEXT:
            SAMPLE_CHECK((0 == pAttr->szText[0]), APP_ERR_INVALID_PARAM);
            /* Use snprintf instead of strncpy so overly long external text is truncated and always '\0'-terminated. */
            snprintf(szText, sizeof(szText), "%s", pAttr->szText);
            break;
        default:
            return APP_ERR_INVALID_PARAM;
    }

    /*==== Step 2: render the text into the bitmap memory provided by the caller ==== */
    return com_bitmap_gen_text_to_bitmap(szText, pAttr, (APP_U8 *)pBitmapBuf, u32BufSize, pResult);
}

/**
 * @brief Read raw bitmap content from a file into caller-allocated memory.
 *
 * @param[in]  pFilePath   Bitmap file path.
 * @param[out] pBitmapBuf  Caller-allocated target memory.
 * @param[in]  u32BufSize  Target memory size in bytes, must be no smaller than the actual file size.
 * @param[out] pReadSize   Actual number of bytes read, may be NULL.
 *
 * @return APP_SUCCESS on success.
 * @return APP_ERR_POINTER_INVALID when an input pointer is NULL.
 * @return APP_ERR_INVALID_PARAM when the target memory size is 0, the file is empty, or the file is larger than the target memory.
 * @return APP_ERR_INIT_FAILED when opening, seeking, or reading the file fails.
 *
 * @note Does not parse the BMP/i4 file header; moves raw bytes, so the caller must ensure the file content is the target bitmap data.
 * @note All failure paths close the file through EXIT_FUNC to avoid fd leaks; on success pReadSize is filled with the actual byte count.
 */
APP_S32 com_bitmap_gen_fromfile(const APP_CHAR *pFilePath,
                               APP_VOID *pBitmapBuf,
                               APP_U32 u32BufSize,
                               APP_U32 *pReadSize)
{
    APP_S32 s32Ret = APP_SUCCESS;
    FILE *fp = NULL;
    long lFileSize = 0;
    size_t stReadSize = 0;

    SAMPLE_CHECK((!pFilePath), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!pBitmapBuf), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((0 == u32BufSize), APP_ERR_INVALID_PARAM);

    /*==== Step 1: open the raw bitmap/logo file in binary mode ==== */
    fp = fopen(pFilePath, "rb");
    SAMPLE_CHECK_GOTO((!fp), APP_ERR_INIT_FAILED, EXIT_FUNC);

    /*==== Step 2: get the file size and confirm the caller buffer is large enough ==== */
    s32Ret = fseek(fp, 0, SEEK_END);
    SAMPLE_CHECK_GOTO((0 != s32Ret), APP_ERR_INIT_FAILED, EXIT_FUNC);
    lFileSize = ftell(fp);
    SAMPLE_CHECK_GOTO((lFileSize <= 0), APP_ERR_INVALID_PARAM, EXIT_FUNC);
    SAMPLE_CHECK_GOTO(((APP_U32)lFileSize > u32BufSize), APP_ERR_INVALID_PARAM, EXIT_FUNC);
    rewind(fp);

    /*==== Step 3: read the file content in one go into caller-allocated memory ==== */
    stReadSize = fread(pBitmapBuf, 1, (size_t)lFileSize, fp);
    /* A short read means the file was modified during reading or the medium is faulty; treat it as a failure instead of using partial data. */
    SAMPLE_CHECK_GOTO((stReadSize != (size_t)lFileSize), APP_ERR_INIT_FAILED, EXIT_FUNC);

    if (pReadSize) {
        *pReadSize = (APP_U32)stReadSize;
    }

EXIT_FUNC:
    /* Unified cleanup point: both success and failure paths must close the file to prevent fd leaks. */
    if (fp) {
        fclose(fp);
        fp = NULL;
    }

    return s32Ret;
}
