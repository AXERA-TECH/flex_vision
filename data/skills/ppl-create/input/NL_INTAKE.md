# 自然语言需求采集（默认入口）

> 客户不需要填 YAML，也不需要知道 `grp/chn`、`recipe`、`link mode`。
> **流程：客户自由描述原始需求 → Agent 解析并复述 → 只对缺口提问 → 生成卡 → 确认。**

## 1. 原始需求（第一步，必做）

启动后先请客户**完整说一遍需求**，不要打断、不要给选项。提示客户尽量覆盖：

| 维度 | 需要说清的内容 |
|---|---|
| 功能目标 | 板子要做什么 |
| 数据源 | sensor 型号、路数、分辨率、帧率 |
| **链路结构** | 每个 cam 出几个 VIN chn；主/子 chn 各接到哪；是否过 IVPS；硬件 link 还是用户态取帧 |
| 画面处理 | 裁剪、缩放、分流、拼接、AI 推理、抓拍、画中画、e-zoom |
| 输出 | RTSP / UVC / 文件 / 显示，路数与几何 |
| 约束 | 同步方式、帧率、带宽/内存、能否上板、**若上板必须给出可用板子 IP**、只读层限制 |
| 验收 | 怎么算成功 |

推荐提示语：

> 请先完整描述需求，尽量说明：功能目标、几路什么 sensor、每个 cam 出几个 VIN 通道以及主/子通道
> 的链路、要做哪些画面处理、输出几路到哪里、同步/帧率等约束、以及验收标准。

客户描述不完整也没关系，先收全，再进入第 2 步解析。

## 2. Agent 解析与复述

收到描述后，**先输出解析，不要立刻给选项**：

1. 结构化清单：目标 / 数据源 / 链路 / 处理 / 输出 / 约束 / 验收；
2. 拓扑草图（VIN chn → 处理 → VENC/输出）；
3. 缺口列表（生成卡必须知道、但用户还没说的项）。

示例（客户原始描述：8 路 60fps，每 cam 两个 VIN chn，主 chn 直连编码，子 chn 缩放后送 SKEL）：

```text
【解析】
- 数据源：8 × OG02C10，1600x1200@60，PWM 同步（待确认）
- 链路：pipeN 出 chn0 / chn1
    chn0 -> VENC N（link，源分辨率）
    chn1 -> 用户态取帧 -> SKEL（库内缩放）
- 处理：NPU 推理；无拼接 / 抓拍 / 画中画
- 输出：RTSP 8 路（编码格式与码率待确认）
- 验收：VIN/VENC 计数、SKEL 回调、RTSP 可拉流

【缺口】
1. 编码格式与码率
2. SKEL 模型目录与推理帧率
3. 检测结果是否画框 / 上报
4. 主码流帧率验收口径
```

## 3. 缺口确认（只问缺的）

- 只问缺口列表里的项，每轮只问尚未确认的；
- 能用枚举/二选一的才用选项，**选项不得替代开放式描述**；
- 用户改口时只改对应项，重新输出解析，不重写整张卡；
- 缺口清零后，用 3~8 行复述关键参数，客户确认后才生成 `input/<scene>.yaml`。

常见缺口与对应字段：

| 缺口 | 示例回答 | 落到卡里的字段 |
|---|---|---|
| 功能目标 | “8 路各自编码 + SKEL 推理” | `goal`、`features[].recipe` |
| sensor 型号/路数 | “8 路 OG02C10” | `sensors.cameras[]` |
| 链路结构 | “每 cam 2 个 VIN chn，chn0 直连 VENC，chn1 送 SKEL” | `vin`、`links` |
| 输出 | “RTSP 8 路，1600x1200@60” | `outputs`、`constraints.fps` |
| 约束 | “PWM 同步，能上板” | `sensors.overrides`、`constraints` |
| 验收 | “VLC 能拉 8 路，不花屏” | `accept` |
| 上板 | “能上板，x.x.x.x” | `constraints.board_verify` + **板子 IP（必须当场给出）** |
| 明确不需要 | “不要音频/IMU/双目/UVC/抓拍” | 生成前裁剪决策 |

## 4. 生成意图卡

客户确认解析后，Agent 生成 `input/<scene>.yaml`（字段参考 `input/intent_template.yaml`），
再用 3~8 行复述一次，确认后进入 `validate_input.py` / `compile_plan.py`。

简单示例（8 路各自编码，无额外处理）：

```yaml
scene: pow_test
platform: AX650_emmc
ppl_type: video
baseline: media_front_ppl
sensors:
  skill: sensor-adapt
  board: AX650_emmc
  cameras:
    - {model: og02c10, count: 8}
  overrides: {sync: pwm35, sync_fps: 30}
  resolved: {}
goal: "8 路 OG02C10 各自编码，不拼接，RTSP 输出"
features:
  - {id: main, recipe: scale_ivps, params: {size: 1600x1200, fps: 30}}
outputs:
  - {kind: rtsp, source: main, path: axstream0}
constraints: {fps: 30, board_verify: true}
accept: ["8 路 RTSP 可同时拉流，1600x1200 30fps，无花屏"]
```

## 5. 两种生成方式

### 5.1 对话式（推荐）

Agent 按第 1~4 步采集，直接写 `input/<scene>.yaml`。  
客户只回答自然语言，不接触 YAML。

### 5.2 命令行向导

客户或 Agent 在终端运行：

```bash
python3 data/skills/ppl-create/scripts/new_intent.py
```

向导会列出可用 sensor/平台，逐项提问，生成并立即校验：

```text
[OK] 已生成：.../input/<scene>.yaml
[OK] validation passed
下一步：对 Agent 说：“按 .../input/<scene>.yaml 生成场景”
```

非交互模式（自动化/测试）：

```bash
python3 data/skills/ppl-create/scripts/new_intent.py --non-interactive \
    --scene pow_test --model og02c10 --count 8 \
    --goal "8 路各自编码，不拼接" \
    --recipe scale_ivps --size 1600x1200 --fps 30 --output rtsp \
    --out input/<scene>.yaml
```

## 6. 裁剪决策（生成前 + 生成后）

新场景从 `media_front_ppl` 复制，会带上一堆本场景不需要的功能。**裁不裁由用户决定**，分两次问：

### 6.1 生成前（复制场景之前）

```bash
python3 data/skills/ppl-create/scripts/prune_report.py \
        --stage pre --plan data/skills/ppl-create/out/<scene>/plan.json
```

报告列出 SKEL、IVES、RGN/OSD、多路拼接/宫格、手动抓拍、UVC、音频、IMU、双目、VIN 监视、NT，
标“必需 / 可裁剪”。Agent 逐项问用户 `keep` 还是 `prune`，结果写进
`ppl_design.md` 的 `pruning.pre_decisions`。

### 6.2 生成后（代码能编译之后）

```bash
python3 data/skills/ppl-create/scripts/prune_report.py \
        --stage post --scene <scene>
```

扫描实际残留，列出命中文件和行数。Agent 再次逐项问用户，结果写进
`ppl_design.md` 的 `pruning.post_decisions`。

### 6.3 规则

- **只删除用户明确说 prune 的项**；用户没表态的保留，并在报告里写“未决策，保留”。
- 删除后重新跑 `check_plan.py`、`verify_change.sh` 和编译。
- 不要因为“看起来没用”就自动删代码。

## 7. 执行模式选择（yaml 生成并校验通过后立即问）

`input/<scene>.yaml` 生成并通过 `validate_input.py` 后，**立即**问用户：

> “接下来走**单步确认模式**还是**连贯模式**？”

先确定模式，再进入第 8 节的确认循环；`confirm_intent.py` 与 `compile_plan.py`
之间不允许连续执行，模式未确定前不要开始生成计划或改代码。

| 模式 | 行为 |
|---|---|
| **单步确认模式** | 每完成一步就停下，把成果物给用户检查，确认后再下一步。约 4~6 步，风险低、准确性高，但需要人工间断性干预。 |
| **连贯模式** | 卡确认后直接告诉用户接下来需要确认的事项，然后连续执行；只在决策点停。 |

单步确认的检查点：

1. `plan.md` / `plan.json`；
2. 生成前裁剪报告 + keep/prune 决策；
3. 场景代码 + ini + 首次 `clean all` 编译；
4. 生成后裁剪报告 + keep/prune 决策；
5. 上板闭环结果（如果上板）；
6. `ppl_agent_adapt.md` 交付报告。

连贯模式在卡确认后一次性说清：

- 是否裁剪不相关功能代码（生成前 + 生成后）；
- 是否上板闭环测试；
- 期望结果（VIN dev/pipe/chn、IVPS chn、VENC/JENC、SKEL、RTSP）。

### 上板闭环问题

上板 IP 属于需求：需求问答阶段一旦确认要上板，就在**那一轮**把 IP 拿到，
不要留到执行阶段再问。这里只确认验收项；IP 已在需求阶段给出时直接复用，不要重复问。

> “验收项是否按默认：VIN dev/pipe/chn 计数、IVPS chn 计数、VENC/JENC 计数、SKEL 回调、RTSP？”
>
> （IP 已在需求阶段拿到；只有异常缺失时才补问。）

采集用：

```bash
bash data/skills/ppl-create/scripts/board_probe.sh <ip> \
     --scene <scene> --tag after_start
```

失败就按 `references/board-test.md` 闭环修，直到通过或 blocked。

## 8. 确认循环（强制）

生成或修改 YAML 后，**不要直接生成 plan**。流程是：

```text
Agent 生成/修改 input/<scene>.yaml
   → Agent 复述关键参数
   → 用户确认？
        ├─ 有问题：用户指出 → Agent 只改对应字段 → validate → 再复述 → 再确认
        └─ 没问题：confirm_intent.py 写确认标记 → compile_plan.py 生成 plan
```

命令：

```bash
# 1) 校验
python3 data/skills/ppl-create/scripts/validate_input.py \
        data/skills/ppl-create/input/<scene>.yaml

# 2) 展示摘要并确认；确认后用 --yes 非交互写入标记
python3 data/skills/ppl-create/scripts/confirm_intent.py \
        data/skills/ppl-create/input/<scene>.yaml

# 3) 只有确认标记匹配时才生成 plan
python3 data/skills/ppl-create/scripts/compile_plan.py \
        data/skills/ppl-create/input/<scene>.yaml
```

行为约定：

- 没有 `<card>.confirmed` → `compile_plan.py` 打印 `[CONFIRM REQUIRED]`，不生成 plan；
- YAML 改过（归一化内容变化）→ 打印 `[CONFIRM STALE]`，必须重新确认；
- 用户说“不对”时，Agent **不要**改 plan/代码，先改 YAML；
- 只有用户明确说“确认/没问题/可以”时，才运行 `confirm_intent.py --yes`；
- 自动化/回归可以给 `compile_plan.py` 加 `--no-confirm`，但交付流程不要用。

## 9. 规则

1. **先收原始需求，再问缺口**；不要用选项替客户描述需求，也不要猜 sensor 型号、路数、输出路数。
2. 客户说“就按默认”时，用默认值，并明确告诉客户用了什么默认。
3. 生成卡后先用 3~8 行复述，客户确认后再 `validate_input.py` / `compile_plan.py`。
4. 客户提到“拼接”时先问清楚是 **平铺/宫格** 还是 **AVS 无缝拼接**：
   - 平铺/宫格 → `grid_compose`（verified）
   - AVS → `avs_stitch`（blocked，先说明风险）
5. 客户提到“抓拍”时先确认是 **按命令抓拍**（`jpeg_manual`，基线已有）还是 **外部触发/爆闪帧**（`flash_snap`，需要硬件触发）。
6. 客户提到“放大/变倍”时先确认是 **电子变倍**（`ezoom`）还是 **光学变倍/云台**（不在本 skill 范围）。
7. 生成卡只是中间产物；真正的编号、资源和 ini 由 `compile_plan.py` 决定。
