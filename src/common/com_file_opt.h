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
 * @file    com_file_opt.h
 * @brief   L4 common support layer - generic file operation interface declarations.
 *
 * A thin wrapper over standard C file IO with unified parameter validation and error logging for upper-layer reuse.
 * Design points:
 * 1. Open failure returns NULL; the handle must be returned through com_file_close by the caller;
 * 2. The close interface returns APP_ERR_POINTER_INVALID for a null handle;
 * 3. The write interface allows the actual written length output parameter to be NULL;
 * 4. Interfaces are not internally locked; concurrent access to the same handle must be serialized by the caller.
 */
#ifndef _COM_FILE_OPT_H_
#define _COM_FILE_OPT_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <stdio.h>
#include "com_define.h"

/**
 * @brief   Open a file with the specified mode.
 *
 * @param[in] pFileName  File path.
 * @param[in] pMode      Open mode, same semantics as fopen.
 *
 * @return  File handle on success, NULL on failure.
 *
 * @note    A non-NULL returned handle must be returned through com_file_close by the caller.
 */
FILE *com_file_open(const APP_CHAR *pFileName, const APP_CHAR *pMode);

/**
 * @brief   Close a file and release the handle.
 *
 * @param[in] fp  File handle.
 *
 * @return  APP_SUCCESS on success, APP_ERR_* on failure.
 *
 * @note    The handle is released regardless of success or failure; the caller must not use it again.
 */
APP_S32 com_file_close(FILE *fp);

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
 * @note    An incomplete write returns APP_ERR_FATAL and the remaining data is not retried automatically.
 */
APP_S32 com_file_write(FILE *fp, const APP_VOID *pBuf, APP_U32 nSize, APP_U32 *pWrittenSize);

#ifdef __cplusplus
}
#endif

#endif /* _COM_FILE_OPT_H_ */