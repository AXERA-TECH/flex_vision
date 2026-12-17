# integration-seams — 新场景改造的接入点

> 适用前提：`src/media_<name>/` 已从 `media_front_ppl` 复制完成，需要把新功能接入 Pipeline。
> 字段与函数的真实位置见 `references/repo-map.md`（自动生成）。

## 0. 先读 plan，再找接缝

- 先执行 `python3 scripts/compile_plan.py input/<scene>.yaml`，按 `plan.md` 的
  `code_delta` 逐项改；不要凭感觉在 1 万多行基线里找位置。
- 每改完一项就跑 `python3 scripts/check_plan.py --plan out/<scene>/plan.json`；
  `verify_change.sh` 也会在末尾调用它。
- `references/link-matrix.md` 是连接的唯一事实源；`references/invariants.md`
  是硬约束清单；`references/feature-inventory.md` 说明哪些能力真的有实现。
- 遇到只在 L3 才能解决的问题，按 `references/layer-rules.md` 的“只读层例外”登记回灌。

## 0.1 决策顺序

1. 能在 ini 里改值 → `apply_params.py`（只改已有键）。
2. 能通过已有 `sdk_hal_*` 组合 → 在 `media_cfg/flow/thread/cmd` 内改。
3. 需要新底层路径 → 轻量代码写进场景的 6 个固定文件；成体系的 L3 补充写成
   `sdk_hal_add_*.c`（见第 5 节）。
4. 必须改 L3/L4 → 受控回灌，不要静默修改。

## 0.2 先确定“不要做什么”

- 不要修改 `src/sdk_hal/` 或 `src/common/`；现有 `data/ini/*/*.ini` 只读。
- 每个场景生成新的 ini；不要添加解析器不识别的键。ini 无法表达的参数，硬编码为
  `media_cfg.h` 常量，并登记到契约的 `unsupported_params`。
- 不要引用其他 `media_*` 目录的头文件或符号。

## 1. 配置层（`media_cfg.h` / `media_cfg.c`）与 INI

1. **生成新 ini**：把最接近的现有 ini 复制为
   `data/skills/tmp/ppl-create/<scene>/cfg_<scene>_<sensor>_<topology>.ini`，
   只调整**已有键**的值。`data/ini/` 完全只读，不新增也不修改。
2. 若所需参数在 ini 中没有对应的键：硬编码为 `media_cfg.h` 常量（`MEDIA_<FEATURE>_*`），
   并登记到契约的 `unsupported_params`。**不要把解析器不识别的键塞进 ini**。
3. 在 `media_cfg.h` 中新增本功能的常量/宏以及（如有必要）setup 参数结构体。
4. 在 `MEDIA_CFG_S` 中新增 setup 参数指针。
5. 在 `media_cfg.c` 中新增 `media_cfg_<feature>_init()`，并在 `media_cfg_init()` 的适当位置调用。
6. 在 `media_cfg_deinit()` 中按**相反顺序**释放；释放后立即把指针置为 `NULL`。
7. 若使用 VB 池：按**不同几何**追加池条目，并说明块数的依据（见 P-02/P-03）。
8. 若使用 IVPS 通道：把通道追加到通道配置表，`u32DstFps` 与上游实际帧率一致（P-07）。

## 2. 运行层（`media_flow.h` / `media_flow.c`）

1. 把句柄/线程上下文加入 `MEDIA_CONTEXT_S`。
2. 按现有顺序插入 `media_flow_setup()`：
   `base → public VB → downstream modules (VENC/SKEL/IVES/audio) → IVPS/RGN/merge → output backend
   → IMU → threads → CMD → SKEL-RGN binding → Sensor → Sync → Link → NT`
3. 依赖 IVPS 帧的新模块，必须在 `sdk_hal_ivps_setup()` 之后创建。
4. 任何链路关系都只能在两端都存在之后再建立（Step 12.1）。
5. 在 `media_flow_teardown()` 中：**先停线程，再停 CMD，再拆链路，再拆模块，最后拆公共池/base**。
6. 失败路径依赖“句柄非 NULL 即有效”的约定，因此创建失败时必须显式置为 `NULL`。

## 3. 线程层（`media_thread_base.c` 或独立的 `media_<feature>.c`）

1. 把线程上下文放入 `MEDIA_CONTEXT_S`。
2. `start()` 创建线程；`stop()` 置 `bRunning=0` 并调用 `join`；两个接口成对。
3. 循环必须限速：`usleep(1e6 / fps)`（P-13）。
4. 把队列满/取帧超时视为 "backpressure": 限制打印频率，不要计为硬失败（P-12/P-26）。
5. 线程仍在使用的句柄，不要在线程退出前释放。

## 4. 命令与可观测性（`media_cmd.c` / `media_cmd.h`）

1. `status` 必须按 `cam-dev-pipe-chn-ivpsgrp-ivpschn-downstream` 展示新链路。
2. 在 `media_cmd_process()` 的分支中新增命令，并提供 `help` 文本。
3. 日志使用 `APP_LOG/APP_LOG_ERR/APP_LOG_WAR`；保留 SDK 原始错误码。

## 5. 底层能力（固定文件或 `sdk_hal_add_*.c`，仅 T2/T3）

> `Makefile.dynamic` 用 `media_$(PPL_SCENARIO)/sdk_hal_add_*.c` wildcard 收集场景内 L3 补充文件；
> 其它新增 `.c` 不会被编译，修改 Makefile 仍属构建层违规（I-23）。HAL 封装的具体位置：
> 线程/取流 → `media_thread_base.c`；资源/配置/初始化顺序 → `media_cfg.c`；
> 命令入口 → `media_cmd.c`；成体系的底层模块 → `sdk_hal_add_<module>.c` + 对应 `.h`。

1. 先读参考 sample，记录实际的 SDK 调用时序。
2. 按项目既有风格提供不透明句柄 + `setup/run/release/teardown`。
3. 只操作自己创建的资源；复用 sdk_hal 资源必须走其公开接口。
4. 在契约中声明资源编号范围，并在启动时校验不重叠。
5. 错误码原样返回；不要吞掉 `AX_ERR_*`。
6. 在头文件注释中说明：资源归属、并发约束、错误码语义和回滚行为。

## 6. 构建（`Makefile` / `Makefile.dynamic` 只读）

1. 6 个固定文件（`media_cfg/flow/thread_base/imu/cmd/stereo`）由 `PPL_SCENARIO` 自动选择；**其文件名不得更改**。
2. **不得修改构建文件**：不加 `SRCS`、不加 `CLIB`、不改 `INSTALL_ETC`、不加 target。
   场景内新增的 `.c` 只有 `sdk_hal_add_*.c` 会被 wildcard 收集；其它新代码放进固定文件。
3. 场景 ini 的安装用 `data/skills/tmp/ppl-create/<scene>/install_scene_ini.sh`
   （模板 `templates/install_scene_ini.sh.tmpl`），在 `make install` 之后单独执行。
4. 需要新增链接库时走 `layer-rules.md` 的受控回灌，由维护者单独改构建文件。
5. 切换场景必须执行 `make clean`（P-01）。

## 6.1 裁剪后的静态复查（生成阶段就能做，不用上板）

从基线复制后，**每一个被删改的结构都要反查所有读它的地方**。以下六条都是实测踩过的：

| 改了什么 | 必须同步检查 | 后果 |
|---|---|---|
| 缩小了 IVPS/VENC 表长 | 所有 `for (... < MEDIA_IVPS_CHN_NUM/MEDIA_VENC_CHN_NUM ...)`、NT 配置遍历 | 越界读 → setup 返回 `0x80000001`（P-42） |
| 禁用了某类编码通道 | `media_flow.c` 里以该类型为条件的线程启动 | 线程永不启动且无日志（P-46） |
| 新增了 `MEIDA_IVPS_CHN_FUNC_*` | `media_cmd.c` 的 `pszDown` 映射 | `status` 显示 `UNKNOWN`（P-47） |
| 通道改为用户态取帧 | 该通道 filter1 的 `bInplace` 必须是 `AX_FALSE` | 抓拍/推理帧的 OSD 破碎（P-44） |
| 删除某个模块 | 该模块配置指针的解引用是否有 NULL 守卫 | 开机 SIGSEGV（I-22 / P-40） |
| 新增 link | 在 `references/verified-paths.md` 查证据等级 | 主链路用了 `unsupported` 路径（P-43） |

`check_plan.py` §9–§12 与 `preflight.py` A/E 已覆盖其中大部分；每改完一个固定文件就跑一次，
不要等全部写完再跑。

## 7. 收尾检查

- [ ] `python3 scripts/compile_plan.py` 已生成 `plan.json`
- [ ] `python3 scripts/check_plan.py --plan out/<scene>/plan.json` 无 FAIL
- [ ] `scripts/verify_change.sh <name>` 全部通过（内部会跑 check_plan）
- [ ] 生成前/生成后裁剪报告已给用户，`pre_decisions` / `post_decisions` 已记录
- [ ] 有板时 `scripts/board_probe.sh <ip> --scene <name>` 采集 VIN/IVPS/VENC/SKEL/RTSP
- [ ] `scripts/sync_baseline.sh <name>` 已生成差异列表
- [ ] `ppl_design.md` 中的 `ini_plan` / `unsupported_params` / `pruning` 与代码及新 ini 一致
- [ ] `ppl_agent_adapt.md` 包含“模块化改进建议”和回灌清单
- [ ] 基线 `media_front_ppl` 仍可编译并可启动
