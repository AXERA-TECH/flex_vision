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
 * @file    media_tsync.c
 * @brief   L2 媒体控制层：跨板时间同步 / 帧触发会话。
 *
 * 【这个模块解决什么问题】
 *   两台相机拼图时，只“同帧率”不够：启动有相位差、晶振有频差、逐帧走网络触发又会带入排队抖动。
 *   本模块的做法是：由同步库提前约定“未来每一帧的参考时刻”，每块板用本机高精度定时器在截止时刻
 *   写 /dev/ax_frame_pulse，从而让两块板在同一参考时间点出沿。网络只传共同起点、控制状态和事后反馈。
 *
 * 【在 flex_vision 里的位置】
 *   - 它不碰 VIN/ISP，只负责“相机帧触发的时刻”；
 *   - AX637 上 IMX273 是从模式，帧触发来自 LPWM chn8。启用本模块后，sensor HAL 不再配置 chn8，
 *     由 ax_frame_pulse.ko 独占该通道；
 *   - 未启用时，本模块完全不启动；需要本地触发的 sensor（如 OG05B10 的 SyncSlave 表）由
 *     sdk_hal_sensor.c 的本地 LPWM 分支接管。
 *
 * 【线程模型】
 *
 *     media_tsync_prepare()       // 读取 ini [wireless_sync]；告诉 sensor HAL 使用外部帧触发
 *              |
 *     media_tsync_start()         // 打开库会话
 *              |---- tidWorker  -> sdk_hal_tsync_run()    // 阻塞，负责真正的定时与出沿
 *              |---- tidMonitor -> 每 5 秒读状态并打印    // 只观测，不参与控制
 *              |
 *     media_tsync_stop()          // 置停止标志 -> join worker -> join monitor -> close
 *
 * 【ini [wireless_sync] 配置项】（缺省段 = 关闭）
 *   enable         1=启用会话（默认 0）
 *   ref            ptp|mcu|aic（默认 ptp）
 *   role           standalone|controller|follower（默认 standalone）
 *   phc            PTP 参考设备（默认 /dev/ptp0）
 *   uart           C5 参考的 TSF 串口（默认 /dev/ttyS3）
 *   baud           C5 参考波特率（默认 921600）
 *   lock_chn       参考锁存通道（默认 0）
 *   peer           controller 的对端地址 ip:port（默认空）
 *   listen_port    follower 监听端口（默认 47654）
 *   pps_period_us  AIC follower 参考周期（默认 0）
 *   fps            帧率，两端必须一致（默认 30）
 *   width_us       脉宽，要求 width × fps < 1,000,000（默认 1000）
 *   cpu            定时线程绑定的 CPU（默认 2）
 *   rt_priority    SCHED_FIFO 优先级（默认 90）
 *   auto_start     controller/standalone 是否立即起发（默认 1）
 *   pulse_dev      输出设备（默认 /dev/ax_frame_pulse）
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "media_tsync.h"
#include "media_flow.h"
#include "com_cfg_parse.h"

/* prepare 阶段解析出来的库配置；生命周期覆盖整个会话（库在 open 时会拷贝所需字段） */
static SDK_HAL_TSYNC_CFG_S g_stTsyncCfg;

static APP_U64 media_tsync_mono_ms(APP_VOID)
{
    struct timespec stTs;

    if (0 != clock_gettime(CLOCK_MONOTONIC, &stTs)) {
        return 0;
    }
    return ((APP_U64)stTs.tv_sec * 1000ULL) + ((APP_U64)stTs.tv_nsec / 1000000ULL);
}

const APP_CHAR *media_tsync_state_str(MEDIA_TSYNC_STATE_E eState)
{
    switch (eState) {
    case MEDIA_TSYNC_STATE_DISABLED:     return "DISABLED";
    case MEDIA_TSYNC_STATE_SKIPPED:      return "SKIPPED";
    case MEDIA_TSYNC_STATE_OPEN_FAILED:  return "OPEN_FAILED";
    case MEDIA_TSYNC_STATE_START_FAILED: return "START_FAILED";
    case MEDIA_TSYNC_STATE_RUNNING:      return "RUNNING";
    case MEDIA_TSYNC_STATE_EXITED:       return "EXITED";
    default:                             return "UNKNOWN";
    }
}

/**
 * @brief 解析 ini [wireless_sync]，并把“是否由外部设备出触发”告诉 sensor HAL。
 *
 * 【为什么必须在 sdk_hal_sensor_init() 之前调用】
 *   AX637 的 IMX273 是从模式，`sdk_hal_sensor.c` 在打开相机时会配置 LPWM chn8/chn5/chn0。
 *   启用 TSF 后 chn8 要交给 /dev/ax_frame_pulse 独占，所以必须提前告诉 HAL；
 *   反过来，未启用 TSF 时 HAL 可以为需要本地触发的 sensor（OG05B10）配置本地 LPWM。
 *
 * @param[in] pstMediaCtx 媒体运行上下文（stTsync 字段由这里初始化）
 */
APP_VOID media_tsync_prepare(MEDIA_CONTEXT_S *pstMediaCtx)
{
    MEDIA_TSYNC_THREAD_S       *pstTsync = NULL;
    const COM_CFG_WIRELESS_SYNC_S  *pCfg     = NULL;

    if (!pstMediaCtx || !pstMediaCtx->pstComCfgIni) {
        return;
    }

    pstTsync = &pstMediaCtx->stTsync;
    memset(pstTsync, 0, sizeof(*pstTsync));
    memset(&g_stTsyncCfg, 0, sizeof(g_stTsyncCfg));

    pCfg = &pstMediaCtx->pstComCfgIni->stWirelessSync;

    /* 未启用：不建线程、不开设备。sensor HAL 会走本地触发/自由运行路径。 */
    if (!pCfg->bEnable) {
        APP_LOG("[TSYNC] disabled by [wireless_sync] enable=0");
        return;
    }

    /* 参考源：字符串转枚举，未知值回落到 PTP */
    g_stTsyncCfg.eRef = SDK_HAL_TSYNC_REF_PTP;
    if (0 == strcmp(pCfg->szRef, "mcu")) {
        g_stTsyncCfg.eRef = SDK_HAL_TSYNC_REF_MCU;      /* ESP32-C5 */
    } else if (0 == strcmp(pCfg->szRef, "aic")) {
        g_stTsyncCfg.eRef = SDK_HAL_TSYNC_REF_AIC;      /* AIC8800 */
    }

    /* 角色：字符串转枚举，未知值回落到单板 */
    g_stTsyncCfg.eRole = SDK_HAL_TSYNC_ROLE_STANDALONE;
    if (0 == strcmp(pCfg->szRole, "controller")) {
        g_stTsyncCfg.eRole = SDK_HAL_TSYNC_ROLE_CONTROLLER;  /* 主端：发起点、收集反馈 */
    } else if (0 == strcmp(pCfg->szRole, "follower")) {
        g_stTsyncCfg.eRole = SDK_HAL_TSYNC_ROLE_FOLLOWER;    /* 从端：跟随主端时间表，自行纠偏 */
    }

    /* 参考相关参数：只有对应参考源才会被 sdk_hal_tsync_open() 使用 */
    g_stTsyncCfg.pPhc  = pCfg->szPhc;
    g_stTsyncCfg.pUart = pCfg->szUart;
    g_stTsyncCfg.u32Baud    = pCfg->u32Baud;
    g_stTsyncCfg.u32LockChn = pCfg->u32LockChn;
    g_stTsyncCfg.pPeer      = (pCfg->szPeer[0]) ? pCfg->szPeer : NULL;
    g_stTsyncCfg.u32ListenPort  = pCfg->u32ListenPort;
    g_stTsyncCfg.u32PpsPeriodUs = pCfg->u32PpsPeriodUs;

    /* 帧调度参数：fps 和 width_us 必须与对端一致 */
    g_stTsyncCfg.u32Fps     = pCfg->u32Fps;
    g_stTsyncCfg.u32WidthUs = pCfg->u32WidthUs;
    g_stTsyncCfg.u32Cpu     = pCfg->u32Cpu;
    g_stTsyncCfg.s32RtPrio  = pCfg->s32RtPrio;
    g_stTsyncCfg.bAutoStart = pCfg->bAutoStart;
    g_stTsyncCfg.pPulseDev  = (pCfg->szPulseDev[0]) ? pCfg->szPulseDev : "/dev/ax_frame_pulse";

    pstTsync->bEnabled = APP_TRUE;

    APP_LOG("[TSYNC] prepared: ref=%s role=%s fps=%u width=%u cpu=%u prio=%d auto=%d pulse=%s",
            pCfg->szRef, pCfg->szRole, g_stTsyncCfg.u32Fps, g_stTsyncCfg.u32WidthUs,
            g_stTsyncCfg.u32Cpu, g_stTsyncCfg.s32RtPrio, (APP_S32)g_stTsyncCfg.bAutoStart,
            g_stTsyncCfg.pPulseDev);
}

/**
 * @brief 工作线程：执行库的阻塞运行循环。
 *
 * sdk_hal_tsync_run() 内部完成：建立参考映射、按绝对时刻排程、在截止时刻写输出设备。
 * 它只在 bStop 被置位（或库内部故障）时返回，所以必须放在独立线程里。
 *
 * @param[in] pArg MEDIA_CONTEXT_S 指针
 *
 * @return 恒为 NULL
 */
static APP_VOID *media_tsync_worker_thread(APP_VOID *pArg)
{
    MEDIA_CONTEXT_S      *pstMediaCtx = (MEDIA_CONTEXT_S *)pArg;
    MEDIA_TSYNC_THREAD_S *pstTsync    = &pstMediaCtx->stTsync;
    APP_S32               s32Ret      = 0;

    (void)pthread_setname_np(pthread_self(), "tsync_worker");
    s32Ret = sdk_hal_tsync_run(pstTsync->hSync);

    pstTsync->s32RunRet = s32Ret;
    pstTsync->bRunning  = APP_FALSE;
    if (!pstTsync->bStop) {
        pstTsync->eState = MEDIA_TSYNC_STATE_EXITED;
    }

    if (!pstTsync->bStop) {
        APP_LOG_ERR("[TSYNC] worker exited unexpectedly, ret=%d (pulses stopped)", s32Ret);
    } else {
        APP_LOG("[TSYNC] worker exit, ret=%d", s32Ret);
    }
    return NULL;
}

/**
 * @brief 监控线程：每 5 秒静默采样一次会话状态，更新窗口脉率供 -c status 参考。
 *
 * 只做只读观测，不参与控制，也不主动打印周期日志（状态可通过 -c status 查询）。
 *
 * @param[in] pArg MEDIA_CONTEXT_S 指针
 *
 * @return 恒为 NULL；bStop 置位后退出
 */
static APP_VOID *media_tsync_monitor_thread(APP_VOID *pArg)
{
    MEDIA_CONTEXT_S       *pstMediaCtx   = (MEDIA_CONTEXT_S *)pArg;
    MEDIA_TSYNC_THREAD_S  *pstTsync      = &pstMediaCtx->stTsync;
    SDK_HAL_TSYNC_STATUS_S stStatus;
    APP_S32                s32Elapsed    = 0;
    APP_U64                u64PrevFrames = 0;
    APP_U64                u64PrevMs     = media_tsync_mono_ms();

    (void)pthread_setname_np(pthread_self(), "tsync_monitor");

    /* 200 ms 一段睡眠，便于及时响应停止；每 5 s 刷新一次窗口脉率 */
    while (!pstTsync->bStop) {
        struct timespec stReq = {0, 200 * 1000 * 1000};
        APP_U64         u64NowMs  = 0;
        APP_U64         u64DtMs   = 0;
        APP_U64         u64Delta  = 0;
        APP_F32         fPulseHz  = 0.0f;

        (void)nanosleep(&stReq, NULL);
        s32Elapsed += 200;
        if (s32Elapsed < MEDIA_TSYNC_STATUS_PERIOD_MS) {
            continue;
        }
        s32Elapsed = 0;

        memset(&stStatus, 0, sizeof(stStatus));
        if (pstTsync->hSync) {
            sdk_hal_tsync_status(pstTsync->hSync, &stStatus);
        }
        u64NowMs = media_tsync_mono_ms();
        u64DtMs  = (u64NowMs > u64PrevMs) ? (u64NowMs - u64PrevMs) : (APP_U64)MEDIA_TSYNC_STATUS_PERIOD_MS;
        u64Delta = (stStatus.u64Frames >= u64PrevFrames) ? (stStatus.u64Frames - u64PrevFrames) : 0;
        fPulseHz = (u64DtMs > 0) ? (APP_F32)((double)u64Delta * 1000.0 / (double)u64DtMs) : 0.0f;

        pstTsync->u64LastFrames = stStatus.u64Frames;
        pstTsync->fPulseHz      = fPulseHz;
        pstTsync->stLastStatus  = stStatus;

        u64PrevFrames = stStatus.u64Frames;
        u64PrevMs     = u64NowMs;
    }
    return NULL;
}

/**
 * @brief 打开会话并启动工作/监控线程。
 *
 * 【调用时机】相机已经打开之后（AX637 的从模式 sensor 需要等第一帧触发），
 *             且必须在 sdk_hal_sensor_deinit() 之前停止。
 *
 * @param[in] pstMediaCtx 媒体运行上下文
 *
 * @return APP_SUCCESS；未启用或启动成功；APP_ERR_INIT_FAILED：会话打开/线程创建失败
 */
APP_S32 media_tsync_start(MEDIA_CONTEXT_S *pstMediaCtx)
{
    MEDIA_TSYNC_THREAD_S *pstTsync = NULL;
    APP_S32               s32Ret   = 0;

    if (!pstMediaCtx) {
        return APP_ERR_POINTER_INVALID;
    }

    pstTsync = &pstMediaCtx->stTsync;
    if (!pstTsync->bEnabled) {
        pstTsync->eState = MEDIA_TSYNC_STATE_DISABLED;
        return APP_SUCCESS;
    }

    pstTsync->bStop          = APP_FALSE;
    pstTsync->s32OpenRet     = 0;
    pstTsync->s32RunRet      = 0;
    pstTsync->u64StartMonoMs = media_tsync_mono_ms();
    pstTsync->fPulseHz       = 0.0f;
    memset(&pstTsync->stLastStatus, 0, sizeof(pstTsync->stLastStatus));
    /* 停止标志的生命周期必须覆盖整个会话，所以指向上下文里的字段而不是栈变量 */
    g_stTsyncCfg.pbStop      = &pstTsync->bStop;

    /* 1. 打开库会话；失败时不继续创建线程，避免出现“线程在跑但句柄为空” */
    s32Ret = sdk_hal_tsync_open(&g_stTsyncCfg, &pstTsync->hSync);
    pstTsync->s32OpenRet = s32Ret;
    if (0 != s32Ret) {
        APP_LOG_ERR("[TSYNC] open failed, ret=%d (ref=%d role=%d); camera trigger will stay silent",
                    s32Ret, (APP_S32)g_stTsyncCfg.eRef, (APP_S32)g_stTsyncCfg.eRole);
        pstTsync->eState   = MEDIA_TSYNC_STATE_OPEN_FAILED;
        pstTsync->bEnabled = APP_FALSE;
        return APP_ERR_INIT_FAILED;
    }
    if (NULL == pstTsync->hSync) {
        APP_LOG("[TSYNC] skipped by platform HAL (no active session)");
        pstTsync->eState   = MEDIA_TSYNC_STATE_SKIPPED;
        pstTsync->bEnabled = APP_FALSE;
        return APP_SUCCESS;
    }

    /* 2. 工作线程：真正跑库的阻塞循环 */
    pstTsync->bRunning = APP_TRUE;
    pstTsync->eState   = MEDIA_TSYNC_STATE_RUNNING;
    if (0 != pthread_create(&pstTsync->tidWorker, NULL, media_tsync_worker_thread, pstMediaCtx)) {
        APP_LOG_ERR("[TSYNC] worker thread create failed");
        pstTsync->bRunning = APP_FALSE;
        pstTsync->eState   = MEDIA_TSYNC_STATE_START_FAILED;
        sdk_hal_tsync_close(pstTsync->hSync);
        pstTsync->hSync    = NULL;
        pstTsync->bEnabled = APP_FALSE;
        return APP_ERR_INIT_FAILED;
    }

    /* 3. 监控线程：仅打印状态；失败不影响功能 */
    if (0 != pthread_create(&pstTsync->tidMonitor, NULL, media_tsync_monitor_thread, pstMediaCtx)) {
        APP_LOG_WAR("[TSYNC] monitor thread create failed, running without status log");
        pstTsync->tidMonitor = 0;
    }

    APP_LOG("[TSYNC] session started");
    return APP_SUCCESS;
}

/**
 * @brief 停止会话：先停触发，再释放连接。
 *
 * 【为什么是这个顺序】
 *   1. 置 bStop：库在下一次循环退出，不再产生新的脉冲；
 *   2. join 工作线程：确认 run() 已返回，库不再访问输出设备；
 *   3. join 监控线程：确认监控不再读句柄；
 *   4. 关闭会话：此时释放资源才是安全的。
 *
 * 该函数可重复调用；未启用或已停止时直接返回成功。
 *
 * @param[in] pstMediaCtx 媒体运行上下文
 *
 * @return APP_SUCCESS
 */
APP_S32 media_tsync_stop(MEDIA_CONTEXT_S *pstMediaCtx)
{
    MEDIA_TSYNC_THREAD_S *pstTsync = NULL;

    if (!pstMediaCtx) {
        return APP_ERR_POINTER_INVALID;
    }

    pstTsync = &pstMediaCtx->stTsync;
    if (!pstTsync->hSync && !pstTsync->bRunning && !pstTsync->tidWorker && !pstTsync->tidMonitor) {
        return APP_SUCCESS;
    }

    /* 1. 通知库停止（库使用的停止标志由 sdk_hal 维护），同时置本地标志让监控线程退出 */
    sdk_hal_tsync_request_stop(pstTsync->hSync);
    pstTsync->bStop = APP_TRUE;

    /* 2. 等 run() 返回，确保不再有输出动作 */
    if (pstTsync->tidWorker) {
        (void)pthread_join(pstTsync->tidWorker, NULL);
        pstTsync->tidWorker = 0;
    }

    /* 3. 等监控线程退出 */
    if (pstTsync->tidMonitor) {
        (void)pthread_join(pstTsync->tidMonitor, NULL);
        pstTsync->tidMonitor = 0;
    }

    /* 4. 关闭会话并复位状态 */
    if (pstTsync->hSync) {
        sdk_hal_tsync_status(pstTsync->hSync, &pstTsync->stLastStatus);
        pstTsync->u64LastFrames = pstTsync->stLastStatus.u64Frames;
        sdk_hal_tsync_close(pstTsync->hSync);
        pstTsync->hSync = NULL;
    }
    pstTsync->bRunning = APP_FALSE;
    pstTsync->bEnabled = APP_FALSE;
    if (MEDIA_TSYNC_STATE_RUNNING == pstTsync->eState) {
        pstTsync->eState = MEDIA_TSYNC_STATE_EXITED;
    }

    APP_LOG("[TSYNC] session stopped, last frames=%llu",
            (unsigned long long)pstTsync->u64LastFrames);
    return APP_SUCCESS;
}

APP_VOID media_tsync_get_snapshot(const MEDIA_CONTEXT_S *pstMediaCtx, MEDIA_TSYNC_SNAPSHOT_S *pstSnap)
{
    const MEDIA_TSYNC_THREAD_S *pstTsync = NULL;
    SDK_HAL_TSYNC_HANDLE        hSync    = NULL;
    APP_U64                     u64NowMs = 0;

    if (!pstSnap) {
        return;
    }
    memset(pstSnap, 0, sizeof(*pstSnap));
    if (!pstMediaCtx) {
        return;
    }

    pstTsync = &pstMediaCtx->stTsync;
    u64NowMs = media_tsync_mono_ms();

    pstSnap->eState     = pstTsync->eState;
    pstSnap->s32OpenRet = pstTsync->s32OpenRet;
    pstSnap->s32RunRet  = pstTsync->s32RunRet;
    pstSnap->fPulseHz   = pstTsync->fPulseHz;
    if (pstTsync->u64StartMonoMs > 0 && u64NowMs >= pstTsync->u64StartMonoMs) {
        pstSnap->u64UptimeMs = u64NowMs - pstTsync->u64StartMonoMs;
    }
    hSync = pstTsync->hSync;
    if (hSync) {
        sdk_hal_tsync_status(hSync, &pstSnap->stHal);
    } else {
        pstSnap->stHal = pstTsync->stLastStatus;
    }
    /* 首个 5s 监控周期尚未完成前，按启动至今的累计帧率给出即时参考值 */
    if (pstSnap->fPulseHz <= 0.0f && pstSnap->stHal.u64Frames > 0 && pstSnap->u64UptimeMs >= 500ULL) {
        pstSnap->fPulseHz = (APP_F32)((double)pstSnap->stHal.u64Frames * 1000.0 / (double)pstSnap->u64UptimeMs);
    }
}
