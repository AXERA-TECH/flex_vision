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
 * @file    sdk_hal_tsync.c
 * @brief   L3 适配层：AX TSF 时间同步 / 帧触发会话的封装实现。
 *
 * 【本文件干什么】
 *   把厂商的同步库 ax_tsf_sync（C 接口、参数直接用库自己的结构体）包装成 flex_vision 内部的
 *   一套“中性接口”：对外只暴露不透明句柄 SDK_HAL_TSYNC_HANDLE 和中性枚举，库的类型不出这一层。
 *   这样 L2 的 media_tsync.c 以及所有 media_*.h 都不需要 include "ax_tsf_sync.h"，
 *   满足工程的层间规则（media 头文件禁止出现 ax_*.h / AX_* 类型）。
 *
 * 【调用流程（上层看到的样子）】
 *
 *   上层(media_tsync)                     本文件                       厂商库
 *   ------------------                    --------                     -------
 *   sdk_hal_tsync_open(cfg, &h)   -->  填 ax_tsf_sync_config/opt  -->  ax_tsf_sync_open_ex()
 *   工作线程 sdk_hal_tsync_run(h) -->  直接转调                     -->  ax_tsf_sync_run()   // 阻塞
 *   监控线程 sdk_hal_tsync_status -->  读库状态并转成中性结构        -->  ax_tsf_sync_status()
 *   停止时 sdk_hal_tsync_close    -->  直接转调                     -->  ax_tsf_sync_close()
 *
 * 【四种参考源怎么填配置】
 *   - MCU（ESP32-C5）：UART 收 TSF 数值 + 硬件锁存通道记录本机时刻；
 *   - PTP：读已经同步好的网卡 PHC（/dev/ptpN）；
 *   - AIC（AIC8800）：控制端读 /dev/aic_tsf 收包时间戳，从端用周期沿锁存；
 *   - NONE：不启用。
 *   三者互斥：填了一路必须把另外两路清空，否则库会认为配置冲突并返回 -EINVAL。
 */
#include "sdk_hal_tsync.h"

#include <string.h>

#if defined(PLATFORM_AX637)
#include "ax_tsf_sync.h"

#include <stdlib.h>
#include <unistd.h>
#include <dirent.h>

/**
 * @brief 本层句柄的私有实现：只包住库会话指针。
 *
 * @note 上层拿到的是 SDK_HAL_TSYNC_HANDLE（void*），看不到 ax_tsf_sync 的存在。
 */
typedef struct {
    struct ax_tsf_sync       *pstSync;   /* 厂商库的会话对象；NULL 表示未打开 */
    volatile sig_atomic_t    *pbStop;    /* 库轮询的停止标志（指向 stStop） */
    volatile sig_atomic_t     stStop;    /* 静态停止标志，避免库把堆指针当自有指针释放 */
    APP_CHAR                  szPulseDev[APP_PATH_LEN]; /* 实际使用的脉冲设备路径，用于收尾时关闭 fd */
} SDK_HAL_TSYNC_OBJ_S;

/* One session per process. The object is static on purpose: libax_tsf_sync 1.0.1 corrupts
 * the heap blocks around its session (observed: the wrapper's first fields were overwritten
 * and close() freed non-owned pointers). Keeping the wrapper out of the heap and skipping
 * the library close avoids all free() calls on the TSF path; process exit reclaims the rest. */
static SDK_HAL_TSYNC_OBJ_S s_stTsyncObj;

/**
 * @brief 把本层的中性角色枚举翻译成厂商库的角色枚举。
 *
 * @param[in] eRole 本层角色：standalone / controller / follower
 *
 * @return 对应的 ax_tsf_sync_role；未知值按 standalone 处理（不参与跨板控制）。
 */
static enum ax_tsf_sync_role sdk_hal_tsync_role(SDK_HAL_TSYNC_ROLE_E eRole)
{
    switch (eRole) {
    case SDK_HAL_TSYNC_ROLE_CONTROLLER:
        return AX_TSF_SYNC_ROLE_CONTROLLER;   /* 主端：发布共同起点，决定从哪一帧开始 */
    case SDK_HAL_TSYNC_ROLE_FOLLOWER:
        return AX_TSF_SYNC_ROLE_FOLLOWER;     /* 从端：按主端时间表出沿，并按帧号反馈/纠偏 */
    case SDK_HAL_TSYNC_ROLE_STANDALONE:
    default:
        return AX_TSF_SYNC_ROLE_STANDALONE;   /* 单板：只按本机参考出沿，不开控制连接 */
    }
}

/**
 * @brief 打开一个时间同步会话。
 *
 * 【流程】
 *   1. 参数检查：必须有配置、输出句柄，且参考源不是 NONE；
 *   2. 分配本层私有对象；
 *   3. 先取库默认配置 ax_tsf_sync_config_default()；
 *   4. 把默认值里“参考相关”的字段全部清空，再按 eRef 只填一路（关键，见下）；
 *   5. 填公共参数：fps、脉宽、CPU、RT 优先级、自动起发、输出设备、停止标志；
 *   6. controller 填对端地址，follower 填监听端口；
 *   7. 调 ax_tsf_sync_open_ex() 真正打开；
 *   8. 成功则返回不透明句柄，失败释放内存并回传库错误码。
 *
 * @param[in]  pstCfg 配置（只在本次调用内被读取，不会被保存）
 * @param[out] phSync 输出会话句柄
 *
 * @return 0 成功；负数/库错误码失败。
 *
 * @note 【易错点】ax_tsf_sync_config_default() 并不是“什么都不选”的中性默认值：
 *       它把 mcu_latch 设为 true、mcu_baud 设为 921600（mcu_uart/phc_path 为 NULL），
 *       fps=30、width_us=5、auto_start=false、role=standalone。
 *       因此切到 PTP/AIC 时，只覆盖 phc_path 而不清 mcu_latch，库会认为“同时配置了 MCU 锁存参考”，
 *       直接返回 -EINVAL（-22）。集成时踩过这个坑；样例 tsf_sync_sample.c 也显式做了同样的清零。
 */
APP_S32 sdk_hal_tsync_open(const SDK_HAL_TSYNC_CFG_S *pstCfg, SDK_HAL_TSYNC_HANDLE *phSync)
{
    SDK_HAL_TSYNC_OBJ_S *pstObj = NULL;
    struct ax_tsf_sync_config stCfg;
    struct ax_tsf_sync_opt opt = {0};
    APP_S32 s32Ret = 0;

    /* 1. 基本参数检查：参考源为 NONE 时上层不应该走到这里 */
    if (!pstCfg || !phSync || SDK_HAL_TSYNC_REF_NONE == pstCfg->eRef) {
        return -1;
    }

    /* 2. 分配本层对象（库会话对象在 open_ex 成功后才有值） */
    pstObj = &s_stTsyncObj;
    memset(pstObj, 0, sizeof(*pstObj));

    /* 3. opt.size 必须由调用者填写，库用它判断版本兼容；其余字段按需覆盖 */
    opt.size = sizeof(opt);
    ax_tsf_sync_config_default(&stCfg);

    /* 4. 清空所有参考相关字段，保证后面只填“一路参考”。
     *    默认值里 mcu_latch=true（参考 MCU 锁存），不清掉的话 PTP/AIC 会被库判为参考冲突。 */
    stCfg.mcu_uart          = NULL;
    stCfg.mcu_latch         = APP_FALSE;
    stCfg.mcu_lock_channel  = 0;
    stCfg.phc_path          = NULL;

    /* 5. 公共参数：两端必须一致的是 fps 和 width_us；cpu/rt_priority 决定定时线程的调度条件。
     *    停止标志由本层在堆上分配：libax_tsf_sync 1.0.1 的 close() 会把它当成自有指针释放，
     *    传入调用者的栈/静态地址会被 free() 成非法指针。 */
    pstObj->pbStop = &pstObj->stStop;
    stCfg.stop_flag      = pstObj->pbStop;
    stCfg.fps            = pstCfg->u32Fps;
    stCfg.width_us       = pstCfg->u32WidthUs;
    stCfg.cpu            = pstCfg->u32Cpu;
    stCfg.rt_priority    = pstCfg->s32RtPrio;
    stCfg.auto_start     = pstCfg->bAutoStart;
    stCfg.role           = sdk_hal_tsync_role(pstCfg->eRole);
    /* NULL selects the library's built-in default (/dev/ax_frame_pulse). Remember the
     * effective path so close can release the device fd. */
    if (pstCfg->pPulseDev && pstCfg->pPulseDev[0] &&
        0 != strcmp(pstCfg->pPulseDev, "/dev/ax_frame_pulse")) {
        stCfg.pulse_device = pstCfg->pPulseDev;
        snprintf(pstObj->szPulseDev, sizeof(pstObj->szPulseDev), "%s", pstCfg->pPulseDev);
    } else {
        stCfg.pulse_device = NULL;
        snprintf(pstObj->szPulseDev, sizeof(pstObj->szPulseDev), "%s", "/dev/ax_frame_pulse");
    }

    /* 6. 按参考源只填一路 */
    switch (pstCfg->eRef) {
    case SDK_HAL_TSYNC_REF_MCU:
        /* ESP32-C5：UART 收 TSF 数值；mcu_latch=true 表示同时使用硬件锁存通道记录本机时刻，
         * 两者配对后才是可信的“参考时间样本”。 */
        stCfg.mcu_uart          = pstCfg->pUart;
        stCfg.mcu_baud          = pstCfg->u32Baud;
        stCfg.mcu_latch         = APP_TRUE;
        stCfg.mcu_lock_channel  = pstCfg->u32LockChn;
        break;
    case SDK_HAL_TSYNC_REF_PTP:
        /* 有线 PTP 对照：只读已经同步好的 PHC，不负责同步网卡本身。
         * 注意：PTP 路径没有 stimer 绑定，ax_tsf_sync_tsf_from_stimer() 不可用。 */
        stCfg.phc_path          = pstCfg->pPhc;
        break;
    case SDK_HAL_TSYNC_REF_AIC:
        /* AIC8800：控制端(AP)读收包时间戳；从端(STA)用周期沿锁存并给出参考周期。
         * 这些参数通过 opt 传给库，不是 config 的字段。 */
        opt.aic_dev             = "/dev/aic_tsf";
        opt.aic_use_ap_tsf      = (SDK_HAL_TSYNC_ROLE_FOLLOWER == pstCfg->eRole) ? true : false;
        opt.pps_enable          = (SDK_HAL_TSYNC_ROLE_FOLLOWER == pstCfg->eRole) ? true : false;
        opt.pps_phi_us          = -1;      /* 由库自标定，不手工指定相位 */
        opt.pps_period_us       = (int64_t)pstCfg->u32PpsPeriodUs;
        stCfg.mcu_latch         = (SDK_HAL_TSYNC_ROLE_FOLLOWER == pstCfg->eRole) ? false : true;
        stCfg.mcu_lock_channel  = pstCfg->u32LockChn;
        break;
    case SDK_HAL_TSYNC_REF_NONE:
    default:
        pstObj->pstSync = NULL;
        return -1;
    }

    /* 7. 角色相关的连接参数：
     *    controller 必须知道 follower 的 "ip:port"；follower 必须给出监听端口。 */
    if (SDK_HAL_TSYNC_ROLE_CONTROLLER == pstCfg->eRole) {
        if (!pstCfg->pPeer || !pstCfg->pPeer[0]) {
            pstObj->pstSync = NULL;
            return -1;
        }
        stCfg.peers[0]   = pstCfg->pPeer;
        stCfg.peer_count = 1;
    } else if (SDK_HAL_TSYNC_ROLE_FOLLOWER == pstCfg->eRole) {
        if (0 == pstCfg->u32ListenPort) {
            pstObj->pstSync = NULL;
            return -1;
        }
        stCfg.listen_port = pstCfg->u32ListenPort;
    }

    /* 8. 真正打开库会话 */
    s32Ret = ax_tsf_sync_open_ex(&pstObj->pstSync, &stCfg, &opt);
    if (0 != s32Ret) {
        pstObj->pstSync = NULL;
        return s32Ret;
    }

    *phSync = (SDK_HAL_TSYNC_HANDLE)pstObj;
    return 0;
}

/**
 * @brief 运行同步会话（阻塞）。
 *
 * 由调用者的工作线程执行：库内部负责建立参考映射、按绝对时刻排程、在截止时刻写输出设备。
 * 只有 stop_flag 被置位（或内部故障）时才会返回。
 *
 * @param[in] hSync 会话句柄
 *
 * @return 库返回码；0 表示正常停止。
 *
 * @note 不要在取帧线程或主线程里直接调用，会卡住整条业务。
 */
APP_S32 sdk_hal_tsync_run(SDK_HAL_TSYNC_HANDLE hSync)
{
    SDK_HAL_TSYNC_OBJ_S *pstObj = (SDK_HAL_TSYNC_OBJ_S *)hSync;

    if (!pstObj || !pstObj->pstSync) {
        return -1;
    }
    return ax_tsf_sync_run(pstObj->pstSync);
}

/**
 * @brief 显式起发（auto_start=false 时使用）。
 *
 * controller/standalone 可以用它等到“相机已就绪”后再开始出沿；
 * follower 一般不需要调用，它按主端发来的开始消息执行。
 *
 * @param[in] hSync 会话句柄
 *
 * @return 0 成功，其它为库错误码。
 */
APP_S32 sdk_hal_tsync_start(SDK_HAL_TSYNC_HANDLE hSync)
{
    SDK_HAL_TSYNC_OBJ_S *pstObj = (SDK_HAL_TSYNC_OBJ_S *)hSync;

    if (!pstObj || !pstObj->pstSync) {
        return -1;
    }
    return ax_tsf_sync_start(pstObj->pstSync);
}

/**
 * @brief 读取会话状态，并转换成不依赖厂商头文件的中性结构。
 *
 * 上层监控线程按固定周期调用（本项目 5 秒一次），用于日志和判据：
 *   frames 增长、bad/gaps/skipped 不增长、trigger=on；
 *   ref_lost=1 表示参考丢失、正在外推（free_run 帧数应视为不可用）。
 *
 * @param[in]  hSync     会话句柄
 * @param[out] pstStatus 输出状态；句柄无效时清零返回
 */
APP_VOID sdk_hal_tsync_status(SDK_HAL_TSYNC_HANDLE hSync, SDK_HAL_TSYNC_STATUS_S *pstStatus)
{
    SDK_HAL_TSYNC_OBJ_S *pstObj  = (SDK_HAL_TSYNC_OBJ_S *)hSync;
    struct ax_tsf_sync  *pstSync = NULL;
    struct ax_tsf_sync_status st;

    if (!pstStatus) {
        return;
    }
    memset(&st, 0, sizeof(st));
    memset(pstStatus, 0, sizeof(*pstStatus));
    pstSync = pstObj ? pstObj->pstSync : NULL;
    if (!pstSync) {
        return;
    }

    ax_tsf_sync_status(pstSync, &st);

    /* 只暴露上层需要判读的字段，避免把库的大结构体带进 L2 */
    pstStatus->u64Frames        = st.frames;          /* 已出沿帧数 */
    pstStatus->u64Bad           = st.bad;             /* 输出错误计数 */
    pstStatus->s64LateAvgNs     = st.late_avg_ns;     /* 平均出沿延迟（ns） */
    pstStatus->s64LateMaxNs     = st.late_max_ns;     /* 最大出沿延迟（ns） */
    pstStatus->u64Gaps          = st.gap_events;      /* 参考时间断档事件 */
    pstStatus->u64Skipped       = st.skipped;         /* 主动跳过的帧 */
    pstStatus->s32DriftPpb      = st.drift_ppb;       /* 估计频偏（ppb） */
    pstStatus->bTrigger         = st.trigger_active ? APP_TRUE : APP_FALSE;  /* 是否正在出沿 */
    pstStatus->bRefLost         = st.ref_lost ? APP_TRUE : APP_FALSE;        /* 参考是否丢失 */
    pstStatus->u64RefLostEvents = st.ref_lost_events; /* 参考丢失累计次数 */
    pstStatus->s64RefLostMs     = st.ref_lost_ms;     /* 参考丢失时长（ms） */
    pstStatus->u64FreeRun       = st.free_run_frames; /* 参考丢失期间外推的帧数 */
    pstStatus->bEpochLost       = st.epoch_lost ? APP_TRUE : APP_FALSE;      /* 参考纪元是否丢失 */
    pstStatus->s32Fault         = (APP_S32)st.fault;  /* 库内部故障码 */
    pstStatus->s32FaultErrno    = st.fault_errno;     /* 故障 errno */
}

/**
 * @brief 关闭会话并释放本层对象。
 *
 * @param[in] hSync 会话句柄
 *
 * @note 调用前必须已经让 sdk_hal_tsync_run() 返回（停止标志生效 + join 工作线程），
 *       否则会在库仍在使用资源时释放，属于 use-after-free。
 */
APP_VOID sdk_hal_tsync_request_stop(SDK_HAL_TSYNC_HANDLE hSync)
{
    SDK_HAL_TSYNC_OBJ_S *pstObj = (SDK_HAL_TSYNC_OBJ_S *)hSync;

    if (pstObj && pstObj->pbStop) {
        *pstObj->pbStop = 1;
    }
}

APP_VOID sdk_hal_tsync_close(SDK_HAL_TSYNC_HANDLE hSync)
{
    SDK_HAL_TSYNC_OBJ_S *pstObj = (SDK_HAL_TSYNC_OBJ_S *)hSync;

    if (!pstObj) {
        return;
    }

    if (pstObj->pstSync) {
        /* libax_tsf_sync 1.0.1 的 close() 会把会话对象内部的一些非自有指针（如 session+0x20
         * 和 stop_flag）当作字符串释放，实测触发 "free(): invalid pointer" 并 abort。
         * run 线程此时已经返回，这里只关闭会话占用的脉冲设备 fd，其余资源交由进程退出回收。
         * 后续拿到修复版库时可恢复 ax_tsf_sync_close()。 */
        DIR           *pDir = opendir("/proc/self/fd");
        struct dirent *pEnt = NULL;

        if (pDir) {
            APP_CHAR szLink[320];
            APP_CHAR szTarget[320];

            while ((pEnt = readdir(pDir)) != NULL) {
                int   fd = -1;
                ssize_t n = 0;

                if (pEnt->d_name[0] < '0' || pEnt->d_name[0] > '9') {
                    continue;
                }
                fd = atoi(pEnt->d_name);
                if (fd == dirfd(pDir)) {
                    continue;
                }
                (void)snprintf(szLink, sizeof(szLink), "/proc/self/fd/%s", pEnt->d_name);
                n = readlink(szLink, szTarget, sizeof(szTarget) - 1);
                if (n <= 0) {
                    continue;
                }
                szTarget[n] = '\0';
                if (0 == strcmp(szTarget, pstObj->szPulseDev)) {
                    (void)close(fd);
                }
            }
            (void)closedir(pDir);
        }
        pstObj->pstSync = NULL;
    }

    /* 库 close 不调用；静态对象不释放，进程退出统一回收。 */
    pstObj->pbStop = NULL;
    pstObj->stStop = 0;
}

#else /* !defined(PLATFORM_AX637) */

APP_S32 sdk_hal_tsync_open(const SDK_HAL_TSYNC_CFG_S *pstCfg, SDK_HAL_TSYNC_HANDLE *phSync)
{
    (void)pstCfg;
    if (phSync) {
        *phSync = NULL;
    }
    return APP_SUCCESS;
}

APP_S32 sdk_hal_tsync_run(SDK_HAL_TSYNC_HANDLE hSync)
{
    (void)hSync;
    return APP_SUCCESS;
}

APP_S32 sdk_hal_tsync_start(SDK_HAL_TSYNC_HANDLE hSync)
{
    (void)hSync;
    return APP_SUCCESS;
}

APP_VOID sdk_hal_tsync_status(SDK_HAL_TSYNC_HANDLE hSync, SDK_HAL_TSYNC_STATUS_S *pstStatus)
{
    (void)hSync;
    if (pstStatus) {
        memset(pstStatus, 0, sizeof(*pstStatus));
    }
}

APP_VOID sdk_hal_tsync_request_stop(SDK_HAL_TSYNC_HANDLE hSync)
{
    (void)hSync;
}

APP_VOID sdk_hal_tsync_close(SDK_HAL_TSYNC_HANDLE hSync)
{
    (void)hSync;
}

#endif /* defined(PLATFORM_AX637) */
