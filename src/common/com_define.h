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
 * @file    com_define.h
 * @brief   typical_sample global macros, enumerations, and basic type definitions.
 *
 * This file is the common base header shared by the L1/L2/L3/L4 layers and contains only cross-module constants and types:
 * 1. APP_* error codes and global macros, used by the upper business layers for unified return values and logging;
 * 2. The APP_* basic type system used by every layer of this project;
 * 3. Common arithmetic macros such as ALIGN_UP/APP_CLAMP, avoiding duplicate definitions in each module;
 * 4. APP_LOG/APP_LOG_ERR/APP_LOG_WAR log macros and the SAMPLE_CHECK assertion macro.
 * Design points:
 * - Log macros include the function name and line number; the leading interface macro evaluates the expression only once;
 * - SAMPLE_CHECK expands to a statement containing return, so it can only be used in functions with a compatible return type;
 * - This file introduces no runtime dependencies and can be safely included by any layer;
 *   it deliberately includes no AX SDK header: the APP_* widths are asserted against the SDK
 *   types at the sdk_hal boundary (sdk_hal_internal.h) instead of being pulled in from here.
 */
#ifndef _COM_DEFINE_H_
#define _COM_DEFINE_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stdio.h>
#include <unistd.h>
#include "com_path.h"

/*==============================================================================
 * APP basic type definitions
 *
 * Own code (L1-L4) uses APP_* only; AX_* stays in sdk_hal_xxx.c and common_sdk.
 * The widths are kept identical to the AX SDK types on purpose: the SDK boundary
 * assigns them directly, so sdk_hal_internal.h asserts equality at build time.
 *============================================================================*/
typedef unsigned long long APP_U64;
typedef unsigned int       APP_U32;
typedef unsigned short     APP_U16;
typedef unsigned char      APP_U8;
typedef long long          APP_S64;
typedef int                APP_S32;
typedef short              APP_S16;
typedef signed char        APP_S8;
typedef char               APP_CHAR;
typedef long               APP_LONG;
typedef unsigned long      APP_ULONG;
typedef unsigned long      APP_ADDR;
typedef float              APP_F32;
typedef double             APP_F64;
typedef void               APP_VOID;
typedef unsigned int       APP_SIZE_T;

/* APP_BOOL mirrors the SDK enum so the two can be passed across the SDK boundary;
 * code in the same layer must still compare against APP_TRUE/APP_FALSE. */
typedef enum {
    APP_FALSE = 0,
    APP_TRUE  = 1,
} APP_BOOL;

#ifndef APP_NULL
#define APP_NULL                    ((void *)0)
#endif

/* Compile-time width check, used by sdk_hal_internal.h (C11 _Static_assert) */
#define APP_STATIC_ASSERT(cond, msg)        _Static_assert((cond), msg)
#define APP_TYPE_WIDTH_EQ(a, b)             APP_STATIC_ASSERT(sizeof(a) == sizeof(b), \
                                                #a " vs " #b " width mismatch")

/*==============================================================================
 * APP error code definitions
 * 0 means success; the highest bit set (from 0x80000000) means failure; upper layers use the specific APP_ERR_* values
 * to distinguish failure causes, and unrecognized values are handled as APP_ERR_FATAL.
 *============================================================================*/
#define APP_SUCCESS                  0x00000000
#define APP_ERR_INVALID_PARAM        0x80000001
#define APP_ERR_POINTER_INVALID      0x80000002
#define APP_ERR_MALLOC_FAILED        0x80000003
#define APP_ERR_INIT_FAILED          0x80000004
#define APP_ERR_FATAL                0x80000005
#define APP_ERR_NOT_SUPPORT        0x80000006
/* Normal "no data yet" statuses: the SDK codes are absorbed by sdk_hal so L2 only
 * ever sees these values (see sdk_hal_venc_getStream / sdk_hal_ivps_getChnFrame). */
#define APP_ERR_TIMEOUT              0x80000006
#define APP_ERR_BUF_EMPTY            0x80000007
#define APP_ERR_BUF_FULL             0x80000008
#define APP_ERR_FLOW_END             0x80000009

//  APP global macro definitions
#define APP_NAME                            "flex_vision"
/* CMD debug service listening port, consistent with the connection port used by com_cmd_client */
#define APP_CMD_PORT                        9090
/* Path and name buffer length; callers pass file paths in character arrays of this length */
#define APP_PATH_LEN                        256
#define APP_NAME_LEN                        64
/* Maximum number of supported cameras, which determines the size of the per-camera arrays.
 * The value is injected by sdk_hal/platform/<chip>/platform.mk (it must match PLAT_MAX_CAMERA_NUM in
 * platform_caps.h); the fallback keeps the header self-contained for standalone parsing. */
#ifndef APP_MAX_CAMERA_NUM
#define APP_MAX_CAMERA_NUM                  8
#endif
/* Maximum number of supported VIN channels, must be >= APP_MAX_CAMERA_NUM */
#ifndef APP_MAX_VIN_CHN_NUM
#define APP_MAX_VIN_CHN_NUM                 16
#endif
/* VENC channel-table capacity, equal to the chip's VENC hardware ceiling (injected by
 * platform.mk: AX650 64, AX615 16, AX637 8). It sizes the [Encode]/[pathN] tables (L4), the
 * media thread slots (L2) and the per-channel state (L3), and bounds every vencChn, so an id
 * the SDK cannot create is rejected at configuration time. It is not derived from the camera
 * count: one sensor may own several VENC channels ([pathN]).
 * The fallback keeps the header self-contained for standalone parsing/tools. */
#ifndef APP_MAX_VENC_CHN_NUM
#define APP_MAX_VENC_CHN_NUM                32
#endif
#define APP_VENC_CHN_NUM                    APP_MAX_VENC_CHN_NUM

/* Flexible data-driven pipeline descriptors ([pathN]/[uvcN]/[stitchN]). A path is one IVPS
 * output channel; these upper bounds bound the fixed-size descriptor arrays in COM_CFG_INI_S. */
#ifndef APP_MAX_PATH_NUM
#define APP_MAX_PATH_NUM                    16
#endif
#ifndef APP_MAX_UVC_NUM
#define APP_MAX_UVC_NUM                    4
#endif
#ifndef APP_MAX_STITCH_NUM
#define APP_MAX_STITCH_NUM                  2
#endif
#ifndef APP_STITCH_MAX_SRC_NUM
#define APP_STITCH_MAX_SRC_NUM              4
#endif

/* Mode value for loadraw debug mode */
#define APP_LOADRAW_MODE_RAW                1

/* NT stream service and NT control service ports */
#define APP_NT_STREAM_PORT                  6000
#define APP_NT_CTRL_PORT                    8082

/*==============================================================================
 * SDK spelling differences live in sdk_hal/platform/<chip>/platform_caps.h: this file no
 * longer aliases AX_* symbols, so the L4 tools stay independent of the SDK.
 *============================================================================*/

//  APP common utility macro definitions
#ifndef ALIGN_UP
#define ALIGN_UP(VALUE, ALIGN)              (((VALUE) + ((ALIGN) - 1)) & ~((ALIGN) - 1))
#endif
#define ALIGN_UP_16(value)                  ALIGN_UP((value), 16)
#define ALIGN_UP_128(value)                 ALIGN_UP((value), 128)
#define ALIGN_UP_256(value)                 ALIGN_UP((value), 256)
#define APP_CLAMP(value, min_value, max_value) \
    (((value) < (min_value)) ? (min_value) : (((value) > (max_value)) ? (max_value) : (value)))
/* Clamp to the APP_S16/APP_U16 range, used for saturation before writing back narrow integer SDK fields */
#define APP_CLAMP_S16(value)                ((APP_S16)APP_CLAMP((value), -32768, 32767))
#define APP_CLAMP_U16(value)                ((APP_U16)APP_CLAMP((value), 0, 65535))

/*==============================================================================
 * APP_LOG print macro switch (enabled by default; comment out the definition below to disable)
 *============================================================================*/
#define APP_LOG_ENABLE

#if defined(APP_LOG_ENABLE)
/* General info log: outputs the function name and line number to help locate the call site */
#define APP_LOG(fmt, ...) \
    printf("[APP][%-35s][%4d] " fmt "\n", __FUNCTION__, __LINE__, ##__VA_ARGS__)
#else
/* Expands to an empty statement when disabled, avoiding unused-variable warnings */
#define APP_LOG(fmt, ...)       ((void)0)
#endif

/* Error and warning logs: not controlled by APP_LOG_ENABLE and always output */
#define APP_LOG_ERR(fmt, ...) \
    printf("[APP][%-35s][%4d] ERROR: " fmt "\n", __FUNCTION__, __LINE__, ##__VA_ARGS__)
#define APP_LOG_WAR(fmt, ...) \
    printf("[APP][%-35s][%4d] WAR: " fmt "\n", __FUNCTION__, __LINE__, ##__VA_ARGS__)

/*==============================================================================
 * Debug option when SAMPLE_CHECK fails (disabled by default).
 * When enabled, a failed check suspends the current thread for 1 hour, convenient for online debugging and thread state inspection.
 *============================================================================*/
// #define SAMPLE_CHECK_FAIL_SLEEP

#if defined(SAMPLE_CHECK_FAIL_SLEEP)
/* Preserve the scene: block the thread so a debugger can attach, only for issue reproduction */
#define SAMPLE_CHECK_SLEEP() \
    do { \
        APP_LOG("!!! SAMPLE_CHECK triggered, thread blocked for 3600s to preserve scene. " \
                 "Please analyze sys state. !!!"); \
        sleep(3600); \
    } while (0)
#else
#define SAMPLE_CHECK_SLEEP()    ((void)0)
#endif

/* On failure, log and return the specified error code; expands to include return, so it can only be used inside a function body */
#define SAMPLE_CHECK(flag, ret) \
    do { \
        if (flag) { \
            APP_S32 nCheckRet = (ret); \
            APP_LOG_ERR("sample check failed: %s, ret=0x%x", #flag, nCheckRet); \
            SAMPLE_CHECK_SLEEP(); \
            return nCheckRet; \
        } \
    } while (0)
/* On failure, log, write the error code to s32Ret, and jump to the cleanup label, for unified resource reclamation */
#define SAMPLE_CHECK_GOTO(flag, ret, labelGOTO) \
    do { \
        if (flag) { \
            APP_S32 nCheckRet = (ret); \
            APP_LOG_ERR("sample check failed: " #flag ", ret=0x%x", nCheckRet); \
            SAMPLE_CHECK_SLEEP(); \
            s32Ret = nCheckRet; \
            goto labelGOTO; \
        } \
    } while (0)



#ifdef __cplusplus
}
#endif

#endif /* _COM_DEFINE_H_ */
