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
 * @file    sdk_hal_audio.h
 * @brief   L3 SDK HAL layer: configuration structs and data I/O interface declarations for audio AI/AO.
 *
 * @details
 * This file exposes wrapper interfaces for audio capture (AI + AENC) and playback (AO + ADEC/WAV) upward,
 * hiding AX_AI/AX_AO/AX_AENC/AX_ADEC SDK details; downward it relies on sdk_hal_audio.c for the actual calls.
 * Two typical paths:
 *  - capture: AI device -> AENC encoding -> sdk_hal_audio_getstream() to fetch the bitstream -> must release when done;
 *  - playback: ADEC bitstream or WAV PCM -> AX_AO_SendFrame() to the sound card.
 *
 * Key design points:
 *  - handles (AUDIO_AI_HANDLE/AUDIO_AO_HANDLE) wrap context pointers; setup/teardown must be paired;
 *  - AO supports two modes: ADEC bitstream and WAV PCM pass-through, distinguished by bWavMode;
 *  - the memory pool is created by setup or wav_play_open, and ownership is marked by bPoolCreatedByWav
 *    to avoid freeing a caller-created pool during teardown.
 */
#ifndef _SDK_HAL_AUDIO_H_
#define _SDK_HAL_AUDIO_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "com_define.h"

/*==============================================================================
 * SDK-neutral mirror types (mapped onto AX_* inside sdk_hal_audio.c)
 *============================================================================*/

typedef enum {
    SDK_HAL_AUDIO_SAMPLE_RATE_8000  = 8000,
    SDK_HAL_AUDIO_SAMPLE_RATE_12000 = 12000,
    SDK_HAL_AUDIO_SAMPLE_RATE_11025 = 11025,
    SDK_HAL_AUDIO_SAMPLE_RATE_16000 = 16000,
    SDK_HAL_AUDIO_SAMPLE_RATE_22050 = 22050,
    SDK_HAL_AUDIO_SAMPLE_RATE_24000 = 24000,
    SDK_HAL_AUDIO_SAMPLE_RATE_32000 = 32000,
    SDK_HAL_AUDIO_SAMPLE_RATE_44100 = 44100,
    SDK_HAL_AUDIO_SAMPLE_RATE_48000 = 48000,
    SDK_HAL_AUDIO_SAMPLE_RATE_64000 = 64000,
    SDK_HAL_AUDIO_SAMPLE_RATE_96000 = 96000,
} SDK_HAL_AUDIO_SAMPLE_RATE_E;

typedef enum {
    SDK_HAL_AUDIO_BIT_WIDTH_8 = 0,
    SDK_HAL_AUDIO_BIT_WIDTH_16,
    SDK_HAL_AUDIO_BIT_WIDTH_24,
    SDK_HAL_AUDIO_BIT_WIDTH_32,
    SDK_HAL_AUDIO_BIT_WIDTH_BUTT,
} SDK_HAL_AUDIO_BIT_WIDTH_E;

typedef enum {
    SDK_HAL_AUDIO_SOUND_MODE_MONO = 0,
    SDK_HAL_AUDIO_SOUND_MODE_STEREO,
    SDK_HAL_AUDIO_SOUND_MODE_BUTT,
} SDK_HAL_AUDIO_SOUND_MODE_E;

typedef enum {
    SDK_HAL_AI_LAYOUT_MIC_MIC = 0,
    SDK_HAL_AI_LAYOUT_MIC_REF,
    SDK_HAL_AI_LAYOUT_REF_MIC,
    SDK_HAL_AI_LAYOUT_MIC_MIC_DEAL = 6,
    SDK_HAL_AI_LAYOUT_BUTT,
} SDK_HAL_AI_LAYOUT_MODE_E;

typedef enum {
    SDK_HAL_AUDIO_PAYLOAD_PCM = 0,
    SDK_HAL_AUDIO_PAYLOAD_G711A,
    SDK_HAL_AUDIO_PAYLOAD_G711U,
    SDK_HAL_AUDIO_PAYLOAD_AAC,
    SDK_HAL_AUDIO_PAYLOAD_BUTT,
} SDK_HAL_AUDIO_PAYLOAD_E;

/* Audio bitstream frame, mirror of AX_AUDIO_STREAM_T */
typedef struct {
    APP_U8   *pStream;      /* the virtual address of stream */
    APP_U64   u64PhyAddr;   /* the physics address of stream */
    APP_U32   u32Len;       /* stream length, in bytes */
    APP_U64   u64TimeStamp; /* frame time stamp */
    APP_U32   u32Seq;       /* frame seq; 0 when the stream is not a valid frame */
    APP_BOOL  bEof;
} SDK_HAL_AUDIO_STREAM_S;

/*==============================================================================
 * Constants
 *============================================================================*/

/* Maximum AI channel count; overridable via build macro for different boards */
#ifndef APP_AUDIO_AI_CHN_NUM
#define APP_AUDIO_AI_CHN_NUM            2
#endif

/* Maximum AO channel count; overridable via build macro */
#ifndef APP_AUDIO_AO_CHN_NUM
#define APP_AUDIO_AO_CHN_NUM            2
#endif

/* Audio memory pool block size in bytes */
#define APP_AUDIO_POOL_BLK_SIZE         (15 * 1024)
/* Audio memory pool block count; must exceed concurrent blocks within one frame period */
#define APP_AUDIO_POOL_BLK_CNT          33
/* Pool metadata area size in bytes */
#define APP_AUDIO_POOL_META_SIZE        (8 * 1024)
/* Default sample rate 16kHz */
#define APP_AUDIO_SAMPLE_RATE           SDK_HAL_AUDIO_SAMPLE_RATE_16000
/* Samples per period */
#define APP_AUDIO_PERIOD_SIZE           160
/* Number of periods; affects buffer depth and latency */
#define APP_AUDIO_PERIOD_COUNT          4

/*==============================================================================
 * AO stream push (boot prompt tone) definitions
 *============================================================================*/
#define AO_PROMPT_PERIOD_SIZE    1024
#define AO_PROMPT_POOL_BLK_SIZE  15360
#define AO_PROMPT_POOL_BLK_CNT   8
#define AO_ADEC_G711_MAX_FRAME_SIZE 2048

/*==============================================================================
 * L3 internal data structures (not exposed)
 *============================================================================*/

/**
 * @brief AI audio management handle.
 */
typedef APP_VOID *AUDIO_AI_HANDLE;

/**
 * @brief AO audio management handle.
 */
typedef APP_VOID *AUDIO_AO_HANDLE;

/*==============================================================================
 * Data structures visible to L2 (setup input parameters)
 *============================================================================*/

/**
 * @brief AI channel configuration parameters.
 */
typedef struct {
    APP_U8                  u8Card                    ;  /* AI sound card number. */
    APP_U8                  u8Device                  ;  /* AI device number. */
    APP_U8                  u32ChnCnt                 ;  /* Channel count. */
    SDK_HAL_AUDIO_SAMPLE_RATE_E enSampleRate         ;  /* Sample rate. */
    SDK_HAL_AUDIO_BIT_WIDTH_E enBitwidth             ;  /* Bit width. */
    SDK_HAL_AI_LAYOUT_MODE_E enLayoutMode            ;  /* Sound layout mode. */
    }                      SDK_HAL_AUDIO_AI_CHN_CFG_S;

/**
 * @brief AENC encoding channel configuration parameters.
 * @note  u32PtNumPerFrm sets the samples per frame and must match the AO period setting;
 *        otherwise encoded frames and playback periods misalign, causing audio dropouts.
 */
typedef struct {
    APP_U8             u8AencChn               ;  /* AENC channel number. */
    SDK_HAL_AUDIO_PAYLOAD_E enType            ;  /* Encoding type (G711A/G711U/AAC, etc.). */
    APP_U32            u32PtNumPerFrm          ;  /* Samples per frame. */
    APP_U32            u32BufSize              ;  /* Encoded output buffer size in bytes. */
    }                 SDK_HAL_AUDIO_AENC_CFG_S;

/**
 * @brief AO channel configuration parameters.
 */
typedef struct {
    APP_U8                  u8Card                    ;  /* AO sound card number. */
    APP_U8                  u8Device                  ;  /* AO device number. */
    APP_U8                  u32ChnCnt                 ;  /* Channel count. */
    SDK_HAL_AUDIO_SAMPLE_RATE_E enSampleRate         ;  /* Sample rate; must match the source bitstream. */
    SDK_HAL_AUDIO_BIT_WIDTH_E enBitwidth             ;  /* Bit width; must match the source bitstream. */
    SDK_HAL_AUDIO_SOUND_MODE_E enSoundmode           ;  /* Sound mode (mono/stereo). */
    }                      SDK_HAL_AUDIO_AO_CHN_CFG_S;

/**
 * @brief ADEC decoding channel configuration parameters.
 */
typedef struct {
    APP_U8             u8AdecChn               ;  /* ADEC channel number. */
    SDK_HAL_AUDIO_PAYLOAD_E enType            ;  /* Decoding type; must match the compressed bitstream. */
    APP_U32            u32PtNumPerFrm          ;  /* Samples per frame. */
    APP_U32            u32BufSize              ;  /* Decoded output buffer size in bytes. */
    }                 SDK_HAL_AUDIO_ADEC_CFG_S;

/**
 * @brief AI/AENC audio input setup parameters.
 * @note  A zero u32PoolBlkSize/u32PoolBlkCnt skips pool creation and uses an existing external pool.
 */
typedef struct {
    SDK_HAL_AUDIO_AI_CHN_CFG_S stAiCfg                      ;  /* AI configuration. */
    SDK_HAL_AUDIO_AENC_CFG_S   stAencCfg                    ;  /* AENC configuration. */
    APP_U32                     u32PoolBlkSize               ;  /* Audio pool block size in bytes. */
    APP_U32                     u32PoolBlkCnt                ;  /* Audio pool block count. */
    }                          SDK_HAL_AUDIO_AI_SETUP_ARGS_S;


// /**
//  * @brief AI/AENC audio input configuration parameters (legacy per-channel-array implementation, deprecated).
//  */
// typedef struct {
//     APP_U32 u32AiChnCnt;                      /* AI channel count. */
//     SDK_HAL_AUDIO_AI_CFG_S      *pstAiCfg;   /* AI input channel configuration table */
// } SDK_HAL_AUDIO_AI_SETUP_ARGS_S;
/**
 * @brief AO/ADEC audio output setup parameters.
 * @note  A non-NULL pWavFilePath selects WAV PCM pass-through mode, where ADEC is not involved;
 *        zero pool parameters skip pool creation, and zero u32PeriodSize/Count uses the header defaults.
 */
typedef struct {
    SDK_HAL_AUDIO_AO_CHN_CFG_S stAoCfg                      ;  /* AO configuration. */
    SDK_HAL_AUDIO_ADEC_CFG_S   stAdecCfg                    ;  /* ADEC configuration. */
    APP_U32                     u32PoolBlkSize               ;  /* Audio pool block size in bytes; 0 means do not create. */
    APP_U32                     u32PoolBlkCnt                ;  /* Audio pool block count; 0 means do not create. */
    const APP_CHAR             *pWavFilePath                 ;  /* WAV file path; non-NULL selects WAV PCM mode. */
    APP_U32                     u32PeriodSize                ;  /* AO period samples; 0 means use APP_AUDIO_PERIOD_SIZE. */
    APP_U32                     u32PeriodCount               ;  /* AO period count; 0 means use APP_AUDIO_PERIOD_COUNT. */
    }                          SDK_HAL_AUDIO_AO_SETUP_ARGS_S;

/*==============================================================================
 * Interfaces visible to L2
 *============================================================================*/

/**
 * @brief  Initialize the AI/AENC audio input path.
 * @param[in]  pArgs            AI/AENC setup parameters; must not be NULL.
 * @param[out] audio_ai_handle  Output AI management handle; required by later calls.
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 * @note   Internally runs in the order "create pool -> enable AI device -> create AENC -> link AI and AENC";
 *         any intermediate failure rolls back acquired resources, so teardown need not be called after a failure.
 */
APP_S32 sdk_hal_audio_ai_setup(const SDK_HAL_AUDIO_AI_SETUP_ARGS_S *pArgs, AUDIO_AI_HANDLE *audio_ai_handle);

/**
 * @brief  Deinitialize the AI/AENC audio input path.
 * @param[in] audio_ai_handle AI management handle.
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 * @note   Releases in reverse setup order: unlink -> destroy AENC -> disable AI device -> release pool;
 *         a NULL handle returns success directly so the upper layer can call unconditionally.
 */
APP_S32 sdk_hal_audio_ai_teardown(AUDIO_AI_HANDLE audio_ai_handle);

/**
 * @brief  Fetch one audio bitstream frame from AENC.
 * @param[in]  audio_ai_handle AI management handle.
 * @param[out] pStream         Output bitstream; owned by the caller after a successful return.
 * @param[in]  nMilliSec       Timeout in milliseconds; -1 waits indefinitely.
 * @return APP_SUCCESS on success; APP_ERR_* on failure or timeout.
 * @note   A successfully fetched bitstream must be returned via sdk_hal_audio_release_stream();
 *         otherwise the AENC output buffer is exhausted.
 */
APP_S32 sdk_hal_audio_getstream(AUDIO_AI_HANDLE audio_ai_handle, SDK_HAL_AUDIO_STREAM_S *pStream, APP_S32 nMilliSec);

/**
 * @brief  Return an audio bitstream fetched from AENC.
 * @param[in] audio_ai_handle AI management handle.
 * @param[in] pStream         Bitstream to return.
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 * @note   Must be called in pairs with sdk_hal_audio_getstream().
 */
APP_S32 sdk_hal_audio_release_stream(AUDIO_AI_HANDLE audio_ai_handle, SDK_HAL_AUDIO_STREAM_S *pStream);

/**
 * @brief  Initialize the AO/ADEC audio output path.
 * @param[in]  pArgs            AO/ADEC setup parameters; must not be NULL.
 * @param[out] audio_ao_handle  Output AO management handle.
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 * @note   A non-NULL pWavFilePath selects WAV mode: ADEC is skipped and PCM frames go directly to AO.
 */
APP_S32 sdk_hal_audio_ao_setup(const SDK_HAL_AUDIO_AO_SETUP_ARGS_S *pArgs, AUDIO_AO_HANDLE *audio_ao_handle);

/**
 * @brief  Deinitialize the AO/ADEC audio output path.
 * @param[in] audio_ao_handle AO management handle.
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 * @note   WAV mode closes the file first; only pools created by this module are released (per bPoolCreatedByWav).
 */
APP_S32 sdk_hal_audio_ao_teardown(AUDIO_AO_HANDLE audio_ao_handle);

/**
 * @brief  Send audio data to the playback path: bitstream mode feeds ADEC, WAV mode sends PCM frames to AO.
 *
 * ADEC mode: pStream is the encoded bitstream, sent for decoding via AX_ADEC_SendStream.
 * WAV mode: pStream is ignored (may be NULL); each call reads one PCM frame from the internal WAV file and sends it via AX_AO_SendFrame.
 *
 * @param[in] audio_ao_handle AO management handle.
 * @param[in] pStream         Audio bitstream to push (ignored in WAV mode).
 * @param[in] nMilliSec       Timeout in milliseconds.
 * @return APP_SUCCESS on success (in WAV mode it means data remains); -1 means the WAV file is exhausted;
 *         other values are error codes.
 * @note   In WAV mode the caller must use a return value of -1 to detect playback end, not treat it as a plain failure.
 */
APP_S32 sdk_hal_audio_pushstream(AUDIO_AO_HANDLE audio_ao_handle, const SDK_HAL_AUDIO_STREAM_S *pStream, APP_S32 nMilliSec);

/**
 * @brief  Wait for AO playback to finish (WAV mode).
 * @param[in] audio_ao_handle AO management handle.
 * @param[in] nTimeoutMs      Timeout in milliseconds.
 * @return APP_SUCCESS when playback completes; APP_ERR_* on timeout or error.
 * @note   Synchronizes after prompt tone playback so an immediate teardown does not truncate the tail audio.
 */
APP_S32 sdk_hal_audio_wait_ao_idle(AUDIO_AO_HANDLE audio_ao_handle, APP_S32 nTimeoutMs);

/**
 * @brief  WAV playback preparation: open the file, parse the header, and fill the context (no AO setup involved).
 *
 * Reuses an initialized AO handle and fills only WAV-related fields (fpWav / u32WavDataRemain /
 * u32WavFrameBytes / bWavMode). Creates a memory pool automatically from the input if none exists yet.
 *
 * @param[in] audio_ao_handle Initialized AO management handle.
 * @param[in] pWavFilePath    WAV file path; must not be NULL.
 * @param[in] u32PoolBlkSize  Pool block size (applies only when no pool exists).
 * @param[in] u32PoolBlkCnt   Pool block count (applies only when no pool exists).
 * @param[in] u32PeriodSize   AO period samples.
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 * @note   Only PCM WAV is supported; a parse failure leaves the context untouched, so the caller can keep using bitstream mode.
 */
APP_S32 sdk_hal_audio_wav_play_open(AUDIO_AO_HANDLE audio_ao_handle, const APP_CHAR *pWavFilePath,
                                   APP_U32 u32PoolBlkSize, APP_U32 u32PoolBlkCnt,
                                   APP_U32 u32PeriodSize);

/**
 * @brief  WAV playback end: close the file and clear the WAV fields in the context.
 * @param[in] audio_ao_handle Initialized AO management handle.
 * @return None.
 * @note   Safe to call repeatedly; returns immediately when not in WAV mode.
 */
APP_VOID sdk_hal_audio_wav_play_close(AUDIO_AO_HANDLE audio_ao_handle);

#ifdef __cplusplus
}
#endif

#endif /* _SDK_HAL_AUDIO_H_ */
