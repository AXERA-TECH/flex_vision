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
 * @file    com_cmd.c
 * @brief   L4 common support layer - CMD debug command parsing utility implementation.
 *
 * This file provides common string processing and socket communication utilities for CMD debug commands:
 * - com_cmd_rtrim:       remove trailing whitespace characters from a string
 * - com_cmd_send_text:   send text to a socket
 * - com_cmd_send_format: send formatted text to a socket
 * - com_cmd_appendf:     append a formatted string to a buffer
 * - com_cmd_dump_proc:   print SDK proc nodes according to the configuration, for field diagnosis
 * Design points:
 * 1. All parameters are validated before use; failures return APP_ERR_* and the CMD layer decides whether to disconnect;
 * 2. Send interfaces perform a single send; any mismatch between the return value and the length is a failure, with no retry;
 * 3. The append interface checks remaining space; truncation is treated as failure to avoid half-written command responses;
 * 4. Interfaces have no global state; concurrent writes to a socket fd must be serialized by the CMD service thread.
 */

#include <stdlib.h>
#include <string.h>
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "com_cmd.h"

/**
 * @brief   Remove trailing whitespace characters from a string.
 *
 * @param[in,out] pLine  String to process; trailing whitespace is replaced with '\0' in the original buffer.
 *
 * @return APP_VOID
 *
 * @note    A NULL pointer returns immediately with no side effects; the function only truncates the tail and does not touch whitespace in the middle.
 *
 * ======================================
 * Processing flow:
 * ======================================
 *   Step 1: check for a NULL pointer and return immediately
 *   Step 2: skip isspace characters from the end of the string backwards
 *   Step 3: write '\0' at the whitespace position
 */
APP_VOID com_cmd_rtrim(APP_CHAR *pLine)
{
    size_t nLen;

    /*============================================================================
     * Step 1: check for a NULL pointer
     *============================================================================*/
    if (!pLine) {
        return;
    }

    /*============================================================================
     * Step 2: iterate backwards from the end over isspace characters
     *============================================================================*/
    nLen = strlen(pLine);
    while (nLen > 0 && isspace((unsigned char)pLine[nLen - 1])) {
        /*============================================================================
         * Step 3: replace the whitespace characters with '\0'
         *============================================================================*/
        pLine[--nLen] = '\0';
    }
}

/**
 * @brief   Send a plain text segment to the client socket.
 *
 * @param[in] nClientFd  Client socket file descriptor.
 * @param[in] pText      '\0'-terminated string to send.
 *
 * @return APP_SUCCESS                Send succeeded.
 * @return APP_ERR_POINTER_INVALID    Invalid parameter.
 * @return APP_ERR_FATAL              Actual bytes sent differ from the string length.
 *
 * @note    Calls send only once without retrying short writes; when a short write occurs, the partial data
 *          already sent cannot be rolled back and the caller should usually close the connection. This function takes no lock; concurrent writes to the same fd must be serialized by the upper layer.
 *
 * ======================================
 * Processing flow:
 * ======================================
 *   Step 1: validate parameters
 *   Step 2: calculate the string length
 *   Step 3: call send to transmit the data
 *   Step 4: verify the send result
 */
APP_S32 com_cmd_send_text(APP_S32 nClientFd, const APP_CHAR *pText)
{
    size_t  nLen   = 0;
    ssize_t nSent  = 0;

    /*============================================================================
     * Step 1: validate parameters
     *============================================================================*/
    SAMPLE_CHECK((nClientFd < 0 || !pText), APP_ERR_POINTER_INVALID);

    /*============================================================================
     * Step 2: calculate the string length
     *============================================================================*/
    nLen = strlen(pText);

    /*============================================================================
     * Step 3: call send to transmit the data
     *============================================================================*/
    nSent = send(nClientFd, pText, nLen, 0);

    /*============================================================================
     * Step 4: verify the send result
     *============================================================================*/
    SAMPLE_CHECK((nSent != (ssize_t)nLen), APP_ERR_FATAL);

    return APP_SUCCESS;
}

/**
 * @brief   Send a formatted string to the client socket.
 *
 * @param[in] nClientFd  Client socket file descriptor.
 * @param[in] pFmt       printf-style format string.
 * @param[in] ...        Variable arguments matching the format string.
 *
 * @return APP_SUCCESS                Send succeeded.
 * @return APP_ERR_POINTER_INVALID    Invalid parameter.
 * @return APP_ERR_FATAL              Formatting or sending failed.
 *
 * @note    The internal buffer is fixed at 4096 bytes; overly long content is truncated and still sent;
 *          this function takes no lock; concurrent writes to the same fd must be serialized by the upper layer.
 *
 * ======================================
 * Processing flow:
 * ======================================
 *   Step 1: validate parameters
 *   Step 2: format into the local buffer (4096 bytes) with vsnprintf
 *   Step 3: send via com_cmd_send_text
 */
APP_S32 com_cmd_send_format(APP_S32 nClientFd, const APP_CHAR *pFmt, ...)
{
    APP_CHAR szBuf[4096] = {0};
    va_list ap;
    int nRet;

    /*============================================================================
     * Step 1: validate parameters
     *============================================================================*/
    SAMPLE_CHECK((nClientFd < 0 || !pFmt), APP_ERR_POINTER_INVALID);

    /*============================================================================
     * Step 2: format into the local buffer with vsnprintf
     *============================================================================*/
    va_start(ap, pFmt);
    nRet = vsnprintf(szBuf, sizeof(szBuf), pFmt, ap);
    va_end(ap);
    SAMPLE_CHECK((nRet < 0), APP_ERR_FATAL);

    /*============================================================================
     * Step 3: send via com_cmd_send_text
     *============================================================================*/
    return com_cmd_send_text(nClientFd, szBuf);
}

/**
 * @brief   Append a formatted string to a buffer (snprintf wrapper with bounds checking).
 *
 * @param[in,out] pBuf      Target buffer.
 * @param[in]     nBufSize  Total buffer size in bytes.
 * @param[in,out] pOffset   Write offset; updated to the new offset on return.
 * @param[in]     pFmt      printf-style format string.
 * @param[in]     ...       Variable arguments matching the format string.
 *
 * @return APP_SUCCESS                Append succeeded.
 * @return APP_ERR_INVALID_PARAM      Invalid parameter or the buffer is full.
 * @return APP_ERR_FATAL              Formatting failed or the output was truncated.
 *
 * @note    Truncation is treated as failure so the caller always gets a complete fragment and never a half-built response;
 *          on failure *pOffset remains unchanged. Fragments can be appended in order and then sent in one go.
 *
 * ======================================
 * Processing flow:
 * ======================================
 *   Step 1: validate parameters (including a buffer bounds pre-check)
 *   Step 2: calculate the remaining space
 *   Step 3: format with vsnprintf and append to the buffer
 *   Step 4: verify the formatting result and update the offset
 */
APP_S32 com_cmd_appendf(APP_CHAR *pBuf, size_t nBufSize, size_t *pOffset, const APP_CHAR *pFmt, ...)
{
    va_list ap;
    int nRet;
    size_t nRemain;

    /*============================================================================
     * Step 1: validate parameters (including a buffer bounds pre-check)
     *============================================================================*/
    SAMPLE_CHECK((!pBuf || !pOffset || !pFmt || *pOffset >= nBufSize), APP_ERR_INVALID_PARAM);

    /*============================================================================
     * Step 2: calculate the remaining space
     *============================================================================*/
    nRemain = nBufSize - *pOffset;

    /*============================================================================
     * Step 3: format with vsnprintf and append to the buffer
     *============================================================================*/
    va_start(ap, pFmt);
    nRet = vsnprintf(pBuf + *pOffset, nRemain, pFmt, ap);
    va_end(ap);

    /*============================================================================
     * Step 4: verify the formatting result and update the offset
     *============================================================================*/
    SAMPLE_CHECK((nRet < 0), APP_ERR_FATAL);
    /* A return value >= remaining space means truncation; the buffer content is incomplete and cannot be considered success */
    SAMPLE_CHECK(((size_t)nRet >= nRemain), APP_ERR_FATAL);

    *pOffset += (size_t)nRet;
    return APP_SUCCESS;
}

/**
 * @brief   Print proc nodes according to the configuration, for diagnosing SDK runtime status.
 *
 * @param[in] pCfg  proc print configuration, determining which node groups to print; returns immediately when NULL.
 *
 * @return APP_VOID
 *
 * @note    Calls cat through system() internally; this is a blocking external command and should only be used in debugging;
 *          when bAll is true the other flags are ignored. Output goes directly to the process stdout, not through log macros.
 */
APP_VOID com_cmd_dump_proc(const COM_CMD_DUMP_PROC_CFG_S *pCfg)
{
    if (!pCfg) {
        return;
    }

    /* When bAll or bVin matches, print the whole video input pipeline: VIN/statistics, sensor, MIPI-RX, ISP */
    if (pCfg->bAll || pCfg->bVin) {
        (void)system(
            "cat /proc/ax_proc/vin/attr;"
            "cat /proc/ax_proc/vin/statistics;"
            "cat /proc/ax_proc/sensor/info;"
            "cat /proc/ax_proc/mipi_rx/attr;"
            "cat /proc/ax_proc/mipi_rx/status;"
            "cat /proc/ax_proc/isp/info;"
            "cat /proc/ax_proc/isp/status;");
    }

    /* VENC channel status, used to confirm whether encode channels were created successfully and whether frames are output */
    if (pCfg->bAll || pCfg->bVenc) {
        (void)system("cat /proc/ax_proc/venc");
    }

    /* Processing status of each IVPS group, used to troubleshoot the scaling/cropping pipeline */
    if (pCfg->bAll || pCfg->bIvps) {
        (void)system("cat /proc/ax_proc/ivps");
    }

    /* Binding relationships between kernel modules, used to troubleshoot whether the VIN->IVPS->VENC pipeline is established */
    if (pCfg->bAll || pCfg->bLink) {
        (void)system("cat /proc/ax_proc/link_table");
    }
}
