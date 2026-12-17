# verified-paths — 本工程的路径级运行证据

> 目的：把「头文件里有 API」和「本工程跑出过结果」分开。
> `references/capability-matrix.md` 回答「有没有封装」，本文件回答「这条路跑不跑得通」。
> 生成 plan 时，**主链路必须是 `verified`**；`unverified` 只能作为候选，并且必须同时给出
> `verified` 的降级方案；`unsupported` 不得出现在主链路。
>
> **平台范围**：本表的实测证据默认来自 **AX650 V3.16**（实测板 / single5 / grid6）。
> AX615/AX637 的同一路径若未在其 `platform-constraints.<chip>.md` 中列为 verified，
> 一律按 `unverified` 处理；不要因为本表写了 verified 就在其他平台直接照抄。

证据等级：

| 等级 | 含义 |
|---|---|
| `verified` | 本工程某个场景 + 某块板实测出过目标结果（附场景/板/现象） |
| `unverified` | 只有头文件、内核代码或 SDK sample 支撑，本工程没跑过 |
| `unsupported` | 本工程实测失败，或有未解决的阻塞 |

## 1. 数据通路

| 路径 | 平台 | 等级 | 证据 |
|---|---|---|---|
| VIN → IVPS（link） | all | verified | front_ppl / grid6，实测板 |
| IVPS → VENC H.264/H.265（link） | all | verified | front_ppl 8 摄主码流、single5 chn2/chn3 |
| IVPS 非 link tap → `sdk_hal_ivps_getFrame` → SKEL | all | verified | front_ppl、single5 chn1（12fps，473+ 帧） |
| IVPS 非 link tap → GetFrame → `sdk_hal_venc_sendFrame` | all | verified | grid6、single5 chn4（400x300@30） |
| IVPS → VENC **JPEG 通道（link，PT_JPEG）** | ax650 | **unsupported** | single5：建链成功（`/proc/ax_proc/link_table` 有 `(IVPS 0 0) -> (VENC 0 5)`），但 `/proc/ax_proc/jenc` 的 `frmSize/PTS/SeqNum` 恒 0，永不出码流 |
| IVPS TDP（`bFbcCompress=TRUE`）→ H26x link | all | verified | front_ppl 主码流 |
| IVPS TDP（FBC）→ JENC link | ax650 | **unsupported** | 同 JPEG link，无码流 |
| TDP + FRC 30→1（不接 JENC） | ax650 | **unverified** | single5 一度尝试，未单独求证；最终改用 VPP |
| `AX_VENC_JpegEncodeOneFrame`（用户态取帧） | all | verified | front_ppl 手动抓拍、single5 定时 + 手动（121~137KB/张） |
| VIN DEV/chn 级 crop | ax650 | **unsupported** | grid6：`AX_VIN_CreateDev` 返回 `0x80110114`；chn 小于 pipe 时 0 帧 |
| AVS 拼接 | ax650 | **unsupported** | `AX_AVS_StartGrp` 返回 `0x80160229` |

## 2. 叠加与叠加位置

| 路径 | 平台 | 等级 | 证据 |
|---|---|---|---|
| RGN OSD/矩形 挂 filter1(VGP) + link H26x | ax650 | verified | front_ppl 时间戳、single5 chn2/chn3 |
| RGN OSD/矩形 挂 filter1 + 用户态取帧（**out-of-place**） | ax650 | verified | single5 chn1（手动抓拍带 OSD） |
| 同一路径 **in-place** | all | **unsupported** | single5 chn0：JPEG 抓拍图的 OSD 变成破碎白块；改 out-of-place 后正常 |
| RGN MOSAIC 只影响目标通道 | ax650 | **unsupported** | single5：chn0 的马赛克会出现在 chn1 的抓拍帧；改 filter0/filter1、in-place/out-of-place、VGP/VPP 均无效；link 到 VENC 的主/辅流不受影响 |

## 3. 编码与输出

| 路径 | 平台 | 等级 | 证据 |
|---|---|---|---|
| VENC H.265 VBR / CBR / AVBR / CVBR | all | verified | front_ppl Appendix-1 配置、single5 VBR |
| VENC GOP = 2×fps（HAL 固定） | all | verified | single5 `/proc/ax_proc/venc` GOP=60 |
| RTSP（com_rtsp，8554） | all | verified | 全部场景 |
| UVC gadget | all | unverified | 部分 Type-C 口枚举异常，非默认输出 |
| 音频 AI→AENC→RTSP | all | unverified | 代码就绪，长期稳定性未复测 |

## 4. 分析与外设

| 路径 | 平台 | 等级 | 证据 |
|---|---|---|---|
| SKEL（HVCFP，模型 `<root>/<W>x<H>/full`） | all | verified | front_ppl、single5（库内缩放到 1024x576） |
| SKEL 检测框 RGN（每通道一个句柄） | ax650 | unverified | 逻辑已接，single5 现场无目标，框未目视 |
| IVES MD（窗口 32 对齐，帧 ≥ 窗口） | all | verified | single5：400x300 tap + 384x288 窗口 |
| IVES 640x352 窗口 | all | verified | 基线 8 摄 |
| IMU（SCS3302 / BMI088） | all | verified | 其它场景实测，本工程 memory 有记录 |
| 双目 depth | ax650 | verified | front_ppl 5 摄 stereo |

## 5. 使用方式

1. 写 plan 时，为每条 link 标注 `evidence`（取自本表）。
2. `unsupported` 出现在主链路 → 直接改方案，不要指望上板能过。
3. `unverified` 出现在主链路 → 必须：
   - 在 `ppl_design.md` 的 `verification.first_experiment` 写明最小验证方法；
   - 在 `risk` 里写明 `verified` 的降级路径；
   - 上板第一轮**只跑这条最小验证**，不要同时铺开其它功能。
4. 发现新结论时更新本表，并同步 `pitfalls.md`。
