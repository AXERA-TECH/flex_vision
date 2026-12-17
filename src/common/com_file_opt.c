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
 * @file    com_file_opt.c
 * @brief   L4 common support layer - generic file operation implementation.
 *
 * Adds unified parameter validation and error logging on top of standard C file IO, so upper layers (such as stream
 * file dumping and configuration file read/write) can reuse it and avoid repeated null checks. Design points:
 * 1. Open failure only returns NULL and logs; no automatic retry, the caller decides the policy;
 * 2. The close interface returns APP_ERR_POINTER_INVALID directly for a null handle, preventing fclose(NULL);
 * 3. The write interface allows pWrittenSize to be NULL and makes a best effort to fill in the written byte count on failure;
 * 4. All interfaces have no internal lock; concurrent access to a handle must be serialized by the caller.
 */

#include "com_file_opt.h"

/**
 * @brief   Open a file with the specified mode.
 *
 * @param[in] pFileName  File path.
 * @param[in] pMode      Open mode, same semantics as fopen.
 *
 * @return  File handle on success, NULL on failure.
 *
 * @note    On failure, logs an error but does not retry; a non-NULL handle must be returned by the caller through
 *          com_file_close.
 */
FILE *com_file_open(const APP_CHAR *pFileName, const APP_CHAR *pMode)
{
    FILE *fp = NULL;

    /* Validate parameters first to avoid passing NULL to fopen and triggering undefined behavior */
    if (!pFileName || !pMode) {
        APP_LOG_ERR("invalid file open args");
        return NULL;
    }

    fp = fopen(pFileName, pMode);
    if (!fp) {
        APP_LOG_ERR("open file[%s] mode[%s] failed", pFileName, pMode);
    }

    return fp;
}

/**
 * @brief   Close a file and release the handle.
 *
 * @param[in] fp  File handle.
 *
 * @return  APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note    The handle is released whether the call succeeds or fails, and the caller must not use it again; a null handle returns
 *          APP_ERR_POINTER_INVALID with no side effects.
 */
APP_S32 com_file_close(FILE *fp)
{
    SAMPLE_CHECK((!fp), APP_ERR_POINTER_INVALID);

    if (fclose(fp) != 0) {
        APP_LOG_ERR("close file failed");
        return APP_ERR_FATAL;
    }

    return APP_SUCCESS;
}

/**
 * @brief   Write data of the specified length to a file.
 *
 * @param[in]  fp            File handle.
 * @param[in]  pBuf          Data buffer to write.
 * @param[in]  nSize         Number of bytes to write; returns success directly when 0.
 * @param[out] pWrittenSize  Actual number of bytes written, may be NULL.
 *
 * @return  APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note    The output parameter is cleared before validation, so the written length seen by the caller is trustworthy on failure paths;
 *          an incomplete write returns APP_ERR_FATAL and the remaining data is not retried automatically.
 */
APP_S32 com_file_write(FILE *fp, const APP_VOID *pBuf, APP_U32 nSize, APP_U32 *pWrittenSize)
{
    size_t nWritten = 0;

    /* Clear early so the output parameter never holds stale data on any failure branch */
    if (pWrittenSize) {
        *pWrittenSize = 0;
    }

    SAMPLE_CHECK((!fp || (!pBuf && nSize > 0)), APP_ERR_POINTER_INVALID);
    if (nSize == 0) {
        /* An empty write is treated as success so callers need no special case for zero-length data */
        return APP_SUCCESS;
    }

    nWritten = fwrite(pBuf, 1, nSize, fp);
    if (pWrittenSize) {
        *pWrittenSize = (APP_U32)nWritten;
    }

    /* A short write usually means the disk is full or a stream error; report it as a fatal error */
    if (nWritten != nSize) {
        APP_LOG_ERR("write file size %zu/%u failed", nWritten, nSize);
        return APP_ERR_FATAL;
    }

    return APP_SUCCESS;
}
