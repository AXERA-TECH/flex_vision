/**************************************************************************************************
 *
 * Copyright (c) 2019-2025 Axera Semiconductor Co., Ltd. All Rights Reserved.
 *
 * This source file is the property of Axera Semiconductor Co., Ltd. and
 * may not be copied or distributed in any isomorphic form without the prior
 * written consent of Axera Semiconductor Co., Ltd.
 *
 **************************************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <stdarg.h>
#include <unistd.h>
#include <pthread.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/ioctl.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <ifaddrs.h>

#include <smolrtsp.h>

#include "rtsp_server.h"
#include "ring_fifo.h"

#define RTSP_DEFAULT_PORT 8554
#define RTSP_MAX_CLIENTS  16
#define RTSP_MAX_BUFFER   (1024 * 1024)
#define VIDEO_CLOCK_RATE  90000
#define AUDIO_CLOCK_RATE  8000
#define RTSP_VIDEO_FIFO_SIZE  (768*1024)
#define RTSP_AUDIO_FIFO_SIZE  (128*1024)
#define RTSP_HTTP_COOKIE_LEN  64

/* RTP payload types */
#define RTP_PT_H264       96
#define RTP_PT_H265       97
#define RTP_PT_JPEG       26    /* RFC 3551 static PT for JPEG (RFC 2435 packetization) */
#define RTP_PT_G711A      8
#define RTP_PT_G711U      0
#define RTP_PT_AAC        102
#define RTP_PT_G726       98    /* G.726 ADPCM (dynamic) */
#define MAX_RTP_PAYLOAD   1400

/* Channel state */
typedef enum {
    CHN_STATE_IDLE = 0,
    CHN_STATE_READY,
    CHN_STATE_PLAYING
} RTSP_CHN_STATE_E;

/* RTP transport info */
typedef struct {
    uint8_t bTcp;
    uint8_t nRtpChannel;
    uint8_t nRtcpChannel;
    struct sockaddr_in stUdpAddr;
    int32_t nUdpSock;
} RTSP_TRANSPORT_T;

/* Session client info */
typedef struct {
    int32_t nFd;
    int32_t nHttpGetFd;
    int32_t nHttpPostFd;
    uint32_t nSessionId;
    uint32_t nChn;
    RTSP_TRANSPORT_T stVideoTransport;
    RTSP_TRANSPORT_T stAudioTransport;
    uint32_t nCSeq;
    uint8_t bPlaying;
    uint8_t bVideoSetup;
    uint8_t bAudioSetup;
    uint8_t bHttpTunnelGet;
    uint8_t bHttpTunnelPost;
    char szHttpSessionCookie[RTSP_HTTP_COOKIE_LEN];
} RTSP_CLIENT_T;

/* Channel context */
typedef struct {
    RTSP_SESS_ATTR_T stAttr;
    RTSP_CHN_STATE_E eState;
    uint32_t nVideoSeqNum;
    uint32_t nAudioSeqNum;
    uint64_t nVideoPts;
    uint64_t nVideoLastTs;
    uint64_t nAudioPts;
    uint64_t nAudioLastTs;
    /* MJPEG (RFC 2435) needs the complete JPEG to be contiguous for header parsing */
    uint8_t *pJpegBuf;
    uint32_t nJpegBufSize;
} RTSP_CHANNEL_T;

/* RTSP handle context */
typedef struct {
    int32_t nServerSock;
    uint8_t bRunning;
    pthread_t hThread;
    pthread_mutex_t hMutex;

    RTSP_CHANNEL_T stChannels[RTSP_MAX_CHN_NUM];
    RTSP_CLIENT_T stClients[RTSP_MAX_CLIENTS];
    int32_t nClientCount;

    uint16_t nPort;

    /* Video FIFO and send thread */
    RINGFIFO_HANDLE hVideoFifo;
    pthread_t hVideoSendThread;
    uint8_t bVideoSendRunning;
    pthread_cond_t hVideoCond;
    pthread_mutex_t hVideoMutex;

    /* Audio FIFO and send thread */
    RINGFIFO_HANDLE hAudioFifo;
    pthread_t hAudioSendThread;
    uint8_t bAudioSendRunning;
    pthread_cond_t hAudioCond;
    pthread_mutex_t hAudioMutex;
} RTSP_CTX_T;

static char* g_szRtspStreamPrefix = "axstream";

#define RTSP_SEND_FMT_OR_FAIL(ctx, client, buf, fmt, ...) do { if (RTSP_SendFormattedResponse((ctx), (client), (buf), sizeof(buf), (fmt), ##__VA_ARGS__) != 0) return -1; } while (0)
#define RTSP_PTHREAD_RET_OR_FAIL(expr) do { if ((expr) != 0) return -1; } while (0)
#define RTSP_PTHREAD_RET_OR_NULL(expr) do { if ((expr) != 0) return NULL; } while (0)
#define RTSP_PTHREAD_WAIT_OR_NULL(cond, mutex) do { if (pthread_cond_wait((cond), (mutex)) != 0) { pthread_mutex_unlock((mutex)); return NULL; } } while (0)

/* Forward declarations */
static void *RTSP_ServerThread(void *pArg);
static int32_t RTSP_HandleClient(RTSP_CTX_T *pCtx, int32_t nFd, RTSP_CLIENT_T *pClient);
static void *RTSP_VideoSendThread(void *pArg);
static void *RTSP_AudioSendThread(void *pArg);
static int32_t RTSP_DoSendVideo(RTSP_CTX_T *pCtx, uint8_t nChn,
                                const uint8_t* pBuf0, uint32_t nLen0,
                                const uint8_t* pBuf1, uint32_t nLen1,
                                uint64_t nPts, uint8_t bIFrame);
static int32_t RTSP_SendMjpegFrame(RTSP_CTX_T *pCtx, uint8_t nChn,
                                   const uint8_t* pBuf0, uint32_t nLen0,
                                   const uint8_t* pBuf1, uint32_t nLen1,
                                   uint64_t nPts);
static int32_t RTSP_DoSendAudio(RTSP_CTX_T *pCtx, uint8_t nChn,
                                const uint8_t* pBuf0, uint32_t nLen0,
                                const uint8_t* pBuf1, uint32_t nLen1,
                                uint64_t nPts);
static int32_t RTSP_SendAll(int32_t nFd, const uint8_t *pBuf, size_t nLen);

static void RTSP_CloseClientSockets(RTSP_CLIENT_T *pClient) {
    int32_t nFd = pClient->nFd;
    int32_t nGetFd = pClient->nHttpGetFd;
    int32_t nPostFd = pClient->nHttpPostFd;

    if (nFd >= 0) {
        close(nFd);
    }
    if (nGetFd >= 0 && nGetFd != nFd) {
        close(nGetFd);
    }
    if (nPostFd >= 0 && nPostFd != nFd && nPostFd != nGetFd) {
        close(nPostFd);
    }

    pClient->nFd = -1;
    pClient->nHttpGetFd = -1;
    pClient->nHttpPostFd = -1;
    if (pClient->stVideoTransport.nUdpSock >= 0) {
        close(pClient->stVideoTransport.nUdpSock);
        pClient->stVideoTransport.nUdpSock = -1;
    }
    if (pClient->stAudioTransport.nUdpSock >= 0) {
        close(pClient->stAudioTransport.nUdpSock);
        pClient->stAudioTransport.nUdpSock = -1;
    }
    pClient->bPlaying = 0;
    pClient->bVideoSetup = 0;
    pClient->bAudioSetup = 0;
    pClient->bHttpTunnelGet = 0;
    pClient->bHttpTunnelPost = 0;
    pClient->szHttpSessionCookie[0] = '\0';
}

static int32_t RTSP_B64Value(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static int32_t RTSP_Base64Encode(const uint8_t *pIn, size_t nInLen, char *pOut, size_t nOutSize, size_t *pOutLen) {
    static const char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t outNeed = ((nInLen + 2) / 3) * 4;
    size_t i = 0;
    size_t o = 0;

    if (nOutSize < outNeed + 1) {
        return -1;
    }

    while (i < nInLen) {
        uint32_t b0 = pIn[i++];
        uint32_t b1 = (i < nInLen) ? pIn[i++] : 0;
        uint32_t b2 = (i < nInLen) ? pIn[i++] : 0;
        uint32_t n = (b0 << 16) | (b1 << 8) | b2;

        pOut[o++] = table[(n >> 18) & 0x3F];
        pOut[o++] = table[(n >> 12) & 0x3F];
        pOut[o++] = (i - 1 > nInLen) ? '=' : table[(n >> 6) & 0x3F];
        pOut[o++] = (i > nInLen) ? '=' : table[n & 0x3F];
    }

    if (nInLen % 3 == 1) {
        pOut[o - 2] = '=';
        pOut[o - 1] = '=';
    } else if (nInLen % 3 == 2) {
        pOut[o - 1] = '=';
    }

    pOut[o] = '\0';
    if (pOutLen) {
        *pOutLen = o;
    }

    return 0;
}

static int32_t RTSP_Base64Decode(const char *pIn, size_t nInLen, uint8_t *pOut, size_t nOutSize, size_t *pOutLen) {
    int32_t vals[4];
    size_t i;
    uint32_t nValCnt = 0;
    size_t o = 0;

    for (i = 0; i < nInLen; i++) {
        char c = pIn[i];

        if (isspace((unsigned char)c)) {
            continue;
        }

        if (c == '=') {
            vals[nValCnt++] = -2;
        } else {
            int32_t v = RTSP_B64Value(c);
            if (v < 0) {
                continue;
            }
            vals[nValCnt++] = v;
        }

        if (nValCnt == 4) {
            uint32_t n = 0;
            uint32_t pad = 0;

            for (uint32_t j = 0; j < 4; j++) {
                if (vals[j] == -2) {
                    vals[j] = 0;
                    pad++;
                }
                n = (n << 6) | (uint32_t)vals[j];
            }

            if (o + 3 - pad > nOutSize) {
                return -1;
            }

            pOut[o++] = (uint8_t)((n >> 16) & 0xFF);
            if (pad < 2) {
                pOut[o++] = (uint8_t)((n >> 8) & 0xFF);
            }
            if (pad < 1) {
                pOut[o++] = (uint8_t)(n & 0xFF);
            }

            nValCnt = 0;
        }
    }

    if (pOutLen) {
        *pOutLen = o;
    }
    return 0;
}

static char *RTSP_FindHeaderValue(const char *pBuf, const char *pHeader) {
    char *p = (char *)pBuf;
    size_t nHeaderLen = strlen(pHeader);

    while (p && *p) {
        char *pLineEnd = strstr(p, "\r\n");
        if (!pLineEnd) {
            break;
        }
        if (pLineEnd == p) {
            break;
        }

        if ((size_t)(pLineEnd - p) > nHeaderLen && strncasecmp(p, pHeader, nHeaderLen) == 0) {
            char *pVal = p + nHeaderLen;
            while (*pVal == ' ' || *pVal == '\t') {
                pVal++;
            }
            return pVal;
        }

        p = pLineEnd + 2;
    }

    return NULL;
}

static void RTSP_CopyHeaderToken(const char *pBuf, const char *pHeader,
                                    char *pOut, size_t nOutSize) {
    char *pVal = RTSP_FindHeaderValue(pBuf, pHeader);

    if (!pOut || nOutSize == 0) {
        return;
    }

    pOut[0] = '\0';
    if (!pVal) {
        return;
    }

    char *pEnd = strstr(pVal, "\r\n");
    size_t nLen = pEnd ? (size_t)(pEnd - pVal) : strlen(pVal);
    if (nLen >= nOutSize) {
        nLen = nOutSize - 1;
    }

    memcpy(pOut, pVal, nLen);
    pOut[nLen] = '\0';
}

static int32_t RTSP_ParseRequestMethod(const char *pReq, char *pMethod, size_t nMethodSize) {
    const char *pLineEnd;
    size_t nLen = 0;

    if (!pReq || !pMethod || nMethodSize == 0) {
        return -1;
    }

    pLineEnd = strstr(pReq, "\r\n");
    if (!pLineEnd) {
        return -1;
    }

    while (pReq + nLen < pLineEnd && pReq[nLen] != ' ' && nLen + 1 < nMethodSize) {
        pMethod[nLen] = pReq[nLen];
        nLen++;
    }

    if (nLen == 0) {
        return -1;
    }

    pMethod[nLen] = '\0';
    return 0;
}

static RTSP_CLIENT_T *RTSP_FindHttpGetClientByCookie(RTSP_CTX_T *pCtx, const char *pCookie) {
    if (!pCookie || pCookie[0] == '\0') {
        return NULL;
    }

    for (int32_t i = 0; i < RTSP_MAX_CLIENTS; i++) {
        RTSP_CLIENT_T *pClient = &pCtx->stClients[i];
        if (pClient->nFd >= 0 && pClient->bHttpTunnelGet && strcmp(pClient->szHttpSessionCookie, pCookie) == 0) {
            return pClient;
        }
    }

    return NULL;
}

static int32_t RTSP_GetOutputFdForClient(RTSP_CTX_T *pCtx, RTSP_CLIENT_T *pClient) {
    if (pClient->bHttpTunnelPost) {
        RTSP_CLIENT_T *pGetClient = RTSP_FindHttpGetClientByCookie(pCtx, pClient->szHttpSessionCookie);
        if (!pGetClient) {
            return -1;
        }
        return pGetClient->nFd;
    }

    return pClient->nFd;
}

static int32_t RTSP_SendVector(RTSP_CTX_T *pCtx, RTSP_CLIENT_T *pClient,
                              const uint8_t **ppSeg, const uint32_t *pnLen, uint32_t nSegCnt) {
    int32_t nFd = RTSP_GetOutputFdForClient(pCtx, pClient);
    uint32_t nTotalLen = 0;

    if (nFd < 0) {
        return -1;
    }

    for (uint32_t i = 0; i < nSegCnt; i++) {
        nTotalLen += pnLen[i];
    }

    if (nTotalLen == 0) {
        return 0;
    }

    if (pClient->bHttpTunnelPost) {
        uint8_t *pRaw = NULL;
        char *pB64 = NULL;
        uint32_t nOff = 0;
        size_t nB64Len = 0;
        int32_t nRet;

        pRaw = (uint8_t *)malloc(nTotalLen);
        if (!pRaw) {
            return -1;
        }

        for (uint32_t i = 0; i < nSegCnt; i++) {
            if (pnLen[i] > 0) {
                memcpy(pRaw + nOff, ppSeg[i], pnLen[i]);
                nOff += pnLen[i];
            }
        }

        pB64 = (char *)malloc(((nTotalLen + 2) / 3) * 4 + 1);
        if (!pB64) {
            free(pRaw);
            return -1;
        }

        nRet = RTSP_Base64Encode(pRaw, nTotalLen, pB64, ((nTotalLen + 2) / 3) * 4 + 1, &nB64Len);
        free(pRaw);
        if (nRet != 0) {
            free(pB64);
            return -1;
        }

        nRet = RTSP_SendAll(nFd, (const uint8_t *)pB64, nB64Len);
        free(pB64);
        return nRet;
    }

    for (uint32_t i = 0; i < nSegCnt; i++) {
        if (pnLen[i] > 0 && RTSP_SendAll(nFd, ppSeg[i], pnLen[i]) != 0) {
            return -1;
        }
    }

    return 0;
}

static int32_t RTSP_SendFormattedResponse(RTSP_CTX_T *pCtx, RTSP_CLIENT_T *pClient,
                                         char *pBuf, size_t nBufSize, const char *pFmt, ...) {
    va_list ap;
    int32_t nLen;
    const uint8_t *segs[1];
    uint32_t lens[1];

    if (!pBuf || nBufSize == 0 || !pFmt) {
        return -1;
    }

    va_start(ap, pFmt);
    nLen = vsnprintf(pBuf, nBufSize, pFmt, ap);
    va_end(ap);

    if (nLen <= 0 || (size_t)nLen >= nBufSize) {
        return -1;
    }

    segs[0] = (const uint8_t *)pBuf;
    lens[0] = (uint32_t)nLen;
    return RTSP_SendVector(pCtx, pClient, segs, lens, 1);
}

static uint8_t RTSP_ParseU32(const char *pText, uint32_t *pOut) {
    char *pEnd = NULL;
    unsigned long v;

    if (!pText || !pOut) {
        return 0;
    }

    errno = 0;
    v = strtoul(pText, &pEnd, 10);
    if (errno != 0 || pEnd == pText || v > 0xFFFFFFFFUL) {
        return 0;
    }

    *pOut = (uint32_t)v;
    return 1;
}

static void RTSP_SetupTrackTransport(RTSP_CLIENT_T *pClient, uint32_t nTrackId,
                                        uint8_t bTcp, uint8_t nRtpCh, uint8_t nRtcpCh) {
    RTSP_TRANSPORT_T *pTransport = (nTrackId == 0) ? &pClient->stVideoTransport : &pClient->stAudioTransport;
    uint8_t *pSetup = (nTrackId == 0) ? &pClient->bVideoSetup : &pClient->bAudioSetup;

    pTransport->bTcp = bTcp;
    pTransport->nRtpChannel = nRtpCh;
    pTransport->nRtcpChannel = nRtcpCh;
    *pSetup = 1;
}

static int32_t RTSP_ConfigUdpTransport(int32_t nCtrlFd, RTSP_TRANSPORT_T *pTransport,
                                      uint16_t nClientRtpPort, uint16_t *pServerRtpPort) {
    struct sockaddr_in stPeer;
    socklen_t nPeerLen = sizeof(stPeer);
    struct sockaddr_in stLocal;
    socklen_t nLocalLen = sizeof(stLocal);
    int32_t nSock;

    if (getpeername(nCtrlFd, (struct sockaddr *)&stPeer, &nPeerLen) < 0) {
        return -1;
    }

    nSock = socket(AF_INET, SOCK_DGRAM, 0);
    if (nSock < 0) {
        return -1;
    }

    memset(&stLocal, 0, sizeof(stLocal));
    stLocal.sin_family = AF_INET;
    stLocal.sin_addr.s_addr = INADDR_ANY;
    stLocal.sin_port = 0;
    if (bind(nSock, (struct sockaddr *)&stLocal, sizeof(stLocal)) < 0) {
        close(nSock);
        return -1;
    }

    if (getsockname(nSock, (struct sockaddr *)&stLocal, &nLocalLen) < 0) {
        close(nSock);
        return -1;
    }

    if (pTransport->nUdpSock >= 0) {
        close(pTransport->nUdpSock);
    }

    memset(&pTransport->stUdpAddr, 0, sizeof(pTransport->stUdpAddr));
    pTransport->stUdpAddr.sin_family = AF_INET;
    pTransport->stUdpAddr.sin_addr = stPeer.sin_addr;
    pTransport->stUdpAddr.sin_port = htons(nClientRtpPort);
    pTransport->nUdpSock = nSock;
    pTransport->bTcp = 0;

    if (pServerRtpPort) {
        *pServerRtpPort = ntohs(stLocal.sin_port);
    }

    return 0;
}

static int32_t RTSP_SendAll(int32_t nFd, const uint8_t *pBuf, size_t nLen) {
    size_t nSent = 0;

    while (nSent < nLen) {
        ssize_t nRet = send(nFd, pBuf + nSent, nLen - nSent, MSG_NOSIGNAL);
        if (nRet < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }

        if (nRet == 0) {
            return -1;
        }

        nSent += (size_t)nRet;
    }

    return 0;
}

int32_t RTSP_SERVER_Init(RTSP_SERVER_HANDLE *pHandle, uint32_t nVideoFifoSize, uint32_t nAudioFifoSize) {
    uint8_t bMutexInited = 0;
    uint8_t bVideoFifoInited = 0;
    uint8_t bVideoMutexInited = 0;
    uint8_t bVideoCondInited = 0;
    uint8_t bVideoThreadStarted = 0;
    uint8_t bAudioFifoInited = 0;
    uint8_t bAudioMutexInited = 0;
    uint8_t bAudioCondInited = 0;
    uint8_t bAudioThreadStarted = 0;

    if (NULL == pHandle) {
        return -1;
    }

    RTSP_CTX_T *pCtx = (RTSP_CTX_T *)malloc(sizeof(RTSP_CTX_T));
    if (NULL == pCtx) {
        return -1;
    }

    memset(pCtx, 0, sizeof(RTSP_CTX_T));
    if (pthread_mutex_init(&pCtx->hMutex, NULL) != 0) {
        free(pCtx);
        return -1;
    }
    bMutexInited = 1;
    pCtx->nPort = RTSP_DEFAULT_PORT;
    pCtx->nServerSock = -1;
    pCtx->bRunning = 0;

    /* Initialize client slots */
    for (int32_t i = 0; i < RTSP_MAX_CLIENTS; i++) {
        pCtx->stClients[i].nFd = -1;
        pCtx->stClients[i].nHttpGetFd = -1;
        pCtx->stClients[i].nHttpPostFd = -1;
        pCtx->stClients[i].stVideoTransport.nUdpSock = -1;
        pCtx->stClients[i].stAudioTransport.nUdpSock = -1;
    }

    /* Initialize video FIFO and send thread */
    if (RINGFIFO_Init(&pCtx->hVideoFifo, (nVideoFifoSize == 0) ? RTSP_VIDEO_FIFO_SIZE : nVideoFifoSize, "rtsp_video_fifo", NULL) != 0) {
        goto init_fail;
    }
    bVideoFifoInited = 1;
    if (pthread_mutex_init(&pCtx->hVideoMutex, NULL) != 0) {
        goto init_fail;
    }
    bVideoMutexInited = 1;
    if (pthread_cond_init(&pCtx->hVideoCond, NULL) != 0) {
        goto init_fail;
    }
    bVideoCondInited = 1;
    pCtx->bVideoSendRunning = 1;
    if (pthread_create(&pCtx->hVideoSendThread, NULL, RTSP_VideoSendThread, pCtx) != 0) {
        goto init_fail;
    }
    bVideoThreadStarted = 1;

    /* Initialize audio FIFO and send thread */
    if (RINGFIFO_Init(&pCtx->hAudioFifo, (nAudioFifoSize == 0) ? RTSP_AUDIO_FIFO_SIZE : nAudioFifoSize, "rtsp_audio_fifo", NULL) != 0) {
        goto init_fail;
    }
    bAudioFifoInited = 1;
    if (pthread_mutex_init(&pCtx->hAudioMutex, NULL) != 0) {
        goto init_fail;
    }
    bAudioMutexInited = 1;
    if (pthread_cond_init(&pCtx->hAudioCond, NULL) != 0) {
        goto init_fail;
    }
    bAudioCondInited = 1;
    pCtx->bAudioSendRunning = 1;
    if (pthread_create(&pCtx->hAudioSendThread, NULL, RTSP_AudioSendThread, pCtx) != 0) {
        goto init_fail;
    }
    bAudioThreadStarted = 1;

    /* Initialize random seed for session IDs */
    srand((uint32_t)time(NULL));

    *pHandle = (RTSP_SERVER_HANDLE)pCtx;
    return 0;

init_fail:
    if (bAudioThreadStarted) {
        pCtx->bAudioSendRunning = 0;
        pthread_cond_signal(&pCtx->hAudioCond);
        pthread_join(pCtx->hAudioSendThread, NULL);
    }
    if (bAudioCondInited) {
        pthread_cond_destroy(&pCtx->hAudioCond);
    }
    if (bAudioMutexInited) {
        pthread_mutex_destroy(&pCtx->hAudioMutex);
    }
    if (bAudioFifoInited) {
        RINGFIFO_Deinit(pCtx->hAudioFifo);
    }
    if (bVideoThreadStarted) {
        pCtx->bVideoSendRunning = 0;
        pthread_cond_signal(&pCtx->hVideoCond);
        pthread_join(pCtx->hVideoSendThread, NULL);
    }
    if (bVideoCondInited) {
        pthread_cond_destroy(&pCtx->hVideoCond);
    }
    if (bVideoMutexInited) {
        pthread_mutex_destroy(&pCtx->hVideoMutex);
    }
    if (bVideoFifoInited) {
        RINGFIFO_Deinit(pCtx->hVideoFifo);
    }
    if (bMutexInited) {
        pthread_mutex_destroy(&pCtx->hMutex);
    }
    free(pCtx);
    return -1;
}

int32_t RTSP_SERVER_Deinit(RTSP_SERVER_HANDLE pHandle) {
    if (NULL == pHandle) {
        return -1;
    }

    RTSP_CTX_T *pCtx = (RTSP_CTX_T *)pHandle;

    if (pCtx->bRunning) {
        RTSP_SERVER_Stop(pHandle);
    }

    if (pCtx->nServerSock >= 0) {
        close(pCtx->nServerSock);
        pCtx->nServerSock = -1;
    }

    /* Cleanup video FIFO */
    if (pCtx->hVideoFifo) {
        RINGFIFO_Deinit(pCtx->hVideoFifo);
        pCtx->hVideoFifo = NULL;
    }
    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_destroy(&pCtx->hVideoMutex));
    RTSP_PTHREAD_RET_OR_FAIL(pthread_cond_destroy(&pCtx->hVideoCond));

    /* Cleanup audio FIFO */
    if (pCtx->hAudioFifo) {
        RINGFIFO_Deinit(pCtx->hAudioFifo);
        pCtx->hAudioFifo = NULL;
    }
    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_destroy(&pCtx->hAudioMutex));
    RTSP_PTHREAD_RET_OR_FAIL(pthread_cond_destroy(&pCtx->hAudioCond));

    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_destroy(&pCtx->hMutex));

    for (uint32_t i = 0; i < RTSP_MAX_CHN_NUM; i++) {
        free(pCtx->stChannels[i].pJpegBuf);
        pCtx->stChannels[i].pJpegBuf = NULL;
        pCtx->stChannels[i].nJpegBufSize = 0;
    }

    free(pCtx);

    return 0;
}

int32_t RTSP_SERVER_AddSessionAttr(RTSP_SERVER_HANDLE pHandle, uint32_t nChn, const RTSP_SESS_ATTR_T *pstSessAttr) {
    if (NULL == pHandle || NULL == pstSessAttr || nChn >= RTSP_MAX_CHN_NUM) {
        return -1;
    }

    RTSP_CTX_T *pCtx = (RTSP_CTX_T *)pHandle;

    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_lock(&pCtx->hMutex));
    memcpy(&pCtx->stChannels[nChn].stAttr, pstSessAttr, sizeof(RTSP_SESS_ATTR_T));
    pCtx->stChannels[nChn].eState = CHN_STATE_READY;
    pCtx->stChannels[nChn].nVideoPts = 0;
    pCtx->stChannels[nChn].nVideoLastTs = 0;
    pCtx->stChannels[nChn].nAudioPts = 0;
    pCtx->stChannels[nChn].nAudioLastTs = 0;
    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hMutex));

    return 0;
}

int32_t RTSP_SERVER_GetSessionAttr(RTSP_SERVER_HANDLE pHandle, uint32_t nChn, RTSP_SESS_ATTR_T* pstSessAttr) {
    if (NULL == pHandle || NULL == pstSessAttr || nChn >= RTSP_MAX_CHN_NUM) {
        return -1;
    }

    RTSP_CTX_T *pCtx = (RTSP_CTX_T *)pHandle;

    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_lock(&pCtx->hMutex));
    memcpy(pstSessAttr, &pCtx->stChannels[nChn].stAttr, sizeof(RTSP_SESS_ATTR_T));
    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hMutex));

    return 0;
}

int32_t RTSP_SERVER_UpdateSessionAttr(RTSP_SERVER_HANDLE pHandle, uint32_t nChn, const RTSP_SESS_ATTR_T* pstSessAttr) {
    return RTSP_SERVER_AddSessionAttr(pHandle, nChn, pstSessAttr);
}

int32_t RTSP_SERVER_RestartSessions(RTSP_SERVER_HANDLE pHandle) {
    if (NULL == pHandle) {
        return -1;
    }

    RTSP_CTX_T *pCtx = (RTSP_CTX_T *)pHandle;

    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_lock(&pCtx->hMutex));
    for (uint32_t i = 0; i < RTSP_MAX_CHN_NUM; i++) {
        if (pCtx->stChannels[i].eState == CHN_STATE_PLAYING) {
            pCtx->stChannels[i].eState = CHN_STATE_READY;
        }
    }
    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hMutex));

    return 0;
}

int32_t RTSP_SERVER_Start(RTSP_SERVER_HANDLE pHandle) {
    if (NULL == pHandle) {
        return -1;
    }

    RTSP_CTX_T *pCtx = (RTSP_CTX_T *)pHandle;

    if (pCtx->bRunning) {
        return 0;
    }

    /* Create server socket */
    pCtx->nServerSock = socket(AF_INET, SOCK_STREAM, 0);
    if (pCtx->nServerSock < 0) {
        perror("socket");
        return -1;
    }

    /* Set socket options */
    int32_t opt = 1;
    if (setsockopt(pCtx->nServerSock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        perror("setsockopt");
        close(pCtx->nServerSock);
        pCtx->nServerSock = -1;
        return -1;
    }

    /* Bind */
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(pCtx->nPort);

    if (bind(pCtx->nServerSock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        close(pCtx->nServerSock);
        pCtx->nServerSock = -1;
        return -1;
    }

    /* Listen */
    if (listen(pCtx->nServerSock, 5) < 0) {
        perror("listen");
        close(pCtx->nServerSock);
        pCtx->nServerSock = -1;
        return -1;
    }

    pCtx->bRunning = 1;

    /* Create server thread */
    if (pthread_create(&pCtx->hThread, NULL, RTSP_ServerThread, pCtx) != 0) {
        pCtx->bRunning = 0;
        close(pCtx->nServerSock);
        pCtx->nServerSock = -1;
        return -1;
    }

    /* Get IP address and print RTSP URLs and direct pull commands */
    char szIP[64] = {0};
    if (RTSP_SERVER_GetIP(szIP, sizeof(szIP)) != 0) {
        snprintf(szIP, sizeof(szIP), "<board_ip>");
    }
    for (uint32_t i = 0; i < RTSP_MAX_CHN_NUM; i++) {
        if (pCtx->stChannels[i].eState >= CHN_STATE_READY) {
            char url[128] = {0};
            snprintf(url, sizeof(url), "rtsp://%s:%u/%s%u", szIP, pCtx->nPort, g_szRtspStreamPrefix, i);
            printf("Play the stream using url: <<<<< %s >>>>>\n", url);
            printf("  vlc     : vlc --rtsp-tcp %s\n", url);
            printf("  ffplay  : ffplay -rtsp_transport tcp %s\n", url);
            printf("  ffprobe : ffprobe -v error -rtsp_transport tcp -show_streams %s\n", url);
        }
    }

    return 0;
}

int32_t RTSP_SERVER_Stop(RTSP_SERVER_HANDLE pHandle) {
    if (NULL == pHandle) {
        return -1;
    }

    RTSP_CTX_T *pCtx = (RTSP_CTX_T *)pHandle;

    if (!pCtx->bRunning) {
        return 0;
    }

    pCtx->bRunning = 0;

    /* Close all client connections */
    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_lock(&pCtx->hMutex));
    for (int32_t i = 0; i < RTSP_MAX_CLIENTS; i++) {
        RTSP_CloseClientSockets(&pCtx->stClients[i]);
    }
    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hMutex));

    /* Close server socket */
    if (pCtx->nServerSock >= 0) {
        close(pCtx->nServerSock);
        pCtx->nServerSock = -1;
    }

    /* Wait for thread to finish */
    RTSP_PTHREAD_RET_OR_FAIL(pthread_join(pCtx->hThread, NULL));

    /* Stop video send thread */
    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_lock(&pCtx->hVideoMutex));
    pCtx->bVideoSendRunning = 0;
    RTSP_PTHREAD_RET_OR_FAIL(pthread_cond_signal(&pCtx->hVideoCond));
    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hVideoMutex));
    RTSP_PTHREAD_RET_OR_FAIL(pthread_join(pCtx->hVideoSendThread, NULL));

    /* Stop audio send thread */
    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_lock(&pCtx->hAudioMutex));
    pCtx->bAudioSendRunning = 0;
    RTSP_PTHREAD_RET_OR_FAIL(pthread_cond_signal(&pCtx->hAudioCond));
    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hAudioMutex));
    RTSP_PTHREAD_RET_OR_FAIL(pthread_join(pCtx->hAudioSendThread, NULL));

    return 0;
}

/* ---------- MJPEG over RTP (RFC 2435) ---------- */

#define RTSP_JPEG_HDR_LEN 8
#define RTSP_MJPEG_QTABLES_LEN 128  /* 64-byte luma + 64-byte chroma, 8-bit precision */

typedef struct {
    uint8_t nType;                  /* RFC 2435 type: 0 = 4:2:2, 1 = 4:2:0 */
    uint8_t nWidthBlocks;           /* frame width in 8-pixel blocks */
    uint8_t nHeightBlocks;          /* frame height in 8-pixel blocks */
    uint16_t nRestartInterval;      /* DRI value, 0 if no restart markers */
    const uint8_t *pScan;           /* entropy-coded scan data (after SOS) */
    uint32_t nScanLen;              /* scan data length without trailing EOI */
    uint8_t aQtable[RTSP_MJPEG_QTABLES_LEN];
    uint32_t nQtableLen;
} RTSP_JPEG_INFO_T;

static uint32_t RTSP_ReadBE16(const uint8_t *p) {
    return ((uint32_t)p[0] << 8) | (uint32_t)p[1];
}

/* Parse the JFIF headers of a complete JPEG frame.
 * RFC 2435 senders must not put the JFIF markers on the wire: the receiver
 * rebuilds SOI/DQT/DHT/SOF/SOS and only expects entropy-coded scan data,
 * so extract dimensions, sampling, quantization tables and scan data here. */
static int32_t RTSP_ParseJpeg(const uint8_t *pBuf, uint32_t nLen, RTSP_JPEG_INFO_T *pInfo) {
    uint32_t nPos = 2;
    uint8_t bQ0 = 0;
    uint8_t bQ1 = 0;

    memset(pInfo, 0, sizeof(*pInfo));

    if (nLen < 4 || pBuf[0] != 0xFF || pBuf[1] != 0xD8) {
        return -1;
    }

    while (nPos + 1 < nLen) {
        uint32_t nMarker;
        uint32_t nSegLen;
        uint32_t nSegEnd;
        const uint8_t *pSeg;
        uint32_t nSegDataLen;

        if (pBuf[nPos] != 0xFF) {
            return -1;
        }
        nMarker = pBuf[nPos + 1];
        if (nMarker == 0xFF) {
            nPos++; /* fill byte */
            continue;
        }
        nPos += 2;

        if (nMarker == 0xD9) {
            return -1; /* EOI before SOS */
        }
        if (nMarker == 0xD8 || nMarker == 0x01 || (nMarker >= 0xD0 && nMarker <= 0xD7)) {
            continue;
        }
        if (nPos + 2 > nLen) {
            return -1;
        }
        nSegLen = RTSP_ReadBE16(pBuf + nPos);
        if (nSegLen < 2 || nPos + nSegLen > nLen) {
            return -1;
        }
        nSegEnd = nPos + nSegLen;
        pSeg = pBuf + nPos + 2;
        nSegDataLen = nSegLen - 2;

        if (nMarker == 0xDB) {
            /* DQT: [precision(4)|id(4)][64 bytes] repeated */
            uint32_t n = 0;
            while (n + 65 <= nSegDataLen) {
                uint8_t nPrec = pSeg[n] >> 4;
                uint8_t nId = pSeg[n] & 0x0F;
                if (nPrec != 0 || nId > 1) {
                    return -1;
                }
                if (nId == 0 && !bQ0) {
                    memcpy(pInfo->aQtable, pSeg + n + 1, 64);
                    bQ0 = 1;
                } else if (nId == 1 && !bQ1) {
                    memcpy(pInfo->aQtable + 64, pSeg + n + 1, 64);
                    bQ1 = 1;
                }
                n += 65;
            }
        } else if (nMarker == 0xC0 || nMarker == 0xC1) {
            /* SOF0/SOF1: precision, height, width, components, sampling */
            uint32_t nH, nW, nComps;
            uint8_t nSamp, nHs, nVs;

            if (nSegDataLen < 6 || pSeg[0] != 8) {
                return -1;
            }
            nH = RTSP_ReadBE16(pSeg + 1);
            nW = RTSP_ReadBE16(pSeg + 3);
            nComps = pSeg[5];
            if (nComps != 3 || nSegDataLen < 6 + nComps * 3 || nW == 0 || nH == 0) {
                return -1;
            }
            nSamp = pSeg[7]; /* component 1: id(1) then sampling(1) */
            nHs = nSamp >> 4;
            nVs = nSamp & 0x0F;
            /* ffmpeg's depacketizer rebuilds SOF0 for 4:2:2 (type 0) or 4:2:0 (type 1) */
            if (nHs == 2 && nVs == 2) {
                pInfo->nType = 1;
            } else if (nHs == 2 && nVs == 1) {
                pInfo->nType = 0;
            } else {
                return -1;
            }
            pInfo->nWidthBlocks = (uint8_t)((nW + 7) / 8);
            pInfo->nHeightBlocks = (uint8_t)((nH + 7) / 8);
            if ((uint32_t)pInfo->nWidthBlocks * 8 < nW || (uint32_t)pInfo->nHeightBlocks * 8 < nH) {
                return -1; /* exceeds the 8-bit RFC 2435 field */
            }
        } else if (nMarker == 0xDD) {
            if (nSegDataLen < 2) {
                return -1;
            }
            pInfo->nRestartInterval = (uint16_t)RTSP_ReadBE16(pSeg);
        } else if (nMarker == 0xDA) {
            /* SOS: scan data starts after this segment, ends at the last EOI */
            if (nLen < nSegEnd + 2 || pBuf[nLen - 2] != 0xFF || pBuf[nLen - 1] != 0xD9) {
                return -1;
            }
            pInfo->pScan = pBuf + nSegEnd;
            pInfo->nScanLen = nLen - 2 - nSegEnd;
            if (!bQ0 || !bQ1) {
                return -1;
            }
            pInfo->nQtableLen = RTSP_MJPEG_QTABLES_LEN;
            return 0;
        }

        nPos = nSegEnd;
    }

    return -1;
}

/* Send one MJPEG frame, packetized per RFC 2435.
 * The JPEG headers are stripped (quantization tables travel in the first
 * packet, q=255) and only entropy-coded scan data is sent, which is what
 * standard depacketizers such as ffmpeg reconstruct. */
static int32_t RTSP_SendMjpegFrame(RTSP_CTX_T *pCtx, uint8_t nChn,
                                   const uint8_t* pBuf0, uint32_t nLen0,
                                   const uint8_t* pBuf1, uint32_t nLen1,
                                   uint64_t nPts) {
    RTSP_CHANNEL_T *pChn = &pCtx->stChannels[nChn];
    RTSP_JPEG_INFO_T stJpeg;
    uint32_t nTotalLen = nLen0 + nLen1;
    uint64_t nVideoBasePts;
    uint64_t nTs64;
    uint32_t ts;
    int32_t nPlayingClients = 0;
    static uint32_t nParseFail;

    if (nTotalLen == 0) {
        return -1;
    }

    if (pChn->nJpegBufSize < nTotalLen) {
        uint8_t *pNew = (uint8_t *)realloc(pChn->pJpegBuf, nTotalLen);
        if (NULL == pNew) {
            return -1;
        }
        pChn->pJpegBuf = pNew;
        pChn->nJpegBufSize = nTotalLen;
    }
    if (nLen0 > 0) {
        memcpy(pChn->pJpegBuf, pBuf0, nLen0);
    }
    if (nLen1 > 0) {
        memcpy(pChn->pJpegBuf + nLen0, pBuf1, nLen1);
    }

    if (RTSP_ParseJpeg(pChn->pJpegBuf, nTotalLen, &stJpeg) != 0 || stJpeg.nScanLen == 0) {
        if (nParseFail < 3) {
            uint32_t nDbg;
            static int bDumped;
            if (!bDumped) {
                FILE *fp = fopen("/tmp/fvframe.jpg", "wb");
                if (fp) {
                    fwrite(pChn->pJpegBuf, 1, nTotalLen, fp);
                    fclose(fp);
                }
                bDumped = 1;
            }
            printf("RTSP: invalid JPEG frame on chn %u (len %u) head:", nChn, nTotalLen);
            for (nDbg = 0; nDbg < 16 && nDbg < nTotalLen; nDbg++) {
                printf(" %02x", pChn->pJpegBuf[nDbg]);
            }
            printf(" tail:");
            for (nDbg = (nTotalLen > 8 ? nTotalLen - 8 : 0); nDbg < nTotalLen; nDbg++) {
                printf(" %02x", pChn->pJpegBuf[nDbg]);
            }
            printf("\n");
        } else if ((nParseFail % 60) == 0) {
            printf("RTSP: invalid JPEG frame on chn %u (len %u), dropped\n", nChn, nTotalLen);
        }
        nParseFail++;
        return -1;
    }

    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_lock(&pCtx->hMutex));

    for (int32_t i = 0; i < RTSP_MAX_CLIENTS; i++) {
        RTSP_CLIENT_T *pClient = &pCtx->stClients[i];
        if (pClient->nFd >= 0 && pClient->bPlaying && pClient->nChn == nChn && pClient->bVideoSetup) {
            nPlayingClients++;
        }
    }

    if (nPlayingClients == 0) {
        RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hMutex));
        return 0;
    }

    nVideoBasePts = pChn->nVideoPts;
    if (nVideoBasePts == 0 || nPts < nVideoBasePts) {
        nVideoBasePts = nPts;
        pChn->nVideoPts = nVideoBasePts;
        pChn->nVideoLastTs = 0;
    }

    nTs64 = ((nPts - nVideoBasePts) * VIDEO_CLOCK_RATE) / 1000000;
    if (nTs64 < pChn->nVideoLastTs) {
        nTs64 = pChn->nVideoLastTs;
    } else {
        pChn->nVideoLastTs = nTs64;
    }
    ts = (uint32_t)nTs64;

    for (int32_t i = 0; i < RTSP_MAX_CLIENTS; i++) {
        RTSP_CLIENT_T *pClient = &pCtx->stClients[i];
        uint16_t nSeq;
        uint32_t nSent = 0;
        uint8_t bFail = 0;

        if (!(pClient->nFd >= 0 && pClient->bPlaying && pClient->nChn == nChn && pClient->bVideoSetup)) {
            continue;
        }

        nSeq = (uint16_t)pChn->nVideoSeqNum;

        while (nSent < stJpeg.nScanLen) {
            uint8_t aRtpHdr[12];
            uint8_t aJpegHdr[RTSP_JPEG_HDR_LEN];
            uint8_t aRstHdr[4];
            uint8_t aQtHdr[4];
            uint32_t nChunk;
            uint32_t nMax;
            uint32_t nRstLen = 0;
            uint32_t nQtLen = 0;
            uint8_t bFirst = (nSent == 0) ? 1 : 0;
            uint8_t bLast;
            uint8_t nType = stJpeg.nType;

            if (stJpeg.nRestartInterval > 0) {
                nType |= 0x40;
                nRstLen = sizeof(aRstHdr);
            }
            if (bFirst && stJpeg.nQtableLen > 0) {
                nQtLen = sizeof(aQtHdr) + stJpeg.nQtableLen;
            }

            nMax = MAX_RTP_PAYLOAD - RTSP_JPEG_HDR_LEN - nRstLen - nQtLen;
            nChunk = stJpeg.nScanLen - nSent;
            if (nChunk > nMax) {
                nChunk = nMax;
            }
            bLast = (nSent + nChunk >= stJpeg.nScanLen) ? 1 : 0;

            aRtpHdr[0] = 0x80;
            aRtpHdr[1] = (bLast ? 0x80 : 0x00) | RTP_PT_JPEG;
            aRtpHdr[2] = (nSeq >> 8) & 0xFF;
            aRtpHdr[3] = nSeq & 0xFF;
            aRtpHdr[4] = (ts >> 24) & 0xFF;
            aRtpHdr[5] = (ts >> 16) & 0xFF;
            aRtpHdr[6] = (ts >> 8) & 0xFF;
            aRtpHdr[7] = ts & 0xFF;
            aRtpHdr[8] = 0x00;
            aRtpHdr[9] = 0x00;
            aRtpHdr[10] = 0x00;
            aRtpHdr[11] = 0x01;
            nSeq++;

            aJpegHdr[0] = 0;
            aJpegHdr[1] = (uint8_t)((nSent >> 16) & 0xFF);
            aJpegHdr[2] = (uint8_t)((nSent >> 8) & 0xFF);
            aJpegHdr[3] = (uint8_t)(nSent & 0xFF);
            aJpegHdr[4] = nType;
            aJpegHdr[5] = 255; /* Q: explicit tables, reloaded every frame */
            aJpegHdr[6] = stJpeg.nWidthBlocks;
            aJpegHdr[7] = stJpeg.nHeightBlocks;

            /* Restart header: F=L=1, count=0x3FFF => receiver must buffer the whole frame */
            aRstHdr[0] = (uint8_t)((stJpeg.nRestartInterval >> 8) & 0xFF);
            aRstHdr[1] = (uint8_t)(stJpeg.nRestartInterval & 0xFF);
            aRstHdr[2] = 0xFF;
            aRstHdr[3] = 0xFF;

            /* Quantization table header: MBZ, 8-bit precision, length, tables */
            aQtHdr[0] = 0x00;
            aQtHdr[1] = 0x00;
            aQtHdr[2] = (uint8_t)((stJpeg.nQtableLen >> 8) & 0xFF);
            aQtHdr[3] = (uint8_t)(stJpeg.nQtableLen & 0xFF);

            if (pClient->stVideoTransport.bTcp) {
                uint8_t aFrameHdr[4];
                const uint8_t *segs[6];
                uint32_t lens[6];
                uint32_t nSegCnt = 0;
                uint32_t nPktLen;

                nPktLen = sizeof(aRtpHdr) + RTSP_JPEG_HDR_LEN + nRstLen + nQtLen + nChunk;
                aFrameHdr[0] = '$';
                aFrameHdr[1] = pClient->stVideoTransport.nRtpChannel;
                aFrameHdr[2] = (uint8_t)((nPktLen >> 8) & 0xFF);
                aFrameHdr[3] = (uint8_t)(nPktLen & 0xFF);

                segs[nSegCnt] = aFrameHdr;
                lens[nSegCnt++] = sizeof(aFrameHdr);
                segs[nSegCnt] = aRtpHdr;
                lens[nSegCnt++] = sizeof(aRtpHdr);
                segs[nSegCnt] = aJpegHdr;
                lens[nSegCnt++] = sizeof(aJpegHdr);
                if (nRstLen > 0) {
                    segs[nSegCnt] = aRstHdr;
                    lens[nSegCnt++] = nRstLen;
                }
                if (nQtLen > 0) {
                    segs[nSegCnt] = aQtHdr;
                    lens[nSegCnt++] = sizeof(aQtHdr);
                    segs[nSegCnt] = stJpeg.aQtable;
                    lens[nSegCnt++] = stJpeg.nQtableLen;
                }
                segs[nSegCnt] = stJpeg.pScan + nSent;
                lens[nSegCnt++] = nChunk;

                if (RTSP_SendVector(pCtx, pClient, segs, lens, nSegCnt) != 0) {
                    bFail = 1;
                    break;
                }
            } else if (pClient->stVideoTransport.nUdpSock >= 0) {
                uint8_t aPkt[1600];
                uint32_t nOff = 0;

                memcpy(aPkt, aRtpHdr, sizeof(aRtpHdr));
                nOff += sizeof(aRtpHdr);
                memcpy(aPkt + nOff, aJpegHdr, sizeof(aJpegHdr));
                nOff += sizeof(aJpegHdr);
                if (nRstLen > 0) {
                    memcpy(aPkt + nOff, aRstHdr, nRstLen);
                    nOff += nRstLen;
                }
                if (nQtLen > 0) {
                    memcpy(aPkt + nOff, aQtHdr, sizeof(aQtHdr));
                    nOff += sizeof(aQtHdr);
                    memcpy(aPkt + nOff, stJpeg.aQtable, stJpeg.nQtableLen);
                    nOff += stJpeg.nQtableLen;
                }
                memcpy(aPkt + nOff, stJpeg.pScan + nSent, nChunk);
                nOff += nChunk;

                if (sendto(pClient->stVideoTransport.nUdpSock, aPkt, nOff, MSG_NOSIGNAL,
                           (struct sockaddr *)&pClient->stVideoTransport.stUdpAddr,
                           sizeof(pClient->stVideoTransport.stUdpAddr)) < 0) {
                    bFail = 1;
                    break;
                }
            } else {
                bFail = 1;
                break;
            }

            nSent += nChunk;
        }

        pChn->nVideoSeqNum = nSeq;

        if (bFail) {
            printf("RTSP: send mjpeg failed, close client fd=%d\n", pClient->nFd);
            RTSP_CloseClientSockets(pClient);
        }
    }

    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hMutex));

    return 0;
}

/* Actual video sending logic (called by send thread)
 * Supports two discontinuous data buffers (from ring fifo wrap-around)
 * pBuf0/nLen0: first data segment
 * pBuf1/nLen1: second data segment (can be NULL/0 if no wrap)
 */
static int32_t RTSP_DoSendVideo(RTSP_CTX_T *pCtx, uint8_t nChn,
                                const uint8_t* pBuf0, uint32_t nLen0,
                                const uint8_t* pBuf1, uint32_t nLen1,
                                uint64_t nPts, uint8_t bIFrame) {
    (void)bIFrame;
    if (nChn >= RTSP_MAX_CHN_NUM) {
        return -1;
    }

    uint32_t nTotalLen = nLen0 + nLen1;
    if (nTotalLen == 0) {
        return -1;
    }

    /* Helper function to get byte from segmented buffer */
    #define GET_BYTE(idx) (((idx) < nLen0) ? pBuf0[(idx)] : pBuf1[(idx) - nLen0])

    /* Get video codec type from channel attribute */
    RTSP_PAYLOAD_TYPE_E eVideoPt = pCtx->stChannels[nChn].stAttr.stVideoAttr.ePt;
    if (eVideoPt == RTSP_PT_MJPEG) {
        return RTSP_SendMjpegFrame(pCtx, nChn, pBuf0, nLen0, pBuf1, nLen1, nPts);
    }
    uint8_t nRtpPt = (eVideoPt == RTSP_PT_H265) ? RTP_PT_H265 : RTP_PT_H264;
    uint8_t bIsH265 = (eVideoPt == RTSP_PT_H265);

    /* Skip H.264/H.265 start code (00 00 00 01 or 00 00 01) */
    uint32_t nStartCodeLen = 0;
    if (nTotalLen >= 4 && GET_BYTE(0) == 0 && GET_BYTE(1) == 0) {
        if (GET_BYTE(2) == 0 && GET_BYTE(3) == 1) {
            nStartCodeLen = 4;
        } else if (GET_BYTE(2) == 1) {
            nStartCodeLen = 3;
        }
    }

    uint32_t nNaluLen = nTotalLen - nStartCodeLen;
    if (nNaluLen == 0) {
        return -1;
    }

    /* Get NAL unit type from first byte after start code */
    uint8_t nFirstByte = GET_BYTE(nStartCodeLen);
    uint8_t nNaluType, nNri;

    if (bIsH265) {
        /* H.265: NAL type is in bits 1-6 of first byte */
        nNaluType = (nFirstByte >> 1) & 0x3F;
        nNri = 0; /* H.265 doesn't use NRI */
    } else {
        /* H.264: NAL type is in bits 0-4, NRI in bits 5-6 */
        nNaluType = nFirstByte & 0x1F;
        nNri = nFirstByte & 0xE0;
    }

    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_lock(&pCtx->hMutex));

    /* Count playing clients */
    int32_t nPlayingClients = 0;
    for (int32_t i = 0; i < RTSP_MAX_CLIENTS; i++) {
        RTSP_CLIENT_T *pClient = &pCtx->stClients[i];
        if (pClient->nFd >= 0 && pClient->bPlaying && pClient->nChn == nChn && pClient->bVideoSetup) {
            nPlayingClients++;
        }
    }

    if (nPlayingClients == 0) {
        RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hMutex));
        return 0;
    }

    uint64_t nVideoBasePts;
    uint64_t nTs64;
    uint32_t ts;

    nVideoBasePts = pCtx->stChannels[nChn].nVideoPts;
    if (nVideoBasePts == 0 || nPts < nVideoBasePts) {
        nVideoBasePts = nPts;
        pCtx->stChannels[nChn].nVideoPts = nVideoBasePts;
        pCtx->stChannels[nChn].nVideoLastTs = 0;
    }

    nTs64 = ((nPts - nVideoBasePts) * VIDEO_CLOCK_RATE) / 1000000;
    if (nTs64 < pCtx->stChannels[nChn].nVideoLastTs) {
        nTs64 = pCtx->stChannels[nChn].nVideoLastTs;
    } else {
        pCtx->stChannels[nChn].nVideoLastTs = nTs64;
    }
    ts = (uint32_t)nTs64;

    /* Send to all playing clients for this channel */
    for (int32_t i = 0; i < RTSP_MAX_CLIENTS; i++) {
        RTSP_CLIENT_T *pClient = &pCtx->stClients[i];

        if (pClient->nFd >= 0 && pClient->bPlaying && pClient->nChn == nChn && pClient->bVideoSetup) {
            if (pClient->stVideoTransport.bTcp) {
                uint8_t nRtpCh = pClient->stVideoTransport.nRtpChannel;

                if (nNaluLen <= MAX_RTP_PAYLOAD) {
                    /* Single NAL unit packet */
                    uint8_t rtp_header[12];
                    rtp_header[0] = 0x80;
                    rtp_header[1] = 0x80 | nRtpPt;
                    rtp_header[2] = (pCtx->stChannels[nChn].nVideoSeqNum >> 8) & 0xFF;
                    rtp_header[3] = pCtx->stChannels[nChn].nVideoSeqNum & 0xFF;
                    rtp_header[4] = (ts >> 24) & 0xFF;
                    rtp_header[5] = (ts >> 16) & 0xFF;
                    rtp_header[6] = (ts >> 8) & 0xFF;
                    rtp_header[7] = ts & 0xFF;
                    rtp_header[8] = 0x00;
                    rtp_header[9] = 0x00;
                    rtp_header[10] = 0x00;
                    rtp_header[11] = 0x01;

                    pCtx->stChannels[nChn].nVideoSeqNum++;

                    uint16_t pkt_len = (uint16_t)(sizeof(rtp_header) + nNaluLen);
                    uint8_t frame_header[4];
                    frame_header[0] = '$';
                    frame_header[1] = nRtpCh;
                    frame_header[2] = (pkt_len >> 8) & 0xFF;
                    frame_header[3] = pkt_len & 0xFF;

                    {
                        const uint8_t *segs[4];
                        uint32_t lens[4];
                        uint32_t nSegCnt = 0;
                        uint32_t nNaluOff = nStartCodeLen;

                        segs[nSegCnt] = frame_header;
                        lens[nSegCnt++] = sizeof(frame_header);
                        segs[nSegCnt] = rtp_header;
                        lens[nSegCnt++] = sizeof(rtp_header);

                        if (nLen0 > nNaluOff) {
                            segs[nSegCnt] = pBuf0 + nNaluOff;
                            lens[nSegCnt++] = nLen0 - nNaluOff;
                        }
                        if (nLen1 > 0) {
                            segs[nSegCnt] = pBuf1;
                            lens[nSegCnt++] = nLen1;
                        }

                        if (RTSP_SendVector(pCtx, pClient, segs, lens, nSegCnt) != 0) {
                            goto video_send_fail;
                        }
                    }
                } else {
                    /* Fragmentation */
                    uint32_t nFragLen, nOffset, nPayloadStart;
                    uint16_t nSeq = pCtx->stChannels[nChn].nVideoSeqNum;

                    if (bIsH265) {
                        /* H.265 FU (RFC 7798): Fragmentation Unit */
                        nFragLen = nNaluLen - 2; /* NALU payload without 2-byte header */
                        nPayloadStart = nStartCodeLen + 2; /* Skip start code + 2-byte NAL header */
                    } else {
                        /* H.264 FU-A (RFC 6184) */
                        nFragLen = nNaluLen - 1; /* NALU payload without 1-byte header */
                        nPayloadStart = nStartCodeLen + 1; /* Skip start code + 1-byte NAL header */
                    }

                    nOffset = 0;

                    while (nOffset < nFragLen) {
                        uint32_t nChunkSize = nFragLen - nOffset;
                        if (nChunkSize > MAX_RTP_PAYLOAD - 3) {
                            nChunkSize = MAX_RTP_PAYLOAD - 3;
                        }

                        uint8_t bIsFirst = (nOffset == 0);
                        uint8_t bIsLast = (nOffset + nChunkSize >= nFragLen);

                        uint8_t fu_indicator, fu_header;

                        if (bIsH265) {
                            /* H.265 FU: PayloadHdr (2 bytes) + FU header (1 byte) + payload */
                            fu_indicator = (nFirstByte & 0x81) | (49 << 1); /* Keep F bit, set type to 49 */
                            fu_header = (bIsFirst ? 0x80 : 0) | (bIsLast ? 0x40 : 0) | nNaluType;
                        } else {
                            /* H.264 FU-A: FU indicator (1 byte) + FU header (1 byte) + payload */
                            fu_indicator = nNri | 28; /* Type=28 for FU-A */
                            fu_header = (bIsFirst ? 0x80 : 0) | (bIsLast ? 0x40 : 0) | (nNaluType & 0x1F);
                        }

                        uint8_t rtp_header[12];
                        rtp_header[0] = 0x80;
                        rtp_header[1] = (bIsLast ? 0x80 : 0x00) | nRtpPt;
                        rtp_header[2] = (nSeq >> 8) & 0xFF;
                        rtp_header[3] = nSeq & 0xFF;
                        rtp_header[4] = (ts >> 24) & 0xFF;
                        rtp_header[5] = (ts >> 16) & 0xFF;
                        rtp_header[6] = (ts >> 8) & 0xFF;
                        rtp_header[7] = ts & 0xFF;
                        rtp_header[8] = 0x00;
                        rtp_header[9] = 0x00;
                        rtp_header[10] = 0x00;
                        rtp_header[11] = 0x01;

                        nSeq++;

                        uint16_t pkt_len;
                        if (bIsH265) {
                            pkt_len = (uint16_t)(sizeof(rtp_header) + 3 + nChunkSize);
                        } else {
                            pkt_len = (uint16_t)(sizeof(rtp_header) + 2 + nChunkSize);
                        }

                        uint8_t frame_header[4];
                        frame_header[0] = '$';
                        frame_header[1] = nRtpCh;
                        frame_header[2] = (pkt_len >> 8) & 0xFF;
                        frame_header[3] = pkt_len & 0xFF;

                        {
                            uint8_t fu_payload_hdr[2] = {0};
                            const uint8_t *segs[6];
                            uint32_t lens[6];
                            uint32_t nSegCnt = 0;
                            uint32_t nChunkOff = nPayloadStart + nOffset;
                            uint32_t nPart0 = 0;
                            uint32_t nPart1 = 0;

                            if (nChunkOff < nLen0) {
                                uint32_t nAvailable = nLen0 - nChunkOff;
                                nPart0 = (nAvailable < nChunkSize) ? nAvailable : nChunkSize;
                                nPart1 = nChunkSize - nPart0;
                            } else {
                                nPart0 = 0;
                                nPart1 = nChunkSize;
                            }

                            segs[nSegCnt] = frame_header;
                            lens[nSegCnt++] = sizeof(frame_header);
                            segs[nSegCnt] = rtp_header;
                            lens[nSegCnt++] = sizeof(rtp_header);

                            if (bIsH265) {
                                fu_payload_hdr[0] = (nFirstByte & 0x81) | (49 << 1);
                                fu_payload_hdr[1] = GET_BYTE(nStartCodeLen + 1);
                                segs[nSegCnt] = fu_payload_hdr;
                                lens[nSegCnt++] = sizeof(fu_payload_hdr);
                                segs[nSegCnt] = &fu_header;
                                lens[nSegCnt++] = sizeof(fu_header);
                            } else {
                                segs[nSegCnt] = &fu_indicator;
                                lens[nSegCnt++] = sizeof(fu_indicator);
                                segs[nSegCnt] = &fu_header;
                                lens[nSegCnt++] = sizeof(fu_header);
                            }

                            if (nPart0 > 0) {
                                segs[nSegCnt] = pBuf0 + nChunkOff;
                                lens[nSegCnt++] = nPart0;
                            }
                            if (nPart1 > 0) {
                                uint32_t nBuf1Off = nChunkOff + nPart0 - nLen0;
                                segs[nSegCnt] = pBuf1 + nBuf1Off;
                                lens[nSegCnt++] = nPart1;
                            }

                            if (RTSP_SendVector(pCtx, pClient, segs, lens, nSegCnt) != 0) {
                                goto video_send_fail;
                            }
                        }

                        nOffset += nChunkSize;
                    }

                    pCtx->stChannels[nChn].nVideoSeqNum = nSeq;
                }

                continue;

video_send_fail:
                printf("RTSP: send video failed, close client fd=%d\n", pClient->nFd);
                RTSP_CloseClientSockets(pClient);
            } else if (pClient->stVideoTransport.nUdpSock >= 0) {
                int32_t nUdpSock = pClient->stVideoTransport.nUdpSock;

                if (nNaluLen <= MAX_RTP_PAYLOAD) {
                    uint8_t pkt[1600];
                    uint32_t nPktOff = 0;
                    uint32_t nNaluOff = nStartCodeLen;

                    pkt[nPktOff++] = 0x80;
                    pkt[nPktOff++] = 0x80 | nRtpPt;
                    pkt[nPktOff++] = (pCtx->stChannels[nChn].nVideoSeqNum >> 8) & 0xFF;
                    pkt[nPktOff++] = pCtx->stChannels[nChn].nVideoSeqNum & 0xFF;
                    pkt[nPktOff++] = (ts >> 24) & 0xFF;
                    pkt[nPktOff++] = (ts >> 16) & 0xFF;
                    pkt[nPktOff++] = (ts >> 8) & 0xFF;
                    pkt[nPktOff++] = ts & 0xFF;
                    pkt[nPktOff++] = 0x00;
                    pkt[nPktOff++] = 0x00;
                    pkt[nPktOff++] = 0x00;
                    pkt[nPktOff++] = 0x01;

                    pCtx->stChannels[nChn].nVideoSeqNum++;

                    if (nLen0 > nNaluOff) {
                        uint32_t nCopy = nLen0 - nNaluOff;
                        memcpy(pkt + nPktOff, pBuf0 + nNaluOff, nCopy);
                        nPktOff += nCopy;
                    }
                    if (nLen1 > 0) {
                        memcpy(pkt + nPktOff, pBuf1, nLen1);
                        nPktOff += nLen1;
                    }

                    if (sendto(nUdpSock, pkt, nPktOff, MSG_NOSIGNAL,
                               (struct sockaddr *)&pClient->stVideoTransport.stUdpAddr,
                               sizeof(pClient->stVideoTransport.stUdpAddr)) < 0) {
                        printf("RTSP: send video udp failed, close client fd=%d\n", pClient->nFd);
                        RTSP_CloseClientSockets(pClient);
                        continue;
                    }
                } else {
                    uint32_t nFragLen, nOffset, nPayloadStart;
                    uint16_t nSeq = pCtx->stChannels[nChn].nVideoSeqNum;

                    if (bIsH265) {
                        nFragLen = nNaluLen - 2;
                        nPayloadStart = nStartCodeLen + 2;
                    } else {
                        nFragLen = nNaluLen - 1;
                        nPayloadStart = nStartCodeLen + 1;
                    }

                    nOffset = 0;
                    while (nOffset < nFragLen) {
                        uint8_t pkt[1600];
                        uint32_t nPktOff = 0;
                        uint32_t nChunkSize = nFragLen - nOffset;
                        uint8_t bIsFirst;
                        uint8_t bIsLast;
                        uint8_t fu_indicator, fu_header;
                        uint32_t nChunkOff;
                        uint32_t nPart0 = 0;
                        uint32_t nPart1 = 0;

                        if (nChunkSize > MAX_RTP_PAYLOAD - 3) {
                            nChunkSize = MAX_RTP_PAYLOAD - 3;
                        }

                        bIsFirst = (nOffset == 0);
                        bIsLast = (nOffset + nChunkSize >= nFragLen);

                        if (bIsH265) {
                            fu_indicator = (nFirstByte & 0x81) | (49 << 1);
                            fu_header = (bIsFirst ? 0x80 : 0) | (bIsLast ? 0x40 : 0) | nNaluType;
                        } else {
                            fu_indicator = nNri | 28;
                            fu_header = (bIsFirst ? 0x80 : 0) | (bIsLast ? 0x40 : 0) | (nNaluType & 0x1F);
                        }

                        pkt[nPktOff++] = 0x80;
                        pkt[nPktOff++] = (bIsLast ? 0x80 : 0x00) | nRtpPt;
                        pkt[nPktOff++] = (nSeq >> 8) & 0xFF;
                        pkt[nPktOff++] = nSeq & 0xFF;
                        pkt[nPktOff++] = (ts >> 24) & 0xFF;
                        pkt[nPktOff++] = (ts >> 16) & 0xFF;
                        pkt[nPktOff++] = (ts >> 8) & 0xFF;
                        pkt[nPktOff++] = ts & 0xFF;
                        pkt[nPktOff++] = 0x00;
                        pkt[nPktOff++] = 0x00;
                        pkt[nPktOff++] = 0x00;
                        pkt[nPktOff++] = 0x01;
                        nSeq++;

                        if (bIsH265) {
                            pkt[nPktOff++] = (nFirstByte & 0x81) | (49 << 1);
                            pkt[nPktOff++] = GET_BYTE(nStartCodeLen + 1);
                            pkt[nPktOff++] = fu_header;
                        } else {
                            pkt[nPktOff++] = fu_indicator;
                            pkt[nPktOff++] = fu_header;
                        }

                        nChunkOff = nPayloadStart + nOffset;
                        if (nChunkOff < nLen0) {
                            uint32_t nAvail = nLen0 - nChunkOff;
                            nPart0 = (nAvail < nChunkSize) ? nAvail : nChunkSize;
                            nPart1 = nChunkSize - nPart0;
                        } else {
                            nPart1 = nChunkSize;
                        }

                        if (nPart0 > 0) {
                            memcpy(pkt + nPktOff, pBuf0 + nChunkOff, nPart0);
                            nPktOff += nPart0;
                        }
                        if (nPart1 > 0) {
                            uint32_t nBuf1Off = nChunkOff + nPart0 - nLen0;
                            memcpy(pkt + nPktOff, pBuf1 + nBuf1Off, nPart1);
                            nPktOff += nPart1;
                        }

                        if (sendto(nUdpSock, pkt, nPktOff, MSG_NOSIGNAL,
                                   (struct sockaddr *)&pClient->stVideoTransport.stUdpAddr,
                                   sizeof(pClient->stVideoTransport.stUdpAddr)) < 0) {
                            printf("RTSP: send video udp frag failed, close client fd=%d\n", pClient->nFd);
                            RTSP_CloseClientSockets(pClient);
                            break;
                        }

                        nOffset += nChunkSize;
                    }

                    pCtx->stChannels[nChn].nVideoSeqNum = nSeq;
                }
            }
        }
    }

    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hMutex));
    return 0;

    #undef GET_BYTE
}

/* Actual audio sending logic (called by send thread)
 * Supports two discontinuous data buffers (from ring fifo wrap-around)
 */
static int32_t RTSP_DoSendAudio(RTSP_CTX_T *pCtx, uint8_t nChn,
                                const uint8_t* pBuf0, uint32_t nLen0,
                                const uint8_t* pBuf1, uint32_t nLen1,
                                uint64_t nPts) {
    if (nChn >= RTSP_MAX_CHN_NUM) {
        return -1;
    }

    /* Get audio codec type from channel attribute */
    RTSP_PAYLOAD_TYPE_E eAudioPt = pCtx->stChannels[nChn].stAttr.stAudioAttr.ePt;
    uint8_t nRtpPt;

    switch (eAudioPt) {
        case RTSP_PT_G711U:
            nRtpPt = RTP_PT_G711U;
            break;
        case RTSP_PT_AAC:
            nRtpPt = RTP_PT_AAC;
            break;
        case RTSP_PT_G726:
            nRtpPt = RTP_PT_G726;
            break;
        case RTSP_PT_G711A:
        default:
            nRtpPt = RTP_PT_G711A;
            break;
    }

    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_lock(&pCtx->hMutex));

    for (int32_t i = 0; i < RTSP_MAX_CLIENTS; i++) {
        RTSP_CLIENT_T *pClient = &pCtx->stClients[i];

        if (pClient->nFd >= 0 && pClient->bPlaying && pClient->nChn == nChn && pClient->bAudioSetup) {
            uint32_t nSampleRate = pCtx->stChannels[nChn].stAttr.stAudioAttr.nSampleRate;
            uint32_t ts;
            uint64_t nBasePts;
            uint64_t nTs64;

            if (nSampleRate == 0) nSampleRate = AUDIO_CLOCK_RATE;

            nBasePts = pCtx->stChannels[nChn].nAudioPts;
            if (nBasePts == 0 || nPts < nBasePts) {
                nBasePts = nPts;
                pCtx->stChannels[nChn].nAudioPts = nBasePts;
                pCtx->stChannels[nChn].nAudioLastTs = 0;
            }

            nTs64 = ((nPts - nBasePts) * nSampleRate) / 1000000;
            if (nTs64 < pCtx->stChannels[nChn].nAudioLastTs) {
                nTs64 = pCtx->stChannels[nChn].nAudioLastTs;
            } else {
                pCtx->stChannels[nChn].nAudioLastTs = nTs64;
            }

            ts = (uint32_t)nTs64;

            if (pClient->stAudioTransport.bTcp) {
                uint8_t rtp_header[12];
                rtp_header[0] = 0x80;
                rtp_header[1] = nRtpPt;
                rtp_header[2] = (pCtx->stChannels[nChn].nAudioSeqNum >> 8) & 0xFF;
                rtp_header[3] = pCtx->stChannels[nChn].nAudioSeqNum & 0xFF;
                rtp_header[4] = (ts >> 24) & 0xFF;
                rtp_header[5] = (ts >> 16) & 0xFF;
                rtp_header[6] = (ts >> 8) & 0xFF;
                rtp_header[7] = ts & 0xFF;
                rtp_header[8] = 0x00;
                rtp_header[9] = 0x00;
                rtp_header[10] = 0x00;
                rtp_header[11] = 0x02;

                pCtx->stChannels[nChn].nAudioSeqNum++;

                uint32_t nTotalLen = nLen0 + nLen1;
                uint16_t pkt_len = (uint16_t)(sizeof(rtp_header) + nTotalLen);
                uint8_t frame_header[4];
                frame_header[0] = '$';
                frame_header[1] = pClient->stAudioTransport.nRtpChannel;
                frame_header[2] = (pkt_len >> 8) & 0xFF;
                frame_header[3] = pkt_len & 0xFF;

                {
                    const uint8_t *segs[4];
                    uint32_t lens[4];
                    uint32_t nSegCnt = 0;

                    segs[nSegCnt] = frame_header;
                    lens[nSegCnt++] = sizeof(frame_header);
                    segs[nSegCnt] = rtp_header;
                    lens[nSegCnt++] = sizeof(rtp_header);
                    if (nLen0 > 0) {
                        segs[nSegCnt] = pBuf0;
                        lens[nSegCnt++] = nLen0;
                    }
                    if (nLen1 > 0) {
                        segs[nSegCnt] = pBuf1;
                        lens[nSegCnt++] = nLen1;
                    }

                    if (RTSP_SendVector(pCtx, pClient, segs, lens, nSegCnt) != 0) {
                        printf("RTSP: send audio header failed, close client fd=%d\n", pClient->nFd);
                        RTSP_CloseClientSockets(pClient);
                        continue;
                    }
                }
            } else if (pClient->stAudioTransport.nUdpSock >= 0) {
                uint8_t pkt[2048];
                uint32_t nPktOff = 0;
                uint32_t nTotalLen = nLen0 + nLen1;

                pkt[nPktOff++] = 0x80;
                pkt[nPktOff++] = nRtpPt;
                pkt[nPktOff++] = (pCtx->stChannels[nChn].nAudioSeqNum >> 8) & 0xFF;
                pkt[nPktOff++] = pCtx->stChannels[nChn].nAudioSeqNum & 0xFF;
                pkt[nPktOff++] = (ts >> 24) & 0xFF;
                pkt[nPktOff++] = (ts >> 16) & 0xFF;
                pkt[nPktOff++] = (ts >> 8) & 0xFF;
                pkt[nPktOff++] = ts & 0xFF;
                pkt[nPktOff++] = 0x00;
                pkt[nPktOff++] = 0x00;
                pkt[nPktOff++] = 0x00;
                pkt[nPktOff++] = 0x02;

                pCtx->stChannels[nChn].nAudioSeqNum++;

                if (nTotalLen > sizeof(pkt) - nPktOff) {
                    printf("RTSP: audio udp packet too large, drop\n");
                    continue;
                }

                if (nLen0 > 0) {
                    memcpy(pkt + nPktOff, pBuf0, nLen0);
                    nPktOff += nLen0;
                }
                if (nLen1 > 0) {
                    memcpy(pkt + nPktOff, pBuf1, nLen1);
                    nPktOff += nLen1;
                }

                if (sendto(pClient->stAudioTransport.nUdpSock, pkt, nPktOff, MSG_NOSIGNAL,
                           (struct sockaddr *)&pClient->stAudioTransport.stUdpAddr,
                           sizeof(pClient->stAudioTransport.stUdpAddr)) < 0) {
                    printf("RTSP: send audio udp failed, close client fd=%d\n", pClient->nFd);
                    RTSP_CloseClientSockets(pClient);
                    continue;
                }
            }
        }
    }

    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hMutex));

    return 0;
}

/* Video send thread */
static void *RTSP_VideoSendThread(void *pArg) {
    RTSP_CTX_T *pCtx = (RTSP_CTX_T *)pArg;
    RINGFIFO_ELEMENT_T stData;

    while (pCtx->bVideoSendRunning) {
        RTSP_PTHREAD_RET_OR_NULL(pthread_mutex_lock(&pCtx->hVideoMutex));

        /* Wait for data or stop signal */
        while (pCtx->bVideoSendRunning && RINGFIFO_Size(pCtx->hVideoFifo) == 0) {
            RTSP_PTHREAD_WAIT_OR_NULL(&pCtx->hVideoCond, &pCtx->hVideoMutex);
        }

        if (!pCtx->bVideoSendRunning) {
            RTSP_PTHREAD_RET_OR_NULL(pthread_mutex_unlock(&pCtx->hVideoMutex));
            break;
        }

        /* Get data from FIFO (returns 0 on success) */
        if (RINGFIFO_Get(pCtx->hVideoFifo, &stData) == 0) {
            /* Channel number is stored in first byte of data[0] */
            uint8_t nChn = ((uint8_t*)stData.data[0].buf)[0];

            /* Video data format: [chn(1 byte)][video data...]
             * data[0] contains: [chn][video part1]
             * data[1] contains: [video part2] (if ring wraps)
             * Skip channel byte and pass both segments to send function
             */
            uint32_t nTotalLen = stData.data[0].len + stData.data[1].len;
            if (nTotalLen > 1) {
                /* First segment: skip channel byte */
                const uint8_t *pBuf0 = ((uint8_t*)stData.data[0].buf) + 1;
                uint32_t nLen0 = stData.data[0].len - 1;

                /* Second segment: as-is (may be 0 length) */
                const uint8_t *pBuf1 = (uint8_t*)stData.data[1].buf;
                uint32_t nLen1 = stData.data[1].len;

                /* Send video data directly without memory copy */
                RTSP_DoSendVideo(pCtx, nChn, pBuf0, nLen0, pBuf1, nLen1,
                                 stData.nPts, stData.bIFrame);
            }

            /* Free FIFO element */
            RINGFIFO_Free(pCtx->hVideoFifo, &stData, 0);
        }

        /* Pop from FIFO */
        RINGFIFO_Pop(pCtx->hVideoFifo, 0);

        RTSP_PTHREAD_RET_OR_NULL(pthread_mutex_unlock(&pCtx->hVideoMutex));
    }

    return NULL;
}

/* Audio send thread */
static void *RTSP_AudioSendThread(void *pArg) {
    RTSP_CTX_T *pCtx = (RTSP_CTX_T *)pArg;
    RINGFIFO_ELEMENT_T stData;

    while (pCtx->bAudioSendRunning) {
        RTSP_PTHREAD_RET_OR_NULL(pthread_mutex_lock(&pCtx->hAudioMutex));

        /* Wait for data or stop signal */
        while (pCtx->bAudioSendRunning && RINGFIFO_Size(pCtx->hAudioFifo) == 0) {
            RTSP_PTHREAD_WAIT_OR_NULL(&pCtx->hAudioCond, &pCtx->hAudioMutex);
        }

        if (!pCtx->bAudioSendRunning) {
            RTSP_PTHREAD_RET_OR_NULL(pthread_mutex_unlock(&pCtx->hAudioMutex));
            break;
        }

        /* Get data from FIFO (returns 0 on success) */
        if (RINGFIFO_Get(pCtx->hAudioFifo, &stData) == 0) {
            /* Channel number is stored in first byte of data[0] */
            uint8_t nChn = ((uint8_t*)stData.data[0].buf)[0];

            /* Audio data format: [chn(1 byte)][audio data...]
             * Skip channel byte and pass both segments to send function
             */
            uint32_t nTotalLen = stData.data[0].len + stData.data[1].len;
            if (nTotalLen > 1) {
                /* First segment: skip channel byte */
                const uint8_t *pBuf0 = ((uint8_t*)stData.data[0].buf) + 1;
                uint32_t nLen0 = stData.data[0].len - 1;

                /* Second segment: as-is (may be 0 length) */
                const uint8_t *pBuf1 = (uint8_t*)stData.data[1].buf;
                uint32_t nLen1 = stData.data[1].len;

                /* Send audio data directly without memory copy */
                RTSP_DoSendAudio(pCtx, nChn, pBuf0, nLen0, pBuf1, nLen1, stData.nPts);
            }

            /* Free FIFO element */
            RINGFIFO_Free(pCtx->hAudioFifo, &stData, 0);
        }

        /* Pop from FIFO */
        RINGFIFO_Pop(pCtx->hAudioFifo, 0);

        RTSP_PTHREAD_RET_OR_NULL(pthread_mutex_unlock(&pCtx->hAudioMutex));
    }

    return NULL;
}

int32_t RTSP_SERVER_SendVideo(RTSP_SERVER_HANDLE pHandle, uint8_t nChn, const uint8_t* pBuf, uint32_t nLen, uint64_t nPts, uint8_t bIFrame) {
    if (NULL == pHandle || NULL == pBuf || nLen == 0 || nChn >= RTSP_MAX_CHN_NUM) {
        return -1;
    }

    RTSP_CTX_T *pCtx = (RTSP_CTX_T *)pHandle;

    /* Put data into video FIFO */
    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_lock(&pCtx->hVideoMutex));

    if (pCtx->hVideoFifo == NULL) {
        RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hVideoMutex));
        return -1;
    }

    /* Store channel number as header */
    uint8_t nChnData = nChn;
    int32_t nRet = RINGFIFO_Put(pCtx->hVideoFifo, pBuf, nLen, nPts, bIFrame, &nChnData, sizeof(uint8_t));

    if (nRet == 0) {  /* RINGFIFO_Put returns 0 on success */
        /* Signal send thread */
        RTSP_PTHREAD_RET_OR_FAIL(pthread_cond_signal(&pCtx->hVideoCond));
    }

    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hVideoMutex));

    return (nRet == 0) ? 0 : -1;
}

int32_t RTSP_SERVER_SendAudio(RTSP_SERVER_HANDLE pHandle, uint8_t nChn, const uint8_t* pBuf, uint32_t nLen, uint64_t nPts) {
    if (NULL == pHandle || NULL == pBuf || nLen == 0 || nChn >= RTSP_MAX_CHN_NUM) {
        return -1;
    }

    RTSP_CTX_T *pCtx = (RTSP_CTX_T *)pHandle;

    /* Put data into audio FIFO */
    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_lock(&pCtx->hAudioMutex));

    if (pCtx->hAudioFifo == NULL) {
        RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hAudioMutex));
        return -1;
    }

    /* Store channel number as header */
    uint8_t nChnData = nChn;
    int32_t nRet = RINGFIFO_Put(pCtx->hAudioFifo, pBuf, nLen, nPts, 0, &nChnData, sizeof(uint8_t));

    if (nRet == 0) {  /* RINGFIFO_Put returns 0 on success */
        /* Signal send thread */
        RTSP_PTHREAD_RET_OR_FAIL(pthread_cond_signal(&pCtx->hAudioCond));
    }

    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hAudioMutex));

    return (nRet == 0) ? 0 : -1;
}

int32_t RTSP_SERVER_GetIP(char* pIPAddr, uint32_t nLen) {
    if (NULL == pIPAddr || nLen < 16) {
        return -1;
    }

    struct ifaddrs *ifaddr, *ifa;

    if (getifaddrs(&ifaddr) < 0) {
        return -1;
    }

    for (ifa = ifaddr; ifa != NULL; ifa = ifa->ifa_next) {
        if (ifa->ifa_addr == NULL) continue;

        /* Skip loopback */
        if ((ifa->ifa_flags & IFF_LOOPBACK) != 0) continue;

        if (ifa->ifa_addr->sa_family == AF_INET) {
            struct sockaddr_in *addr = (struct sockaddr_in *)ifa->ifa_addr;
            const char *ip = inet_ntoa(addr->sin_addr);
            strncpy(pIPAddr, ip, nLen - 1);
            pIPAddr[nLen - 1] = '\0';
            freeifaddrs(ifaddr);
            return 0;
        }
    }

    freeifaddrs(ifaddr);
    return -1;
}

/* Server thread */
static void *RTSP_ServerThread(void *pArg) {
    RTSP_CTX_T *pCtx = (RTSP_CTX_T *)pArg;

    fd_set read_fds;
    struct timeval tv;
    int32_t nMaxFd;

    while (pCtx->bRunning) {
        FD_ZERO(&read_fds);
        FD_SET(pCtx->nServerSock, &read_fds);
        nMaxFd = pCtx->nServerSock;

        /* Add client sockets */
        RTSP_PTHREAD_RET_OR_NULL(pthread_mutex_lock(&pCtx->hMutex));
        for (int32_t i = 0; i < RTSP_MAX_CLIENTS; i++) {
            if (pCtx->stClients[i].nFd >= 0) {
                FD_SET(pCtx->stClients[i].nFd, &read_fds);
                if (pCtx->stClients[i].nFd > nMaxFd) {
                    nMaxFd = pCtx->stClients[i].nFd;
                }
            }
            if (pCtx->stClients[i].nHttpPostFd >= 0 && pCtx->stClients[i].nHttpPostFd != pCtx->stClients[i].nFd) {
                FD_SET(pCtx->stClients[i].nHttpPostFd, &read_fds);
                if (pCtx->stClients[i].nHttpPostFd > nMaxFd) {
                    nMaxFd = pCtx->stClients[i].nHttpPostFd;
                }
            }
        }
        RTSP_PTHREAD_RET_OR_NULL(pthread_mutex_unlock(&pCtx->hMutex));

        tv.tv_sec = 1;
        tv.tv_usec = 0;

        int32_t nRet = select(nMaxFd + 1, &read_fds, NULL, NULL, &tv);

        if (nRet < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (nRet == 0) continue;

        /* Accept new connection */
        if (FD_ISSET(pCtx->nServerSock, &read_fds)) {
            struct sockaddr_in client_addr;
            socklen_t addr_len = sizeof(client_addr);
            int32_t nClientFd = accept(pCtx->nServerSock, (struct sockaddr *)&client_addr, &addr_len);

            if (nClientFd >= 0) {
                RTSP_PTHREAD_RET_OR_NULL(pthread_mutex_lock(&pCtx->hMutex));
                /* Find free slot */
                int32_t nSlot = -1;
                for (int32_t i = 0; i < RTSP_MAX_CLIENTS; i++) {
                    if (pCtx->stClients[i].nFd < 0) {
                        nSlot = i;
                        break;
                    }
                }

                if (nSlot >= 0) {
                    pCtx->stClients[nSlot].nFd = nClientFd;
                    pCtx->stClients[nSlot].nHttpGetFd = -1;
                    pCtx->stClients[nSlot].nHttpPostFd = -1;
                    pCtx->stClients[nSlot].stVideoTransport.nUdpSock = -1;
                    pCtx->stClients[nSlot].stAudioTransport.nUdpSock = -1;
                    pCtx->stClients[nSlot].nSessionId = 0;
                    pCtx->stClients[nSlot].bPlaying = 0;
                    pCtx->stClients[nSlot].bVideoSetup = 0;
                    pCtx->stClients[nSlot].bAudioSetup = 0;
                    pCtx->stClients[nSlot].bHttpTunnelGet = 0;
                    pCtx->stClients[nSlot].bHttpTunnelPost = 0;
                    pCtx->stClients[nSlot].szHttpSessionCookie[0] = '\0';
                    printf("RTSP: Client %d connected from %s\n", nSlot, inet_ntoa(client_addr.sin_addr));
                } else {
                    close(nClientFd);
                    printf("RTSP: Max clients reached, rejecting connection\n");
                }
                RTSP_PTHREAD_RET_OR_NULL(pthread_mutex_unlock(&pCtx->hMutex));
            }
        }

        /* Snapshot ready fds under lock, then process I/O without holding lock. */
        int32_t readyIdx[RTSP_MAX_CLIENTS];
        int32_t readyFd[RTSP_MAX_CLIENTS];
        int32_t readyCnt = 0;
        int32_t readyPostIdx[RTSP_MAX_CLIENTS];
        int32_t readyPostFd[RTSP_MAX_CLIENTS];
        int32_t readyPostCnt = 0;

        RTSP_PTHREAD_RET_OR_NULL(pthread_mutex_lock(&pCtx->hMutex));
        for (int32_t i = 0; i < RTSP_MAX_CLIENTS; i++) {
            if (pCtx->stClients[i].nFd >= 0 && FD_ISSET(pCtx->stClients[i].nFd, &read_fds) && readyCnt < RTSP_MAX_CLIENTS) {
                readyIdx[readyCnt] = i;
                readyFd[readyCnt] = pCtx->stClients[i].nFd;
                readyCnt++;
            }

            if (pCtx->stClients[i].nHttpPostFd >= 0 && pCtx->stClients[i].nHttpPostFd != pCtx->stClients[i].nFd &&
                FD_ISSET(pCtx->stClients[i].nHttpPostFd, &read_fds) && readyPostCnt < RTSP_MAX_CLIENTS) {
                readyPostIdx[readyPostCnt] = i;
                readyPostFd[readyPostCnt] = pCtx->stClients[i].nHttpPostFd;
                readyPostCnt++;
            }
        }
        RTSP_PTHREAD_RET_OR_NULL(pthread_mutex_unlock(&pCtx->hMutex));

        for (int32_t k = 0; k < readyCnt; k++) {
            int32_t i = readyIdx[k];
            int32_t fd = readyFd[k];

            RTSP_PTHREAD_RET_OR_NULL(pthread_mutex_lock(&pCtx->hMutex));
            uint8_t bValid = (pCtx->stClients[i].nFd == fd);
            RTSP_PTHREAD_RET_OR_NULL(pthread_mutex_unlock(&pCtx->hMutex));

            if (!bValid) {
                continue;
            }

            if (RTSP_HandleClient(pCtx, fd, &pCtx->stClients[i]) < 0) {
                RTSP_PTHREAD_RET_OR_NULL(pthread_mutex_lock(&pCtx->hMutex));
                if (pCtx->stClients[i].nFd == fd) {
                    printf("RTSP: Client %d disconnected\n", i);
                    RTSP_CloseClientSockets(&pCtx->stClients[i]);
                }
                RTSP_PTHREAD_RET_OR_NULL(pthread_mutex_unlock(&pCtx->hMutex));
            }
        }

        for (int32_t k = 0; k < readyPostCnt; k++) {
            int32_t i = readyPostIdx[k];
            int32_t fd = readyPostFd[k];

            RTSP_PTHREAD_RET_OR_NULL(pthread_mutex_lock(&pCtx->hMutex));
            uint8_t bValid = (pCtx->stClients[i].nHttpPostFd == fd && pCtx->stClients[i].nHttpPostFd != pCtx->stClients[i].nFd);
            RTSP_PTHREAD_RET_OR_NULL(pthread_mutex_unlock(&pCtx->hMutex));

            if (!bValid) {
                continue;
            }

            if (RTSP_HandleClient(pCtx, fd, &pCtx->stClients[i]) < 0) {
                RTSP_PTHREAD_RET_OR_NULL(pthread_mutex_lock(&pCtx->hMutex));
                if (pCtx->stClients[i].nHttpPostFd == fd) {
                    printf("RTSP: Client %d HTTP POST disconnected\n", i);
                    close(pCtx->stClients[i].nHttpPostFd);
                    pCtx->stClients[i].nHttpPostFd = -1;
                    pCtx->stClients[i].bHttpTunnelPost = 0;
                }
                RTSP_PTHREAD_RET_OR_NULL(pthread_mutex_unlock(&pCtx->hMutex));
            }
        }
    }

    return NULL;
}

/* Handle RTSP client request */
static int32_t RTSP_HandleClient(RTSP_CTX_T *pCtx, int32_t nFd, RTSP_CLIENT_T *pClient) {
    char buf[4096];
    int32_t nRet = (int32_t)recv(nFd, buf, sizeof(buf) - 1, 0);

    if (nRet <= 0) {
        return -1;
    }

    buf[nRet] = '\0';

    if (strncmp(buf, "GET ", 4) == 0) {
        char cookie[RTSP_HTTP_COOKIE_LEN] = {0};
        RTSP_CopyHeaderToken(buf, "x-sessioncookie:", cookie, sizeof(cookie));

        if (cookie[0] == '\0') {
            snprintf(cookie, sizeof(cookie), "fd-%d", nFd);
        }

        RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_lock(&pCtx->hMutex));
        pClient->bHttpTunnelGet = 1;
        pClient->bHttpTunnelPost = 0;
        pClient->nHttpGetFd = nFd;
        pClient->nFd = nFd;
        strncpy(pClient->szHttpSessionCookie, cookie, sizeof(pClient->szHttpSessionCookie) - 1);
        pClient->szHttpSessionCookie[sizeof(pClient->szHttpSessionCookie) - 1] = '\0';
        RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hMutex));

        {
            char resp[512];
            int32_t len = snprintf(resp, sizeof(resp),
                "HTTP/1.0 200 OK\r\n"
                "Connection: close\r\n"
                "Cache-Control: no-store\r\n"
                "Pragma: no-cache\r\n"
                "Content-Type: application/x-rtsp-tunnelled\r\n"
                "\r\n");
            if (len <= 0 || RTSP_SendAll(nFd, (const uint8_t *)resp, (size_t)len) != 0) {
                return -1;
            }
        }

        printf("RTSP: HTTP GET tunnel established, cookie=%s\n", cookie);
        return 0;
    }

    if (strncmp(buf, "POST ", 5) == 0) {
        char cookie[RTSP_HTTP_COOKIE_LEN] = {0};
        char *pContentLen = RTSP_FindHeaderValue(buf, "Content-Length:");
        char *pBody = strstr(buf, "\r\n\r\n");
        uint32_t nContentLen = 0;

        RTSP_CopyHeaderToken(buf, "x-sessioncookie:", cookie, sizeof(cookie));

        if (cookie[0] == '\0') {
            printf("RTSP: HTTP POST missing x-sessioncookie\n");
            return -1;
        }

        uint8_t bHasGetClient = 0;
        RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_lock(&pCtx->hMutex));
        pClient->bHttpTunnelPost = 1;
        pClient->nHttpPostFd = nFd;
        strncpy(pClient->szHttpSessionCookie, cookie, sizeof(pClient->szHttpSessionCookie) - 1);
        pClient->szHttpSessionCookie[sizeof(pClient->szHttpSessionCookie) - 1] = '\0';
        bHasGetClient = (RTSP_FindHttpGetClientByCookie(pCtx, cookie) != NULL);
        RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hMutex));

        if (!bHasGetClient) {
            printf("RTSP: HTTP POST waiting GET tunnel, cookie=%s\n", cookie);
            return 0;
        }

        if (!pBody) {
            return 0;
        }

        pBody += 4;
        if (pContentLen) {
            if (!RTSP_ParseU32(pContentLen, &nContentLen)) {
                return 0;
            }
        }

        if (nContentLen > 0) {
            uint32_t nBodyLen = (uint32_t)(nRet - (pBody - buf));
            if (nBodyLen < nContentLen) {
                return 0;
            }
        }

        if (*pBody != '\0') {
            uint8_t decoded[4096];
            size_t nDecodedLen = 0;
            size_t nDecodeLen = nContentLen > 0 ? nContentLen : strlen(pBody);
            if (RTSP_Base64Decode(pBody, nDecodeLen, decoded, sizeof(decoded) - 1, &nDecodedLen) != 0 || nDecodedLen == 0) {
                return 0;
            }
            if (nDecodedLen >= sizeof(buf)) {
                nDecodedLen = sizeof(buf) - 1;
            }
            memcpy(buf, decoded, nDecodedLen);
            buf[nDecodedLen] = '\0';
            nRet = (int32_t)nDecodedLen;
        } else {
            return 0;
        }
    }

    /* Standard RTSP-over-HTTP sends continuous base64 data on POST socket
     * after the initial HTTP POST header. Decode it before RTSP parsing.
     */
    {
        uint8_t bHttpPostStream = 0;
        RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_lock(&pCtx->hMutex));
        bHttpPostStream = (pClient->bHttpTunnelPost && pClient->nHttpPostFd == nFd);
        RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hMutex));

        if (bHttpPostStream && strncmp(buf, "POST ", 5) != 0) {
            uint8_t decoded[4096];
            size_t nDecodedLen = 0;

            if (RTSP_Base64Decode(buf, (size_t)nRet, decoded, sizeof(decoded) - 1, &nDecodedLen) != 0) {
                return 0;
            }

            if (nDecodedLen == 0) {
                return 0;
            }

            if (nDecodedLen >= sizeof(buf)) {
                nDecodedLen = sizeof(buf) - 1;
            }

            memcpy(buf, decoded, nDecodedLen);
            buf[nDecodedLen] = '\0';
            nRet = (int32_t)nDecodedLen;
        }
    }

    /* Check if this is RTP/RTCP interleaved data (starts with '$') */
    if (buf[0] == '$') {
        /* Parse interleaved packet: $ + channel(1) + length(2) + data */
        if (nRet >= 4) {
            uint8_t nChannel = (uint8_t)buf[1];
            uint16_t nPktLen = ((uint8_t)buf[2] << 8) | (uint8_t)buf[3];
            (void)nChannel;
            (void)nPktLen;
        }
        return 0;  /* Continue processing */
    }

    /* Check if this is RTCP data (starts with 0x80-0x83 for V=2) */
    if ((buf[0] & 0xC0) == 0x80) {
        /* RTCP packet, skip it */
        return 0;
    }

    /* Parse request */
    char method[32] = {0};
    uint32_t cseq = 0;
    char *pTransport = NULL;

    if (RTSP_ParseRequestMethod(buf, method, sizeof(method)) != 0) {
        strncpy(method, "UNKNOWN", sizeof(method) - 1);
    }

    if (strcmp(method, "OPTIONS") != 0 && strcmp(method, "DESCRIBE") != 0 &&
        strcmp(method, "SETUP") != 0 && strcmp(method, "PLAY") != 0 &&
        strcmp(method, "TEARDOWN") != 0) {
        strncpy(method, "UNKNOWN", sizeof(method) - 1);
    }

    /* Extract CSeq */
    char *pCSeq = RTSP_FindHeaderValue(buf, "CSeq:");
    if (pCSeq) {
        (void)RTSP_ParseU32(pCSeq, &cseq);
    }

    /* Extract Transport */
    pTransport = RTSP_FindHeaderValue(buf, "Transport:");

    printf("RTSP: %s CSeq=%u\n", method, cseq);

    /* Handle methods */
    if (strcmp(method, "OPTIONS") == 0) {
        char resp[512];
        RTSP_SEND_FMT_OR_FAIL(pCtx, pClient, resp, "RTSP/1.0 200 OK\r\nCSeq: %u\r\nPublic: OPTIONS, DESCRIBE, SETUP, TEARDOWN, PLAY\r\n\r\n", cseq);
    }
    else if (strcmp(method, "DESCRIBE") == 0) {
        /* Parse requested stream from URL */
        uint32_t nReqChn = 0;
        char *pStream = strstr(buf, g_szRtspStreamPrefix);
        if (pStream) {
            nReqChn = (uint32_t)atoi(pStream + strlen(g_szRtspStreamPrefix));
        }
        if (nReqChn >= RTSP_MAX_CHN_NUM) nReqChn = 0;

        /* Build SDP */
        char sdp[2048];
        int32_t sdp_len = 0;

        /* Get IP for SDP */
        char szIP[64] = {0};
        RTSP_SERVER_GetIP(szIP, sizeof(szIP));

        sdp_len += snprintf(sdp + sdp_len, (size_t)(sizeof(sdp) - sdp_len),
            "v=0\r\n"
            "o=- %u %u IN IP4 %s\r\n"
            "s=Live Stream\r\n"
            "c=IN IP4 %s\r\n"
            "t=0 0\r\n",
            (uint32_t)time(NULL), (uint32_t)time(NULL), szIP, szIP);

        /* Only include the requested channel in SDP */
        if (pCtx->stChannels[nReqChn].eState >= CHN_STATE_READY) {
            RTSP_SESS_ATTR_T *pAttr = &pCtx->stChannels[nReqChn].stAttr;

            if (pAttr->stVideoAttr.bEnable) {
                uint8_t pt = RTP_PT_H264;
                const char *codec = "H264";
                if (pAttr->stVideoAttr.ePt == RTSP_PT_H265) {
                    pt = RTP_PT_H265;
                    codec = "H265";
                } else if (pAttr->stVideoAttr.ePt == RTSP_PT_MJPEG) {
                    pt = RTP_PT_JPEG;
                    codec = "JPEG";
                }
                /* Use track0 for video (relative URL) */
                sdp_len += snprintf(sdp + sdp_len, (size_t)(sizeof(sdp) - sdp_len),
                    "m=video 0 RTP/AVP %u\r\n"
                    "a=control:track0\r\n"
                    "a=rtpmap:%u %s/90000\r\n",
                    pt, pt, codec);

                if (pAttr->stVideoAttr.ePt == RTSP_PT_H264) {
                    sdp_len += snprintf(sdp + sdp_len, (size_t)(sizeof(sdp) - sdp_len),
                        "a=fmtp:%u packetization-mode=1\r\n", pt);
                }
            }

            if (pAttr->stAudioAttr.bEnable) {
                uint8_t pt = RTP_PT_G711A;
                const char *codec = "PCMA";
                if (pAttr->stAudioAttr.ePt == RTSP_PT_G711U) {
                    pt = RTP_PT_G711U;
                    codec = "PCMU";
                } else if (pAttr->stAudioAttr.ePt == RTSP_PT_G726) {
                    pt = RTP_PT_G726;
                    codec = "G726";
                } else if (pAttr->stAudioAttr.ePt == RTSP_PT_AAC) {
                    pt = RTP_PT_AAC;
                    codec = "AAC";
                }
                uint32_t sample_rate = pAttr->stAudioAttr.nSampleRate;
                if (sample_rate == 0) {
                    sample_rate = AUDIO_CLOCK_RATE;
                }
                /* Use track1 for audio (relative URL) */
                sdp_len += snprintf(sdp + sdp_len, (size_t)(sizeof(sdp) - sdp_len),
                    "m=audio 0 RTP/AVP %u\r\n"
                    "a=control:track1\r\n"
                    "a=rtpmap:%u %s/%u/1\r\n",
                    pt, pt, codec, sample_rate);
            }
        }

        printf("RTSP: DESCRIBE %s%u, SDP len=%d\n", g_szRtspStreamPrefix, nReqChn, sdp_len);

        char resp[4096];
        RTSP_SEND_FMT_OR_FAIL(pCtx, pClient, resp, "RTSP/1.0 200 OK\r\nCSeq: %u\r\nContent-Type: application/sdp\r\nContent-Length: %d\r\n\r\n%s", cseq, sdp_len, sdp);
    }
    else if (strcmp(method, "SETUP") == 0) {
        /* Use existing session_id if already set, or create new one */
        uint32_t session_id = 0;
        uint32_t nChn = 0;

        RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_lock(&pCtx->hMutex));
        if (pClient->nSessionId == 0) {
            session_id = (uint32_t)rand();
            if (session_id == 0) session_id = 1;
            pClient->nSessionId = session_id;
        }
        session_id = pClient->nSessionId;

        /* Parse channel from URL - look for axstreamN */
        char *pStream = strstr(buf, g_szRtspStreamPrefix);
        if (pStream) {
            nChn = (uint32_t)atoi(pStream + strlen(g_szRtspStreamPrefix));
        }
        if (nChn >= RTSP_MAX_CHN_NUM) nChn = 0;
        pClient->nChn = nChn;

        /* Parse track ID: support both "track1" and "trackID=1" styles */
        uint32_t nTrackId = 0;
        char *pTrack = strstr(buf, "track");
        if (pTrack) {
            char *pDigit = pTrack + 5;
            if (strncmp(pDigit, "ID=", 3) == 0) {
                pDigit += 3;
            }
            nTrackId = (uint32_t)atoi(pDigit);
        }

        printf("RTSP: SETUP %s%u track%u\n", g_szRtspStreamPrefix, nChn, nTrackId);

        char resp[1024];
        uint8_t bInterleavedTcp = 0;
        uint8_t bInterleavedHttp = 0;
        if (pTransport) {
            if (strstr(pTransport, "TCP") || strstr(pTransport, "tcp")) {
                bInterleavedTcp = 1;
            } else if (strstr(pTransport, "HTTP") || strstr(pTransport, "http")) {
                bInterleavedHttp = 1;
            }
        }

        if (bInterleavedTcp || bInterleavedHttp) {
            /* TCP/HTTP interleaved */
            uint8_t rtp_ch = 0, rtcp_ch = 1;
            char *pInterleaved = pTransport ? strstr(pTransport, "interleaved=") : NULL;
            if (pInterleaved) {
                int32_t nParsed = sscanf(pInterleaved, "interleaved=%hhu-%hhu", &rtp_ch, &rtcp_ch);
                if (nParsed != 2) {
                    printf("RTSP: invalid interleaved transport, fallback to 0-1\n");
                    rtp_ch = 0;
                    rtcp_ch = 1;
                }
            }

            RTSP_SetupTrackTransport(pClient, nTrackId, 1, rtp_ch, rtcp_ch);
            RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hMutex));

            RTSP_SEND_FMT_OR_FAIL(pCtx, pClient, resp, "RTSP/1.0 200 OK\r\nCSeq: %u\r\nSession: %u;timeout=60\r\nTransport: RTP/AVP/%s;unicast;interleaved=%u-%u\r\n\r\n", cseq, session_id, bInterleavedHttp ? "HTTP" : "TCP", rtp_ch, rtcp_ch);
        } else {
            uint16_t nClientRtpPort = 0;
            uint16_t nClientRtcpPort = 0;
            uint16_t nServerRtpPort = 0;
            uint16_t nServerRtcpPort = 0;
            char *pClientPort = pTransport ? strstr(pTransport, "client_port=") : NULL;

            if (!pClientPort || sscanf(pClientPort, "client_port=%hu-%hu", &nClientRtpPort, &nClientRtcpPort) != 2) {
                RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hMutex));
                char errResp[256];
                RTSP_SEND_FMT_OR_FAIL(pCtx, pClient, errResp, "RTSP/1.0 461 Unsupported Transport\r\nCSeq: %u\r\n\r\n", cseq);
                return -1;
            }

            /* track0 = video, track1 = audio */
            if (nTrackId == 0) {
                if (RTSP_ConfigUdpTransport(nFd, &pClient->stVideoTransport, nClientRtpPort, &nServerRtpPort) != 0) {
                    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hMutex));
                    return -1;
                }
                nServerRtcpPort = nServerRtpPort + 1;
            } else {
                if (RTSP_ConfigUdpTransport(nFd, &pClient->stAudioTransport, nClientRtpPort, &nServerRtpPort) != 0) {
                    RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hMutex));
                    return -1;
                }
                nServerRtcpPort = nServerRtpPort + 1;
            }

            RTSP_SetupTrackTransport(pClient, nTrackId, 0, nClientRtpPort, nClientRtcpPort);
            RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hMutex));

            RTSP_SEND_FMT_OR_FAIL(pCtx, pClient, resp, "RTSP/1.0 200 OK\r\nCSeq: %u\r\nSession: %u;timeout=60\r\nTransport: RTP/AVP;unicast;client_port=%u-%u;server_port=%u-%u\r\n\r\n", cseq, session_id, nClientRtpPort, nClientRtcpPort, nServerRtpPort, nServerRtcpPort);
        }
    }
    else if (strcmp(method, "PLAY") == 0) {
        uint32_t session_id = 0;
        uint32_t nChn = 0;
        uint8_t bAudioSetup = 0;
        uint16_t nVideoSeq = 0;
        uint32_t nVideoTs = 0;
        uint16_t nAudioSeq = 0;
        uint32_t nAudioTs = 0;

        RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_lock(&pCtx->hMutex));
        pClient->bPlaying = 1;
        session_id = pClient->nSessionId;
        nChn = pClient->nChn;
        bAudioSetup = pClient->bAudioSetup;
        nVideoSeq = (uint16_t)pCtx->stChannels[nChn].nVideoSeqNum;
        nVideoTs = (uint32_t)pCtx->stChannels[nChn].nVideoLastTs;
        nAudioSeq = (uint16_t)pCtx->stChannels[nChn].nAudioSeqNum;
        nAudioTs = (uint32_t)pCtx->stChannels[nChn].nAudioLastTs;
        RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hMutex));

        /* Get IP for RTP-Info */
        char szIP[64] = {0};
        RTSP_SERVER_GetIP(szIP, sizeof(szIP));

        char resp[768];
        if (bAudioSetup) {
            RTSP_SEND_FMT_OR_FAIL(pCtx, pClient, resp, "RTSP/1.0 200 OK\r\nCSeq: %u\r\nRange: npt=0.000-\r\nSession: %u\r\nRTP-Info: url=rtsp://%s:%u/%s%u/track0;seq=%u;rtptime=%u,url=rtsp://%s:%u/%s%u/track1;seq=%u;rtptime=%u\r\n\r\n", cseq, session_id, szIP, pCtx->nPort, g_szRtspStreamPrefix, nChn, nVideoSeq, nVideoTs, szIP, pCtx->nPort, g_szRtspStreamPrefix, nChn, nAudioSeq, nAudioTs);
        } else {
            RTSP_SEND_FMT_OR_FAIL(pCtx, pClient, resp, "RTSP/1.0 200 OK\r\nCSeq: %u\r\nRange: npt=0.000-\r\nSession: %u\r\nRTP-Info: url=rtsp://%s:%u/%s%u/track0;seq=%u;rtptime=%u\r\n\r\n", cseq, session_id, szIP, pCtx->nPort, g_szRtspStreamPrefix, nChn, nVideoSeq, nVideoTs);
        }

        printf("RTSP: Client started playing channel %u\n", nChn);
    }
    else if (strcmp(method, "TEARDOWN") == 0) {
        RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_lock(&pCtx->hMutex));
        pClient->bPlaying = 0;
        RTSP_PTHREAD_RET_OR_FAIL(pthread_mutex_unlock(&pCtx->hMutex));

        char resp[256] = {0};
        RTSP_SendFormattedResponse(pCtx, pClient, resp, sizeof(resp), "RTSP/1.0 200 OK\r\nCSeq: %u\r\n\r\n", cseq);
        return -1; /* Close connection */
    }
    else {
        char resp[256] = {0};
        RTSP_SEND_FMT_OR_FAIL(pCtx, pClient, resp, "RTSP/1.0 405 Method Not Allowed\r\nCSeq: %u\r\n\r\n", cseq);
    }

    return 0;
}
