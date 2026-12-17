# platform-constraints.ax650 — AX650 平台设计约束（生成阶段的第一道门）

> **范围**：本文件只适用于 **AX650**（证据默认 V3.16，实测板）。
> AX615 见 `platform-constraints.ax615.md`，AX637 见 `platform-constraints.ax637.md`。
> 机器可读取值以 `platforms/ax650/profile.json` 的 `constraints` 为准。

> **目的**：把"只能在板上才发现"的硬件/SDK 约束前移到生成阶段，让 PPL 生成后尽量一次上板跑通。
> **用法**：写卡片前、写 plan 前、写代码前各读一遍；命中 `unsupported` 的路径不得进入主链路。
> **维护**：每轮上板的新结论按文末模板追加一条（带日期/板子/错误码/证据）；不要只记在报告里。
> 与 `verified-paths.md`（路径证据）、`invariants.md`（代码硬约束）、`pitfalls.md`（现象）互为索引；
> 本文件是**面向生成决策的汇总视图**，冲突时以代码 + 实测为准。

## 0. 状态与证据等级

| 状态 | 含义 | 生成阶段动作 |
|---|---|---|
| `verified` | 本工程 + 板端实测通过 | 可直接使用 |
| `conditional` | 满足前置条件才通过 | 条件写进 plan 的 risks，并在代码里校验条件 |
| `unsupported` | 实测失败或有硬阻塞 | **禁止进入主链路**；降级方案写进契约 |
| `unverified` | 只有头文件/样例支撑 | 只能作为首轮最小实验，且必须预写 fallback |

证据格式：`日期 / 板子 / 场景 / 现象或错误码`。

---

## A. VIN / dev / pipe / chn

### PC-01 一个 dev 的"多 pipe"是 ROI 复用，不是整帧复制
- 状态：**unsupported（全帧多 pipe）**；conditional（各 pipe 取不同 ROI）
- 证据：2026-11-21 / x.x.x.x / its_3pipe：
  - 3 pipe + 默认 1MULTIPLEX → `AX_VIN_SetDevBindPipe` 返回 `0x8011010a`
  - 改 multiplex 后 3 个全帧 ROI → `AX_VIN_CreateDev` 返回 `0x80110114`
- 生成规则：**同一 cam 只允许 1 个 VIN pipe**；需要多路不同帧率 → 1 pipe 出 MAIN/SUB1/SUB2，帧率差异用 **IVPS chn 的 `u32DstFps`**（1fps/6fps 已实测）
- 卡片校验：`validate_input.py` 已实现（同一 cam 多个 pipe → ERROR）

### PC-02 dev → pipe 绑定的硬件分组
- 状态：verified
- 证据：`msp/sample/vin/sample_vin.c:418-438`（dev0→pipe0/1/2，dev4→pipe3/4/5）；`data/ini/ax650/cfg_og02c10_8cam_2lan.ini`（8 摄：dev i → pipe i，每 dev 1 pipe）
- 生成规则：写 `nPipeId` 前先确认该 dev 的 pipe 组；1 dev 1 pipe 时 `nPipeId = nDevId` 是本工程最稳的映射

### PC-03 只读 HAL 的 pipe 上限与 mode 写死
- 状态：verified（代码事实）
- 证据：`src/sdk_hal/sdk_hal_sensor.h:74` `SDK_HAL_SENSOR_MAX_PIPE=2`；`sdk_hal_sensor.c:430` `ePipeMode = SAMPLE_PIPE_MODE_VIDEO`
- 生成规则：需要 >2 pipe 或非 VIDEO 模式 → 场景内 `sdk_hal_add_vin.c` 直接构造 `AX_CAMERA_T` 调 `COMMON_CAM_Open`；不要改只读层

### PC-04 每 pipe 的 VIN chn ≤3，且 SUB 来自 downscaler
- 状态：verified
- 证据：`ax_vin_api.h:102-105`（MAIN / SUB1 / SUB2）
- 生成规则：一个 pipe 最多 3 路；SUB1/SUB2 可缩放（如 800x600），MAIN 通常全尺寸

### PC-05 VIN→VENC 直连条件严格
- 状态：conditional（只有 chn0 + FBC LOSSY4 + stride 256 + 尺寸一致）
- 证据：`references/verified-paths.md`、`link-matrix.md`；SUB1→未压缩实测花屏；
  `isp_proton/firmware/src/ax_vin_api.c:1444-1457`：LOSSY 的 8bit 格式 level 必须在 1..8，
  level 0 → `AX_ERR_VIN_NOT_SUPPORT(0x80110114)`；level 10 只对 10bit 格式合法
- 生成规则：
  1. chn0 显式 `SDK_HAL_COMPRESS_MODE_LOSSY` + `u32CompressLevel=4`；
  2. **禁止 AUTO**：AX650 的 `SDK_HAL_VIN_COMPRESS_MODE=NONE/LEVEL=0`，AUTO 会得到未压缩+128 stride；
  3. 默认仍走 VIN→IVPS→VENC；只有明确收益时才用直连，并在 plan 标条件。

### PC-06 帧率差异优先用 IVPS chn FRC
- 状态：verified
- 证据：2026-11-21 / 实测板 / its_3pipe：g1.1 1.0fps、g1.2 6.0fps 长期稳定
- 生成规则：不要为"1fps 抓拍 / 6fps 爆闪"单独建 pipe；在 IVPS 同一 group 内加 chn 并设 `u32DstFps`

---

## B. MIPI / sensor / 资产

### PC-10 OG02C10 的 lane / settingIndex 事实
- 状态：verified
- 证据：`msp/component/isp_proton/sensor/ov_og02c10/og02c10.c:235-260` 自动匹配**只实现 2-lane**；4-lane 需显式 `sdrSettingIndex=1`；30fps 用 `sdrSettingIndex=0`、`sdrDataRate=1499`
- 60fps（2026-12-09，实测板）：库上最新 `isp_proton 2c5256411` 增加 `2lane SyncSlave 60fps`，
  **setting index = 12**，且必须配 `sdrDataRate=1000`；沿用 30fps 的 1499 会导致 VIN 0 帧。
  实测 6 路 59.6~60.6fps；8 路 1600x1200@60 不达 60fps（VENC/视频吞吐上限）。
- 生成规则：8 摄转接板按 2-lane；单摄 4-lane EVB 必须显式指定 index，否则报 `it's not supported`；
  60fps 只用于 6 路档位，并把 `12/1000` 写进 ini 的既有键。

### PC-11 sensor 驱动/调优 bin 的部署位置
- 状态：verified
- 证据：ini `[path] sns_drv_path`；实测板上驱动在 `/soc/lib/libsns_og02c10.so`，bin 在 `/opt/etc/`
- 生成规则：部署脚本按 ini 的 `sns_drv_path` 拷驱动，不要硬编码 `/opt/lib`

### PC-12 tuning bin 与 `bAiIspEnable` 必须一致
- 状态：verified
- 证据：`com_cfg_parse.c`；AI bin ⇔ 1，传统/`null.bin` ⇔ 0
- 生成规则：生成的 ini 必须带四组合注释，且默认组合与板端 bin 一致

---

## C. IVPS / RGN / OSD

### PC-20 IVPS chn 编号与上限
- 状态：verified
- 证据：`invariants.md` I-01；`ax_ivps_type.h` `AX_IVPS_MAX_OUTCHN_NUM=5`
- 生成规则：同一 group 内 chn 必须 0..N-1 连续

### PC-21 级联两级不能都做 FRC
- 状态：**unsupported**
- 证据：2026-11-21 / 实测板 / its_3pipe：两级都设 30→1 时 stage1 `InFrmCnt/OutFrmCnt` 停在 1 后停摆；取消 stage1 FRC 后 1fps/6fps 稳定
- 生成规则：**stage0 负责降帧，stage1 的 `u32DstFps` 必须等于 group 源帧率**
- 静态检查：plan.layout 中同通道两级 `dst_fps < src_fps` → FAIL（TODO PC-21）

### PC-22 VGP 的大尺寸限制
- 状态：**unsupported（高度 >1080）**
- 证据：2026-11-21 / 实测板 / its_3pipe：1600x1200 的 VGP 叠加级只处理 1 帧后停摆；改 VPP 正常
- 生成规则：叠加级（stage1）在 `height > 1080` 时用 **VPP**，不要用 VGP；VGP 只用于小尺寸/弱缩放场景
- 静态检查：plan.layout 中 height>1080 且 stage1=VGP → FAIL（TODO PC-22）

### PC-23 OSD/RGN 的挂载位置
- 状态：verified / conditional
- 证据：`references/verified-paths.md` §2；`media_cfg_rgn_fill_time_osd` 用 filter1
- 生成规则：
  - RGN 挂 IVPS **filter1（stage1）**，所以每个要 OSD 的输出必须是两级 filter
  - link 通道可用 inplace + FBC（基线验证）
  - **用户态取帧（frame tap）必须 out-of-place**，否则 OSD 花屏/白块
  - RGN handle id 连续 0..N-1

### PC-24 非 link tap 的 FIFO 深度
- 状态：verified
- 证据：`invariants.md` I-09
- 生成规则：`u8OutFifoDepth >= 1`；link 通道为 0

### PC-25 时间戳线程只刷新 TIME_STAMP 句柄
- 状态：verified
- 证据：`media_rgn_timeUpdateStart` 过滤 `COM_BITMAP_GEN_TYPE_TIME_STAMP`
- 生成规则：TEXT/logo 画布只在 setup 生成一次；需要动态文本要另起刷新路径
- 现状：文本 logo 在实测板上句柄存在但画面不可见，**图片 logo 需要 common 层扩展（未验证）**

### PC-26 FBC / stride 对齐
- 状态：verified
- 证据：`invariants.md` I-06；`sdk_hal_ivps.c:284-286`
- 生成规则：FBC 256 对齐；非 FBC 16 对齐；VGP 输出非压缩

### PC-27 group 源几何由上游 VIN chn 决定
- 状态：verified
- 证据：its_3pipe 的 `media_cfg_ivps_build_args` 已改为显式传入 group 源尺寸
- 生成规则：多 group 单相机时，**group id 不再等于 camera id**，源尺寸/帧率必须逐 group 显式给出

---

## C2. 多摄宫格（IVPS merge / canvas）

### PC-90 RTSP 路径号 = VENC 通道号，不是会话序号
- 状态：verified
- 证据：2026-11-22 / 实测板 / 8 摄宫格：宫格 VENC chn8，正确 URL 是 `rtsp://<ip>:8554/axstream8`；请求 `axstream0` 返回的 SDP 只有 97 字节、**没有 m= 行**（ffmpeg 报 "does not contain any stream"，很容易误判为不出流）
- 生成规则：`axstreamN` 的 N 必须等于 `status` 里的 VENC 通道号；**宫格模式 N = 相机数**（VENC 2N）
- 排障：`DESCRIBE` 看 SDP 是否有 `m=video`；没有就是路径号错了

### PC-91 宫格必须先做硬件同步
- 状态：verified（PWM/GPIO 同步）；free-run 未验证且大概率不满足
- 证据：2026-11-22 / 实测板：`sync_mode=2`（PWM）下稳态 PTS spread **13~16us**（<100us），但**启动前 2 轮** spread=33334us 被丢弃；Jump 计数 6 次 max=66671us（启动瞬态）
- 生成规则：多摄宫格卡片必须 `sync: pwm35|gpio`，所有 slave `eMasterSlaveSel=3`；验收看 `status` 的 `RESULT: SYNCED` 与 `last_spread < 100us`
- 说明：启动阶段丢 1~2 轮是正常现象，不要当成失败

### PC-92 `grideSource=-1` 时只出宫格流，单路 RTSP 被关闭
- 状态：verified
- 证据：2026-11-22 / 实测板：8 摄 + `grideSource=-1` → `RTSP initialized with 1 channel(s)`，只有 VENC8；每路相机的 IVPS chn0 变成 MERGE tap，没有独立主码流
- 生成规则：需要"单路 + 宫格"同时输出时，把 `grideSource` 设为小于相机数，或改用两路 IVPS 输出（main + AVS tap）

### PC-93 宫格画布与 tile 几何规则
- 状态：verified
- 证据：2026-11-22 / 实测板 / 8 摄：tile 960x720，画布 2880x2160（3x3），VENC8 h264
- 生成规则：
  - tile 宽固定 960，tile 高 = `960 * H / W` 向上取偶（1600x1200 → 720）
  - 布局：2→2x1，3/4→2x2，5/6→3x2，7/8→3x3
  - 画布宽 = 960 × 列数，高 = tileH × 行数
  - 画布必须**非 FBC**，送 VENC 用 **UNLINK + SendFrame**；宫格 VENC 通道号 = 2×相机数

### PC-94 tile tap 是 IVPS 非 link 通道
- 状态：verified
- 证据：2026-11-22 / 实测板：每路相机的 IVPS chn0 = `MERGE`（960x720@30，user）
- 生成规则：tile 用 IVPS 的 AVS 功能通道，`bLinked=FALSE`、`nOutFifoDepth>=1`；composer 按 30fps 取帧

### PC-95 宫格运行统计的正常基线
- 状态：verified
- 证据：2026-11-22 / 实测板：`Compose loop=736 fail=0 timeout=64`，`PTS checked=739 drop_rounds=2 last_spread=13us`
- 生成规则：`fail=0`、`last_spread<100us` 即通过；少量 startup drop_rounds 与 timeout 不是故障

---

## D. VENC / JENC / RTSP

### PC-30 VENC 分组与编号
- 状态：verified
- 证据：`sdk_hal_venc.c`（组号 = chn/2）；历史约定 JPEG 通道从 `2N+3` 起，当前 front_ppl 已无定时 JPEG 通道
- 生成规则：组号 = chn/2；同组不能混 H26x 与 JPEG

### PC-31 IVPS→JENC(JPEG) link 不可用
- 状态：**unsupported**
- 证据：`references/verified-paths.md`；single5：建链成功但 `/proc/ax_proc/jenc` 计数恒 0
- 生成规则：按需 JPEG 一律用 `AX_VENC_JpegEncodeOneFrame()`（不占 VENC 通道）

### PC-32 JPEG 单帧路径必须先开缓冲区
- 状态：verified（代码事实）
- 证据：`sdk_hal_venc.c:618`；未开时报 `jpeg-once: snapshot path not enabled (bJpegOneShotEnable)`
- 生成规则：**只要 plan 里有按需 JPEG tap，`pArgs->bJpegOneShotEnable` 必须为 `AX_TRUE`**
- 静态检查：`check_plan.py` 已实现（有 JPEG tap 且代码里为 FALSE → FAIL）

### PC-96 VIN→VENC 直通的条件（已实测通过）
- 状态：verified（满足条件时）
- 证据：2026-11-22 / 实测板 / vin_sw：VIN chn0（MAIN，1600x1200，FBC LOSSY4，stride 256）→ VENC chn0 LINK，29.81fps，RTSP axstream0 可拉流
- 生成规则：`chn0 + FBC LOSSY4 + stride 256 + VENC 尺寸 == VIN chn 尺寸`；该路径**不经过 IVPS**，因此没有 OSD/缩放
- 反例：SUB1/未压缩→VENC 实测花屏/不出流（见 `verified-paths.md`）

### PC-97 同一 pipe 的两个 chn 可以分别 link 到不同模块
- 状态：verified
- 证据：2026-11-22 / 实测板 / vin_sw：chn0→VENC 直连、chn1→IVPS，两路同时 30fps，无丢帧
- 生成规则：link 表按 `(pipe,chn)` 独立建项；不需要复制 pipe

### PC-98 软件 SendFrame 的节拍：不要叠加固定 usleep
- 状态：verified（易踩）
- 证据：2026-11-22 / 实测板：每轮 `usleep(1e6/30)` + 阻塞 GetFrame → VENC 输出只有 **25fps**；去掉固定 sleep、仅空帧时 sleep 2ms → **29.81fps**
- 生成规则：`sdk_hal_ivps_getFrame` 本身按 tap 帧率阻塞，**已起到限速作用**；固定 usleep 会让输出低于源帧率
- 与 `invariants.md` I-10 的关系：I-10 针对"轮询型"线程；阻塞取帧型线程只需在空帧/失败时退避

### PC-99 SendFrame 的帧所有权与画布约束
- 状态：verified
- 证据：2026-11-22 / 实测板：IVPS tap（非 FBC 800x600）→ `sdk_hal_venc_sendFrame` → 立即 `releaseFrame`，`SendFrame failed=0`
- 生成规则：
  - VENC 必须是 **UNLINK**，画布尺寸 == VENC 尺寸
  - 画布必须**非 FBC**（FBC 画布送 VENC 不出流/码率暴涨）
  - SendFrame 返回即已拷贝，随后立刻释放 IVPS 帧；`QUEUE_FULL` 是正常背压

### PC-100 CropResizeV2* 会回写 dst 帧的 crop 字段，送编码前必须清掉
- 状态：**verified（易踩，实测）**
- 证据：2026-11-22 / 实测板 / ezoom：`AX_IVPS_CropResizeV2Vpp` 返回成功，但会把源 crop box 写进
  `stDst.s16CropX/Y/Width/Height`（实测 `crop=(0,0,1600,1200)`）；随后
  `AX_VENC_SendFrame` 按这些字段校验 → `0x8007020a`（ILLEGAL_PARAM）
- 生成规则：送编码前恢复 `u32Width/u32Height/u32FrameSize` 并清零 `s16Crop*`（以及 `u32FrameFlag`）
- 备注：绕过 CropResize、直接送同一块内存时 SendFrame 正常（29.81fps），证明问题在帧元数据而非内存/池

### PC-101 CropResize 的目的帧要求
- 状态：verified
- 证据：2026-11-22 / 实测板 / ezoom：dst 用用户态 `AX_POOL` block（NONCACHE、anonymous）可正常工作
- 生成规则：
  - `u64PhyAddr[0]` 必须设置；NV12 还要设置 `u64PhyAddr[1] = phy0 + stride*height`
  - stride **16 字节对齐**即可（800 宽实测通过，不要求 256）
  - `u32FrameSize = stride*height*3/2`；块 span 建议 64 KiB 对齐（与 merge 画布一致）

### PC-102 软件 e-zoom 路径（已验证）
- 状态：verified
- 证据：2026-11-22 / 实测板 / ezoom：IVPS 全帧非 link tap → `AX_IVPS_CropResizeV2Vpp` → SendFrame，
  800x600@29.81fps；`ezoom 1` ↔ `ezoom 4` 切换无失败
- 生成规则：IVPS 通道 crop 未暴露（P-33）、VIN crop 不可用，e-zoom 一律走"全帧 tap + 用户态 CropResize + SendFrame"
- 线程节拍同 PC-98：阻塞 GetFrame 已在限速，不要叠加固定 sleep

### PC-103 `stOutput.au32H26xChnIndices[]` 存的是数组下标，不是通道号
- 状态：verified（代码级坑）
- 证据：2026-11-22 / 实测板 / ezoom 诊断：把 chn8 的通道号写进该数组 → RTSP 用 `pChnCfg[8]` 取配置，
  报 `Chn 0: payload type 0 not supported`，RTSP 初始化失败
- 生成规则：该数组填 `pChnCfg[]` 的位置（0..u32ChnCnt-1）；对外的 `axstreamN` 才是 VENC 通道号（PC-90）

### PC-104 PIP 画中画可用 AlphaBlendingTdp（已验证）
- 状态：verified
- 证据：2026-11-22 / 实测板 / pip：主画面 800x600 + 叠加 192x144 @(16,16) alpha 128，
  AlphaBlendingTdp 成功，VENC 29.81fps，RTSP axstream0 800x600@30；抓帧可见左上角小窗
- 生成规则：优先 `AX_IVPS_AlphaBlendingTdp`，失败再回退 `AX_IVPS_AlphaBlendingVgp`
- 备注：基线没有 PIP 模块（原 `MEDIA_PIP_*` 预留结构体已于 2026-12-10 删除），必须按本路径实现，不要期望现成封装

### PC-105 AlphaBlending 不做缩放，叠加帧必须提前缩好
- 状态：verified
- 证据：2026-11-22 / 实测板 / pip：叠加走同一 IVPS group 的第二个 chn（192x144@30），
  AlphaBlending 只做叠加，不缩放
- 生成规则：叠加尺寸必须 16 对齐（192x144；200x150 会在卡片校验告警），位置/alpha 由代码宏给定

### PC-106 PIP 画布与帧元数据
- 状态：verified
- 证据：2026-11-22 / 实测板 / pip：dst 用用户态 NV12 池（非 FBC），混合后按 PC-100 清理
  `s16Crop*` 并恢复 w/h/frameSize，SendFrame 失败 0
- 生成规则：画布 = 主画面尺寸；非 FBC；画布块 64 KiB span；两路源帧与 dst 每轮都要释放

### PC-107 同一 group 的多路 tap 可并行取帧
- 状态：verified
- 证据：2026-11-22 / 实测板 / pip：g0 chn0/chn1 同时 30.3fps，两个 GetFrame 互不影响
- 生成规则：每路 tap `nOutFifoDepth>=1`；一个软件线程内按顺序取两路，取不到就释放已取帧并退避

### PC-33 RTSP 只承载 H26x
- 状态：verified
- 证据：`com_rtsp` 实现
- 生成规则：JPEG 落盘，不走 RTSP；RTSP 通道数 ≤16

### PC-34 码率控制与 GOP
- 状态：verified
- 证据：`references/verified-paths.md` §3
- 生成规则：GOP = 2×fps；VBR/CBR/AVBR/CVBR 均可用；每路码率是 `MEDIA_VENC_*` 宏（ini 只有一个共享 `[Encode]`）

### PC-35 VENC 源帧率必须等于上游实际帧率
- 状态：verified
- 证据：`invariants.md` I-12；P-07/P-08
- 生成规则：IVPS `u32DstFps` 改动时同步 VENC `u32SrcFrameRate`

---

### PC-108 `AX_SYS_Link` 到 `AX_ID_JENC` 在 AX650 上不支持
- 状态：unsupported
- 证据：2026-11-22 / 测试板 / `AX_SYS_Link(IVPS g0/chn0 -> AX_ID_JENC chn4)` 返回 `0x800b0314`（`AX_DEF_ERR(AX_ID_SYS, 0x03, AX_ERR_NOT_SUPPORT)`）；`libax_venc.so` 也没有任何 `AX_JENC_*` 导出符号，SDK sample 里 `AX_ID_JENC` 分支从未被调用（`SAMPLE_Ivps2VencInit` 恒传 `AX_VENC`）
- 生成规则：需求里写"IVPS link JENC、JENC 抽帧"时，生成阶段直接按"软件送帧 + 常规 GetStream/ReleaseStream"落地，不要生成 JENC link
- 静态检查：TODO `check_plan.py` —— link 表出现 `AX_ID_JENC` 直接 FAIL
- 关联：PC-109 / I-xx

### PC-109 IVPS → `AX_ID_VENC`(PT_JPEG) link 建链成功但零帧
- 状态：verified（负结论）
- 证据：2026-11-22 / 测试板 / `AX_SYS_Link` 返回 0x0，`/proc/ax_proc/jenc` 的 chn4 `FrmRecv=0 InFrmCnt=0`；同组 H26x link 正常出帧
- 生成规则：JPEG 通道一律 UNLINK，由场景线程把 IVPS 帧 `SendFrame` 进去；取流侧仍用标准 `GetStream/ReleaseStream`
- 静态检查：TODO —— 若 VENC 表里 PT_JPEG 通道 `enLinkMode` 为 LINK，WARN
- 关联：PC-108 / PC-110

### PC-110 JPEG 通道的 `u32SrcFrameRate` 必须等于实际送帧率
- 状态：verified
- 证据：2026-11-22 / 测试板 / JPEG 通道 Src=30、Dst=1 时，1fps 送帧 93 帧只编码 3 帧（VENC 内部又做一次 30→1 抽帧）；Src 改成 1 后 `FrmRecv=FrmEnc=FrmGet`，逐秒一张
- 生成规则：软件送帧的 JPEG 通道 Src=Dst=实际 fps；H26x link 通道仍用 sensor fps
- 静态检查：TODO —— PT_JPEG + UNLINK 且 Src≠Dst 时 WARN
- 关联：PC-109

### PC-111 `SDK_HAL_VENC_CHN_CFG_S.enLinkMode` 的取值语义与 VENC 枚举一致，不是全局枚举
- 状态：verified
- 证据：2026-11-22 / 测试板 / `AX_UNLINK_MODE`（全局枚举=0）被原样写入 `AX_VENC_LINK_MODE_E`，0 在 VENC 里表示 LINK，`SendFrame` 返回 `0x80070215`（NOT_PERM）
- 生成规则：LINK 写 `AX_VENC_LINK_MODE`(0)，UNLINK 写 `AX_LINK_MODE`(1)；两个枚举含义相反，别按字面选择
- 静态检查：TODO `verify_change.sh` —— `enLinkMode = AX_UNLINK_MODE` 直接 FAIL
- 关联：PC-96 / PC-99

### PC-112 IVPS 的 TDP 引擎不做缩放
- 状态：verified
- 证据：2026-11-22 / 测试板 / 1600x1200 → 800x600 的通道 `bFbcCompress=TRUE`（选到 TDP）后 `InFrmCnt=0 OutFrmCnt=0`，无任何报错；改 VPP 后立刻 30fps
- 生成规则：只要某路 IVPS 输出尺寸 ≠ 组输入尺寸，就必须用 VPP（`bFbcCompress=FALSE`）；TDP 只适合 1:1 + OSD
- 静态检查：TODO `check_plan.py` —— IVPS 布局里缩放通道选了 TDP/FBC 时 FAIL
- 关联：PC-21 / PC-22 / PC-114

### PC-113 RGN 画布宽度不得超过目标输出宽度
- 状态：verified
- 证据：2026-11-22 / 测试板 / 400x300 的 sub2 通道套用 512x64 时间戳画布，整帧被写坏（dump 出全白、码流全灰）；换成 384x24 + 字体 16 后画面与时间戳都正常
- 生成规则：按输出宽度选画布：≥800 用 512x64/字号 48；400 用 384x24/字号 16；不确定就按 `min(目标宽, 512)`
- 静态检查：TODO —— RGN 画布宽 > 目标通道宽时 FAIL
- 关联：PC-105

### PC-114 1600x1200 的多路 fanout 优先全 VPP，不用 TDP 级联
- 状态：conditional
- 证据：2026-11-22 / 测试板 / main 通道 TDP+FBC 两级 + OSD：in-place 时 OSD 破碎、out-of-place 时整帧灰；同一布局全改 VPP 非 FBC 后三路 30fps 稳定、OSD 完整
- 生成规则：大分辨率（≥1080p）要 OSD 时，filter0/filter1 都用 VPP 且 out-of-place；全非 FBC 的带宽代价可接受
- 静态检查：TODO —— 1600x1200 及以上 + filter1 + TDP 时 WARN
- 关联：PC-22 / PC-112

### PC-115 同一 IVPS 通道被 IVES 和 SendFrame 同时消费时，必须合并成一个线程
- 状态：verified
- 证据：2026-11-22 / 测试板 / `GetFrame` 是队列弹出而非广播，两个线程会各抢一半帧；合并为"取一帧 → IVES → SendFrame → Release"后 `sendOk=1279 sendFail=0`，编码 30fps
- 生成规则：一个非 link 通道有多个消费者时，在同一线程内串行处理，禁止各起一个取帧线程
- 静态检查：TODO —— 同一 IVPS grp/chn 出现在两个取帧线程配置里时 FAIL

### PC-116 实时 RTSP 抓帧出现灰屏/花屏不能直接判定场景故障
- 状态：verified（调试方法）
- 证据：2026-11-22 / 测试板 / `ffmpeg` 实时抽帧报 `Could not find ref with POC`、画面灰；`-c copy` 录 6 秒后再解码，画面与 OSD 完整
- 生成规则：验收画面时先录制再抽帧；实时抓帧只用于确认分辨率/帧率
- 静态检查：无（流程约定）
- 关联：I 区调试条目

---

### PC-117 DEV image region 可以裁剪，但与 RAW 压缩模式相关
- 状态：conditional
- 证据：
  - 可用：`data/flex_vision_qizhenbak` 的 `media_user_flow1`（OG05B10，2592x1944 → DEV ROI 1952x1944，`x=320,y=0`）实测 5 路 30fps；要求 crop 宽 16 对齐（1944 宽花屏，1952 正常），dev/pipe/chn 压缩全为 `NONE`，VIN 只启 chn1(SUB1)
  - 2026-11-22 / 实测板 / qizhen（OG02C10）：DEV ROI 800x600 + dev `LOSSLESS` → `AX_VIN_CreateDev 0x80110114`
  - 同板复测（VIN 全链路非压缩 + 公共池也 NONE，已排除 PC-122 的池问题）：DEV ROI 800x600 / 800x1200 均 CreateDev 成功但 VIN chn `OutFrmCnt=0`；同一二进制去掉 ROI 即 29.99fps
  - 同板基线：全帧 + `LOSSLESS` 正常 30fps；全帧 + `NONE` 也 0 帧 → 该 sensor 的 RAW 域必须 LOSSLESS
- 生成规则：
  1. 需求写"VIN 裁剪"时，优先按 DEV ROI 设计（`stDevAttr.u32StartX/Y/Width/Height`，pipe/chn 同步用 crop 尺寸）；
  2. 压缩模式按 sensor 选：OG05B10 用 `NONE`；OG02C10 用 `LOSSLESS`，而 LOSSLESS 与 DEV ROI 在当前 SDK 互斥，需要先与 sensor 侧确认或改用 IVPS crop（PC-121）；
  3. crop 宽必须 16 对齐。
- 静态检查：TODO —— 生成阶段把 "VIN crop" 映射为 DEV ROI，并校验 (crop 宽 % 16 == 0)
- 关联：PC-118 / PC-121

### PC-118 `AX_VIN_SetChnCrop` 会让 VIN 通道零帧（OG02C10）
- 状态：unsupported
- 证据：2026-11-22 / 实测板 / qizhen：`AX_VIN_SetChnCrop(pipe, MAIN, 800x600)` 返回 0，但 `/proc/ax_proc/vin/statistics` 的 CHN `OutFrmCnt=0`（5 路全停）；加 disable/enable 包裹无效
- 生成规则：不要用运行时 VIN chn crop；裁剪走 IVPS filter crop（PC-121）
- 静态检查：TODO —— 代码出现 `AX_VIN_SetChnCrop` 时 FAIL
- 关联：PC-117 / PC-119

### PC-119 VENC crop 在当前 SDK 上不可设置
- 状态：unsupported
- 证据：2026-11-22 / 实测板 / qizhen：通道运行中 `AX_VENC_SetChnAttr` 带 crop 返回 `0x8007020a`；StopRecvFrame 后仍失败；销毁重建 `AX_VENC_CreateChn` 带 crop 同样 `0x8007020a`（800x600 与 800x592 都试过）
- 生成规则：不要依赖 VENC `stCropCfg`；裁剪走 IVPS
- 静态检查：TODO
- 关联：PC-118

### PC-120 IVPS 的 crop 通道必须用 VPP，不能用 TDP
- 状态：verified
- 证据：2026-11-22 / 实测板 / qizhen：裁剪直通通道开 FBC（→TDP）时 `InFrmCnt=0 OutFrmCnt=0`，而同组 VPP tile 通道 30fps；改 VPP 非 FBC 后 5 路 29.81fps
- 生成规则：IVPS 通道要 crop 时 `bFbcCompress=FALSE`（VPP）
- 静态检查：TODO —— crop + FBC 组合 FAIL
- 关联：PC-112 / PC-121

### PC-121 OG02C10 上的裁剪兜底链路 = VIN 全帧 → IVPS crop(1:1) → VENC link
- 状态：verified
- 证据：2026-11-22 / 实测板 / qizhen：5 路 800x600@29.81，宫格 1440x720@30.77；`/proc/ax_proc/ivps` FILTER INFO 显示 5 个 grp 的 chn0 为 `Crop Y 400 300 800 600`、Dst 800x600、SclMode NORMAL
- 生成规则（仅当 DEV ROI 不可用时使用；DEV ROI 可用时优先按 PC-117 走 VIN）：
  1. `sdk_hal_ivps` 的 `bCrop` 写死 FALSE，需在 `sdk_hal_ivps_setup()` 之后 `sdk_hal_ivps_stop()` → `AX_IVPS_GetPipelineAttr` → 改 `tFilter[chn+1][0].bCrop/tCropRect` → `AX_IVPS_SetPipelineAttr` → `sdk_hal_ivps_start()`；
  2. 输出通道尺寸 = crop 尺寸（1:1，不缩放），非 FBC；
  3. 宫格 tap 用同组另一通道缩放，避免多一次 VIN link；
  4. tile 尺寸推导必须用裁剪后的源分辨率。
- 静态检查：TODO —— 生成阶段把 "VIN crop" 需求映射到该链路而不是 `AX_VIN_SetChnCrop`
- 关联：PC-117~PC-120

---

### PC-122 VIN 改非压缩（no-fbc）必须连 VB pool 一起改
- 状态：verified
- 证据：2026-11-22 / 实测板 / qizhen（OG02C10）：把 `stDevAttr/stPipeAttr/en3dnr/stChnAttr` 全部改成 `AX_COMPRESS_MODE_NONE` 但公共 VB pool 仍是 `LOSSY/4` 时，VIN chn `OutFrmCnt=0`（DEV 有 30fps）；把公共池的对应几何也改成 `NONE`、stride 按 128 对齐后立即恢复 29.99fps
- 生成规则：
  1. 只要 VIN 链路任一层改成 `NONE`，公共池中同几何的块必须同步 `enCompressMode=NONE`、`u32WidthStride=(w+127)&~127`；
  2. 反过来，VIN 用 `LOSSY` 时池用 `LOSSY` + 256 对齐（PC-96 直通要求）；
  3. 判断"VIN 是否 no-fbc"要看 `/proc/ax_proc/vin/statistics` 的 CHN `OutFrmCnt`，不看 CreateDev 返回值。
- 静态检查：TODO —— 生成场景时对比 VIN chn 压缩模式与公共池同几何的压缩模式，不一致直接 FAIL
- 关联：PC-96 / PC-117

### PC-123 OG02C10 上 VIN 通道只能用 MAIN，SUB1 零帧
- 状态：verified（本 sensor/板）
- 证据：2026-11-22 / 实测板 / qizhen：只启 SUB1（chn0 关闭、chn1 depth=2、全帧或裁剪、压缩 NONE、pool NONE）时 VIN chn `OutFrmCnt=0`；同一配置改用 MAIN(chn0) 即 30fps
- 生成规则：本 sensor 的 VIN 只启用 MAIN；若需求来自 OG05B10 的参考实现（其只启 SUB1），换 sensor 后必须重新验证
- 静态检查：TODO —— OG02C10 场景若 `au32ChnNum` 启用 SUB1 直接 WARN
- 关联：PC-117 / PC-122

---

### PC-124 `AX_IVPS_CropResizeTdp` 的源帧必须是非 FBC
- 状态：verified
- 证据：2026-11-22 / 实测板 / ansi_membw：拼接源用 IVPS FBC 输出（1600x1200 LOSSY4）时，TDP 逐 tile 拷进非压缩画布后，VENC 画布通道 `SPS` 宽高为 0、`RealBr` 40–80 Mbps（设定 8 Mbps）、`MaxStrmSz` ≈1 MB；改为源 NONE 后同一份代码立即正常（6400x1200@30、7.6 Mbps、SPS 正确）
- 生成规则：凡是用 `AX_IVPS_CropResizeTdp/V2Tdp` 做"用户态拼图/贴图"的通道，输入侧（IVPS 通道输出或 VIN chn）必须是 `bFbcCompress=FALSE`；画布本身也只能是非压缩（逐 tile 偏移写）
- 静态检查：TODO —— 场景内出现 TDP compose 且源通道 FBC 时 FAIL
- 关联：PC-125 / PC-121

### PC-125 IVPS 输出改 NONE 时必须补同几何的 raw VB 池
- 状态：verified
- 证据：2026-11-22 / 实测板 / ansi_membw：IVPS 通道 `bFbcCompress=FALSE` 但公共池只有 LOSSY 几何时，`/proc/ax_proc/ivps` 显示 `InFrmCnt` 持续增长、`OutFrmCnt=0`、`BlkMiss` 同步增长，合成线程 `taps` 全部取不到帧（0fps）；补一条 1600x1200 NONE（stride 128 对齐）池后恢复 30fps
- 生成规则：压缩模式与池必须成对出现（PC-122）；混合 FBC/NONE 通道时，公共池要为每个 (几何, 压缩) 组合各建一条
- 静态检查：TODO —— 场景内 IVPS/VIN 通道压缩模式集合与池集合做差集，缺失即 FAIL
- 关联：PC-122 / PC-124

### PC-126 拼接画布通道建议独占一个 VENC 硬件组并取最大通道号
- 状态：conditional
- 证据：2026-11-22 / 实测板 / ansi_membw：最初把画布放 chn0（与 LINK 的 chn1 同属 grp0），画布码率/SPS 异常；改为"直连 chn0..N-M-1 + 画布 chn(N-M)"后配合 PC-124 的源 NONE 才完全正常（同组混用 LINK/UNLINK 未单独隔离验证）
- 生成规则：`grp = chn/2`，画布（UNLINK）与直连（LINK）不要落在同一对；画布放在数组末尾，RTSP 会话顺序随之固定
- 静态检查：TODO —— VENC 表中 LINK 与 UNLINK 通道同 grp 时 WARN
- 关联：PC-124

---

### PC-127 帧率 / sdrSettingIndex / sdrDataRate 是一个不可拆的三元组
- 状态：verified
- 证据：2026-11-22 / 实测板 / ansi_membw：只把 `sync_fps` 改成 60、其余沿用 30fps 的 `sdrDataRate=1499 + settingIndex=0` 时，camera open 成功但 VIN `OutFrmCnt` 0–1、DEV `UndoneCnt` 增长、无任何错误日志；改成 `sdrSettingIndex=10 + sdrDataRate=799` 后 4 路 60.00fps 立即出流。OG02C10 对照：30fps = index 6 / 1499，60fps = index 10 / 799。
  **2026-12-09 更新**：换成库上最新 `isp_proton 2c5256411` 后枚举变了（9/10=MIPI1000M，11/12=60fps），
  实测 6 路 60fps 对应 **index 12 / sdrDataRate=1000**；旧数字（10/799）只对旧驱动成立。
  索引必须以当前 `og02c10_settings.h` 的枚举为准，禁止照抄历史值。
- 生成规则：
  1. 卡片的 `sensors.overrides.sync_fps` ≥ 60 时，`sensors.resolved.cameras[]` 必须显式带 `sdr_data_rate` 与 `setting_index`；
  2. 取值优先用 `data/ini/` 里**同 sensor + 同 fps 的已验证 ini**，不要从 30fps 参数线性外推；
  3. 只改帧率不同步 MIPI rate 的卡片，生成阶段直接拒绝。
- 静态检查：`validate_input.py::validate_frame_rate_matrix()`（ERROR），并与已验证 ini 交叉 WARN
- 关联：PC-128

### PC-128 60fps 依赖板端 sensor .so 含 60fps 寄存器表
- 状态：verified
- 证据：2026-11-22 / ：镜像自带 `/soc/lib/libsns_og02c10.so`（4343984B）不含 60fps 表，表现为 open 成功、status fps=60、VIN 0 帧；替换为本地编译库（4371432B，含 60fps setting）后 60fps 正常。当前板已带替换库（md5 与 `msp/out/lib` 一致）。2026-12-09：最新编译的
  `libsns_og02c10.so` 为 4399256B（枚举 max=13），已在实测板验证 30/60fps 均正常。
- 生成规则：60fps 场景在部署清单里写清所需的 sensor .so 版本/大小，并在上板第一步核对 `/soc/lib/libsns_<model>.so` 与本地 `msp/out/lib` 的 md5
- 静态检查：TODO —— 部署脚本比对 md5
- 关联：PC-127

### PC-129 PWM 同步模式下的配置失败会把 PWM 设备置为 "already freed"
- 状态：verified
- 证据：2026-11-22 / 实测板：60fps 参数配错时 PWM 反复启停，dmesg 出现 `PWM device already freed`，此后即使配置正确也 `create_comvb failed 0x80000004`，只有重启板子才恢复
- 生成规则：切换同步相关配置（帧率/lane/主从）失败一次后**先重启板子再试**，不要在原状态上继续换参数
- 静态检查：无（流程约定），写入 board_ai_test 的帧率排查章节
- 关联：PC-127 / PC-130

### PC-130 进程退出后约 10 秒内重启会 create_comvb 失败
- 状态：verified
- 证据：2026-11-22 / 实测板：`pkill -TERM flex_vision` 后 6 秒内重启报 `sdk_hal_base_create_comvb failed 0x80000004`；等待 10 秒以上（或跑 `board_reset.sh`）后正常
- 生成规则：板端脚本/自动化在 stop 与 start 之间固定等待 ≥10s；`board_reset.sh` 的 pool 判据通过即可启动
- 静态检查：无（流程约定）
- 关联：PC-129

---

## E. NPU / SKEL

### PC-40 SKEL 模型目录必须真实存在
- 状态：verified
- 证据：2026-11-21 / 实测板：`/opt/etc/skelModels/640x360/full` 不存在 → `AX_SKEL_Init 0x8014010a`；板端只有 `1024x576`、`512x288`
- 生成规则：模型目录从**板端资产清单**（见 PC-90）里选；tap 尺寸可以与模型尺寸不同（库内缩放）
- 静态检查：`validate_input.py` 已实现（不在已知尺寸表 → WARN）

### PC-41 SKEL 输入与模型尺寸分离
- 状态：verified
- 证据：`sdk_hal_skel` / 基线注释：库内把源帧缩放到模型尺寸
- 生成规则：tap 可 640x360，模型可用 1024x576

### PC-42 QUEUE_FULL 是正常背压
- 状态：verified
- 证据：P-12/P-26
- 生成规则：丢帧 + 限速打印，不要当硬失败

### PC-43 回调里不能做重活
- 状态：verified
- 证据：its_3pipe：回调只做置信度过滤 + 去抖 + 投递请求
- 生成规则：回调内只投递事件，编码/落盘放到独立线程

---

## F. IVES

### PC-50 MD 窗口宽高必须 32 对齐
- 状态：**unsupported（非 32 对齐）**
- 证据：2026-11-21 / 实测板 / its_3pipe：640x360 → `AX_IVES_MD_CreateChn 0x8013010a`；640x352 正常
- 生成规则：`ai.ives.size` 宽高取最近 32 的倍数；tap 可 640x360，窗口用 640x352
- 静态检查：`validate_input.py` 已实现（`%32 != 0` → ERROR）

### PC-51 MD 帧必须 ≥ 窗口
- 状态：verified
- 证据：`sdk_hal_ives.c` 计算 `nMbCols/nMbRows`
- 生成规则：tap 尺寸 ≥ 窗口；5fps 足够

---

## G. VB / 内存

### PC-60 每种（几何 + 压缩）一个 pool
- 状态：verified
- 证据：AX_POOL 选择能容纳请求的最小 pool；4K 大 pool 会让小 tap 占整块
- 生成规则：按 `(w,h,compress)` 去重建 pool；FBC pool stride 256；非 FBC 128/16

### PC-61 公共池 vs VIN 私有池
- 状态：verified
- 证据：`media_cfg_mem_init` / `COMMON_CAM_PrivPoolInit`；2026-12-09 实测板：公共池只有 4 块时
  只有 2 路 VIN 有帧，其余 `IFE InFrmDrop≈100%`；改为 10 块/相机后 8 路全部稳定。
- 生成规则：VIN RAW 用私有池（`AX_VIN_SetPoolAttr`）；**VIN chn 输出的 YUV 帧用公共池**。
  公共池块数必须按每个 VIN chn 的后级在途帧求和：
  `chn0 = depth(1) + VENC InFifoDep(4)`；`chn1 = depth(2) + SKEL 队列/在处理(约 2~3)`；
  再加 safety 1 块/相机。本场景 8 摄 = 80 块。参数见 `profile.constraints.vb_pool`。

---

## H. 时序 / 按需抓拍

### PC-70 低速 tap 的按需取帧要按帧周期重试
- 状态：verified
- 证据：2026-11-21 / 实测板：启动后立刻 `capjpeg 0`，1fps tap 尚未出帧 → `AX_IVPS_GetChnFrame 0x800d0120`
- 生成规则：取帧超时 ≥2 个帧周期（1fps 至少 2s），并重试一次；建议上电后 ≥2s 再触发

### PC-71 触发去抖
- 状态：verified
- 生成规则：NPU 触发加阈值（如 0.5）+ 去抖（如 2s），避免 10fps 回调刷爆抓拍队列

---

## I. 命令 / 调试

### PC-80 CMD 参数必须整体加引号
- 状态：verified
- 证据：`-c capjpeg 1` 被 shell 拆成两个参数，实际只执行 `capjpeg`
- 生成规则：`flex_vision -c 'capjpeg 1'`；文档里的示例一律带引号

### PC-81 上板前先复位媒体状态
- 状态：verified
- 证据：`board_reset.sh`；上一轮 OOM/SIGSEGV 后残留会导致 `create_comvb failed (0x80000004)`
- 生成规则：部署后先跑 `board_reset.sh <scene>`

### PC-82 程序落盘目录要可写
- 状态：verified
- 证据：JPEG 写到进程当前目录；从 `/opt/data/xxx` 启动
- 生成规则：启动脚本 `cd` 到可写目录再运行

### PC-83 NT 启用时必须注册 VENC→pipe
- 状态：verified
- 证据：2026-12-09 pow_test：漏掉 `stVencChnCfg[].u32PipeId` 循环后，日志刷
  `NT sensor[n] no VENC channel maps to pipe=n`，NT 流映射退化
- 生成规则：`sdk_hal_nt_init` 存在且场景有 VENC 时，必须为每个启用的 VENC 填 `u32VencChn/u32PipeId`；
  `check_plan.py` §15 会检查（strict 模式 FAIL，默认 WARN）

---

## J. 板端资产清单（生成/部署前核对）

| 资产 | 实测板 上的值 | 来源 |
|---|---|---|
| sensor 驱动 | `/soc/lib/libsns_og02c10.so` | sensor 编译产物 |
| tuning bin | `/opt/etc/OG02C10_sdr_t3dnr.bin`（另有 AI bin） | sensor 编译产物 |
| SKEL 模型 | `/opt/etc/skelModels/{1024x576,512x288}/{full,part}` | rootfs |
| 场景 ini | `/opt/etc/cfg_<scene>_*.ini` | tmp 安装脚本 |
| 程序 | `/opt/bin/flex_vision` | `make install` |

> 资产清单应随板子/rootfs 变化更新；生成阶段选模型/驱动/bin 时先查这张表。

---

## K. 生成阶段检查映射（哪条约束由谁守）

| 约束 | 当前由谁检查 | 状态 |
|---|---|---|
| PC-01 单 cam 多 pipe | `validate_input.py`（ERROR） | ✅ 已实现 |
| PC-21 两级 FRC | 尚未自动检查 | TODO：plan.layout + `check_plan.py` |
| PC-22 VGP 大尺寸 | 尚未自动检查 | TODO：plan.layout + `check_plan.py` |
| PC-32 JPEG 单帧缓冲 | `check_plan.py`（FAIL） | ✅ 已实现 |
| PC-40 模型资产 | `validate_input.py`（WARN，内置已知尺寸表） | ✅ 已实现 |
| PC-50 IVES 32 对齐 | `validate_input.py`（ERROR） | ✅ 已实现 |
| PC-70 低速取帧重试 | 配方 | 已写入实现，建议补进 `recipes/jpeg_manual.md` |
| PC-23 用户 tap out-of-place | `check_plan.py` §10（部分） | 已覆盖，仍需人工确认 |
| PC-108 JENC link 不支持 | 待实现 | TODO：`check_plan.py` FAIL |
| PC-109 JPEG 通道必须 UNLINK | 待实现 | TODO：`check_plan.py` WARN |
| PC-110 JPEG SrcFps=实际送帧率 | 待实现 | TODO：`check_plan.py` WARN |
| PC-111 `AX_UNLINK_MODE` 误用 | 待实现 | TODO：`verify_change.sh` FAIL |
| PC-112 TDP 不缩放 | 待实现 | TODO：`check_plan.py` FAIL |
| PC-113 RGN 画布宽度 | 待实现 | TODO：FAIL |
| PC-115 同通道单消费者 | 待实现 | TODO：FAIL |

---

## L. 新条目模板

```markdown
### PC-XX 一句话结论
- 状态：verified | conditional | unsupported | unverified
- 证据：YYYY-MM-DD / 板子 / 场景 / 错误码或现象
- 生成规则：生成阶段应该怎么做（拓扑/参数/代码位置）
- 静态检查：哪个脚本、什么条件、FAIL 还是 WARN（没有就写 TODO）
- 关联：invariants I-xx / pitfalls P-xx / verified-paths 行
```
