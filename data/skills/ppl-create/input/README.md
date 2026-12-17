# ppl-create 输入指南

只写“你想要什么”；编号、资源、ini 和代码增量由脚本推导。

> `input/` 根目录只放**模板与指南**；所有示例卡统一放在 `input/example/`。

## 推荐入口：客户先说需求，不填 YAML

客户不需要懂 `recipe`、`grp/chn`、`link mode`。默认流程是：

1. 客户用自然语言回答 6 个问题（见 `input/NL_INTAKE.md`）：
   目标、几路相机/型号、输出、画面处理、约束、验收；
2. Agent 生成 `input/<scene>.yaml`，用 3~5 句话复述；
3. 客户确认后，再跑 `validate_input.py` / `compile_plan.py`。

也可以让客户或 Agent 直接运行中文向导：

```bash
python3 data/skills/ppl-create/scripts/new_intent.py
```

向导会列出现有 sensor/平台，逐项提问，生成并立即校验。  
`input/intent_template.yaml` 是 **Agent 生成物** 的参考，不是让客户手工填的。

## 0. 三条使用路径

| 你想做什么 | 入口 | 命令 |
|---|---|---|
| 只改分辨率/码率/压缩/帧率 | 意图卡 + `apply_params.py` | `python3 scripts/apply_params.py --card ... --ini ... --out ...` |
| 改通道数/link/chn 连接 | 完整 YAML 卡 | `validate_input.py` → `compile_plan.py` |
| 加 crop/缩放/分流/抓拍/画中画/e-zoom/AVS | 意图卡 + `recipes/` | `compile_plan.py` 产出 `code_delta` |

## 1. 推荐流程

事实生成由 Agent 自动完成（解析工程根 → `factgen.sh` → 校验 `references/project.json`），
用户不需要手动执行。下面是 Agent 无法代劳或需要人工复现的步骤：

```bash
# 若需人工复现事实生成：
FLEX_VISION_ROOT=<flex_vision> bash data/skills/ppl-create/scripts/factgen.sh

# 注意：需求阶段一旦确认上板，必须在同一轮拿到可用板子 IP。

# 2) 生成卡（二选一）
#    a) 跟 Agent 说需求，由 Agent 生成 input/<scene>.yaml
#    b) 命令行向导：
python3 data/skills/ppl-create/scripts/new_intent.py

# 3) 校验 yaml
python3 data/skills/ppl-create/scripts/validate_input.py \
        data/skills/ppl-create/input/<scene>.yaml

# 3.1) 选择执行模式（yaml 生成并校验通过后立即问，早于 confirm_intent）
#   单步确认：plan / pre 裁剪 / 代码编译 / post 裁剪 / 上板 / 报告，每步停下给用户确认
#   连贯模式：先告知裁剪、上板、验收三项，然后连续执行，只在决策点停

# 3.5) 用户确认 yaml
python3 data/skills/ppl-create/scripts/confirm_intent.py \
        data/skills/ppl-create/input/<scene>.yaml

# 4) 生成计划
python3 data/skills/ppl-create/scripts/compile_plan.py \
        data/skills/ppl-create/input/<scene>.yaml

# 5) 生成前裁剪决策（复制场景之前）
python3 data/skills/ppl-create/scripts/prune_report.py \
        --stage pre --plan data/skills/ppl-create/out/<scene>/plan.json
```

> 没有确认标记时 `compile_plan.py` 会拒绝生成 plan；YAML 改过之后必须重新确认。
> 生成前 `prune_report.py` 会列出 stereo/IMU/IVES/拼接/抓拍/UVC/音频/RGN/NT 等
> “必需 / 可裁剪”项，由用户逐项决定 keep/prune；只删用户确认 prune 的项。

代码生成、能编译后，再做一次生成后决策：

```bash
python3 data/skills/ppl-create/scripts/prune_report.py \
        --stage post --scene <scene>
```

把用户选择写进 `ppl_design.md` 的 `pruning.pre_decisions` / `post_decisions`。
删除确认项后重新跑 `check_plan.py`、`verify_change.sh` 和编译。

上板闭环（可选，推荐）：

```bash
bash data/skills/ppl-create/scripts/board_probe.sh <ip> \
     --scene <scene> --tag after_start
```

默认检查 VIN dev/pipe/chn、IVPS chn、VENC/JENC 计数，以及 SKEL 回调和 RTSP。
失败按 `references/board-test.md` 修到通过或 blocked。

> `compile_plan.py` 对意图卡会提示“先展开拓扑”；这是有意的：
> 编号/连接由计划层确定，客户不手写。

校验/计划通过后，对 Agent 说：**“按 <scene>.yaml 生成场景”**。

生成代码后再跑：

```bash
python3 data/skills/ppl-create/scripts/check_plan.py \
        --plan data/skills/ppl-create/out/<scene>/plan.json
bash data/skills/ppl-create/scripts/verify_change.sh <scene>
```

## 2. 意图卡字段

| 段 | 必填 | 说明 |
|---|---|---|
| `scene` / `platform` | ★ | 生成 `src/media_<scene>/`；平台键如 `AX650_emmc` |
| `sensors.cameras` | ★ | 只写 `{model, count}`；混合 sensor 写多个条目 |
| `sensors.resolved` | | **不要手工填**；由 `sensor-adapt` 回填 |
| `features` | | 能力列表：`{id, recipe, params}`；recipe 查 `recipes/index.md` |
| `outputs` | ★ | `{kind: rtsp|uvc|file|vo, source, path}` |
| `constraints` | | 帧率、是否能上板、禁止项 |
| `accept` | | 可观测验收标准；`compile_plan` 会生成 `runtime_checks` |
| `vin` | | 完整卡才需要；可省略，由 Agent 展开 |
| `ivps` | | 不需要 IVPS 时整段删除 |
| `venc` | ★（完整卡） | `codec/size/fps/rc/bitrate` |
| `ai` | | `skel` / `ives` |
| `rgn` | | `target` 必须是 IVPS；OSD 需要 VGP/filter1 |
| `sw` | | 软件合成节点：`kind: grid|pip|send`、`canvas`、`overlay_rect` |
| `links` | ★（完整卡） | 连接唯一事实源；规则见 `references/link-matrix.md` |

## 3. 如何写 links

```yaml
links:
  - {from: vin0.0, to: ivps0, mode: link}             # VIN -> IVPS
  - {from: ivps0.0, to: venc0, mode: link}            # IVPS -> VENC
  - {from: ivps0.1, to: skel0, mode: frame}           # 用户态取帧
  - {from: ivps0.2, to: sw:pip, mode: frame}          # 软件合成输入
  - {from: sw:pip, to: venc0, mode: sendframe}        # 软件送帧（VENC UNLINK）
```

硬规则（校验器会检查）：

- 目的端只能有一个 link 上游；VENC 不能同时 link + sendframe。
- link 两端尺寸必须一致；帧率不能升高。
- `frame` 的目的端必须是非 link 通道；tap 的 depth ≥ 1。
- `sendframe` 的画布尺寸必须等于 VENC 尺寸，且画布必须非 FBC。
- **VIN→VENC 直连是条件能力**：只有 chn0 + FBC LOSSY4 + stride 256 + 尺寸一致
  才验证通过；否则用 `sw_sendframe`。详见 `references/link-matrix.md`。
- IVPS 每组 chn 必须 `0..N-1` 连续；VENC 组 = chn/2，H26x 与 JPEG 不同组。

## 4. 模板与示例

**模板与指南（留在 `input/`）**

| 文件 | 用途 |
|---|---|
| `intent_template.yaml` | Agent 生成意图卡的参考模板 |
| `ppl_des_template.md` | 旧版拓扑表模板（兼容；建议转 YAML） |
| `requirement.yaml` | 完整字段参考/模板（有占位符，不能直接通过校验） |
| `feature_request.md` | 自然语言需求填写模板 |
| `NL_INTAKE.md` | 自然语言问询基线（6 个问题） |
| `README.md` | 本文件 |

**示例（全部在 `input/example/`）**

| 文件 | 覆盖 |
|---|---|
| `example/t0_config.yaml` | T0 单摄 1600x1200 → IVPS 1280x720 → H.265 |
| `example/t1_fanout.yaml` | T1 一路 IVPS 三路分流（主/子码流 + SKEL） |
| `example/t2_pip.yaml` | T2 双摄画中画（AlphaBlend + UNLINK VENC） |
| `example/user_flow1.yaml` | 5×OG05B10 VIN DEV crop + 软件送帧（真实上板案例） |
| `example/8cam_dualchn_skel.yaml` | 8×OG02C10 双 VIN chn：直连编码 + SKEL 取帧 |
| `example/ansi_membw.yaml` | 内存带宽压测（FBC LOSSY4 + 1xM 拼接） |
| `example/ezoom.yaml` | e-zoom（tap 取帧 + CropResizeVpp + SendFrame） |
| `example/grid_native.yaml` | 源分辨率宫格拼接 + 直连编码混合 |
| `example/ipc5.yaml` | 单摄 IPC 5 路分流（定时 JPEG / SKEL / 手动抓拍） |
| `example/its_3pipe.yaml` | ITS 单摄三 pipe（视频 / 抓拍 / 爆闪帧） |
| `example/pip.yaml` | PIP 画中画（AlphaBlending + SendFrame） |
| `example/pow_test.yaml` | 8 路双 chn 帧率与直连编码压测 |
| `example/qizhen.yaml` | 5 路 VIN 居中裁剪 + 直连编码 + 可选宫格 |
| `example/vin_sw.yaml` | VIN→VENC 直通 + IVPS 软件送帧（条件路径验证） |
| `example/ppl_des_n9.md` | n9 场景的 ppl_des 示例 |
| `example/ppl_des_pip.md` | pip 场景的 ppl_des 示例 |

## 5. 常见错误

| 错误 | 处理 |
|---|---|
| `unknown top-level key` | 只用模板里的键；不要自创 |
| `IVPS group ... channels must be contiguous` | chn 必须 0..N-1；让 `compile_plan.py` 自动分配 |
| `VENC group ... mixes H26x and JPEG` | JPEG 从 `2*cameras+3` 起，或换组 |
| `crop width ... is not 16-aligned` | crop 宽改 16 的倍数（1944 会花屏） |
| `sendframe ... canvas ... does not match` | `sw.<name>.canvas` 必须等于 VENC 尺寸 |
| `VIN->VENC link ... only chn0 + FBC ... verified` | 改用 `sw_sendframe`，或满足全部前置条件 |
| `unknown ini key`（check_plan） | 该键基线不存在；改用已有键或走回灌申请 |
| `fact fingerprint ... mismatch` | 在正确的工程根重新跑 `factgen.sh` |

## 6. 语言边界

- 客户可以只说自然语言；Agent 负责把它写成意图卡/完整卡。
- `grp/chn`、VI 通道号、IVPS 上限、stride 对齐值不要手写，交给脚本。
- 一个需求命中多个 recipe 时，按 `compile_plan.py` 输出的顺序执行。
