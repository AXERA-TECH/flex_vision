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
 * @file    com_imu_display.c
 * @brief   L4 common support layer - IMU data bridge to USB CDC ACM.
 *
 * Wire format:
 *   0xAA 0x55 | u16 payload_len (LE) | N x 20-byte groups | CRC8
 *   group: u64 timestamp, s16 acc xyz, s16 gyr xyz
 *
 * BMI088 single-channel ACC/GYR samples are paired by nearest timestamp;
 * combined-frame drivers are forwarded unchanged. The writer opens /dev/ttyGSx
 * at raw 921600 8N1 and sends ~30 ms batches without blocking the reader.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "com_imu_display.h"

/*==============================================================================
 * Internal types
 *============================================================================*/
/* CDC wire record expected by the PC receiver: "<Qhhhhhh". */
struct com_imu_display_group {
    APP_U64 u64TsUs;
    APP_S16 s16AccX;
    APP_S16 s16AccY;
    APP_S16 s16AccZ;
    APP_S16 s16GyrX;
    APP_S16 s16GyrY;
    APP_S16 s16GyrZ;
} __attribute__((packed));

typedef char com_imu_display_group_size_check[
    (sizeof(struct com_imu_display_group) == 20) ? 1 : -1];

/* Write result: distinguish "packet dropped" from "port is gone". */
#define COM_IMU_DISPLAY_WRITE_OK     0
#define COM_IMU_DISPLAY_WRITE_DROP   1
#define COM_IMU_DISPLAY_WRITE_DEAD  (-1)

#define COM_IMU_DISPLAY_PATH_MAX     512
#define COM_IMU_DISPLAY_PACKET_MAX \
    (4 + COM_IMU_DISPLAY_MAX_BATCH * sizeof(struct com_imu_display_group) + 1)

typedef struct {
    COM_IMU_DISPLAY_CFG_S stCfg;
    APP_S32                s32Fd;
    volatile APP_BOOL      bExit;
    APP_BOOL               bThreadStarted;
    pthread_t             stTid;
    pthread_mutex_t       stMtx;

    COM_IMU_FRAME_T       astRing[COM_IMU_DISPLAY_RING_CNT];
    APP_U32                u32Head;
    APP_U32                u32Tail;
    APP_U32                u32Count;

    APP_U64                u64PushCnt;
    APP_U64                u64DropCnt;
    APP_U64                u64PacketCnt;
    APP_U64                u64GroupCnt;
    APP_U64                u64ErrCnt;
} COM_IMU_DISPLAY_CTX_S;

/*==============================================================================
 * Small helpers
 *============================================================================*/
static APP_U64 com_imu_display_now_ms(APP_VOID)
{
    struct timespec stTs;

    clock_gettime(CLOCK_MONOTONIC, &stTs);
    return (APP_U64)stTs.tv_sec * 1000ULL + (APP_U64)stTs.tv_nsec / 1000000ULL;
}

/* CRC-8, polynomial 0x07. */
static APP_U8 com_imu_display_crc8(const APP_U8 *pu8Data, APP_U32 u32Len)
{
    APP_U8 u8Crc = 0;
    APP_U32 i;

    while (u32Len-- != 0) {
        u8Crc ^= *pu8Data++;
        for (i = 0; i < 8; i++) {
            u8Crc = (u8Crc & 0x80U) ? (APP_U8)((u8Crc << 1) ^ 0x07U)
                                    : (APP_U8)(u8Crc << 1);
        }
    }
    return u8Crc;
}

static APP_U64 com_imu_display_ts_distance(APP_U64 u64A, APP_U64 u64B)
{
    return (u64A > u64B) ? (u64A - u64B) : (u64B - u64A);
}

/* Open a CDC node in raw 921600 8N1 mode. */
static APP_S32 com_imu_display_open_one(const APP_CHAR *pszPath)
{
    struct termios stTerm;
    APP_S32 s32Fd;

    s32Fd = open(pszPath, O_WRONLY | O_NOCTTY | O_NONBLOCK);
    if (s32Fd < 0) {
        return -1;
    }
    if (tcgetattr(s32Fd, &stTerm) != 0) {
        close(s32Fd);
        return -1;
    }
    cfmakeraw(&stTerm);
    stTerm.c_cflag |= (CLOCAL | CREAD);
    stTerm.c_cflag &= ~(CSTOPB | CRTSCTS);
    stTerm.c_cc[VMIN]  = 0;
    stTerm.c_cc[VTIME] = 0;
    if (cfsetispeed(&stTerm, B921600) != 0 ||
        cfsetospeed(&stTerm, B921600) != 0 ||
        tcsetattr(s32Fd, TCSANOW, &stTerm) != 0) {
        close(s32Fd);
        return -1;
    }
    return s32Fd;
}

/* Probe the gadget serial nodes. ttyGS1 is preferred because the USB2 ACM
 * usually owns ttyGS0; GS0 is the fallback for a single-ACM board. */
static APP_S32 com_imu_display_open(COM_IMU_DISPLAY_CTX_S *pCtx)
{
    static const APP_CHAR *const aszProbe[] = {
        "/dev/ttyGS1", "/dev/ttyGS0", "/dev/ttyGS2", "/dev/ttyGS3"
    };
    APP_U32 i;

    if (pCtx->stCfg.szDevPath[0] != '\0') {
        return com_imu_display_open_one(pCtx->stCfg.szDevPath);
    }
    for (i = 0; i < (APP_U32)(sizeof(aszProbe) / sizeof(aszProbe[0])); i++) {
        APP_S32 s32Fd;

        if (access(aszProbe[i], F_OK) != 0) {
            continue;
        }
        s32Fd = com_imu_display_open_one(aszProbe[i]);
        if (s32Fd >= 0) {
            (void)snprintf(pCtx->stCfg.szDevPath, sizeof(pCtx->stCfg.szDevPath), "%s",
                           aszProbe[i]);
            return s32Fd;
        }
    }
    return -1;
}

/* Write a packet; a POLLOUT timeout drops it and keeps the port open. */
static APP_S32 com_imu_display_write_all(APP_S32 s32Fd, const APP_U8 *pu8Data,
                                        APP_U32 u32Len, volatile APP_BOOL *pbExit)
{
    APP_U32 u32Off = 0;

    while (u32Off < u32Len && !*pbExit) {
        ssize_t nWritten = write(s32Fd, pu8Data + u32Off, u32Len - u32Off);

        if (nWritten > 0) {
            u32Off += (APP_U32)nWritten;
            continue;
        }
        if (nWritten < 0 && errno == EINTR) {
            continue;
        }
        if (nWritten < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd stPoll;

            stPoll.fd      = s32Fd;
            stPoll.events  = POLLOUT;
            stPoll.revents = 0;
            if (poll(&stPoll, 1, COM_IMU_DISPLAY_WRITE_POLL_MS) < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return COM_IMU_DISPLAY_WRITE_DROP;
            }
            if (stPoll.revents & (POLLERR | POLLHUP | POLLNVAL)) {
                return COM_IMU_DISPLAY_WRITE_DEAD;
            }
            /* poll timeout: host is not consuming; drop this packet. */
            if (stPoll.revents == 0) {
                return COM_IMU_DISPLAY_WRITE_DROP;
            }
            continue;
        }
        if (nWritten < 0 &&
            (errno == ENODEV || errno == ENXIO || errno == EIO || errno == EPIPE)) {
            return COM_IMU_DISPLAY_WRITE_DEAD;
        }
        return COM_IMU_DISPLAY_WRITE_DROP;
    }
    return (u32Off == u32Len) ? COM_IMU_DISPLAY_WRITE_OK : COM_IMU_DISPLAY_WRITE_DROP;
}

/* Pop up to u32Want frames from the ring; caller must hold stMtx. */
static APP_U32 com_imu_display_pop_locked(COM_IMU_DISPLAY_CTX_S *pCtx,
                                         COM_IMU_FRAME_T *pstBatch, APP_U32 u32Want)
{
    APP_U32 u32Got = (pCtx->u32Count < u32Want) ? pCtx->u32Count : u32Want;
    APP_U32 i;

    for (i = 0; i < u32Got; i++) {
        pstBatch[i] = pCtx->astRing[pCtx->u32Tail];
        pCtx->u32Tail = (pCtx->u32Tail + 1U) % COM_IMU_DISPLAY_RING_CNT;
    }
    pCtx->u32Count -= u32Got;
    return u32Got;
}

/* Append one pending single-channel sample, dropping the oldest when full. */
static APP_VOID com_imu_display_pending_append(COM_IMU_FRAME_T *pstQueue, APP_U32 *pu32Cnt,
                                              const COM_IMU_FRAME_T *pstFrame)
{
    if (*pu32Cnt >= COM_IMU_DISPLAY_PENDING_MAX) {
        (void)memmove(&pstQueue[0], &pstQueue[1],
                      (COM_IMU_DISPLAY_PENDING_MAX - 1U) * sizeof(pstQueue[0]));
        (*pu32Cnt)--;
    }
    pstQueue[(*pu32Cnt)++] = *pstFrame;
}

/* Pair newest GYR with nearest ACC; the group keeps the GYR timestamp. */
static APP_BOOL com_imu_display_pair_queues(COM_IMU_FRAME_T *pstAcc, APP_U32 *pu32AccCnt,
                                           COM_IMU_FRAME_T *pstGyr, APP_U32 *pu32GyrCnt,
                                           COM_IMU_FRAME_T *pstOut)
{
    APP_U32 u32GyrIdx;
    APP_U32 u32Best;
    APP_U32 i;
    APP_U64 u64Ts;
    APP_U64 u64BestDist;
    APP_U64 u64Dist;

    if (*pu32AccCnt == 0 || *pu32GyrCnt == 0) {
        return APP_FALSE;
    }

    u32GyrIdx = *pu32GyrCnt - 1U;
    u64Ts = pstGyr[u32GyrIdx].u64PtsUs;
    u32Best = 0;
    u64BestDist = com_imu_display_ts_distance(u64Ts, pstAcc[0].u64PtsUs);
    for (i = 1; i < *pu32AccCnt; i++) {
        u64Dist = com_imu_display_ts_distance(u64Ts, pstAcc[i].u64PtsUs);
        if (u64Dist < u64BestDist) {
            u64BestDist = u64Dist;
            u32Best = i;
        }
    }

    *pstOut = pstGyr[u32GyrIdx];
    pstOut->u64PtsUs     = u64Ts;
    pstOut->s16AccX      = pstAcc[u32Best].s16AccX;
    pstOut->s16AccY      = pstAcc[u32Best].s16AccY;
    pstOut->s16AccZ      = pstAcc[u32Best].s16AccZ;
    pstOut->s16TempCenti = pstAcc[u32Best].s16TempCenti;
    pstOut->u32Status    = 0;

    for (i = u32Best; i + 1U < *pu32AccCnt; i++) {
        pstAcc[i] = pstAcc[i + 1U];
    }
    (*pu32AccCnt)--;
    (*pu32GyrCnt)--;
    return APP_TRUE;
}

static APP_VOID com_imu_display_group_from_frame(struct com_imu_display_group *pstGroup,
                                                const COM_IMU_FRAME_T *pstFrame)
{
    pstGroup->u64TsUs  = pstFrame->u64PtsUs;
    pstGroup->s16AccX  = pstFrame->s16AccX;
    pstGroup->s16AccY  = pstFrame->s16AccY;
    pstGroup->s16AccZ  = pstFrame->s16AccZ;
    pstGroup->s16GyrX  = pstFrame->s16GyrX;
    pstGroup->s16GyrY  = pstFrame->s16GyrY;
    pstGroup->s16GyrZ  = pstFrame->s16GyrZ;
}

/* Build and send one packet; the caller closes the port on WRITE_DEAD. */
static APP_S32 com_imu_display_flush(COM_IMU_DISPLAY_CTX_S *pCtx,
                                    const struct com_imu_display_group *pstGroups,
                                    APP_U32 u32GroupCnt, APP_BOOL *pbLoggedFirst)
{
    APP_U8 au8Packet[COM_IMU_DISPLAY_PACKET_MAX];
    APP_U32 u32Payload;
    APP_S32 s32Ret;

    if (0 == u32GroupCnt) {
        return COM_IMU_DISPLAY_WRITE_OK;
    }
    if (pCtx->s32Fd < 0) {
        return COM_IMU_DISPLAY_WRITE_DEAD;
    }
    if (u32GroupCnt > COM_IMU_DISPLAY_MAX_BATCH) {
        u32GroupCnt = COM_IMU_DISPLAY_MAX_BATCH;
    }

    u32Payload = u32GroupCnt * (APP_U32)sizeof(struct com_imu_display_group);
    au8Packet[0] = 0xAA;
    au8Packet[1] = 0x55;
    au8Packet[2] = (APP_U8)(u32Payload & 0xFFU);
    au8Packet[3] = (APP_U8)((u32Payload >> 8) & 0xFFU);
    (void)memcpy(au8Packet + 4, pstGroups, u32Payload);
    au8Packet[4 + u32Payload] = com_imu_display_crc8(au8Packet + 2, 2 + u32Payload);

    s32Ret = com_imu_display_write_all(pCtx->s32Fd, au8Packet, 5 + u32Payload,
                                       &pCtx->bExit);
    if (COM_IMU_DISPLAY_WRITE_OK == s32Ret) {
        if (!*pbLoggedFirst) {
            APP_LOG("[IMU display] first packet: groups=%u payload=%u", u32GroupCnt,
                    u32Payload);
            *pbLoggedFirst = APP_TRUE;
        }
        pCtx->u64PacketCnt++;
        pCtx->u64GroupCnt += u32GroupCnt;
    } else {
        pCtx->u64ErrCnt++;
        /* Rate-limited diagnostics for a missing ttyGS node or a stalled host. */
        if (pCtx->u64ErrCnt <= 3U || (pCtx->u64ErrCnt % 300U) == 0U) {
            // APP_LOG_WAR("[IMU display] write dropped (%s), err=%llu",
            //             (COM_IMU_DISPLAY_WRITE_DEAD == s32Ret) ? "port closed"
            //                                                    : "host not reading",
            //             (unsigned long long)pCtx->u64ErrCnt);
        }
        if (COM_IMU_DISPLAY_WRITE_DEAD == s32Ret) {
            close(pCtx->s32Fd);
            pCtx->s32Fd = -1;
            pCtx->stCfg.szDevPath[0] = '\0';
        }
    }
    return s32Ret;
}

/*==============================================================================
 * Gadget ACM function
 *============================================================================*/
static APP_S32 com_imu_display_mkdir_p(const APP_CHAR *pszPath)
{
    APP_CHAR szBuf[COM_IMU_DISPLAY_PATH_MAX];
    APP_CHAR *p;

    if (NULL == pszPath || '\0' == pszPath[0]) {
        return -1;
    }
    (void)snprintf(szBuf, sizeof(szBuf), "%s", pszPath);
    for (p = szBuf + 1; *p != '\0'; p++) {
        if ('/' == *p) {
            *p = '\0';
            if (mkdir(szBuf, 0777) != 0 && errno != EEXIST) {
                return -1;
            }
            *p = '/';
        }
    }
    if (mkdir(szBuf, 0777) != 0 && errno != EEXIST) {
        return -1;
    }
    return 0;
}

static APP_S32 com_imu_display_symlink(const APP_CHAR *pszTarget, const APP_CHAR *pszLink)
{
    if (symlink(pszTarget, pszLink) != 0 && errno != EEXIST) {
        return -1;
    }
    return 0;
}

APP_S32 com_imu_display_gadget_attach(const APP_CHAR *pszGadgetDir)
{
    APP_CHAR szAcm[COM_IMU_DISPLAY_PATH_MAX];
    APP_CHAR szLink[COM_IMU_DISPLAY_PATH_MAX];

    SAMPLE_CHECK((!pszGadgetDir), APP_ERR_POINTER_INVALID);

    (void)snprintf(szAcm, sizeof(szAcm), "%s/functions/acm.usb0", pszGadgetDir);
    (void)snprintf(szLink, sizeof(szLink), "%s/configs/c.1/acm.usb0", pszGadgetDir);

    if (com_imu_display_mkdir_p(szAcm) != 0) {
        APP_LOG_ERR("[IMU display] mkdir %s failed (%s)", szAcm, strerror(errno));
        return APP_ERR_INIT_FAILED;
    }
    if (com_imu_display_symlink(szAcm, szLink) != 0) {
        APP_LOG_ERR("[IMU display] symlink %s -> %s failed (%s)",
                    szLink, szAcm, strerror(errno));
        return APP_ERR_INIT_FAILED;
    }
    return APP_SUCCESS;
}

/*==============================================================================
 * Process-wide convenience wrappers
 *============================================================================*/
/* Process-wide handle; start and push may run on different threads. */
static COM_IMU_DISPLAY_HANDLE s_hAutoDisplay = NULL;

APP_S32 com_imu_display_auto_start(APP_VOID)
{
    COM_IMU_DISPLAY_CFG_S stCfg;
    COM_IMU_DISPLAY_HANDLE hDisplay = NULL;
    APP_S32 s32Ret;

    if (__atomic_load_n(&s_hAutoDisplay, __ATOMIC_ACQUIRE) != NULL) {
        return APP_SUCCESS;
    }
    memset(&stCfg, 0, sizeof(stCfg));
    stCfg.u32OdrHz = COM_IMU_DISPLAY_DEFAULT_ODR_HZ;
    s32Ret = com_imu_display_init(&stCfg, &hDisplay);
    if (APP_SUCCESS != s32Ret) {
        return s32Ret;
    }
    __atomic_store_n(&s_hAutoDisplay, hDisplay, __ATOMIC_RELEASE);
    return APP_SUCCESS;
}

APP_S32 com_imu_display_push_auto(const COM_IMU_FRAME_T *pstFrame)
{
    COM_IMU_DISPLAY_HANDLE hDisplay =
        __atomic_load_n(&s_hAutoDisplay, __ATOMIC_ACQUIRE);

    return com_imu_display_push(hDisplay, pstFrame);
}

APP_S32 com_imu_display_auto_stop(APP_VOID)
{
    COM_IMU_DISPLAY_HANDLE hDisplay =
        __atomic_exchange_n(&s_hAutoDisplay, NULL, __ATOMIC_ACQ_REL);

    return com_imu_display_deinit(hDisplay);
}

/*==============================================================================
 * Writer thread
 *============================================================================*/
static APP_VOID *com_imu_display_thread(APP_VOID *pArg)
{
    COM_IMU_DISPLAY_CTX_S *pCtx = (COM_IMU_DISPLAY_CTX_S *)pArg;
    const APP_U32 u32Batch = pCtx->stCfg.u32BatchGroups;
    COM_IMU_FRAME_T astSamples[COM_IMU_DISPLAY_POP_MAX];
    COM_IMU_FRAME_T astAcc[COM_IMU_DISPLAY_PENDING_MAX];
    COM_IMU_FRAME_T astGyr[COM_IMU_DISPLAY_PENDING_MAX];
    struct com_imu_display_group astGroups[COM_IMU_DISPLAY_MAX_BATCH];
    APP_U32 u32AccCnt = 0;
    APP_U32 u32GyrCnt = 0;
    APP_U32 u32GroupCnt = 0;
    APP_U64 u64LastOpenLogMs = 0;
    APP_U64 u64LastFlushMs = com_imu_display_now_ms();
    APP_BOOL bLoggedFirst = APP_FALSE;

    prctl(PR_SET_NAME, "imu_disp");

    while (!pCtx->bExit) {
        APP_U32 u32Got;
        APP_U32 i;

        /* (Re)open the CDC port. The gadget may bind after the IMU thread starts. */
        if (pCtx->s32Fd < 0) {
            pCtx->s32Fd = com_imu_display_open(pCtx);
            if (pCtx->s32Fd < 0) {
                APP_U64 u64NowMs = com_imu_display_now_ms();

                if (u64NowMs - u64LastOpenLogMs >= 5000U) {
                    APP_LOG_WAR("[IMU display] CDC device not ready, retrying");
                    u64LastOpenLogMs = u64NowMs;
                }
                usleep(100 * 1000);
                continue;
            }
            APP_LOG("[IMU display] CDC opened: %s", pCtx->stCfg.szDevPath);
            /* Discard half-paired samples from a previous session. */
            u32AccCnt = 0;
            u32GyrCnt = 0;
            u32GroupCnt = 0;
            u64LastFlushMs = com_imu_display_now_ms();
        }

        /* Drain a batch; the ring is the only shared object with the reader. */
        pthread_mutex_lock(&pCtx->stMtx);
        u32Got = com_imu_display_pop_locked(pCtx, astSamples, COM_IMU_DISPLAY_POP_MAX);
        pthread_mutex_unlock(&pCtx->stMtx);

        for (i = 0; i < u32Got && !pCtx->bExit; i++) {
            const COM_IMU_FRAME_T *pstSample = &astSamples[i];
            APP_U32 u32Raw = pstSample->u32Status &
                            (COM_IMU_STATUS_RAW_ACC | COM_IMU_STATUS_RAW_GYR);

            if (COM_IMU_STATUS_RAW_ACC == u32Raw) {
                com_imu_display_pending_append(astAcc, &u32AccCnt, pstSample);
            } else if (COM_IMU_STATUS_RAW_GYR == u32Raw) {
                com_imu_display_pending_append(astGyr, &u32GyrCnt, pstSample);
            } else {
                /* Combined-frame driver or an already paired frame. */
                com_imu_display_group_from_frame(&astGroups[u32GroupCnt], pstSample);
                u32GroupCnt++;
            }

            /* Emit as many pairs as the pending queues allow. */
            while (u32GroupCnt < COM_IMU_DISPLAY_MAX_BATCH) {
                COM_IMU_FRAME_T stPaired;

                if (!com_imu_display_pair_queues(astAcc, &u32AccCnt, astGyr, &u32GyrCnt,
                                                 &stPaired)) {
                    break;
                }
                com_imu_display_group_from_frame(&astGroups[u32GroupCnt], &stPaired);
                u32GroupCnt++;
                if (u32GroupCnt >= u32Batch) {
                    (void)com_imu_display_flush(pCtx, astGroups, u32GroupCnt, &bLoggedFirst);
                    u32GroupCnt = 0;
                    u64LastFlushMs = com_imu_display_now_ms();
                }
            }

            if (u32GroupCnt >= u32Batch) {
                (void)com_imu_display_flush(pCtx, astGroups, u32GroupCnt, &bLoggedFirst);
                u32GroupCnt = 0;
                u64LastFlushMs = com_imu_display_now_ms();
            }
        }

        /* Flush a partial batch after the 30 ms window. */
        if (u32GroupCnt > 0 &&
            (com_imu_display_now_ms() - u64LastFlushMs) >= COM_IMU_DISPLAY_BATCH_WINDOW_MS) {
            (void)com_imu_display_flush(pCtx, astGroups, u32GroupCnt, &bLoggedFirst);
            u32GroupCnt = 0;
            u64LastFlushMs = com_imu_display_now_ms();
        }

        if (0 == u32Got && !pCtx->bExit) {
            usleep(2 * 1000);
        }
    }

    if (pCtx->s32Fd >= 0) {
        close(pCtx->s32Fd);
        pCtx->s32Fd = -1;
    }
    APP_LOG("[IMU display] stopped: packets=%llu groups=%llu drops=%llu errors=%llu",
            (unsigned long long)pCtx->u64PacketCnt,
            (unsigned long long)pCtx->u64GroupCnt,
            (unsigned long long)pCtx->u64DropCnt,
            (unsigned long long)pCtx->u64ErrCnt);
    return NULL;
}

/*==============================================================================
 * Public interfaces
 *============================================================================*/
APP_S32 com_imu_display_init(const COM_IMU_DISPLAY_CFG_S *pCfg, COM_IMU_DISPLAY_HANDLE *phDisplay)
{
    COM_IMU_DISPLAY_CTX_S *pCtx = NULL;
    APP_U32 u32OdrHz;
    APP_U32 u32Batch;

    SAMPLE_CHECK((!phDisplay), APP_ERR_POINTER_INVALID);
    *phDisplay = NULL;

    pCtx = (COM_IMU_DISPLAY_CTX_S *)calloc(1, sizeof(*pCtx));
    SAMPLE_CHECK((!pCtx), APP_ERR_MALLOC_FAILED);

    if (pCfg != NULL) {
        pCtx->stCfg = *pCfg;
    }
    pCtx->stCfg.szDevPath[COM_IMU_DISPLAY_DEV_NAME_LEN - 1] = '\0';

    u32OdrHz = (pCtx->stCfg.u32OdrHz > 0) ? pCtx->stCfg.u32OdrHz
                                          : COM_IMU_DISPLAY_DEFAULT_ODR_HZ;
    u32Batch = pCtx->stCfg.u32BatchGroups;
    if (0 == u32Batch) {
        u32Batch = (u32OdrHz * COM_IMU_DISPLAY_BATCH_WINDOW_MS + 500U) / 1000U;
    }
    if (0 == u32Batch) {
        u32Batch = 1;
    }
    if (u32Batch > COM_IMU_DISPLAY_MAX_BATCH) {
        u32Batch = COM_IMU_DISPLAY_MAX_BATCH;
    }
    pCtx->stCfg.u32OdrHz       = u32OdrHz;
    pCtx->stCfg.u32BatchGroups = u32Batch;

    pCtx->s32Fd = -1;
    pCtx->bExit = APP_FALSE;
    if (pthread_mutex_init(&pCtx->stMtx, NULL) != 0) {
        free(pCtx);
        return APP_ERR_INIT_FAILED;
    }
    if (pthread_create(&pCtx->stTid, NULL, com_imu_display_thread, pCtx) != 0) {
        pthread_mutex_destroy(&pCtx->stMtx);
        free(pCtx);
        return APP_ERR_INIT_FAILED;
    }
    pCtx->bThreadStarted = APP_TRUE;

    APP_LOG("[IMU display] started: odr=%uHz batch=%u groups", u32OdrHz, u32Batch);
    *phDisplay = (COM_IMU_DISPLAY_HANDLE)pCtx;
    return APP_SUCCESS;
}

APP_S32 com_imu_display_push(COM_IMU_DISPLAY_HANDLE hDisplay, const COM_IMU_FRAME_T *pstFrame)
{
    COM_IMU_DISPLAY_CTX_S *pCtx = (COM_IMU_DISPLAY_CTX_S *)hDisplay;

    if (NULL == pCtx) {
        return APP_SUCCESS;   /* bridge disabled: silently ignore */
    }
    SAMPLE_CHECK((!pstFrame), APP_ERR_POINTER_INVALID);

    pthread_mutex_lock(&pCtx->stMtx);
    if (pCtx->u32Count == COM_IMU_DISPLAY_RING_CNT) {
        pCtx->u32Tail = (pCtx->u32Tail + 1U) % COM_IMU_DISPLAY_RING_CNT;
        pCtx->u32Count--;
        pCtx->u64DropCnt++;
    }
    pCtx->astRing[pCtx->u32Head] = *pstFrame;
    pCtx->u32Head = (pCtx->u32Head + 1U) % COM_IMU_DISPLAY_RING_CNT;
    pCtx->u32Count++;
    pCtx->u64PushCnt++;
    pthread_mutex_unlock(&pCtx->stMtx);
    return APP_SUCCESS;
}

APP_S32 com_imu_display_deinit(COM_IMU_DISPLAY_HANDLE hDisplay)
{
    COM_IMU_DISPLAY_CTX_S *pCtx = (COM_IMU_DISPLAY_CTX_S *)hDisplay;

    if (NULL == pCtx) {
        return APP_SUCCESS;
    }
    pCtx->bExit = APP_TRUE;
    if (pCtx->bThreadStarted) {
        (void)pthread_join(pCtx->stTid, NULL);
        pCtx->bThreadStarted = APP_FALSE;
    }
    pthread_mutex_destroy(&pCtx->stMtx);
    free(pCtx);
    return APP_SUCCESS;
}
