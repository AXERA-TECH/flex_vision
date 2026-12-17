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
 * @file    sdk_hal_tsync.h
 * @brief   L3 SDK 适配层：AX TSF 时间同步 / 帧触发会话的对外接口。
 *
 * 厂商同步库（data/patch/<platform>/tsf/ax_tsf_sync.h）的公开 ABI 带着自己的结构体和枚举，
 * 不能让这些类型泄漏到 L2 的 media 头文件里，所以这一层只对外暴露：
 *   - 不透明会话句柄 SDK_HAL_TSYNC_HANDLE；
 *   - 与平台无关的参考源/角色枚举和配置结构体。
 * 整个工程只有 sdk_hal_tsync.c 会 include "ax_tsf_sync.h"。
 */
#ifndef _SDK_HAL_TSYNC_H_
#define _SDK_HAL_TSYNC_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "sdk_hal_base.h"
/* 停止标志需要 volatile sig_atomic_t，与厂商库的签名保持一致 */
#include <signal.h>

/* 不透明会话句柄；一个进程同一时刻只允许一个会话。 */
typedef APP_VOID *SDK_HAL_TSYNC_HANDLE;

/* 参考时钟来源。三选一（或关闭），含义见各枚举注释。 */
typedef enum {
    SDK_HAL_TSYNC_REF_NONE = 0,   /* 不同步：不打开任何参考，也不出沿 */
    SDK_HAL_TSYNC_REF_MCU  = 1,   /* ESP32-C5：UART 收 TSF 数值 + NOTIFY 硬件锁存 */
    SDK_HAL_TSYNC_REF_PTP  = 2,   /* 有线 PTP：读取已经同步好的 PHC（不负责同步网卡本身） */
    SDK_HAL_TSYNC_REF_AIC  = 3    /* AIC8800：控制端读收包 TSF，从端用周期沿锁存 */
} SDK_HAL_TSYNC_REF_E;

/* 跨板角色：谁定起点、谁跟随。 */
typedef enum {
    SDK_HAL_TSYNC_ROLE_STANDALONE = 0,  /* 单板：只按本机参考出沿，不开控制连接 */
    SDK_HAL_TSYNC_ROLE_CONTROLLER = 1,  /* 主端：发布共同起点、收集从端反馈 */
    SDK_HAL_TSYNC_ROLE_FOLLOWER   = 2   /* 从端：按主端时间表出沿，并按同帧反馈自行纠偏 */
} SDK_HAL_TSYNC_ROLE_E;

/**
 * @brief 会话配置（平台无关的字段）。
 *
 * 只会读取与 eRef 选中的参考相关的那几项，其余保持 0 即可。
 * 注意：fps 和 u32WidthUs 两端必须一致，且要求 u32WidthUs × u32Fps < 1,000,000。
 */
typedef struct {
    SDK_HAL_TSYNC_REF_E  eRef;            /* 参考时钟来源（见上面的枚举） */
    SDK_HAL_TSYNC_ROLE_E eRole;           /* 单板 / 主端 / 从端 */
    const APP_CHAR      *pUart;           /* MCU 参考：TSF 串口设备，如 /dev/ttyS3 */
    APP_U32              u32Baud;         /* MCU 参考：串口波特率（参考值 921600） */
    APP_U32              u32LockChn;      /* 参考锁存通道（MCU/AIC 用） */
    const APP_CHAR      *pPhc;            /* PTP 参考：PHC 设备，如 /dev/ptp0 */
    APP_U32              u32PpsPeriodUs;  /* AIC 从端：参考周期沿的周期（µs），0 表示非从端 */
    APP_U32              u32Fps;          /* 帧率，两端必须一致 */
    APP_U32              u32WidthUs;      /* 脉冲高电平宽度（µs） */
    APP_U32              u32Cpu;          /* 定时线程绑定的 CPU 编号 */
    APP_S32              s32RtPrio;       /* 定时线程的 SCHED_FIFO 优先级，1..99 */
    APP_BOOL             bAutoStart;      /* 主端/单板：是否打开后立即起发 */
    const APP_CHAR      *pPeer;           /* 主端：从端地址 "ip:port" */
    APP_U32              u32ListenPort;   /* 从端：监听端口 */
    const APP_CHAR      *pPulseDev;       /* 输出设备；传 NULL 时默认 /dev/ax_frame_pulse */
    volatile sig_atomic_t *pbStop;        /* 停止标志，库在运行循环中轮询它 */
} SDK_HAL_TSYNC_CFG_S;

/* 会话最新计数（厂商库 ax_tsf_sync_status 的子集，只暴露上层需要判读的字段）。 */
typedef struct {
    APP_U64  u64Frames;        /* 已输出的脉冲（帧）数，正常应持续增长 */
    APP_U64  u64Bad;           /* 输出错误计数，正常应为 0 */
    APP_S64  s64LateAvgNs;     /* 平均出沿延迟（ns） */
    APP_S64  s64LateMaxNs;     /* 最大出沿延迟（ns） */
    APP_U64  u64Gaps;          /* 参考时间断档事件，正常应为 0 */
    APP_U64  u64Skipped;       /* 主动跳过的帧，正常应为 0 */
    APP_S32  s32DriftPpb;      /* 估计频偏（ppb），越小越稳 */
    APP_BOOL bTrigger;         /* 是否正在出沿 */
    APP_BOOL bRefLost;         /* 参考是否丢失（此时进入外推/holdover） */
    APP_U64  u64RefLostEvents; /* 参考丢失累计次数 */
    APP_S64  s64RefLostMs;     /* 当前/累计参考丢失时长（ms） */
    APP_U64  u64FreeRun;       /* 参考丢失期间外推产生的帧数，这些帧通常应视为不可用 */
    APP_BOOL bEpochLost;       /* 参考纪元是否丢失 */
    APP_S32  s32Fault;         /* 库内部故障码，0 表示正常 */
    APP_S32  s32FaultErrno;    /* 故障对应的 errno */
} SDK_HAL_TSYNC_STATUS_S;

/**
 * @brief 按平台无关配置打开一个同步会话。
 *
 * @param[in]  pstCfg  配置；只在本次调用期间被读取，调用返回后调用者可以释放
 * @param[out] phSync  输出会话句柄
 *
 * @return 0 成功；失败时返回库的错误码（常见 -22/-EINVAL：参考源字段冲突）。
 *
 * @note 库的 ax_tsf_sync_config_default() 默认把 mcu_latch 置为 true，
 *       切到 PTP/AIC 时必须先清掉，否则会被判为“同时选择了两种参考”。
 *       本函数内部已经处理，调用者不需要关心。
 */
APP_S32 sdk_hal_tsync_open(const SDK_HAL_TSYNC_CFG_S *pstCfg, SDK_HAL_TSYNC_HANDLE *phSync);

/** @brief 请求停止运行循环（线程安全；由本层维护库使用的停止标志）。 */
APP_VOID sdk_hal_tsync_request_stop(SDK_HAL_TSYNC_HANDLE hSync);

/** @brief 阻塞式运行循环；只有 sdk_hal_tsync_request_stop() 被调用（或库内部故障）时才返回。必须放在独立线程里调用。 */
APP_S32 sdk_hal_tsync_run(SDK_HAL_TSYNC_HANDLE hSync);

/** @brief 显式起发；用于 auto_start=false 的主端/单板。从端一般不需要调用。 */
APP_S32 sdk_hal_tsync_start(SDK_HAL_TSYNC_HANDLE hSync);

/** @brief 读取最新计数；句柄无效时把输出清零。 */
APP_VOID sdk_hal_tsync_status(SDK_HAL_TSYNC_HANDLE hSync, SDK_HAL_TSYNC_STATUS_S *pstStatus);

/** @brief 关闭会话并释放资源；调用前必须先让 run() 返回（停标志生效并 join 线程）。 */
APP_VOID sdk_hal_tsync_close(SDK_HAL_TSYNC_HANDLE hSync);

#ifdef __cplusplus
}
#endif

#endif /* _SDK_HAL_TSYNC_H_ */
