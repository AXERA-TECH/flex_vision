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
 * @file    com_cmd.h
 * @brief   L4 common support layer - CMD command parsing configuration and utility interface declarations.
 *
 * Provides configuration structures, text sending and buffer assembly utilities, and proc node
 * print switches for the CMD debug service thread. Design points:
 * 1. COM_CMD_DUMP_PROC_CFG_S uses a set of switches to describe the proc node groups to print,
 *    making it easy to select the print scope for the field issue and avoid flooding the serial port with logs;
 * 2. Send interfaces perform a single send; the caller must ensure the socket fd is valid and writes are serialized;
 * 3. The assembly interface com_cmd_appendf guarantees no truncation, and the offset is unchanged on failure;
 * 4. This layer holds no global state and can be called directly from the CMD service thread.
 */
#ifndef _COM_CMD_H_
#define _COM_CMD_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_define.h"

/**
 * @brief CMD configuration information.
 *
 * Currently only a placeholder field is kept, reserved for future CMD service parameters; callers need not care.
 */
typedef struct {
    APP_U32 u32Reserved  ;                   /* Reserved field. */
    }      COM_CMD_CFG_S;

/**
 * @brief proc print configuration, determining which proc nodes to capture this time.
 *
 * Each flag controls one group of proc nodes; when bAll is true the other flags are ignored and all nodes are printed.
 * The actual print scope is decided by the caller according to the runtime state (streaming abnormal, encoding abnormal, link abnormal).
 */
typedef struct {
    APP_BOOL bAll  ;                         /* Print all proc nodes. */
    APP_BOOL bVenc ;                         /* Print venc (H26x and JPEG). */
    APP_BOOL bIvps ;                         /* Print ivps. */
    APP_BOOL bVin  ;                         /* Print vin/sensor/mipi_rx/isp (video input pipeline). */
    APP_BOOL bLink ;                         /* Print link_table_kernel. */
} COM_CMD_DUMP_PROC_CFG_S;

/**
 * @brief   Remove trailing whitespace characters from a string (spaces, tabs, newlines, etc.).
 *
 * @param[in,out] pLine  String to process; modified in place in the original buffer.
 *
 * @return APP_VOID
 *
 * @note    A NULL pointer returns immediately with no side effects; only the tail is truncated and the middle of the string is untouched.
 */
APP_VOID com_cmd_rtrim(APP_CHAR *pLine);

/**
 * @brief   Send plain text to the client socket.
 *
 * @param[in] nClientFd  Client socket file descriptor.
 * @param[in] pText      '\0'-terminated string to send.
 *
 * @return APP_SUCCESS                Send succeeded.
 * @return APP_ERR_POINTER_INVALID    nClientFd < 0 or pText is NULL.
 * @return APP_ERR_FATAL              Actual bytes sent differ from the expected length.
 *
 * @note    A single send with no retry; a short write means the connection is no longer usable and the caller should usually close it.
 */
APP_S32 com_cmd_send_text(APP_S32 nClientFd, const APP_CHAR *pText);

/**
 * @brief   Send a printf-style formatted string to the client socket.
 *
 * @param[in] nClientFd  Client socket file descriptor.
 * @param[in] pFmt       printf-style format string.
 * @param[in] ...        Variable arguments matching the format string.
 *
 * @return APP_SUCCESS                Send succeeded.
 * @return APP_ERR_POINTER_INVALID    Invalid parameter.
 * @return APP_ERR_FATAL              Formatting or sending failed.
 *
 * @note    The internal buffer is 4096 bytes; overly long content is truncated and sent without an extra error.
 */
APP_S32 com_cmd_send_format(APP_S32 nClientFd, const APP_CHAR *pFmt, ...);

/**
 * @brief   Append a formatted string to a buffer (snprintf wrapper with bounds checking).
 *
 * @param[in,out] pBuf      Target buffer.
 * @param[in]     nBufSize  Total buffer size in bytes.
 * @param[in,out] pOffset   Current write offset; updated to the new offset on return.
 * @param[in]     pFmt      printf-style format string.
 * @param[in]     ...       Variable arguments matching the format string.
 *
 * @return APP_SUCCESS                Append succeeded.
 * @return APP_ERR_INVALID_PARAM      Invalid parameter or the buffer is full.
 * @return APP_ERR_FATAL              Formatting failed or the output was truncated.
 *
 * @note    When the output is truncated, failure is returned and *pOffset remains unchanged, ensuring the buffer always holds complete fragments.
 */
APP_S32 com_cmd_appendf(APP_CHAR *pBuf, size_t nBufSize, size_t *pOffset, const APP_CHAR *pFmt, ...);

/**
 * @brief   Print proc nodes according to the configuration, for diagnosing SDK runtime status.
 *
 * @param[in] pCfg  proc print configuration, determining which node groups to print.
 *
 * @return APP_VOID
 *
 * @note    Each flag controls one group of proc nodes; when bAll is true all are printed;
 *          cat is executed internally through system(), a blocking call only for debugging scenarios.
 */
APP_VOID com_cmd_dump_proc(const COM_CMD_DUMP_PROC_CFG_S *pCfg);

#ifdef __cplusplus
}
#endif

#endif /* _COM_CMD_H_ */