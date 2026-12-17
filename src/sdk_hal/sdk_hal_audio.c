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
 * @file    sdk_hal_audio.c
 * @brief   L3 SDK HAL layer: audio AI/AO capture and playback implementation.
 *
 * Design flow:
 * - sdk_hal_audio_ai_setup: configure AI -> create pool and attach -> link AI->AENC -> enable device -> create AENC channel
 * - sdk_hal_audio_ai_teardown: destroy AENC channel -> unlink -> disable AI device -> release memory pool -> release handle
 * - sdk_hal_audio_ao_setup: configure AO -> enable device -> create ADEC channel and bind AO (WAV mode skips ADEC)
 * - sdk_hal_audio_ao_teardown: unlink -> destroy ADEC -> disable AO device -> close file -> release handle
 * - sdk_hal_audio_getstream: fetch the encoded bitstream from AENC
 * - sdk_hal_audio_pushstream: send the bitstream to ADEC for decoding, or send WAV PCM directly to AO
 *
 * Design notes:
 *  - the handle is a heap-allocated context; every create action has a matching bXxx flag, and teardown rolls back item by item based on those flags;
 *  - setup rolls back in reverse order on failure, so the caller does not need to call teardown after getting an error;
 *  - the audio pool uses NONCACHE mode to avoid coherency overhead when the CPU and hardware access the same memory.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sdk_hal_audio.h"
#include "ax_audio_process.h"
#include "ax_ai_api.h"
#include "ax_ao_api.h"
#include "ax_aenc_api.h"
#include "ax_adec_api.h"
#include "ax_sys_api.h"
#include "platform.h"

/*==============================================================================
 * WAV file structure definitions (module-internal use only)
 *============================================================================*/

/* Four-character WAV identifiers (stored little-endian, they read "RIFF"/"WAVE"/"fmt "/"data") */
#define WAV_ID_RIFF  0x46464952
#define WAV_ID_WAVE  0x45564157
#define WAV_ID_FMT   0x20746d66
#define WAV_ID_DATA  0x61746164

/* RIFF file header: identifier, file size, WAVE identifier */
typedef struct {
    APP_U32 riffId;
    APP_U32 riffSize;
    APP_U32 waveId;
} WAV_RIFF_HEADER_T;

/* Generic chunk header: identifier and size; both fmt and data start with it */
typedef struct {
    APP_U32 chunkId;
    APP_U32 chunkSize;
} WAV_CHUNK_HEADER_T;

/* fmt chunk content: format, channels, sample rate, bit width, etc. */
typedef struct {
    APP_U16 audioFormat;
    APP_U16 numChannels;
    APP_U32 sampleRate;
    APP_U32 byteRate;
    APP_U16 blockAlign;
    APP_U16 bitsPerSample;
} WAV_FMT_T;

/*==============================================================================
 * Module-internal context structures (not exposed to L2)
 *============================================================================*/

/**
 * @brief AI capture side context.
 * @note  The bXxx flags keep teardown idempotent: only resources actually created are released.
 */
typedef struct {
    APP_BOOL  bAiDevEnabled         ;        /* AI device enable state. */
    APP_BOOL  bAencChnCreated       ;        /* Whether the AENC channel has been created. */
    APP_BOOL  bAiAencLinked         ;        /* Whether the AI to AENC link has been established. */
    AX_POOL  pool                  ;        /* Audio memory pool. */
    APP_U8    u8AiCard              ;        /* AI sound card number. */
    APP_U8    u8AiDevice            ;        /* AI device number. */
    AENC_CHN aencChn               ;        /* AENC channel number. */
    APP_U64   u64GetCount           ;        /* Successful stream fetch count (statistics). */
    APP_U64   u64PushCount          ;        /* Stream push count (statistics). */
    APP_U64   u64FailCount          ;        /* Failure count (statistics). */
    }        SDK_HAL_AUDIO_AI_CTX_S;

/**
 * @brief AO playback side context.
 * @note  WAV mode uses fpWav/u32WavDataRemain/u32WavFrameBytes;
 *        bitstream mode uses only the ADEC-related fields.
 */
typedef struct {
    APP_BOOL  bAoDevEnabled         ;        /* AO device enable state. */
    APP_BOOL  bAdecChnCreated       ;        /* Whether the ADEC channel has been created. */
    APP_BOOL  bWavMode              ;        /* Whether this is WAV file playback mode. */
    APP_BOOL  bPoolCreatedByWav     ;        /* Whether the memory pool was created by wav_play_open. */
    APP_BOOL  bAdecPoolAttached     ;        /* Whether ADEC has a memory pool attached. */
    APP_BOOL  bAdecAoLinked         ;        /* Whether the ADEC to AO link has been established. */
    AX_POOL  pool                  ;        /* Audio memory pool. */
    APP_VOID *fpWav                 ;        /* WAV file handle (WAV mode). */
    AX_AUDIO_BIT_WIDTH_E  enWavBitwidth   ; /* WAV bit width (WAV mode). */
    AX_AUDIO_SOUND_MODE_E enWavSoundmode  ; /* WAV sound mode (WAV mode). */
    APP_U32   u32WavDataRemain      ;        /* Remaining PCM bytes to send. */
    APP_U32   u32WavFrameBytes      ;        /* PCM bytes per frame, used to align the send granularity. */
    APP_U8    u8AoCard              ;        /* AO sound card number. */
    APP_U8    u8AoDevice            ;        /* AO device number. */
    ADEC_CHN adecChn               ;        /* ADEC channel number. */
    APP_U64   u64GetCount           ;        /* Successful stream fetch count (statistics). */
    APP_U64   u64PushCount          ;        /* Stream push count (statistics). */
    APP_U64   u64FailCount          ;        /* Failure count (statistics). */
    }        SDK_HAL_AUDIO_AO_CTX_S;

/*==============================================================================
 * Neutral-to-SDK conversions
 *============================================================================*/

/* Sample rate/bit width/sound mode/layout mode mirrors reuse the SDK numeric values */
static AX_AUDIO_SAMPLE_RATE_E sdk_hal_audio_sampleRate_toAx(SDK_HAL_AUDIO_SAMPLE_RATE_E eRate)
{
    return (AX_AUDIO_SAMPLE_RATE_E)eRate;
}

static AX_AUDIO_BIT_WIDTH_E sdk_hal_audio_bitWidth_toAx(SDK_HAL_AUDIO_BIT_WIDTH_E eBitwidth)
{
    return (AX_AUDIO_BIT_WIDTH_E)eBitwidth;
}

static AX_AUDIO_SOUND_MODE_E sdk_hal_audio_soundMode_toAx(SDK_HAL_AUDIO_SOUND_MODE_E eMode)
{
    return (AX_AUDIO_SOUND_MODE_E)eMode;
}

static AX_AI_LAYOUT_MODE_E sdk_hal_audio_layoutMode_toAx(SDK_HAL_AI_LAYOUT_MODE_E eMode)
{
    return (AX_AI_LAYOUT_MODE_E)eMode;
}

static AX_PAYLOAD_TYPE_E sdk_hal_audio_payload_toAx(SDK_HAL_AUDIO_PAYLOAD_E eType)
{
    switch (eType) {
        case SDK_HAL_AUDIO_PAYLOAD_PCM:   return PT_PCM_AUDIO;
        case SDK_HAL_AUDIO_PAYLOAD_G711A: return PT_G711A;
        case SDK_HAL_AUDIO_PAYLOAD_G711U: return PT_G711U;
        case SDK_HAL_AUDIO_PAYLOAD_AAC:   return PT_AAC;
        default:                          return PT_BUTT;
    }
}

static APP_VOID sdk_hal_audio_stream_toAx(const SDK_HAL_AUDIO_STREAM_S *pIn, AX_AUDIO_STREAM_T *pOut)
{
    memset(pOut, 0, sizeof(*pOut));
    if (NULL == pIn) {
        return;
    }
    pOut->pStream      = pIn->pStream;
    pOut->u64PhyAddr   = pIn->u64PhyAddr;
    pOut->u32Len       = pIn->u32Len;
    pOut->u64TimeStamp = pIn->u64TimeStamp;
    pOut->u32Seq       = pIn->u32Seq;
    pOut->bEof         = pIn->bEof;
}

static APP_VOID sdk_hal_audio_stream_fromAx(const AX_AUDIO_STREAM_T *pIn, SDK_HAL_AUDIO_STREAM_S *pOut)
{
    memset(pOut, 0, sizeof(*pOut));
    if (NULL == pIn) {
        return;
    }
    pOut->pStream      = pIn->pStream;
    pOut->u64PhyAddr   = pIn->u64PhyAddr;
    pOut->u32Len       = pIn->u32Len;
    pOut->u64TimeStamp = pIn->u64TimeStamp;
    pOut->u32Seq       = pIn->u32Seq;
    pOut->bEof         = pIn->bEof;
}

/*==============================================================================
 * Internal helper functions
 *============================================================================*/

/**
 * @brief  Parse the WAV file header and extract the channel count, sample rate, bit width, and PCM data length.
 *
 * Read the RIFF header -> walk the chunks to find fmt -> find data, and extract:
 *   - channel count (pChannels)
 *   - sample rate (pSampleRate)
 *   - bit width (pBitwidth)
 *   - PCM data size in bytes (pDataSize)
 *
 * @param[in]  fp          Opened WAV file positioned at the start of the file.
 * @param[in]  pFileName   File name, used only for error logs.
 * @param[out] pChannels   Channel count.
 * @param[out] pSampleRate Sample rate.
 * @param[out] pBitwidth   Bit width.
 * @param[out] pDataSize   PCM data length in bytes.
 * @return 0 on success, with fp positioned at the start of the PCM data; -1 on failure (unsupported format or read error).
 * @note   Only PCM format (audioFormat=1) with 16/32-bit width is supported;
 *         unknown chunks such as LIST/fact are skipped, and 2-byte chunk alignment padding is handled.
 */
static APP_S32 sdk_hal_audio_read_wav_header(FILE *fp, const APP_CHAR *pFileName,
                                            APP_U16 *pChannels, AX_AUDIO_SAMPLE_RATE_E *pSampleRate,
                                            AX_AUDIO_BIT_WIDTH_E *pBitwidth, APP_U32 *pDataSize)
{
    WAV_RIFF_HEADER_T  stRiff;
    WAV_CHUNK_HEADER_T stChunk;
    WAV_FMT_T          stFmt = {0};
    APP_BOOL            bFmtFound = APP_FALSE;

    /* Step 1: read the RIFF header and validate the "RIFF" + "WAVE" signatures; fail immediately if not a valid WAV */
    if (fread(&stRiff, sizeof(stRiff), 1, fp) != 1 ||
        stRiff.riffId != WAV_ID_RIFF || stRiff.waveId != WAV_ID_WAVE) {
        APP_LOG_ERR("%s is not a RIFF/WAVE file", pFileName);
        return -1;
    }

    /* Step 2: walk chunk by chunk, fetching fmt first and then data */
    while (fread(&stChunk, sizeof(stChunk), 1, fp) == 1) {
        if (stChunk.chunkId == WAV_ID_FMT) {
            /* ---- fmt chunk: contains encoding format, channel count, sample rate, bit width ---- */
            /* ---- fmt chunk: encoding format, channel count, sample rate, bit width ---- */
            if (stChunk.chunkSize < sizeof(stFmt) || fread(&stFmt, sizeof(stFmt), 1, fp) != 1) {
                APP_LOG_ERR("read WAV fmt chunk failed: %s", pFileName);
                return -1;
            }
            /* fmt may carry extension fields (e.g. WAVE_FORMAT_EXTENSIBLE); skip any length beyond the fixed struct */
            if (stChunk.chunkSize > sizeof(stFmt)) {
                if (fseek(fp, stChunk.chunkSize - sizeof(stFmt), SEEK_CUR) != 0) {
                    APP_LOG_ERR("seek WAV fmt extension failed: %s", pFileName);
                    return -1;
                }
            }
            /* WAV chunks are 2-byte aligned, so an odd length needs one padding byte skipped */
            if (stChunk.chunkSize & 1) {
                if (fseek(fp, 1, SEEK_CUR) != 0) {
                    APP_LOG_ERR("seek WAV fmt padding failed: %s", pFileName);
                    return -1;
                }
            }
            bFmtFound = APP_TRUE;

        } else if (stChunk.chunkId == WAV_ID_DATA) {
            /* ---- data chunk: raw PCM data, can only be read after fmt has been parsed ---- */
            /* ---- data chunk: raw PCM data; fmt must be parsed first to determine the format ---- */
            if (!bFmtFound) {
                APP_LOG_ERR("WAV data chunk found before fmt chunk: %s", pFileName);
                return -1;
            }
            /* Only PCM (audioFormat=1) is supported; compressed WAV must go through ADEC and is not handled here */
            if (stFmt.audioFormat != 1 || stFmt.numChannels == 0) {
                APP_LOG_ERR("unsupported WAV format: audioFormat=%u channels=%u",
                            stFmt.audioFormat, stFmt.numChannels);
                return -1;
            }
            /* Map the bit width to the SDK enum; other widths (e.g. 8-bit/24-bit) are not supported */
            if (stFmt.bitsPerSample == 16) {
                *pBitwidth = AX_AUDIO_BIT_WIDTH_16;
            } else if (stFmt.bitsPerSample == 32) {
                *pBitwidth = AX_AUDIO_BIT_WIDTH_32;
            } else {
                APP_LOG_ERR("unsupported WAV bitsPerSample=%u", stFmt.bitsPerSample);
                return -1;
            }
            /* Output the parse result; fp now sits exactly at the PCM data start, so the caller can fread directly */
            *pChannels   = stFmt.numChannels;
            *pSampleRate = (AX_AUDIO_SAMPLE_RATE_E)stFmt.sampleRate;
            *pDataSize   = stChunk.chunkSize;
            return 0;

        } else {
            /* Skip unrecognized chunks (e.g. LIST, fact); odd-byte padding must be handled here as well */
            if (fseek(fp, stChunk.chunkSize + (stChunk.chunkSize & 1), SEEK_CUR) != 0) {
                APP_LOG_ERR("seek WAV chunk failed: %s", pFileName);
                return -1;
            }
        }
    }
    APP_LOG_ERR("WAV data chunk not found: %s", pFileName);
    return -1;
}

/**
 * @brief  Validate the AI capture setup parameters.
 * @param[in] pArgs Parameters to validate.
 * @return APP_TRUE if valid; APP_FALSE otherwise.
 * @note   Channel count must be greater than 0 and at most APP_AUDIO_AI_CHN_NUM; encoding buffer and pool parameters must be greater than 0;
 *         the AI side requires a pool because the capture path needs a continuous supply of buffer blocks.
 */
static APP_BOOL sdk_hal_audio_isValidAiSetupArgs(const SDK_HAL_AUDIO_AI_SETUP_ARGS_S *pArgs)
{
    if (!pArgs) {
        return APP_FALSE;
    }

    return ((pArgs->stAiCfg.u32ChnCnt > 0) &&
            (pArgs->stAiCfg.u32ChnCnt <= APP_AUDIO_AI_CHN_NUM) &&
            (pArgs->stAencCfg.u32BufSize > 0) &&
            (pArgs->u32PoolBlkSize > 0) &&
            (pArgs->u32PoolBlkCnt > 0));
}

/**
 * @brief  Validate the AO playback setup parameters.
 * @param[in] pArgs Parameters to validate.
 * @return APP_TRUE if valid; APP_FALSE otherwise.
 * @note   WAV mode validates only pool parameters; AO/ADEC parameters are derived from the WAV file header;
 *         bitstream mode must provide the AO channel count and ADEC buffer size.
 */
static APP_BOOL sdk_hal_audio_isValidAoSetupArgs(const SDK_HAL_AUDIO_AO_SETUP_ARGS_S *pArgs)
{
    if (!pArgs) {
        return APP_FALSE;
    }

    /* WAV mode: only pool parameters are needed; AO/ADEC parameters come from the file header, so the caller may omit them */
    if (pArgs->pWavFilePath != NULL) {
        return ((pArgs->u32PoolBlkSize > 0) && (pArgs->u32PoolBlkCnt > 0));
    }

    return ((pArgs->stAoCfg.u32ChnCnt > 0) &&
            (pArgs->stAoCfg.u32ChnCnt <= APP_AUDIO_AO_CHN_NUM) &&
            (pArgs->stAdecCfg.u32BufSize > 0));
}

/**
 * @brief  Release the AI context and clear the handle pointer.
 * @param[in,out] ppCtx Address of the context pointer.
 * @return None.
 * @note   Returns safely when the input or *ppCtx is NULL, keeping teardown idempotent.
 */
static APP_VOID sdk_hal_audio_free_ai_ctx(SDK_HAL_AUDIO_AI_CTX_S **ppCtx)
{
    if (ppCtx && *ppCtx) {
        free(*ppCtx);
        *ppCtx = NULL;
    }
}

/**
 * @brief  Release the AO context and clear the handle pointer.
 * @param[in,out] ppCtx Address of the context pointer.
 * @return None.
 * @note   Frees only the context memory and touches no SDK resources; SDK resources must be released beforehand.
 */
static APP_VOID sdk_hal_audio_free_ao_ctx(SDK_HAL_AUDIO_AO_CTX_S **ppCtx)
{
    if (ppCtx && *ppCtx) {
        free(*ppCtx);
        *ppCtx = NULL;
    }
}

/*==============================================================================
 * AI/AENC audio capture and encoding path
 *============================================================================*/

/**
 * @brief  Initialize the AI/AENC audio input path.
 *
 * @param[in]  pArgs            AI/AENC setup parameters; must not be NULL.
 * @param[out] audio_ai_handle  Output AI management handle.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * Design flow:
 * 1. Validate parameters;
 * 2. Allocate and clear the handle;
 * 3. Globally initialize the AI/AENC modules;
 * 4. Create the audio private memory pool;
 * 5. Link AI -> AENC;
 * 6. Configure the AI public attributes, attach the pool, configure VQE;
 * 7. Enable the AI device and create the AENC channel;
 * 8. Save the context and output the handle.
 *
 * Error handling:
 * - on any step failure, roll back the succeeded steps in reverse order and free the handle memory.
 */
APP_S32 sdk_hal_audio_ai_setup(const SDK_HAL_AUDIO_AI_SETUP_ARGS_S *pArgs, AUDIO_AI_HANDLE *audio_ai_handle)
{
    APP_S32                   s32Ret            = APP_SUCCESS;
    AX_AI_ATTR_T             stAiAttr          = {0};
    AX_AENC_CHN_ATTR_T       stAencAttr        = {0};
    AX_POOL_CONFIG_T         stPoolCfg         = {0};
    AX_POOL                  hPool             = AX_INVALID_POOLID;
    SDK_HAL_AUDIO_AI_CTX_S  *ptSdkHalAudioAiHandle = NULL;
    APP_U8                    u8AiCard           = 0;
    APP_U8                    u8AiDevice         = 0;
    APP_U8                    u8AencChn          = 0;
    APP_BOOL                  bPoolCreated      = APP_FALSE;
    APP_BOOL                  bPoolAttached     = APP_FALSE;
    APP_BOOL                  bAiAencLinked     = APP_FALSE;
    APP_BOOL                  bAiInited         = APP_FALSE;
    APP_BOOL                  bAencInited       = APP_FALSE;

    /* 1. Validate parameters first so no resources need rolling back on failure */
    SAMPLE_CHECK((!audio_ai_handle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!sdk_hal_audio_isValidAiSetupArgs(pArgs)), APP_ERR_INVALID_PARAM);
    *audio_ai_handle = NULL;

    /* 1b. Module-level AI/AENC initialization; repeated calls are reference-counted inside the driver */
    s32Ret = AX_AI_Init();
    SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), (s32Ret = APP_ERR_INIT_FAILED), EXIT_FAIL);
    bAiInited = APP_TRUE;

    s32Ret = AX_AENC_Init();
    SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), (s32Ret = APP_ERR_INIT_FAILED), EXIT_FAIL);
    bAencInited = APP_TRUE;

    /* 2. Allocate and clear the context; preset the pool handle to invalid to simplify rollback checks */
    ptSdkHalAudioAiHandle = (SDK_HAL_AUDIO_AI_CTX_S *)malloc(sizeof(SDK_HAL_AUDIO_AI_CTX_S));
    SAMPLE_CHECK_GOTO((!ptSdkHalAudioAiHandle), APP_ERR_MALLOC_FAILED, EXIT_FAIL);
    memset(ptSdkHalAudioAiHandle, 0, sizeof(*ptSdkHalAudioAiHandle));
    ptSdkHalAudioAiHandle->pool = AX_INVALID_POOLID;

    /* 2b. Create the audio private pool: every AI capture frame is allocated here; the pool name helps debugging via proc */
    stPoolCfg.MetaSize    = APP_AUDIO_POOL_META_SIZE;
    stPoolCfg.BlkSize     = pArgs->u32PoolBlkSize;
    stPoolCfg.BlkCnt      = pArgs->u32PoolBlkCnt;
    stPoolCfg.IsMergeMode = APP_FALSE;
    stPoolCfg.CacheMode   = SDK_HAL_POOL_CACHE_NONCACHE;
    snprintf((APP_CHAR *)stPoolCfg.PartitionName, sizeof(stPoolCfg.PartitionName), "%s", "anonymous");
    snprintf((APP_CHAR *)stPoolCfg.PoolName, sizeof(stPoolCfg.PoolName), "%s", "AUDIO_CAP");

    hPool = AX_POOL_CreatePool(&stPoolCfg);
    if (AX_INVALID_POOLID == hPool) {
        APP_LOG_ERR("AX_POOL_CreatePool for audio failed");
        s32Ret = APP_ERR_INIT_FAILED;
        goto EXIT_FAIL;
    }
    bPoolCreated = APP_TRUE;

    /* 2c. Link AI -> AENC so the encoder fetches frames directly from the capture device.
     * The link is created before device and channel configuration, matching the ai_aenc flow of the official sample_audio;
     * if created later, the attribute configuration stage may fail to get frames because it is not yet bound. */
    {
        AX_MOD_INFO_T stAiMod   = {AX_ID_AI, (APP_S32)pArgs->stAiCfg.u8Card, (APP_S32)pArgs->stAiCfg.u8Device};
        AX_MOD_INFO_T stAencMod = {AX_ID_AENC, 0, (APP_S32)pArgs->stAencCfg.u8AencChn};

        s32Ret = AX_SYS_Link(&stAiMod, &stAencMod);
        SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), (s32Ret = APP_ERR_INIT_FAILED), EXIT_DESTROY_POOL);
        bAiAencLinked = APP_TRUE;
    }

    /* 3. Fill in the AI device and AENC channel attributes; period parameters use fixed defaults to stay consistent with the AO side */
    u8AiCard   = pArgs->stAiCfg.u8Card;
    u8AiDevice = pArgs->stAiCfg.u8Device;
    u8AencChn  = pArgs->stAencCfg.u8AencChn;

    stAiAttr.enSamplerate   = sdk_hal_audio_sampleRate_toAx(pArgs->stAiCfg.enSampleRate);
    stAiAttr.enBitwidth     = sdk_hal_audio_bitWidth_toAx(pArgs->stAiCfg.enBitwidth);
    stAiAttr.u32ChnCnt      = pArgs->stAiCfg.u32ChnCnt;
    stAiAttr.u32PeriodSize  = APP_AUDIO_PERIOD_SIZE;
    stAiAttr.u32PeriodCount = APP_AUDIO_PERIOD_COUNT;
    stAiAttr.U32Depth       = 30;
    stAiAttr.enLinkMode     = AX_LINK_MODE;
    stAiAttr.enLayoutMode   = sdk_hal_audio_layoutMode_toAx(pArgs->stAiCfg.enLayoutMode);

    stAencAttr.enType         = sdk_hal_audio_payload_toAx(pArgs->stAencCfg.enType);
    stAencAttr.u32PtNumPerFrm = pArgs->stAencCfg.u32PtNumPerFrm;
    stAencAttr.u32BufSize     = pArgs->stAencCfg.u32BufSize;
    stAencAttr.enLinkMode     = AX_LINK_MODE;

    /* 4. Configure the AI public attributes (sample rate/bit width/channels/period); must be done before enabling the device */
    s32Ret = AX_AI_SetPubAttr(u8AiCard, u8AiDevice, &stAiAttr);
    SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), (s32Ret = APP_ERR_INIT_FAILED), EXIT_UNLINK_AI_AENC);

    /* 5. Attach the private pool to the AI device so later capture frames allocate from it */
    s32Ret = AX_AI_AttachPool(u8AiCard, u8AiDevice, hPool);
    SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), (s32Ret = APP_ERR_INIT_FAILED), EXIT_UNLINK_AI_AENC);
    bPoolAttached = APP_TRUE;

    /* 5b. Match the FRTDemo uplink VQE configuration: enable denoise and AGC, disable echo cancellation and VAD;
     * AEC is disabled because this scenario has no reference capture channel. */
    {
        AX_AP_UPTALKVQE_ATTR_T stVqeAttr = {0};

        stVqeAttr.s32SampleRate   = (APP_S32)stAiAttr.enSamplerate;
        stVqeAttr.u32FrameSamples = stAiAttr.u32PeriodSize;
        stVqeAttr.stAecCfg.enAecMode = AX_AEC_MODE_DISABLE;
        stVqeAttr.stAecCfg.stAecFixedCfg.eRoutingMode = AX_ROUTING_MODE_LOUD_EARPIECE;
        stVqeAttr.stNsCfg.bNsEnable = APP_TRUE;
        stVqeAttr.stNsCfg.enAggressivenessLevel = AX_AGGRESSIVENESS_LEVEL_HIGH;
        stVqeAttr.stVadCfg.bVadEnable = APP_FALSE;
        stVqeAttr.stVadCfg.u32VadLevel = 2;
        stVqeAttr.stAgcCfg.bAgcEnable = APP_TRUE;
        stVqeAttr.stAgcCfg.enAgcMode = AX_AGC_MODE_FIXED_DIGITAL;
        stVqeAttr.stAgcCfg.s16TargetLevel = -3;
        stVqeAttr.stAgcCfg.s16Gain = 9;

        s32Ret = AX_AI_SetUpTalkVqeAttr(u8AiCard, u8AiDevice, &stVqeAttr);
        SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), (s32Ret = APP_ERR_INIT_FAILED), EXIT_UNLINK_AI_AENC);
    }

    /* 6. Enable the AI device; the flag is set only after a successful enable so rollback checks stay accurate */
    s32Ret = AX_AI_EnableDev(u8AiCard, u8AiDevice);
    SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), (s32Ret = APP_ERR_INIT_FAILED), EXIT_UNLINK_AI_AENC);
    ptSdkHalAudioAiHandle->bAiDevEnabled = APP_TRUE;

    /* 6b. Set the capture gain (matching FRTDemo audio.json); a failure only warns and does not affect the main flow */
    {
        APP_S32 s32VolRet = AX_AI_SetVqeVolume(u8AiCard, u8AiDevice, 5.0);
        if (APP_SUCCESS != s32VolRet) {
            APP_LOG_WAR("AX_AI_SetVqeVolume failed, ret=0x%x, continue", s32VolRet);
        }
    }

    /* 7. Create the AENC encoding channel; the link is ready, so encoding can start right after creation */
    s32Ret = AX_AENC_CreateChn(u8AencChn, &stAencAttr);
    SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), (s32Ret = APP_ERR_INIT_FAILED), EXIT_UNLINK_AI_AENC);
    ptSdkHalAudioAiHandle->bAencChnCreated = APP_TRUE;
    ptSdkHalAudioAiHandle->aencChn = u8AencChn;

    /* 9. Save the runtime context and output the handle (numbering jumps from 7 to 9; original numbers kept) */
    ptSdkHalAudioAiHandle->pool        = hPool;
    ptSdkHalAudioAiHandle->u8AiCard    = u8AiCard;
    ptSdkHalAudioAiHandle->u8AiDevice  = u8AiDevice;
    ptSdkHalAudioAiHandle->bAiAencLinked = bAiAencLinked;
    *audio_ai_handle = (AUDIO_AI_HANDLE)ptSdkHalAudioAiHandle;

    return APP_SUCCESS;

EXIT_UNLINK_AI_AENC:
    /* Rollback path: run in reverse order of "unlink -> disable device -> detach pool -> destroy pool -> deinitialize modules" */
    if (bAiAencLinked) {
        AX_MOD_INFO_T stAiMod   = {AX_ID_AI, (APP_S32)u8AiCard, (APP_S32)u8AiDevice};
        AX_MOD_INFO_T stAencMod = {AX_ID_AENC, 0, (APP_S32)u8AencChn};
        (void)AX_SYS_UnLink(&stAiMod, &stAencMod);
        bAiAencLinked = APP_FALSE;
    }
    /* Fall through: also roll back the AI device and pool if they were already acquired */
    if (ptSdkHalAudioAiHandle && ptSdkHalAudioAiHandle->bAiDevEnabled) {
        (void)AX_AI_DisableDev(u8AiCard, u8AiDevice);
        ptSdkHalAudioAiHandle->bAiDevEnabled = APP_FALSE;
    }

    if (bPoolAttached) {
        (void)AX_AI_DetachPool(u8AiCard, u8AiDevice);
        bPoolAttached = APP_FALSE;
    }

EXIT_DESTROY_POOL:
    if (bPoolCreated) {
        (void)AX_POOL_DestroyPool(hPool);
    }

EXIT_FAIL:
    sdk_hal_audio_free_ai_ctx(&ptSdkHalAudioAiHandle);
    if (bAencInited) {
        APP_S32 s32DeinitRet = AX_AENC_DeInit();
        if (APP_SUCCESS != s32DeinitRet) {
            APP_LOG_ERR("AX_AENC_DeInit failed, ret=0x%x", s32DeinitRet);
        }
    }
    if (bAiInited) {
        APP_S32 s32DeinitRet = AX_AI_DeInit();
        if (APP_SUCCESS != s32DeinitRet) {
            APP_LOG_ERR("AX_AI_DeInit failed, ret=0x%x", s32DeinitRet);
        }
    }
    return s32Ret;
}

/**
 * @brief  Deinitialize the AI/AENC audio input path.
 *
 * @param[in] audio_ai_handle AI management handle.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * Design flow:
 * 1. Validate parameters;
 * 2. Destroy the AENC channel;
 * 3. Unlink AI -> AENC;
 * 4. Disable the AI device and detach the memory pool;
 * 5. Destroy the memory pool;
 * 6. Clear statistics and release the handle;
 * 7. Deinitialize the AI/AENC modules.
 *
 * @note The channel is destroyed before unlinking: the driver may reject an unlink while the channel exists.
 */
APP_S32 sdk_hal_audio_ai_teardown(AUDIO_AI_HANDLE audio_ai_handle)
{
    SDK_HAL_AUDIO_AI_CTX_S *ptSdkHalAudioAiHandle = (SDK_HAL_AUDIO_AI_CTX_S *)audio_ai_handle;
    APP_S32                  s32Ret                = APP_SUCCESS;

    SAMPLE_CHECK((!ptSdkHalAudioAiHandle), APP_ERR_POINTER_INVALID);

    /* Neither key resource was created, so setup did not complete; free the handle and return success to stay idempotent */
    if (!ptSdkHalAudioAiHandle->bAiDevEnabled && !ptSdkHalAudioAiHandle->bAencChnCreated) {
        sdk_hal_audio_free_ai_ctx(&ptSdkHalAudioAiHandle);
        return APP_SUCCESS;
    }

    /* 1. Destroy the AENC channel */
    if (ptSdkHalAudioAiHandle->bAencChnCreated) {
        if (APP_SUCCESS != AX_AENC_DestroyChn(ptSdkHalAudioAiHandle->aencChn)) {
            APP_LOG_ERR("AX_AENC_DestroyChn failed, chn=%d", ptSdkHalAudioAiHandle->aencChn);
            s32Ret = APP_ERR_INIT_FAILED;
        }
        ptSdkHalAudioAiHandle->bAencChnCreated = APP_FALSE;
    }

    /* 2. Unlink AI -> AENC so no data is pushed when the device is disabled later */
    if (ptSdkHalAudioAiHandle->bAiAencLinked) {
        AX_MOD_INFO_T stAiMod   = {AX_ID_AI, (APP_S32)ptSdkHalAudioAiHandle->u8AiCard,
                                   (APP_S32)ptSdkHalAudioAiHandle->u8AiDevice};
        AX_MOD_INFO_T stAencMod = {AX_ID_AENC, 0, (APP_S32)ptSdkHalAudioAiHandle->aencChn};

        if (APP_SUCCESS != AX_SYS_UnLink(&stAiMod, &stAencMod)) {
            APP_LOG_ERR("AX_SYS_UnLink AI->AENC failed, aenc=%d", ptSdkHalAudioAiHandle->aencChn);
            s32Ret = APP_ERR_INIT_FAILED;
        }
        ptSdkHalAudioAiHandle->bAiAencLinked = APP_FALSE;
    }

    /* 3. Disable the device before detaching the pool; detaching while the device runs may make the driver access a freed pool */
    if (ptSdkHalAudioAiHandle->bAiDevEnabled) {
        if (APP_SUCCESS != AX_AI_DisableDev(ptSdkHalAudioAiHandle->u8AiCard, ptSdkHalAudioAiHandle->u8AiDevice)) {
            APP_LOG_ERR("AX_AI_DisableDev failed, ai(%u/%u)", ptSdkHalAudioAiHandle->u8AiCard, ptSdkHalAudioAiHandle->u8AiDevice);
            s32Ret = APP_ERR_INIT_FAILED;
        }

        if (APP_SUCCESS != AX_AI_DetachPool(ptSdkHalAudioAiHandle->u8AiCard, ptSdkHalAudioAiHandle->u8AiDevice)) {
            APP_LOG_ERR("AX_AI_DetachPool failed, ai(%u/%u)", ptSdkHalAudioAiHandle->u8AiCard, ptSdkHalAudioAiHandle->u8AiDevice);
            s32Ret = APP_ERR_INIT_FAILED;
        }

        ptSdkHalAudioAiHandle->bAiDevEnabled = APP_FALSE;
        ptSdkHalAudioAiHandle->u8AiCard = 0;
        ptSdkHalAudioAiHandle->u8AiDevice = 0;
    }

    /* 4. Destroy the audio pool; must happen after every resource using it is released */
    if (ptSdkHalAudioAiHandle->pool != AX_INVALID_POOLID) {
        (void)AX_POOL_DestroyPool(ptSdkHalAudioAiHandle->pool);
        ptSdkHalAudioAiHandle->pool = AX_INVALID_POOLID;
    }

    /* 5. Clear the statistics counters */
    ptSdkHalAudioAiHandle->u64GetCount = 0;
    ptSdkHalAudioAiHandle->u64PushCount = 0;
    ptSdkHalAudioAiHandle->u64FailCount = 0;

    sdk_hal_audio_free_ai_ctx(&ptSdkHalAudioAiHandle);

    /* 6. Module-level AI/AENC deinitialization; must run after the handle is no longer used */
    {
        APP_S32 s32DeinitRet = AX_AENC_DeInit();
        if (APP_SUCCESS != s32DeinitRet) {
            APP_LOG_ERR("AX_AENC_DeInit failed, ret=0x%x", s32DeinitRet);
            s32Ret = APP_ERR_INIT_FAILED;
        }
    }
    {
        APP_S32 s32DeinitRet = AX_AI_DeInit();
        if (APP_SUCCESS != s32DeinitRet) {
            APP_LOG_ERR("AX_AI_DeInit failed, ret=0x%x", s32DeinitRet);
            s32Ret = APP_ERR_INIT_FAILED;
        }
    }

    return s32Ret;
}

/**
 * @brief  Fetch one audio bitstream frame from AENC.
 *
 * @param[in]  audio_ai_handle AI management handle.
 * @param[out] pStream         Output bitstream.
 * @param[in]  nMilliSec       Timeout in milliseconds; -1 waits indefinitely.
 *
 * @return APP_SUCCESS on success; APP_ERR_BUF_EMPTY means no data yet;
 *         APP_ERR_INIT_FAILED when the SDK reports a real failure.
 *
 * Design flow:
 * 1. Validate parameters and channel state;
 * 2. Call AX_AENC_GetStream to fetch the encoded bitstream;
 * 3. Count on success; on failure count and return the APP status code.
 *
 * @note "Buffer empty" is a normal polling result and logs no error; the caller handles it via the counters.
 */
APP_S32 sdk_hal_audio_getstream(AUDIO_AI_HANDLE audio_ai_handle, SDK_HAL_AUDIO_STREAM_S *pStream, APP_S32 nMilliSec)
{
    SDK_HAL_AUDIO_AI_CTX_S *ptSdkHalAudioAiHandle = (SDK_HAL_AUDIO_AI_CTX_S *)audio_ai_handle;
    AX_AUDIO_STREAM_T        stAxStream            = {0};
    APP_S32                  s32Ret                = APP_SUCCESS;

    SAMPLE_CHECK((!ptSdkHalAudioAiHandle || !pStream), APP_ERR_POINTER_INVALID);

    if (!ptSdkHalAudioAiHandle->bAencChnCreated) {
        APP_LOG_ERR("AENC channel not created");
        return APP_ERR_INIT_FAILED;
    }

    /* Fetch the stream; the caller owns the returned bitstream and must call release_stream when done */
    s32Ret = AX_AENC_GetStream(ptSdkHalAudioAiHandle->aencChn, &stAxStream, nMilliSec);
    if (APP_SUCCESS != s32Ret) {
        if (AX_ERR_AENC_BUF_EMPTY == s32Ret || AX_ERR_AI_BUF_EMPTY == s32Ret) {
            /* No data yet: count only and log nothing to avoid flooding logs during high frame rate polling */
            ptSdkHalAudioAiHandle->u64FailCount++;
            return APP_ERR_BUF_EMPTY;
        }
        APP_LOG_ERR("AX_AENC_GetStream Fail: 0x%x", s32Ret);
        ptSdkHalAudioAiHandle->u64FailCount++;
        return APP_ERR_INIT_FAILED;
    }

    sdk_hal_audio_stream_fromAx(&stAxStream, pStream);
    ptSdkHalAudioAiHandle->u64GetCount++;
    return APP_SUCCESS;
}

/**
 * @brief  Return an audio bitstream fetched from AENC.
 *
 * @param[in] audio_ai_handle AI management handle.
 * @param[in] pStream         Bitstream to return.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * Design flow:
 * 1. Validate parameters and channel state;
 * 2. Call AX_AENC_ReleaseStream to return it.
 *
 * @note Each frame may be returned only once; returning it twice corrupts the AENC internal list.
 */
APP_S32 sdk_hal_audio_release_stream(AUDIO_AI_HANDLE audio_ai_handle, SDK_HAL_AUDIO_STREAM_S *pStream)
{
    SDK_HAL_AUDIO_AI_CTX_S *ptSdkHalAudioAiHandle = (SDK_HAL_AUDIO_AI_CTX_S *)audio_ai_handle;
    AX_AUDIO_STREAM_T        stAxStream;

    SAMPLE_CHECK((!ptSdkHalAudioAiHandle || !pStream), APP_ERR_POINTER_INVALID);

    if (!ptSdkHalAudioAiHandle->bAencChnCreated) {
        return APP_ERR_INIT_FAILED;
    }

    sdk_hal_audio_stream_toAx(pStream, &stAxStream);

    if (APP_SUCCESS != AX_AENC_ReleaseStream(ptSdkHalAudioAiHandle->aencChn, &stAxStream)) {
        APP_LOG_ERR("AX_AENC_ReleaseStream failed, chn=%d", ptSdkHalAudioAiHandle->aencChn);
        return APP_ERR_INIT_FAILED;
    }

    return APP_SUCCESS;
}

/*==============================================================================
 * AO/ADEC audio decoding and playback path
 *============================================================================*/

/**
 * @brief  Initialize the AO/ADEC audio output path (supports ADEC bitstream mode and WAV PCM mode).
 *
 * ADEC mode (pWavFilePath == NULL): use the AO/ADEC configuration in pArgs.
 * WAV mode (pWavFilePath != NULL): open the WAV file and parse its header to derive AO parameters,
 *   skip ADEC channel creation, and let sdk_hal_audio_pushstream send PCM frames directly to AO.
 *
 * @param[in]  pArgs            AO/ADEC setup parameters.
 * @param[out] audio_ao_handle  Output AO management handle.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * Error handling:
 * - on any step failure, roll back the succeeded steps in reverse order and free the handle memory.
 *
 * @note In WAV mode the AO sample rate/bit width/channel count all come from the file header, and AO parameters set by the caller are ignored;
 *       both modes share the same handle struct, with bWavMode distinguishing later behavior.
 */
APP_S32 sdk_hal_audio_ao_setup(const SDK_HAL_AUDIO_AO_SETUP_ARGS_S *pArgs, AUDIO_AO_HANDLE *audio_ao_handle)
{
    APP_S32                   s32Ret              = APP_SUCCESS;
    AX_AO_ATTR_T             stAoAttr            = {0};
    AX_ADEC_CHN_ATTR_T       stAdecAttr          = {0};
    AX_POOL_CONFIG_T         stPoolCfg           = {0};
    AX_POOL                  hPool               = AX_INVALID_POOLID;
    SDK_HAL_AUDIO_AO_CTX_S  *ptSdkHalAudioAoHandle = NULL;
    APP_U8                    u8AoCard             = 0;
    APP_U8                    u8AoDevice           = 0;
    APP_U8                    u8AdecChn            = 0;
    APP_BOOL                  bPoolCreated        = APP_FALSE;
    APP_BOOL                  bPoolAttached       = APP_FALSE;
    APP_BOOL                  bWavMode            = APP_FALSE;
    APP_BOOL                  bAoInited           = APP_FALSE;
    APP_BOOL                  bAdecInited         = APP_FALSE;
    FILE                    *fpWav               = NULL;
    /* WAV-derived parameters: used in WAV mode only; initial values provide sane defaults if header parsing fails */
    APP_U16                   nWavChannels        = 0;
    AX_AUDIO_SAMPLE_RATE_E   enWavSampleRate     = AX_AUDIO_SAMPLE_RATE_16000;
    AX_AUDIO_BIT_WIDTH_E     enWavBitwidth       = AX_AUDIO_BIT_WIDTH_16;
    AX_AUDIO_SOUND_MODE_E    enWavSoundmode      = AX_AUDIO_SOUND_MODE_MONO;
    APP_U32                   nWavDataSize        = 0;
    APP_U32                   nWavFrameBytes      = 0;

    /* 1. Validate parameters; in WAV mode AO parameters come from the file header, so validation is relaxed */
    SAMPLE_CHECK((!audio_ao_handle), APP_ERR_POINTER_INVALID);
    SAMPLE_CHECK((!sdk_hal_audio_isValidAoSetupArgs(pArgs)), APP_ERR_INVALID_PARAM);
    *audio_ao_handle = NULL;

    bWavMode = (pArgs->pWavFilePath != NULL) ? APP_TRUE : APP_FALSE;

    /* 1b. Module-level AO/ADEC initialization */
    s32Ret = AX_AO_Init();
    SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), (s32Ret = APP_ERR_INIT_FAILED), EXIT_FAIL);
    bAoInited = APP_TRUE;

    s32Ret = AX_ADEC_Init();
    SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), (s32Ret = APP_ERR_INIT_FAILED), EXIT_FAIL);
    bAdecInited = APP_TRUE;

    /* 2. Allocate and clear the context memory */
    ptSdkHalAudioAoHandle = (SDK_HAL_AUDIO_AO_CTX_S *)malloc(sizeof(SDK_HAL_AUDIO_AO_CTX_S));
    SAMPLE_CHECK_GOTO((!ptSdkHalAudioAoHandle), APP_ERR_MALLOC_FAILED, EXIT_FAIL);
    memset(ptSdkHalAudioAoHandle, 0, sizeof(*ptSdkHalAudioAoHandle));
    ptSdkHalAudioAoHandle->pool = AX_INVALID_POOLID;

    /* ---- WAV mode: open the file and parse its header ---- */
    /* ---- WAV mode: open the file and parse the header; on failure jump to EXIT_CLOSE_WAV to close the file ---- */
    if (bWavMode) {
        APP_U32 nBytesPerSample;

        fpWav = fopen(pArgs->pWavFilePath, "rb");
        if (!fpWav) {
            APP_LOG_ERR("open WAV failed: %s", pArgs->pWavFilePath);
            s32Ret = APP_ERR_INIT_FAILED;
            goto EXIT_FAIL;
        }

        s32Ret = sdk_hal_audio_read_wav_header(fpWav, pArgs->pWavFilePath,
                                               &nWavChannels, &enWavSampleRate,
                                               &enWavBitwidth, &nWavDataSize);
        if (s32Ret != 0) {
            s32Ret = APP_ERR_INIT_FAILED;
            goto EXIT_CLOSE_WAV;
        }

        enWavSoundmode = (nWavChannels == 1)
            ? AX_AUDIO_SOUND_MODE_MONO : AX_AUDIO_SOUND_MODE_STEREO;

        nBytesPerSample = (enWavBitwidth == AX_AUDIO_BIT_WIDTH_16) ? 2 : 4;
        /* Bytes per frame = period samples * channels * bytes per sample; clamp to the block size when larger,
         * otherwise AX_POOL_GetBlock fails on an oversized request */
        if (pArgs->u32PeriodSize > 0) {
            nWavFrameBytes = pArgs->u32PeriodSize * nWavChannels * nBytesPerSample;
        } else {
            nWavFrameBytes = APP_AUDIO_PERIOD_SIZE * nWavChannels * nBytesPerSample;
        }
        if (nWavFrameBytes > pArgs->u32PoolBlkSize || nWavFrameBytes == 0) {
            nWavFrameBytes = pArgs->u32PoolBlkSize;
        }

        ptSdkHalAudioAoHandle->u32WavDataRemain = nWavDataSize;
        ptSdkHalAudioAoHandle->u32WavFrameBytes = nWavFrameBytes;
        ptSdkHalAudioAoHandle->enWavBitwidth    = enWavBitwidth;
        ptSdkHalAudioAoHandle->enWavSoundmode   = enWavSoundmode;
        ptSdkHalAudioAoHandle->fpWav            = (APP_VOID *)fpWav;
    }

    /* 2b. Create the audio private pool; zero pool parameters mean reuse an externally created pool */
    if (pArgs->u32PoolBlkSize > 0 && pArgs->u32PoolBlkCnt > 0) {
        stPoolCfg.MetaSize    = APP_AUDIO_POOL_META_SIZE;
        stPoolCfg.BlkSize     = pArgs->u32PoolBlkSize;
        stPoolCfg.BlkCnt      = pArgs->u32PoolBlkCnt;
        stPoolCfg.IsMergeMode = APP_FALSE;
        stPoolCfg.CacheMode   = SDK_HAL_POOL_CACHE_NONCACHE;
        snprintf((APP_CHAR *)stPoolCfg.PartitionName, sizeof(stPoolCfg.PartitionName), "%s", "anonymous");
        snprintf((APP_CHAR *)stPoolCfg.PoolName, sizeof(stPoolCfg.PoolName), "%s", "AUDIO_PLAY");

        hPool = AX_POOL_CreatePool(&stPoolCfg);
        if (AX_INVALID_POOLID == hPool) {
            APP_LOG_ERR("AX_POOL_CreatePool for audio AO failed");
            s32Ret = APP_ERR_INIT_FAILED;
            goto EXIT_CLOSE_WAV;
        }
        bPoolCreated = APP_TRUE;
    }

    /* 3. Fill in the AO parameters; WAV mode uses header-derived values to avoid pitch shifts from mismatched audio content */
    u8AoCard   = pArgs->stAoCfg.u8Card;
    u8AoDevice = pArgs->stAoCfg.u8Device;
    u8AdecChn  = pArgs->stAdecCfg.u8AdecChn;

    stAoAttr.enBitwidth     = bWavMode ? enWavBitwidth
                                       : sdk_hal_audio_bitWidth_toAx(pArgs->stAoCfg.enBitwidth);
    stAoAttr.enSoundmode    = bWavMode ? enWavSoundmode
                                       : sdk_hal_audio_soundMode_toAx(pArgs->stAoCfg.enSoundmode);
    stAoAttr.u32ChnCnt      = bWavMode ? nWavChannels    : pArgs->stAoCfg.u32ChnCnt;
    stAoAttr.enSamplerate   = bWavMode ? enWavSampleRate
                                       : sdk_hal_audio_sampleRate_toAx(pArgs->stAoCfg.enSampleRate);
    stAoAttr.enLinkMode     = AX_LINK_MODE;
    stAoAttr.U32Depth       = 30;
    stAoAttr.u32PeriodSize  = (pArgs->u32PeriodSize > 0)  ? pArgs->u32PeriodSize  : APP_AUDIO_PERIOD_SIZE;
    stAoAttr.u32PeriodCount = (pArgs->u32PeriodCount > 0) ? pArgs->u32PeriodCount : APP_AUDIO_PERIOD_COUNT;
    stAoAttr.bInsertSilence = APP_FALSE;

    /* 4. Configure the AO public attributes; must precede enabling the device */
    s32Ret = AX_AO_SetPubAttr(u8AoCard, u8AoDevice, &stAoAttr);
    SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), (s32Ret = APP_ERR_INIT_FAILED), EXIT_DESTROY_POOL);

    /* 5. Enable the AO device */
    s32Ret = AX_AO_EnableDev(u8AoCard, u8AoDevice);
    SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), (s32Ret = APP_ERR_INIT_FAILED), EXIT_DESTROY_POOL);
    ptSdkHalAudioAoHandle->bAoDevEnabled = APP_TRUE;

    /* 5b. Set the playback gain (matching FRTDemo audio.json); failure only warns */
    {
        APP_S32 s32VolRet = AX_AO_SetVqeVolume(u8AoCard, u8AoDevice, 5.0);
        if (APP_SUCCESS != s32VolRet) {
            APP_LOG_WAR("AX_AO_SetVqeVolume failed, ret=0x%x, continue", s32VolRet);
        }
    }

    /* 6. Create the ADEC decoding channel; WAV mode is PCM pass-through and needs no decoding */
    if (!bWavMode) {
        stAdecAttr.enType     = sdk_hal_audio_payload_toAx(pArgs->stAdecCfg.enType);
        stAdecAttr.u32BufSize = pArgs->stAdecCfg.u32BufSize;
        stAdecAttr.enMode     = AX_ADEC_MODE_PACK;
        stAdecAttr.enLinkMode = AX_LINK_MODE;

        s32Ret = AX_ADEC_CreateChn(u8AdecChn, &stAdecAttr);
        SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), (s32Ret = APP_ERR_INIT_FAILED), EXIT_DISABLE_AO_DEV);
        ptSdkHalAudioAoHandle->bAdecChnCreated = APP_TRUE;
        ptSdkHalAudioAoHandle->adecChn = u8AdecChn;

        if (hPool != AX_INVALID_POOLID) {
            s32Ret = AX_ADEC_AttachPool(u8AdecChn, hPool);
            SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), (s32Ret = APP_ERR_INIT_FAILED), EXIT_DESTROY_ADEC_CHN);
            bPoolAttached = APP_TRUE;
            ptSdkHalAudioAoHandle->bAdecPoolAttached = APP_TRUE;
        }

        {
            /* AO usage is optional, so the ADEC->AO link is kept inside the HAL as well;
             * the upper layer only needs to pushstream after setup, without knowing about module binding */
            AX_MOD_INFO_T stAdecMod = {AX_ID_ADEC, 0, (APP_S32)u8AdecChn};
            AX_MOD_INFO_T stAoMod   = {AX_ID_AO, (APP_S32)u8AoCard, (APP_S32)u8AoDevice};

            s32Ret = AX_SYS_Link(&stAdecMod, &stAoMod);
            SAMPLE_CHECK_GOTO((APP_SUCCESS != s32Ret), (s32Ret = APP_ERR_INIT_FAILED), EXIT_DETACH_ADEC_POOL);
            ptSdkHalAudioAoHandle->bAdecAoLinked = APP_TRUE;
        }
    }

    /* 7. Save the context and output the handle */
    ptSdkHalAudioAoHandle->bWavMode   = bWavMode;
    ptSdkHalAudioAoHandle->pool       = hPool;
    ptSdkHalAudioAoHandle->u8AoCard   = u8AoCard;
    ptSdkHalAudioAoHandle->u8AoDevice = u8AoDevice;

    *audio_ao_handle = (AUDIO_AO_HANDLE)ptSdkHalAudioAoHandle;
    return APP_SUCCESS;

EXIT_DETACH_ADEC_POOL:
    if (bPoolAttached) {
        (void)AX_ADEC_DetachPool(u8AdecChn);
        bPoolAttached = APP_FALSE;
        ptSdkHalAudioAoHandle->bAdecPoolAttached = APP_FALSE;
    }

EXIT_DESTROY_ADEC_CHN:
    if (ptSdkHalAudioAoHandle->bAdecChnCreated) {
        (void)AX_ADEC_DestroyChn(u8AdecChn);
        ptSdkHalAudioAoHandle->bAdecChnCreated = APP_FALSE;
    }

EXIT_DISABLE_AO_DEV:
    if (ptSdkHalAudioAoHandle && ptSdkHalAudioAoHandle->bAoDevEnabled) {
        (void)AX_AO_DisableDev(u8AoCard, u8AoDevice);
        ptSdkHalAudioAoHandle->bAoDevEnabled = APP_FALSE;
    }

EXIT_DESTROY_POOL:
    if (bPoolCreated) {
        (void)AX_POOL_DestroyPool(hPool);
    }

EXIT_CLOSE_WAV:
    if (fpWav) {
        fclose(fpWav);
    }

EXIT_FAIL:
    sdk_hal_audio_free_ao_ctx(&ptSdkHalAudioAoHandle);
    if (bAdecInited) {
        APP_S32 s32DeinitRet = AX_ADEC_DeInit();
        if (APP_SUCCESS != s32DeinitRet) {
            APP_LOG_ERR("AX_ADEC_DeInit failed, ret=0x%x", s32DeinitRet);
        }
    }
    if (bAoInited) {
        APP_S32 s32DeinitRet = AX_AO_DeInit();
        if (APP_SUCCESS != s32DeinitRet) {
            APP_LOG_ERR("AX_AO_DeInit failed, ret=0x%x", s32DeinitRet);
        }
    }
    return s32Ret;
}

/**
 * @brief  Deinitialize the AO/ADEC audio output path.
 *
 * @param[in] audio_ao_handle AO management handle.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * Design flow:
 * 1. Validate parameters;
 * 2. Unlink ADEC -> AO;
 * 3. Detach the ADEC memory pool;
 * 4. Destroy the ADEC channel;
 * 5. Disable the AO device;
 * 6. Close the WAV file (WAV mode);
 * 7. Destroy the audio pool;
 * 8. Release the handle and deinitialize the AO/ADEC modules.
 *
 * @note Unlink must precede channel destruction; otherwise the driver rejects destruction while the channel is still linked.
 */
APP_S32 sdk_hal_audio_ao_teardown(AUDIO_AO_HANDLE audio_ao_handle)
{
    SDK_HAL_AUDIO_AO_CTX_S *ptSdkHalAudioAoHandle = (SDK_HAL_AUDIO_AO_CTX_S *)audio_ao_handle;
    APP_S32                  s32Ret                = APP_SUCCESS;

    SAMPLE_CHECK((!ptSdkHalAudioAoHandle), APP_ERR_POINTER_INVALID);

    /* If device, channel, and WAV are all inactive, setup did not complete; free the handle directly to stay idempotent */
    if (!ptSdkHalAudioAoHandle->bAoDevEnabled
        && !ptSdkHalAudioAoHandle->bAdecChnCreated
        && !ptSdkHalAudioAoHandle->bWavMode) {
        sdk_hal_audio_free_ao_ctx(&ptSdkHalAudioAoHandle);
        return APP_SUCCESS;
    }

    /* 1. Unlink ADEC -> AO */
    if (ptSdkHalAudioAoHandle->bAdecAoLinked) {
        AX_MOD_INFO_T stAdecMod = {AX_ID_ADEC, 0, (APP_S32)ptSdkHalAudioAoHandle->adecChn};
        AX_MOD_INFO_T stAoMod   = {AX_ID_AO, (APP_S32)ptSdkHalAudioAoHandle->u8AoCard,
                                   (APP_S32)ptSdkHalAudioAoHandle->u8AoDevice};

        if (APP_SUCCESS != AX_SYS_UnLink(&stAdecMod, &stAoMod)) {
            APP_LOG_ERR("AX_SYS_UnLink ADEC->AO failed, adec=%d ao(%u/%u)",
                        ptSdkHalAudioAoHandle->adecChn,
                        ptSdkHalAudioAoHandle->u8AoCard,
                        ptSdkHalAudioAoHandle->u8AoDevice);
            s32Ret = APP_ERR_INIT_FAILED;
        }
        ptSdkHalAudioAoHandle->bAdecAoLinked = APP_FALSE;
    }

    /* 2. Detach the ADEC memory pool so the driver no longer references it after channel destruction */
    if (ptSdkHalAudioAoHandle->bAdecPoolAttached) {
        if (APP_SUCCESS != AX_ADEC_DetachPool(ptSdkHalAudioAoHandle->adecChn)) {
            APP_LOG_ERR("AX_ADEC_DetachPool failed, chn=%d", ptSdkHalAudioAoHandle->adecChn);
            s32Ret = APP_ERR_INIT_FAILED;
        }
        ptSdkHalAudioAoHandle->bAdecPoolAttached = APP_FALSE;
    }

    /* 3. Destroy the ADEC channel */
    if (ptSdkHalAudioAoHandle->bAdecChnCreated) {
        if (APP_SUCCESS != AX_ADEC_DestroyChn(ptSdkHalAudioAoHandle->adecChn)) {
            APP_LOG_ERR("AX_ADEC_DestroyChn failed, chn=%d", ptSdkHalAudioAoHandle->adecChn);
            s32Ret = APP_ERR_INIT_FAILED;
        }
        ptSdkHalAudioAoHandle->bAdecChnCreated = APP_FALSE;
        ptSdkHalAudioAoHandle->adecChn = 0;
    }

    /* 4. Disable the AO device and stop playback */
    if (ptSdkHalAudioAoHandle->bAoDevEnabled) {
        if (APP_SUCCESS != AX_AO_DisableDev(ptSdkHalAudioAoHandle->u8AoCard, ptSdkHalAudioAoHandle->u8AoDevice)) {
            APP_LOG_ERR("AX_AO_DisableDev failed, ao(%u/%u)", ptSdkHalAudioAoHandle->u8AoCard, ptSdkHalAudioAoHandle->u8AoDevice);
            s32Ret = APP_ERR_INIT_FAILED;
        }
        ptSdkHalAudioAoHandle->bAoDevEnabled = APP_FALSE;
        ptSdkHalAudioAoHandle->u8AoCard = 0;
        ptSdkHalAudioAoHandle->u8AoDevice = 0;
    }

    /* 5. Close the WAV file (fpWav is NULL outside WAV mode, so this is skipped naturally) */
    if (ptSdkHalAudioAoHandle->fpWav) {
        fclose((FILE *)ptSdkHalAudioAoHandle->fpWav);
        ptSdkHalAudioAoHandle->fpWav = NULL;
    }

    /* 6. Destroy the audio pool (pool is valid only when this module created it) */
    if (ptSdkHalAudioAoHandle->pool != AX_INVALID_POOLID) {
        (void)AX_POOL_DestroyPool(ptSdkHalAudioAoHandle->pool);
        ptSdkHalAudioAoHandle->pool = AX_INVALID_POOLID;
    }

    sdk_hal_audio_free_ao_ctx(&ptSdkHalAudioAoHandle);

    /* 7. Module-level AO/ADEC deinitialization */
    {
        APP_S32 s32DeinitRet = AX_ADEC_DeInit();
        if (APP_SUCCESS != s32DeinitRet) {
            APP_LOG_ERR("AX_ADEC_DeInit failed, ret=0x%x", s32DeinitRet);
            s32Ret = APP_ERR_INIT_FAILED;
        }
    }
    {
        APP_S32 s32DeinitRet = AX_AO_DeInit();
        if (APP_SUCCESS != s32DeinitRet) {
            APP_LOG_ERR("AX_AO_DeInit failed, ret=0x%x", s32DeinitRet);
            s32Ret = APP_ERR_INIT_FAILED;
        }
    }

    return s32Ret;
}

/**
 * @brief  Push audio data: bitstream mode feeds ADEC, WAV mode sends PCM frames to AO.
 *
 * ADEC mode: pStream is the encoded bitstream, sent for decoding via AX_ADEC_SendStream.
 * WAV mode: pStream is ignored (may be NULL); each call reads one PCM frame from the internal WAV file and sends it via AX_AO_SendFrame.
 *
 * @param[in] audio_ao_handle AO management handle.
 * @param[in] pStream         Audio bitstream to push (ignored in WAV mode).
 * @param[in] nMilliSec       Timeout in milliseconds; a negative value means blocking send.
 *
 * @return APP_SUCCESS on success (in WAV mode it means data remains); -1 means the WAV file is exhausted; other values are error codes.
 *
 * @note In WAV mode the block request takes the smaller of "remaining bytes" and "bytes per frame",
 *       so a trailing partial frame still plays correctly and no data past the end of file is read.
 */
APP_S32 sdk_hal_audio_pushstream(AUDIO_AO_HANDLE audio_ao_handle, const SDK_HAL_AUDIO_STREAM_S *pStream, APP_S32 nMilliSec)
{
    SDK_HAL_AUDIO_AO_CTX_S *ptSdkHalAudioAoHandle = (SDK_HAL_AUDIO_AO_CTX_S *)audio_ao_handle;
    AX_AUDIO_STREAM_T        stAxStream;
    APP_S32                  s32Ret                = APP_SUCCESS;

    SAMPLE_CHECK((!ptSdkHalAudioAoHandle), APP_ERR_POINTER_INVALID);

    /* ---- WAV mode: read one PCM frame from the file, AX_AO_SendFrame ---- */
    /* ---- WAV mode: read one PCM frame from the file, then send it to the sound card via AX_AO_SendFrame ---- */
    if (ptSdkHalAudioAoHandle->bWavMode) {
        AX_AUDIO_FRAME_T stFrame;
        APP_U32 nReadBytes;
        APP_U32 nActualRead;
        FILE  *fp = (FILE *)ptSdkHalAudioAoHandle->fpWav;

        if (ptSdkHalAudioAoHandle->u32WavDataRemain == 0) {
            return -1;  /* EOF */
            /* Zero remaining bytes means playback ended; return -1 for the caller to detect, not treated as an error */
        }

        /* Read by remaining bytes when the tail is shorter than one frame, to avoid reading past the WAV data */
        nReadBytes = (ptSdkHalAudioAoHandle->u32WavDataRemain > ptSdkHalAudioAoHandle->u32WavFrameBytes)
                     ? ptSdkHalAudioAoHandle->u32WavFrameBytes
                     : ptSdkHalAudioAoHandle->u32WavDataRemain;

        memset(&stFrame, 0, sizeof(stFrame));
        /* Allocate a block from the audio pool and get its virtual address; any failure must return the block first */
        stFrame.u32BlkId = AX_POOL_GetBlock(ptSdkHalAudioAoHandle->pool, nReadBytes, NULL);
        if (stFrame.u32BlkId == AX_INVALID_BLOCKID) {
            APP_LOG_ERR("AX_POOL_GetBlock for WAV pushstream failed");
            return APP_ERR_INIT_FAILED;
        }
        stFrame.u64VirAddr = (APP_U8 *)AX_POOL_GetBlockVirAddr(stFrame.u32BlkId);
        if (!stFrame.u64VirAddr) {
            AX_POOL_ReleaseBlock(stFrame.u32BlkId);
            APP_LOG_ERR("AX_POOL_GetBlockVirAddr failed");
            return APP_ERR_INIT_FAILED;
        }
        nActualRead = fread((APP_VOID *)stFrame.u64VirAddr, 1, nReadBytes, fp);
        if (nActualRead == 0) {
            AX_POOL_ReleaseBlock(stFrame.u32BlkId);
            return -1;  /* EOF */
            /* File exhausted: return the block before returning -1 to avoid a leak */
        }

        stFrame.enBitwidth  = ptSdkHalAudioAoHandle->enWavBitwidth;
        stFrame.enSoundmode = ptSdkHalAudioAoHandle->enWavSoundmode;
        stFrame.u32Len      = nActualRead;
#if defined(PLATFORM_AX615) || defined(PLATFORM_AX637)
        /* AX615/AX637 add an explicit mixing input; a NULL mix frame means no mixing. */
        s32Ret = AX_AO_SendFrame(ptSdkHalAudioAoHandle->u8AoCard,
                                 ptSdkHalAudioAoHandle->u8AoDevice,
                                 &stFrame, NULL, 0.0f,
                                 (nMilliSec < 0) ? -1 : nMilliSec);
#else
        s32Ret = AX_AO_SendFrame(ptSdkHalAudioAoHandle->u8AoCard,
                                 ptSdkHalAudioAoHandle->u8AoDevice,
                                 &stFrame,
                                 (nMilliSec < 0) ? -1 : nMilliSec);
#endif
        /* SendFrame copies synchronously, so the block can be returned after it returns without waiting for playback */
        AX_POOL_ReleaseBlock(stFrame.u32BlkId);

        if (APP_SUCCESS != s32Ret) {
            APP_LOG_ERR("AX_AO_SendFrame for WAV failed: 0x%x", s32Ret);
            ptSdkHalAudioAoHandle->u64FailCount++;
            return APP_ERR_INIT_FAILED;
        }

        ptSdkHalAudioAoHandle->u32WavDataRemain -= nActualRead;
        ptSdkHalAudioAoHandle->u64PushCount++;
        return APP_SUCCESS;
    }

    /* ---- ADEC mode ---- */
    /* ---- ADEC bitstream mode ---- */
    SAMPLE_CHECK((!pStream), APP_ERR_POINTER_INVALID);

    if (!ptSdkHalAudioAoHandle->bAdecChnCreated) {
        APP_LOG_ERR("ADEC channel not created");
        return APP_ERR_INIT_FAILED;
    }

    /* nMilliSec < 0 means blocking send, otherwise non-blocking: a full buffer returns an error immediately */
    sdk_hal_audio_stream_toAx(pStream, &stAxStream);
    s32Ret = AX_ADEC_SendStream(ptSdkHalAudioAoHandle->adecChn, &stAxStream, (nMilliSec < 0) ? APP_TRUE : APP_FALSE);
    if (APP_SUCCESS != s32Ret) {
        APP_LOG_ERR("AX_ADEC_SendStream failed: 0x%x", s32Ret);
        ptSdkHalAudioAoHandle->u64FailCount++;
        return APP_ERR_INIT_FAILED;
    }

    ptSdkHalAudioAoHandle->u64PushCount++;
    return APP_SUCCESS;
}

/**
 * @brief  Wait until the AO device finishes playback.
 *
 * @param[in] audio_ao_handle AO management handle.
 * @param[in] nTimeoutMs      Timeout in milliseconds.
 *
 * @return APP_SUCCESS when playback completes; APP_ERR_* on timeout or error.
 *
 * @note Uses 10 ms polling instead of event waiting: simple to implement and imposes no extra driver requirements;
 *       the retry count is derived from the timeout, and a failed query returns success directly to avoid a hang.
 */
APP_S32 sdk_hal_audio_wait_ao_idle(AUDIO_AO_HANDLE audio_ao_handle, APP_S32 nTimeoutMs)
{
    SDK_HAL_AUDIO_AO_CTX_S *ptSdkHalAudioAoHandle = (SDK_HAL_AUDIO_AO_CTX_S *)audio_ao_handle;
    AX_AO_DEV_STATE_T       stStatus;
    APP_S32                  ret;
    APP_S32                  nRetry = nTimeoutMs / 10;

    SAMPLE_CHECK((!ptSdkHalAudioAoHandle), APP_ERR_POINTER_INVALID);

    /* An unenabled device has no pending data and is treated as idle */
    if (!ptSdkHalAudioAoHandle->bAoDevEnabled) {
        return APP_SUCCESS;
    }

    do {
        memset(&stStatus, 0, sizeof(stStatus));
        ret = AX_AO_QueryDevStat(ptSdkHalAudioAoHandle->u8AoCard,
                                 ptSdkHalAudioAoHandle->u8AoDevice, &stStatus);
        /* A failed query or zero busy blocks counts as idle, avoiding an endless wait in an error state */
        if (ret != APP_SUCCESS || stStatus.u32DevBusyNum == 0) {
            return APP_SUCCESS;
        }
        usleep(10 * 1000);
    } while (--nRetry > 0);

    APP_LOG_ERR("wait AO idle timeout");
    return APP_ERR_INIT_FAILED;
}

/**
 * @brief  WAV playback preparation: open the file, parse the header, and fill the context.
 *
 * Reuses an existing AO handle and fills only WAV-related fields. Creates a memory pool automatically if none exists.
 *
 * @param[in] audio_ao_handle Already initialized AO management handle.
 * @param[in] pWavFilePath    WAV file path; must not be NULL.
 * @param[in] u32PoolBlkSize  Pool block size (applies only when no pool exists).
 * @param[in] u32PoolBlkCnt   Pool block count (applies only when no pool exists).
 * @param[in] u32PeriodSize   AO period samples, used to compute bytes per frame.
 *
 * @return APP_SUCCESS on success; APP_ERR_* on failure.
 *
 * @note Unlike WAV mode in ao_setup, this function does not reconfigure the AO device and only prepares the data source,
 *       so the AO sample rate/bit width/channels must already match the WAV file; a mismatch causes pitch shifts or noise.
 */
APP_S32 sdk_hal_audio_wav_play_open(AUDIO_AO_HANDLE audio_ao_handle, const APP_CHAR *pWavFilePath,
                                   APP_U32 u32PoolBlkSize, APP_U32 u32PoolBlkCnt,
                                   APP_U32 u32PeriodSize)
{
    SDK_HAL_AUDIO_AO_CTX_S *ptCtx = (SDK_HAL_AUDIO_AO_CTX_S *)audio_ao_handle;
    APP_U16                  nWavChannels   = 0;
    AX_AUDIO_SAMPLE_RATE_E  enWavSampleRate = AX_AUDIO_SAMPLE_RATE_16000;
    AX_AUDIO_BIT_WIDTH_E    enWavBitwidth   = AX_AUDIO_BIT_WIDTH_16;
    APP_U32                  nWavDataSize    = 0;
    APP_U32                  nBytesPerSample;
    APP_U32                  nFrameBytes;
    FILE                   *fp;
    APP_S32                  s32Ret;

    SAMPLE_CHECK((!ptCtx || !pWavFilePath), APP_ERR_POINTER_INVALID);

    /* Create only when no pool exists and mark ownership so close releases only pools created here */
    if (ptCtx->pool == AX_INVALID_POOLID && u32PoolBlkSize > 0 && u32PoolBlkCnt > 0) {
        AX_POOL_CONFIG_T stPoolCfg = {0};

        stPoolCfg.MetaSize    = APP_AUDIO_POOL_META_SIZE;
        stPoolCfg.BlkSize     = u32PoolBlkSize;
        stPoolCfg.BlkCnt      = u32PoolBlkCnt;
        stPoolCfg.IsMergeMode = APP_FALSE;
        stPoolCfg.CacheMode   = SDK_HAL_POOL_CACHE_NONCACHE;
        snprintf((APP_CHAR *)stPoolCfg.PartitionName, sizeof(stPoolCfg.PartitionName), "%s", "anonymous");
        snprintf((APP_CHAR *)stPoolCfg.PoolName, sizeof(stPoolCfg.PoolName), "%s", "AUDIO_PLAY");

        ptCtx->pool = AX_POOL_CreatePool(&stPoolCfg);
        if (AX_INVALID_POOLID == ptCtx->pool) {
            APP_LOG_ERR("AX_POOL_CreatePool for WAV play failed");
            return APP_ERR_INIT_FAILED;
        }
        ptCtx->bPoolCreatedByWav = APP_TRUE;
    }

    /* Open and parse the WAV file; close the file handle before returning if parsing fails */
    fp = fopen(pWavFilePath, "rb");
    if (!fp) {
        APP_LOG_ERR("open WAV failed: %s", pWavFilePath);
        return APP_ERR_INIT_FAILED;
    }

    s32Ret = sdk_hal_audio_read_wav_header(fp, pWavFilePath,
                                           &nWavChannels, &enWavSampleRate,
                                           &enWavBitwidth, &nWavDataSize);
    if (s32Ret != 0) {
        fclose(fp);
        return APP_ERR_INIT_FAILED;
    }

    nBytesPerSample = (enWavBitwidth == AX_AUDIO_BIT_WIDTH_16) ? 2 : 4;
    /* Clamp bytes per frame to the block size so SendFrame does not fail to allocate a block */
    nFrameBytes = u32PeriodSize * nWavChannels * nBytesPerSample;
    if (nFrameBytes > u32PoolBlkSize || nFrameBytes == 0) {
        nFrameBytes = u32PoolBlkSize;
    }

    ptCtx->bWavMode          = APP_TRUE;
    ptCtx->fpWav             = (APP_VOID *)fp;
    ptCtx->u32WavDataRemain  = nWavDataSize;
    ptCtx->u32WavFrameBytes  = nFrameBytes;
    ptCtx->enWavBitwidth     = enWavBitwidth;
    ptCtx->enWavSoundmode    = (nWavChannels == 1) ? AX_AUDIO_SOUND_MODE_MONO : AX_AUDIO_SOUND_MODE_STEREO;

    return APP_SUCCESS;
}

/**
 * @brief  WAV playback end: close the file and clear the WAV fields in the context.
 *
 * Destroys the memory pool here if wav_play_open created it, avoiding a pool leak.
 *
 * @param[in] audio_ao_handle Already initialized AO management handle.
 *
 * @return None.
 *
 * @note Safe to call repeatedly; clears only WAV state and leaves the AO device and ADEC channel untouched.
 */
APP_VOID sdk_hal_audio_wav_play_close(AUDIO_AO_HANDLE audio_ao_handle)
{
    SDK_HAL_AUDIO_AO_CTX_S *ptCtx = (SDK_HAL_AUDIO_AO_CTX_S *)audio_ao_handle;

    if (!ptCtx) {
        return;
    }

    if (ptCtx->fpWav) {
        fclose((FILE *)ptCtx->fpWav);
        ptCtx->fpWav = NULL;
    }

    if (ptCtx->bPoolCreatedByWav && ptCtx->pool != AX_INVALID_POOLID) {
        (void)AX_POOL_DestroyPool(ptCtx->pool);
        ptCtx->pool = AX_INVALID_POOLID;
        ptCtx->bPoolCreatedByWav = APP_FALSE;
    }

    ptCtx->bWavMode          = APP_FALSE;
    ptCtx->u32WavDataRemain  = 0;
    ptCtx->u32WavFrameBytes  = 0;
}
