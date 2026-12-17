# invariants — 生成代码前必须满足的硬约束

> 这些数字/条件不是"建议"，而是代码或实测强制的。`validate_input.py` 和
> `compile_plan.py` 会尽量自动检查；`check_plan.py` 会在交付前复核。
> 每条都给出可复核的证据位置。

| ID | 平台 | 状态 | 约束 | 证据 | 检查点 |
|---|---|---|---|---|---|
| I-01 | all | verified | 每个 IVPS group 的输出通道号必须是 **0..N-1 连续**；N ≤ 5 | `media_cfg.c:599`（行号=chn）；`ax_ivps_type.h:98` `AX_IVPS_MAX_OUTCHN_NUM=5` | validate：`check_ivps_layout` |
| I-02 | all | verified | IVPS filter 行索引 = chn+1；stage 最多 2 级 | `sdk_hal_ivps.h` 结构注释；`media_cfg.c:599` | validate / plan |
| I-03 | all | verified | VENC 组号 = chn/2；同一组不能同时有 H26x 和 JPEG；JPEG 从 `2N+3` 起；总数 ≤ 27 | `media_cfg.h:109-110` | validate：`check_venc_layout` |
| I-04 | all | verified | RTSP 通道数 ≤ 16 | `com_rtsp_lib/rtsp/rtsp_server.h:19` | validate |
| I-05 | ax650 | verified | VIN crop 宽度必须 **16 对齐**；1944 宽实测花屏；crop 不能大于 sensor 输出 | `input/example/user_flow1.yaml` notes[1] | validate：`check_sizes` |
| I-06 | all | verified | VIN chn stride：FBC 256 / 非 FBC 128（`sdk_hal_sensor.c:620-627`）；IVPS 输出：FBC 256 / 非 FBC 16（`sdk_hal_ivps.c`） | `sdk_hal_ivps.c:284-286` | plan / code |
| I-07 | all | verified | 同一目的端只能有一个 link 上游；VENC 不能同时 link + sendframe | `ax_sys_api.h` link 语义；`check_plan` | validate |
| I-08 | ax650 | conditional | VIN→VENC 直连只有在 **chn0 + FBC LOSSY4 + stride 256 + 尺寸一致** 时可用 | `references/link-matrix.md`；P-31 | validate 警告 / plan 前置条件 |
| I-09 | all | verified | VIN/IVPS 非 link tap 的 `nOutFifoDepth >= 1`；link 通道为 0 | P-23 | plan / code |
| I-10 | all | verified | 软件取帧/合成线程必须按帧周期限速 `usleep(1e6/fps)` | P-13 | code review |
| I-11 | ax650 | verified | 多摄同步：`sync_mode=2/3` 时所有 slave 的 `eMasterSlaveSel=3`；VIN 走 OFFLINE+MODE0+USER，并跳过 `AX_VIN_SetDevBindMipi` | P-24/P-25；`com_cfg_parse.h` 注释 | ini/plan |
| I-12 | all | verified | IVPS grp 的 `u32SrcFps` 必须等于上游真实帧率；VENC `u32SrcFrameRate` 等于上游实际帧率 | P-07/P-08 | plan |
| I-13 | ax650 | verified | RGN/OSD 只能挂 IVPS；需要 overlay filter（filter1/VGP）；实测还需要 inplace + 物理地址 + flush | P-04/P-05/P-06/P-34 | validate 警告 / code |
| I-14 | ax650 | verified@V3.16 | 拼接画布必须用 **非 FBC**；FBC 画布送 VENC 会不出流或码率暴涨 | `references/evidence/aij_multi_cam_direct.md` | plan / code |
| I-15 | all | resolved@2026-12-10 | PIP 没有基线实现；`MEDIA_PIP_*` 预留结构体已删除，新场景必须按 `recipes/pip_alpha.md` 从零封装 | `feature-inventory.md`；PC-104 | facts |
| I-16 | ax650 | verified@V3.16 | 拼接前多路 PTS 同步容差是 **100us**；cadence 的 `slow(>50ms)` 是卡顿阈值，不是同步阈值；`MEDIA_GRIDDISP_PTS_JUMP_US=50ms` 是单路帧间跳变阈值 | `media_flow.h:64,78`；`media_thread_base.c:2258,2415` | code review |
| I-17 | all | verified | 切换 `PPL_SCENARIO` 必须 `make clean`（`OBJS` 用 `notdir`，同名目标会覆盖） | P-01；`Makefile.dynamic:95` | build |
| I-18 | all | verified | 新 ini 只能使用基线 ini 里已经存在的 key；未知 key 会被静默忽略 | `com_cfg_parse.c`；`layer-rules.md` | check_plan |
| I-19 | all | verified | 7 个固定文件必须存在：`media_cfg/flow/thread_base/imu/cmd/tsync/stereo`；场景目录额外只允许 `sdk_hal_add_*.c`（Makefile 用 wildcard 收集，用于场景内 L3 补充），其余 `.c` 不得新增；所有源文件 basename 必须全局唯一（`OBJS` 用 `notdir` 扁平化） | `Makefile.dynamic:44-48,92-93`；`check_plan.py` §2；`verify_change.sh` §2 | check_plan |
| I-20 | all | verified | worktree 与事实快照必须同源：`project.json.project_root` 不匹配时门禁拒绝运行 | `scan_repo.sh` / `check_plan.py` | fingerprint |
| I-21 | all | verified | 线程上下文中的句柄若在对应线程启动**之后**才创建，必须存指针（`HANDLE *phXxx = &ctx->hXxx`）并在每轮循环解引用；不得存值 | `media_flow.h` `MEDIA_SKEL_CHN_THREAD_S.phSensor`；`check_plan.py` §8；P-41 | check_plan §8 |
| I-22 | all | verified | 从数据流中删除某模块后，必须同时删除所有复用函数对该模块配置字段的非空前置检查与解引用 | `media_thread_base.c` `media_skel_ivps_getFrameStart`；`check_plan.py` §7；P-40 | check_plan §7 |
| I-23 | all | verified | `Makefile` / `Makefile.dynamic` 对场景只读：`SRCS` / `CLIB` / `INSTALL_ETC` / target 都不得改；唯一已放开的构建规则是 **`media_$(PPL_SCENARIO)/sdk_hal_add_*.c` wildcard**（已固化在 Makefile.dynamic）。新 ini 由 `data/skills/tmp/ppl-create/<scene>/install_scene_ini.sh` 安装 | `Makefile.dynamic:44-48,154-156`；`templates/install_scene_ini.sh.tmpl` | readonly 指纹 / verify_change §2 |

## 使用方式

1. 写 `ppl_design.md` 前先逐条核对；不能确认的写 `UNKNOWN`，不要猜。
2. `unsupported_params` 必须覆盖所有无法用 ini 表达、只能硬编码的约束。
3. 交付报告里引用本表的 ID；出现新约束时先补本表，再改代码。
4. **平台列**：`all` 为三平台通用硬约束；`ax650` 只在 AX650 检查，其他平台只 WARN。具体阈值不得写进通用脚本，必须读 `platforms/<chip>/profile.json` 的 `constraints`。
