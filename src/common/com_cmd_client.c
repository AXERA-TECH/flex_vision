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
 * @file    com_cmd_client.c
 * @brief   Lightweight TCP client implementation for the flex_vision CMD server.
 *
 * Lets the board-side command line tool forward a debug command (or an interactive session) to the main
 * program's CMD service thread and echo the server text to stdout. Design points:
 * 1. Always connects to the local loopback address and APP_CMD_PORT, only for local debugging, with no cross-host authentication;
 * 2. One-shot command mode: send the command + newline, then shutdown the write end, and loop until the response is fully received;
 * 3. Interactive mode: use select to monitor stdin and the socket simultaneously for bidirectional passthrough;
 * 4. All sends/receives handle EINTR and short writes, ensuring no data loss with large responses or signal interruptions;
 * 5. This file holds no global state; the connection handle is closed before run returns.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include "com_cmd_client.h"
#include "com_define.h"

/* The CMD service always listens on the local loopback address; the debug tool runs on the same board as the main program */
#define COM_CMD_CLIENT_HOST      "127.0.0.1"
/* Send/receive buffer size, must hold one fragment of a single command response */
#define COM_CMD_CLIENT_BUF_SIZE  4096

/*============================================================================
 * Forward declarations of internal helper functions: connect, send the whole packet, send a single command, interactive passthrough.
 * See the Doxygen comment block before each function definition for details.
 *============================================================================*/
static int com_cmd_client_connect(const char *host, unsigned short port);
static int com_cmd_client_send_all(int fd, const char *buf, size_t len);
static int com_cmd_client_send_cmd(int fd, const char *cmd);
static int com_cmd_client_interactive(int fd);

/**
 * @brief   Client entry: send a single command if provided, otherwise enter interactive mode.
 *
 * @param[in] cmd  Command to send; NULL or an empty string enters interactive mode.
 *
 * @return  0 on success, 1 on connection or communication failure.
 *
 * @note    SIGPIPE is ignored so the process is not terminated by the signal when the peer disconnects early;
 *          the connection handle is closed before returning.
 */
int com_cmd_client_run(const char *cmd)
{
    int fd = -1;
    int ret = 0;

    /* The peer may close before us; ignore SIGPIPE so send returns EPIPE and the code handles it */
    signal(SIGPIPE, SIG_IGN);

    fd = com_cmd_client_connect(COM_CMD_CLIENT_HOST, APP_CMD_PORT);
    if (fd < 0) {
        fprintf(stderr, "flex_vision: connect CMD server %s:%d failed: %s\n",
                COM_CMD_CLIENT_HOST, APP_CMD_PORT, strerror(errno));
        return 1;
    }

    /* With a command, use the one-shot path; without a command, enter interactive passthrough */
    if (cmd && cmd[0]) {
        ret = com_cmd_client_send_cmd(fd, cmd);
    } else {
        ret = com_cmd_client_interactive(fd);
    }

    close(fd);
    return ret;
}

/**
 * @brief   Establish a connection to the CMD service.
 *
 * @param[in] host  Server IP string (dotted decimal).
 * @param[in] port  Server port (host byte order).
 *
 * @return  Socket handle on success, -1 on failure with errno set.
 *
 * @note    The failure path closes the temporary socket internally; the caller needs no cleanup;
 *          when inet_pton fails, errno is set to EINVAL.
 */
static int com_cmd_client_connect(const char *host, unsigned short port)
{
    int fd = -1;
    struct sockaddr_in addr;

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }

    /* Fixed IPv4 dotted decimal; release the socket immediately when the address is invalid to avoid a handle leak */
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        close(fd);
        errno = EINVAL;
        return -1;
    }

    /* Use blocking connect: the local loopback usually returns quickly; on failure the upper layer reports the error directly */
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }

    return fd;
}

/**
 * @brief   Send in a loop until the whole data block is written or an error occurs.
 *
 * @param[in] fd   Connected socket handle.
 * @param[in] buf  Data to send.
 * @param[in] len  Number of bytes to send.
 *
 * @return  0 when all data is sent, non-zero on failure.
 *
 * @note    Retries on EINTR internally; when non-zero is returned the peer may have received partial data, so the caller should abandon this session.
 */
static int com_cmd_client_send_all(int fd, const char *buf, size_t len)
{
    size_t sent = 0;

    /* send may perform a short write; loop until all len bytes are sent */
    while (sent < len) {
        ssize_t n = send(fd, buf + sent, len - sent, 0);
        if (n < 0) {
            /* Being interrupted by a signal is not an error; retry this send */
            if (errno == EINTR) {
                continue;
            }
            return 1;
        }
        /* A return of 0 means the peer closed the write direction; continuing to send is pointless */
        if (n == 0) {
            return 1;
        }
        sent += (size_t)n;
    }

    return 0;
}

/**
 * @brief   Send one command and echo the entire response.
 *
 * @param[in] fd   Connected socket handle.
 * @param[in] cmd  Command string; a newline is appended internally.
 *
 * @return  0 when complete, non-zero on send failure.
 *
 * @note    After sending, the write end is shut down to signal the end of the command; otherwise the server keeps waiting for input.
 */
static int com_cmd_client_send_cmd(int fd, const char *cmd)
{
    char buf[COM_CMD_CLIENT_BUF_SIZE];
    ssize_t n = 0;

    if (com_cmd_client_send_all(fd, cmd, strlen(cmd)) != 0) {
        return 1;
    }
    /* The server parses commands line by line, so the command must end with a newline */
    if (com_cmd_client_send_all(fd, "\n", 1) != 0) {
        return 1;
    }

    /* Shut down the write end to tell the server the command is fully sent; then receive only */
    (void)shutdown(fd, SHUT_WR);

    /* Receive fragment by fragment and output immediately to avoid large responses consuming too much stack space */
    while ((n = recv(fd, buf, sizeof(buf) - 1, 0)) > 0) {
        buf[n] = '\0';
        fputs(buf, stdout);
    }
    fflush(stdout);

    return 0;
}

/**
 * @brief   Enter an interactive session, passing data bidirectionally between stdin and the socket.
 *
 * @param[in] fd  Connected socket handle.
 *
 * @return  0 on normal exit, non-zero on select or send error.
 *
 * @note    Exits the loop when the peer closes (recv returns 0) or stdin reaches EOF; this function does not close fd.
 */
static int com_cmd_client_interactive(int fd)
{
    fd_set rfds;
    char buf[COM_CMD_CLIENT_BUF_SIZE];
    ssize_t n = 0;
    int maxfd = 0;

    while (1) {
        /* Rebuild the watch sets each round; select modifies the set contents on return */
        FD_ZERO(&rfds);
        FD_SET(fd, &rfds);
        FD_SET(STDIN_FILENO, &rfds);
        maxfd = (fd > STDIN_FILENO ? fd : STDIN_FILENO) + 1;

        if (select(maxfd, &rfds, NULL, NULL, NULL) < 0) {
            if (errno == EINTR) {
                continue;
            }
            return 1;
        }

        /* Socket readable: the peer has a response or has closed */
        if (FD_ISSET(fd, &rfds)) {
            n = recv(fd, buf, sizeof(buf) - 1, 0);
            if (n <= 0) {
                /* Peer closed or error; end the session */
                break;
            }
            buf[n] = '\0';
            fputs(buf, stdout);
            fflush(stdout);
        }

        /* stdin readable: forward the whole user input line to the server */
        if (FD_ISSET(STDIN_FILENO, &rfds)) {
            if (fgets(buf, sizeof(buf), stdin) == NULL) {
                break;
            }
            if (com_cmd_client_send_all(fd, buf, strlen(buf)) != 0) {
                return 1;
            }
        }
    }

    return 0;
}
