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
 * @file    media_tsync.h
 * @brief   L2 媒体控制层：跨板时间同步 / 帧触发会话。
 *
 * 该会话用共享时间参考（ESP32-C5、AIC8800 或有线 PTP 的 PHC）驱动相机帧触发。
 * 它是可选的：没有设置 FV_TSF=1 时不建线程、不打开任何设备，相机继续使用本地 LPWM 触发。
 *
 * 台架配置目前来自环境变量（变量清单见 media_tsync.c 的文件头）；
 * 生产配置后续应迁入 ini 的独立段落。
 */
#ifndef _MEDIA_TSYNC_H_
#define _MEDIA_TSYNC_H_

#ifdef __cplusplus
extern "C" {
#endif

#include <pthread.h>
#include <signal.h>
#include "sdk_hal_tsync.h"

/* 前向声明；完整定义在 media_flow.h。 */
typedef struct MEDIA_CONTEXT_S MEDIA_CONTEXT_S;

/* 状态日志打印周期（毫秒）。 */
#define MEDIA_TSYNC_STATUS_PERIOD_MS    5000

/**
 * @brief 同步会话的生命周期状态（供 -c status 与超时联动快速定界）。
 */
typedef enum {
    MEDIA_TSYNC_STATE_DISABLED = 0,     /* ini [wireless_sync] enable=0 */
    MEDIA_TSYNC_STATE_SKIPPED,          /* 平台 HAL 层过滤跳过（当前仅 AX637 有效） */
    MEDIA_TSYNC_STATE_OPEN_FAILED,      /* sdk_hal_tsync_open() 失败 */
    MEDIA_TSYNC_STATE_START_FAILED,     /* 工作线程创建失败 */
    MEDIA_TSYNC_STATE_RUNNING,          /* 会话已打开且工作线程运行中 */
    MEDIA_TSYNC_STATE_EXITED            /* 工作线程已退出（停止或异常返回） */
} MEDIA_TSYNC_STATE_E;

/**
 * @brief 同步会话的只读诊断快照。
 */
typedef struct {
    MEDIA_TSYNC_STATE_E     eState;         /* 生命周期状态 */
    APP_S32                 s32OpenRet;     /* open() 返回码，0 表示成功 */
    APP_S32                 s32RunRet;      /* run() 返回码，运行中为 0 */
    APP_U64                 u64UptimeMs;    /* 自会话启动起的运行时长（ms） */
    APP_F32                 fPulseHz;       /* 实测脉冲频率（Hz） */
    SDK_HAL_TSYNC_STATUS_S  stHal;          /* HAL 层最新计数快照 */
} MEDIA_TSYNC_SNAPSHOT_S;

/**
 * @brief 同步会话的运行状态。
 *
 * 由 media_flow 的全局上下文持有；prepare 阶段清零，start 阶段填充，stop 阶段复位。
 */
typedef struct {
    volatile APP_BOOL          bEnabled;       /* 是否启用（[wireless_sync] enable=1 时为真） */
    volatile APP_BOOL          bRunning;       /* 工作线程是否还活着 */
    volatile sig_atomic_t     bStop;          /* 停止标志，与厂商库共享（必须是 sig_atomic_t） */
    MEDIA_TSYNC_STATE_E        eState;         /* 生命周期状态 */
    APP_S32                    s32OpenRet;     /* open() 返回码 */
    pthread_t                  tidWorker;      /* 工作线程：执行阻塞的 sdk_hal_tsync_run() */
    pthread_t                  tidMonitor;     /* 监控线程：周期读取并打印状态 */
    SDK_HAL_TSYNC_HANDLE       hSync;          /* 同步会话句柄（不透明） */
    APP_S32                    s32RunRet;      /* run() 的返回码；运行中为 0 */
    APP_U64                    u64StartMonoMs; /* 会话启动单调时间戳（ms） */
    APP_U64                    u64LastFrames;  /* 最近一次读到的已出沿帧数 */
    APP_F32                    fPulseHz;       /* 最近一个监控窗口实测脉冲频率（Hz） */
    SDK_HAL_TSYNC_STATUS_S     stLastStatus;   /* 最近一次采集的 HAL 状态（退出后仍可追溯） */
} MEDIA_TSYNC_THREAD_S;

/**
 * @brief 读取台架配置，并告知 sensor HAL 帧触发是否来自外部。
 *
 * 必须在 sdk_hal_sensor_init() 之前调用：在 AX637 上，它决定 LPWM chn8 是继续由板级
 * 触发路径配置，还是留给 /dev/ax_frame_pulse 独占。
 *
 * @param[in] pstMediaCtx 媒体运行上下文。
 */
APP_VOID media_tsync_prepare(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief 打开同步会话，并启动工作线程与监控线程。
 *
 * 应在相机打开之后调用（AX637 的从模式 sensor 需要等待第一个触发脉冲）。
 *
 * @return 未启用或启动成功返回 APP_SUCCESS；会话打开失败返回 APP_ERR_INIT_FAILED。
 */
APP_S32 media_tsync_start(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief 停止出沿、join 两个线程并关闭会话（幂等，可重复调用）。
 *
 * 必须在 sensor 反初始化之前调用，保证不会有脉冲晚于相机关闭。
 *
 * @return APP_SUCCESS。
 */
APP_S32 media_tsync_stop(MEDIA_CONTEXT_S *pstMediaCtx);

/**
 * @brief 获取无线同步（TSF）只读状态快照，供 -c status 与超时告警联动参考。
 *
 * @param[in]  pstMediaCtx 媒体运行上下文。
 * @param[out] pstSnap     输出快照；上下文无效时输出清零的 DISABLED 快照。
 */
APP_VOID media_tsync_get_snapshot(const MEDIA_CONTEXT_S *pstMediaCtx, MEDIA_TSYNC_SNAPSHOT_S *pstSnap);

/**
 * @brief 将 MEDIA_TSYNC_STATE_E 转为固定可读字符串。
 */
const APP_CHAR *media_tsync_state_str(MEDIA_TSYNC_STATE_E eState);

#ifdef __cplusplus
}
#endif

#endif /* _MEDIA_TSYNC_H_ */
