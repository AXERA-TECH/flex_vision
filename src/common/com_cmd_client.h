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
 * @file    com_cmd_client.h
 * @brief   Lightweight TCP client interface declarations for the flex_vision CMD server.
 *
 * Intended for the board-side command line debugging tool: forwards one command or an interactive
 * session to the CMD service of the main program and echoes the server text response to stdout. Design points:
 * 1. Always connects to the local loopback address and APP_CMD_PORT, used only for local debugging;
 * 2. One-shot command mode and interactive passthrough mode are selected by whether cmd is empty;
 * 3. The interface creates and closes the connection internally; callers do not manage handles;
 * 4. Failure messages are printed directly to stderr; callers only need to check the return code.
 */
#ifndef __COM_CMD_CLIENT_H__
#define __COM_CMD_CLIENT_H__

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief   Run the CMD client: send a single command if provided, otherwise enter interactive mode.
 *
 * @param[in] cmd  Command to send; NULL or an empty string enters interactive mode.
 *
 * @return  0 on success, 1 on connection or communication failure.
 *
 * @note    SIGPIPE is ignored internally; the connection is closed before returning, so it can be called repeatedly in the same process.
 */
int com_cmd_client_run(const char *cmd);

#ifdef __cplusplus
}
#endif

#endif /* __COM_CMD_CLIENT_H__ */
