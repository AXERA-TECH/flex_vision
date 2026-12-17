---
name: ppl-create
description: 在 AX615/AX650/AX637 flex_vision 工程中新增或改造 PPL 业务场景（src/media_<name>/）：把客户的定制需求编译成数据流、配置、代码增量、ini 与验收计划，并完成受控的复制/裁剪/改造/验证。当客户提出新增场景、改分辨率/码率/压缩、加通道或子码流、改 link/非link、VIN/IVPS 裁剪、缩放、多路分流、VIN→VENC 直通、手动抓拍、双摄画中画、e-zoom 电子变倍、ITS 爆闪帧、AVS 拼接，或要求“基于 flex_vision 改一版给客户”时使用本 skill。
---

# PPL 功能集成（AX615 / AX650 / AX637 / flex_vision）

本 skill 把“客户的一段定制需求”编译成 flex_vision 的一个新场景。核心不是让模型记住
所有规则，而是把工作分成四层，让每一层都可复核：

```text
意图卡（客户）  →  计划（脚本，确定性）  →  配方（代码增量）  →  一致性门（脚本）
intent.yaml        plan.json / plan.md      recipes/<id>.md       check_plan.py
```

工程根目录检测：本 skill 位于 `<flex_vision>/data/skills/<ppl-skill>/`（如 `ppl-create`），
`<flex_vision>` 在其上三级；也可装在全局 `~/.claude/skills/<ppl-skill>/`。
以下必须存在：`src/media_front_ppl/`、`Makefile.dynamic`、`data/ppl/media_front_ppl.md`。

> 本目录是中文版；英文版在 `data/skills/ppl-create/`。两份共享同一套工程事实，
> 但中文版包含计划编译、配方库和一致性门。

---

> **路径约定（临时产物）**：下文所有 `out/<scene>/...`（plan、prune 报告、板端日志）
> 实际生成在 `<skills>/tmp/ppl-create/<scene>/`，`<skills>` = `<flex_vision>/data/skills`。
> 需要换位置时设 `PPL_TMP_ROOT`。`tmp/` 可整体删除，不含任何正式文件；
> 正式内容是 `SKILL.md` / `scripts/` / `templates/` / `references/` / `recipes/` / `input/`。

## 0. 启动：确定平台与工程根 → 自动生成事实（Agent 执行）

**这些步骤由 Agent 完成，不要让用户自己敲 `factgen.sh` 或 `resolve.py`。**
用户只需给出需求和目标平台；只有在无法确定工程根/平台时，才问一次。

### 0.0 确定平台（强制，先于其他步骤）

本 skill 支持 `ax615` / `ax650` / `ax637`，三平台的构建键、产物路径、能力、sensor 布局和 INI 约定不同。
**不得沿用其他平台的 `p=AX...`、产物路径或能力假设。**

1. 平台来源优先级：用户本轮明确给出（`ax615`/`ax650`/`ax637`，或 `AX615_nand` 这类构建键）
   > 环境变量 `FV_PLATFORM` > 工程构建配置。
2. 解析（工程根先按 0.1 确定，再把 `<flex_vision>` 换成实际路径）：

   ```bash
   python3 <flex_vision>/data/skills/platforms/resolve.py --platform <p> --export
   # 或从构建键：--project AX615_nand
   ```

   得到 `PLATFORM` / `PROJECT` / `BUILD_CMD` / `BINARY` / `LIB_PATH` / `SMOKE_INI` 等变量。
3. 读 `data/skills/platforms/<platform>/rules.md`：后续构建、部署、能力开关、sensor 路径、
   INI 约定、验证判据以画像为准。
4. **无法确定平台时**：先执行 0.1/0.1b；若 `BUILD_READY=1` 且 `BUILD_PLATFORM` 非空，
   直接采用该平台（不再询问）。否则问一次（例如“目标平台是 AX615 / AX650 / AX637？”），
   不要默认 AX650，也不要从板子 IP 猜。
5. 本 SKILL.md 中标 `[AX650]` 的段落是 AX650 的参考实现；其他平台以画像为准。

### 0.1 解析 flex_vision 工程根

按以下优先级解析（与 `scripts/_common.sh` 的 `resolve_proj_root` 一致）：

| 优先级 | 来源 | 说明 |
|---|---|---|
| 1 | 本轮消息中给出的路径 | 可以是工程根，也可以是工程内 skill 目录 `<root>/data/skills/<ppl-skill>`（其上三级即根） |
| 2 | 当前工作目录 | 从 `$PWD` 向上查找 |
| 3 | skill 自身位置 | 工程内安装时由脚本自动推导 |

先用探测脚本得到确定结论（`$SKILL_DIR` 指本 skill 的绝对路径；shell 里没定义时直接写绝对路径）：

```bash
bash "$SKILL_DIR/scripts/probe_proj.sh"                  # 自动探测
bash "$SKILL_DIR/scripts/probe_proj.sh" "<用户给的路径>"   # 按用户给的路径探测
```

输出 `ROOT=<path>` 即成功；判定条件是该目录同时存在 `src/media_front_ppl/` 与 `Makefile.dynamic`。

**输出 `NOT_FOUND` 时必须先问用户，不要猜、不要在错误目录下生成事实。**
skill 装在全局位置（`~/.claude/skills/`）且 `$PWD` 不在工程内时，通常都会走到这一步。

一次问清：

> 请给出 flex_vision 工程根路径（需含 `src/media_front_ppl/` 和 `Makefile.dynamic`），
> 例如 `<sdk_root>/msp/sample/flex_vision`。

有 `AskUserQuestion` 就用它；没有就用上面这句文字提问。用户回答后回到 0.1 重新探测，
仍不满足就再问一次，**不要带着不确定的路径继续往下做**。

### 0.1b 构建状态门（先于 factgen，决定后续用哪个编译型号）

```bash
python3 "$SKILL_DIR/scripts/detect_build.py" --root "$ROOT" --platform "${PLATFORM:-}"
```

输出：`BUILD_READY` / `BUILD_PROJECT` / `BUILD_PLATFORM` / `BUILD_CANDIDATES` / `MSP_LIBS_READY`。
检测只读，读 `build/out/<key>/`（`images/`、`timestamp`、`*.axp/*.swu/*.img/*.zip`）；
多 trunk 共享源码时用 `FV_SDK_ROOT` 指向真正要用的 SDK 根。

| 状态 | 处理 |
|---|---|
| `BUILD_READY=1` | **不再询问编译型号**。后续 PPL 编译默认使用 `BUILD_PROJECT`（即 `make p=<BUILD_PROJECT>`）；若用户本轮没指定平台，`PLATFORM` 采用 `BUILD_PLATFORM`。`compile_plan.py` 不带 `--project` 即复用该构建。 |
| `BUILD_READY=0` | 只问一次，二选一：① 让用户从 `make plist`（或平台画像 `build.project_keys`）选择编译型号 → 后续 `compile_plan.py --project <key>`；② 用户选择**跳过编译** → `compile_plan.py --skip-build`。 |

规则：

1. **有完成构建时不得再提示选型号**；`BUILD_CANDIDATES` 多个时，优先平台画像的
   `default_project`，否则取最近修改的那个。
2. 用户选了一个**没有完成 `build/out`** 的型号时，plan 会标记 `project_built=false`，
   编译可能失败；报告必须写明，不得宣称编译通过。
3. 用户选择跳过时，plan 标记 `build.skipped=true`；生成的 PPL **只生成不编译**，
   在工程级编译完成前**无法执行编译**；交付报告的“编译结果”必须写
   “用户选择跳过编译（not compiled）”。
4. 检测结果由 factgen 写入 `references/project.json.build_state`；不要手改。

### 0.2 自动执行 factgen

拿到 `ROOT` 后由 Agent 直接执行：

```bash
FV_PLATFORM=<ax615|ax650|ax637> \
FV_SDK_ROOT=<该平台的 SDK 根；多 trunk 共享源码时必须给> \
FLEX_VISION_ROOT="$ROOT" bash "$SKILL_DIR/scripts/factgen.sh"
```

- 每次拉取新代码后、每次新会话开始时各跑一次；
- **平台必须显式给出**：三平台共享 `flex_vision` 源码时，事实快照会记录
  `project.json.build_surface.platform` 与 `sdk_version`；缺失或与 plan 不一致时
  `check_plan.py` 会 WARN，`--strict` 下 FAIL；
- `FV_SDK_ROOT` 用于多 trunk 场景（例如在 ax637 树里为 ax650 生成事实），
  否则 `sdk_version` 只能是 `unknown`；
- 同一会话内已成功生成、且期间没改过 `src/` 与 `data/ppl/`，不必重复跑；
- 只有只读层基线需要重建时才加 `--refresh-readonly`。

判定：末行必须是

```text
factgen summary: scan_repo=0 scan_capabilities=0 scan_features=0
```

任一非 0：报告 rc 与首个报错行，修好再继续；**不要带着空或过期的工程事实做计划**。

### 0.3 核对事实与工程一致

1. `references/project.json` 的 `project_root` 等于 `$ROOT`；
2. `references/project.json` 的 `git_rev` 与当前 HEAD 一致（拉码后未跑 factgen 的典型症状）；
3. `project.json.build_surface` 与当前仓库一致，并据此规划：
   - `scene_extra_sources=false`：场景 L3 代码只能写进 6 个固定文件（本 checkout 的
     `Makefile.dynamic` 没有 `sdk_hal_add_*.c` wildcard）；
   - `data_driven_paths=true`：新 ini 用 `[pathN]`，不要生成 `[Encode]`；
   - `links_ax_engine=false`：不得规划 `npu_infer`；
4. `repo-map.md`、`feature-inventory.md`、`link-matrix.md` 均非空。

不一致 → 回到 0.2 重跑；仍不一致按脚本给出的提示排查路径。

然后按顺序读：

1. **平台设计约束**（按平台选一份）：
   - AX650：`references/platform-constraints.ax650.md`（VIN 多 pipe、IVPS 引擎/FRC、VENC/JENC、SKEL 资产、IVES 窗口等）；
   - AX615：`references/platform-constraints.ax615.md`（low-memory link、32 位 uClibc、无 Stereo/SerDes/TCM；未实测项标 unknown）；
   - AX637：`references/platform-constraints.ax637.md`（4 摄 / 6 VIN / 8 VENC、无 SKEL/IVES/Stereo、无 H.265、无 tuning bin）；
   - 其他平台：`data/skills/platforms/<platform>/rules.md`。
   命中 `unsupported` 的路径**禁止进入主链路**，只能作为首轮最小实验并预写 fallback；
   `validate_input.py` / `check_plan.py` 会按平台画像拒绝越界通道和不支持的能力；
2. `references/project.json`：工程根、git rev、通道/链路/RTSP 上限；
3. `references/feature-inventory.md`：**哪些能力真的有实现**（declared-only 的不算）；
4. `references/link-matrix.md`：连接的前置条件与实测状态；
5. `references/invariants.md`：生成代码前必须满足的硬约束；
6. `references/pitfalls.md`：现象匹配时逐条查；
7. `data/ppl/media_front_ppl.md` 和 `references/repo-map.md`：真实接缝。

> 文档与代码冲突时以代码为准；引用路径前先 `rg` 复核。
> 不要凭记忆写 `grp/chn`、上限或 stride 对齐值——以 `project.json` / 代码为准。

---

## 1. 四类需求与对应机制

| 类 | 客户说法 | 机制 | 产出 | 典型 tier |
|---|---|---|---|---|
| **值** | 改分辨率、码率、压缩/非压缩、帧率 | `apply_params.py` + `invariants.md` | 新 ini + 硬编码宏 | T0 |
| **形** | 加通道、子码流、link/非link、chn 连接 | `validate_input.py` + `compile_plan.py` | `plan.json`（编号/资源/ini） | T1 |
| **算** | VIN/IVPS crop、缩放、多路分流、VIN→VENC 直通 | `recipes/` | `code_delta`（锚点级改动） | T1/T2 |
| **控** | 抓拍、e-zoom、画中画、ITS 爆闪、AVS | `recipes/` + `hal_add` + 控制面 | plan + PoC 清单 | T2/T3 |

判断规则：

1. **能只改 ini 的，走“值”**；`apply_params.py` 只改已有键，未知键直接拒绝。
2. **只改拓扑和编号的，走“形”**；先 `validate_input.py`，再 `compile_plan.py`。
3. **需要新处理步骤的，走“算”**；先查 `recipes/index.md`，不要从零发明。
4. **需要新 SDK 能力的，走“控”**；先看 `feature-inventory.md` 的 implemented/declared-only，
   再按 recipe 做 PoC；没有 recipe 的按第 7 节的“新能力协议”处理。

分级（决定确认强度）：

| Tier | 判据 | 用户确认 |
|---|---|---|
| T0 | 只改已有 ini/宏的值 | 不需要 |
| T1 | 用已有模块，改拓扑/通道/线程 | 不需要 |
| T2 | 头文件有、sdk_hal 未封装，或需要新场景路径 | **需要** |
| T3 | 多模块新组合，现有拓扑表达不了 | **需要** |
| T4 | 网络/存储/算法后处理等非媒体能力 | **需要** |

不确定时按高一级处理，并在契约里写明不确定性。

---

## 2. 硬性约束（违反即停）

完整清单见 `references/invariants.md`；下面是最容易踩的硬约束：

1. 新场景必须独立目录 `src/media_<name>/`；不得改回 `media_front_ppl`。
2. `src/sdk_hal/`、`src/common/` 只读；确需改动走 `references/layer-rules.md` 的
   “只读层例外/受控回灌”，不要静默违规。
3. `data/ini/*/*.ini` 完全只读；场景新 ini 生成到 `data/skills/tmp/ppl-create/<scene>/`，
   只使用基线已有的键（不再往 `data/ini/` 写新文件）。
   ini 表达不了的参数硬编码为 `MEDIA_<FEATURE>_*`，登记到 `unsupported_params`。
4. 6 个固定文件必须存在：`media_cfg/flow/thread_base/imu/cmd/stereo`（`.c/.h`）。
   **场景目录额外只允许 `sdk_hal_add_*.c/.h`**——`Makefile.dynamic` 已用
   `media_$(PPL_SCENARIO)/sdk_hal_add_*.c` wildcard 收集；其它 `.c` 不得新增。
   轻量 HAL 代码仍优先写进对应固定文件（线程/取流类 → `media_thread_base.c`，资源/配置类 → `media_cfg.c`）；
   需要成体系的 L3 补充（如 VIN 多 pipe）时用 `sdk_hal_add_<module>.c`。
   所有源文件 basename 必须全局唯一（`OBJS` 按 `notdir` 扁平化）。
5. 切换 `PPL_SCENARIO` 必须 `make clean`（P-01）。
6. IVPS 每 group 的 chn 必须 `0..N-1` 连续，N ≤ 5（I-01）；VENC 组 = chn/2，
   H26x 与 JPEG 不能同组（I-03）。
7. VIN crop 宽 16 对齐；FBC stride 256、非 FBC 16（I-05/I-06）。
8. 非 link tap 的 `nOutFifoDepth >= 1`；软件线程按帧周期限速（I-09/I-10）。
9. VIN→VENC 直连必须**显式**满足当前平台的 FBC 策略（I-08/P-31）：
   - chn0(MAIN) + FBC + 平台要求的 compress level + 平台 stride + 尺寸一致；
   - **不得使用 `SDK_HAL_COMPRESS_MODE_AUTO`**：它在 AX650/AX637 解析成 NONE/0，link 路径会 0fps/花屏；
   - 具体 mode/level/stride 读 `data/skills/platforms/<chip>/profile.json` 的
     `constraints.vin_to_venc_link`；`supported=unknown` 时按首轮实验处理并预写降级。
10. 没有板端证据就写“未验证”；不得把 `declared-only` 能力当成已实现。
11. **裁剪由用户两阶段决策**：生成前跑 `prune_report.py --stage pre`，生成后跑
    `--stage post`；只删除用户确认 `prune` 的项，未决策的保留并记录。
    不要因为“看起来没用”就自动删代码。
12. **构建文件只读**：`Makefile`、`Makefile.dynamic` 一律不得修改（`SRCS` / `CLIB` /
    `INSTALL_ETC` / 任何 target 也不行）。已固化的唯一例外是
    `media_$(PPL_SCENARIO)/sdk_hal_add_*.c` wildcard，场景直接按此命名新增文件即可编译。
13. **生成前必须核对当前平台的 `references/platform-constraints.<chip>.md`**：`unsupported` 的路径不得进入
    主链路；`conditional` 的条件必须写进 plan 的 risks 并在代码里校验。上板发现新约束时，
    先补该文件（带日期/板子/错误码），再改代码或 plan。
    - 场景 ini 的安装**不要**加进 `INSTALL_ETC`；在 `<flex_vision>/data/skills/tmp/ppl-create/<scene>/`
      生成临时安装脚本（模板 `templates/install_scene_ini.sh.tmpl`），在 `make install` 之后单独执行。
    - 确需新增链接库（`CLIB`）时按 `references/layer-rules.md` 的受控回灌流程申请，
      不要静默改 Makefile；能用已链接库实现的，优先复用。
14. **公共 VB 池预算必须推导，不得手写最小池**（P-48）：
    `blocks >= Σ_相机 Σ_chn(depth + 下游在途帧) + safety/相机`；
    下游在途帧（VENC input FIFO、SKEL 队列）从 `profile.constraints.vb_pool` 读取；
    平台模型为 `unknown` 时只 WARN，必须在合同里写清推导依据，不能凭空给数。
15. **规则表的平台列**：`references/pitfalls.md` / `invariants.md` / `link-matrix.md` 的条目
    按 `all | ax650 | ax615 | ax637` 标注；没有平台标注的旧条目按 `unknown` 处理，
    只能 WARN，不能据此 FAIL。
16. **构建状态必须来自 `detect_build.py`**：有完成工程构建时复用 `BUILD_PROJECT`，不得再问；
    未构建时必须让用户选择型号或明确跳过；跳过时不得假装编译通过（plan 的 `build.skipped`）。

---

## 3. 输入：原始需求优先，再补缺口

**默认不要让客户直接填 YAML，也不要用选项替客户描述需求。** 客户的入口是一段自然语言；
Agent 的职责是先完整理解，再只针对缺口提问。

### 3.0 原始需求优先（强制）

1. **先请用户自由描述，不打断、不给选项。** 第一次响应只做这件事，提示用户尽量说明：
   - 功能目标：板子要做什么；
   - 数据源：sensor 型号、路数、分辨率、帧率；
   - **链路结构**：每个 cam 出几个 VIN chn，主/子 chn 各接到哪，是否过 IVPS，
     用硬件 link 还是用户态取帧；
   - 画面处理：裁剪、缩放、分流、拼接、AI 推理、抓拍、画中画、e-zoom；
   - 输出：RTSP / UVC / 文件 / 显示，路数与几何；
   - 约束：同步方式、帧率、带宽/内存、能否上板、只读层限制；
   - 验收：怎么算成功。
2. **Agent 先输出需求解析**，不要立刻给选项：
   - 结构化清单（目标 / 数据源 / 链路 / 处理 / 输出 / 约束 / 验收）；
   - 拓扑草图（VIN chn → 处理 → VENC/输出）；
   - **缺口列表**（生成卡必须知道、但用户还没说的项）。
3. **只对缺口提问**，每轮只问尚未确认的项；能用枚举/二选一的才用选项，
   **选项不得替代开放式描述**，也不得因为选项里没有就改变用户原意。
4. 用户描述与工程能力冲突时，先列出冲突、影响与替代方案，再让用户选。

> 本流程的详细模板与示例见 `input/NL_INTAKE.md` 第 1~3 节。

### 3.1 生成意图卡

1. 按解析结果生成 `input/<scene>.yaml`（字段参考 `input/intent_template.yaml`）；
2. 用 3~8 行复述关键参数给客户确认；型号、路数、输出路数缺失时**必须追问**，不要猜；
3. 客户确认后再 `validate_input.py` / `compile_plan.py`。

客户或 Agent 也可以直接运行中文向导：

```bash
python3 data/skills/ppl-create/scripts/new_intent.py
```

`input/intent_template.yaml` 是 **Agent 生成物的参考模板**，不是客户的作业。
下图是一张 Agent 生成的意图卡示例：

```yaml
# platform/board 填构建键；具体平台规则见 data/skills/platforms/<chip>/rules.md
scene: pip_demo
platform: AX650_emmc        # 例：AX615_nand / ax637_demo_only_emmc
sensors: {board: AX650_emmc, cameras: [{model: os08a20, count: 2}]}
goal: "cam0 主画面 1080p 编码；cam1 缩放到 640x360 叠加在左上角；RTSP 输出"
features:
  - {id: pip, recipe: pip_alpha, params: {main: cam0, overlay: cam1, rect: {x: 16, y: 16}}}
  - {id: snap, recipe: jpeg_manual}
outputs:
  - {kind: rtsp, source: pip_out, path: axstream0}
constraints: {fps: 30, board_verify: true}
accept: ["axstream0 1920x1080 30fps", "左上角小窗可见"]
```

兼容输入：

| 形式 | 处理 |
|---|---|
| A 完整 YAML 卡（`input/requirement.yaml`） | 直接 `validate_input.py` → `compile_plan.py` |
| B 拓扑表（`input/ppl_des_template.md`） | 先转成 YAML；编号可省略 |
| C 自然语言 | 先按 3.0 解析原始需求，再归一化为“数据源/链路/处理/输出/约束/验收”，最后转意图卡 |
| D 简化卡（`scenarios` + `goal`） | `validate_input.py` 先校验；**Agent 必须先展开成完整 vin/links**，再 `compile_plan.py` |

缺失项**分批追问**：每轮只问尚未确认的项，不要猜、不要用默认值填空；与工程能力冲突时按
3.0 第 4 条处理。

---

## 4. 工作流

### Step 1 归一化与分类

1. 读卡；如果只有自然语言，先按 3.0 输出需求解析并让用户确认，再写成意图卡
   （未完成 3.0 的“解析 → 缺口 → 确认”，不得进入 3.1 生成卡）。

> **上板 IP 属于需求，不属于执行细节**：需求问答时一旦用户确认要上板验证
> （`constraints.board_verify: true`），必须在**同一轮**追问可用的板子 IP，
> 不允许拖到 Step 5.5 才问。同一会话内记住该 IP，后续步骤不要再重复追问。
2. 运行：

```bash
python3 data/skills/ppl-create/scripts/validate_input.py input/<scene>.yaml
```

`[ERROR]` 先让用户修；`[WARN]` 写进契约的 `risks`。校验器已经检查：
IVPS chn 连续性/上限、VENC 分组/JENC 基址、crop 16 对齐、RTSP 上限、
sendframe 画布尺寸、rgn 目标、VIN→VENC 条件、dataflow 闭环、platform 是否存在。

3. 用 `sensor-adapt` 填 `sensors.resolved`（不要手工覆盖）。

**帧率不是自由参数**：同一个 sensor 在 30fps 和 60fps 下用的是不同的
`sdrSettingIndex` / `sdrDataRate`（OG02C10 实测：30fps → idx 6 / 1499，60fps → idx 10 / 799）。
卡片里 `sensors.overrides.sync_fps ≥ 60` 时，`sensors.resolved.cameras[]` 必须显式带
`sdr_data_rate` 与 `setting_index`，取值来自 `data/ini` 里同 sensor 同 fps 的已验证 ini
（不要从 30fps 外推）；`validate_input.py` 的 PC-127 检查会拦住缺项或写错的卡片。
所以：

- `sensors.overrides.sync_fps` **必须来自用户需求或需求文档**，不得默认填 30；
  需求没给帧率时按第 3 节的原则追问，不要猜。
- 生成 ini 时由 `apply_params.py` 按 `sync_fps` **自动挑选工程内同帧率的 sensor 配置**
  （`resolved.base_ini` 的帧率不符时会自动改选，并打印 `[INFO] sensor timing from ...`）。
- `preflight.py` 的 D 项会复核 ini 的 setting index / lane rate 是否与同帧率基线一致；
  不一致直接 FAIL——这类错误上板后表现为 VIN 全 0 或帧率不符。

### Step 1.5 选择执行模式（yaml 生成并校验通过后立即问）

`input/<scene>.yaml` 生成并通过 `validate_input.py` 后，**立即**问用户走哪种模式，
再进入 1.6 的确认。不要等到 confirm 之后，也不要默认一路跑到底。

> **硬性约束**：`confirm_intent.py` 与 `compile_plan.py` 之间禁止连续执行；
> 执行模式未确定前不得开始生成计划或改代码。

| 模式 | 行为 |
|---|---|
| **单步确认模式** | 每完成一步就停下，把成果物给用户检查，确认后再下一步；约 4~6 步。风险低、准确性高，但需要人工间断性干预。 |
| **连贯模式** | 卡确认后直接告诉用户接下来需要确认的事项，然后连续执行；只在决策点停。 |

单步确认的 6 个检查点：

1. `plan.md` / `plan.json`；
2. 生成前裁剪报告 + keep/prune 决策；
3. 场景代码 + ini + 首次 `clean all` 编译；
4. 生成后裁剪报告 + keep/prune 决策；
5. 上板闭环结果（如果上板）；
6. `ppl_agent_adapt.md` 交付报告。

连贯模式在卡确认后一次性说清：

- 是否裁剪不相关功能代码（生成前 + 生成后两次决策）；
- 是否上板闭环测试；
- 期望结果（VIN dev/pipe/chn、IVPS chn、VENC/JENC、SKEL、RTSP）。

然后连续执行，只在上述决策点停。

### Step 1.6 用户确认（强制，未确认不生成 plan）

生成或修改 `input/<scene>.yaml` 后，**必须先停下来让用户确认**：

1. 把卡里的关键内容用 3~8 行复述给用户：场景、sensor×路数、主码流/子码流、
   SKEL/抓拍/画中画等能力、输出路数、同步方式、编码/码率；
2. 用户说“有问题/不对/改一下”时：
   - 只改对应字段，不重写整张卡；
   - 重新跑 `validate_input.py`；
   - 再次复述，再次等待确认；
   - **循环直到用户明确说“确认/没问题/可以”**；
3. 用户确认后运行：

```bash
python3 data/skills/ppl-create/scripts/confirm_intent.py input/<scene>.yaml
```

`confirm_intent.py` 会先做校验，然后写入 `input/<scene>.yaml.confirmed`（记录归一化 YAML 的 sha256）。
**没有匹配的确认标记，`compile_plan.py` 会拒绝生成 plan；YAML 改过之后标记自动失效，必须重新确认。**
自动化/回归场景可以显式加 `--no-confirm`，但正常交付不要用它绕过用户。

### Step 2 生成计划

```bash
python3 data/skills/ppl-create/scripts/compile_plan.py input/<scene>.yaml
```

> 未确认时这里会打印 `[CONFIRM REQUIRED]`；改过卡之后会打印 `[CONFIRM STALE]`。
> 按提示重新运行 `confirm_intent.py` 即可。

产出 `out/<scene>/plan.json` 和 `plan.md`：

- 节点与 `grp/chn`（省略的字段自动分配，显式的保留）；
- 每条 link 的 mode 与前置条件；
- 资源预算（IVPS/VENC/线程/VB pool/link 数）；
- ini 计划（模板、新文件、changed_keys、unsupported_params）；
- 配方列表与 `code_delta`（文件/函数/锚点/改动）；
- `runtime_checks`（proc/RTSP/日志）；
- `risks`（pitfalls ID）。

**T2/T3 必须让用户先确认 plan**，再写代码。

### Step 2.5 生成前裁剪决策（用户决定）

在复制场景之前，先让用户决定“新场景要不要带走 baseline 的哪些功能”：

```bash
python3 data/skills/ppl-create/scripts/prune_report.py \
        --stage pre --plan out/<scene>/plan.json
```

报告会列出：SKEL、IVES、RGN/OSD、多路拼接/宫格、手动抓拍、UVC、音频、IMU、
双目/深度、VIN 监视、NT 等，标注“必需 / 可裁剪”，并给出证据。

报告还会为每个可裁剪项给出 **“删除后必须同步处理的位置”**（init 调用、`check_cfg` 解引用、
RTSP 字段、线程启停、命令分支）。**按清单逐项处理，不要只注释 init 调用**：
漏掉解引用会在开机时 SIGSEGV，漏掉赋值会让输出静默失效（UVC 的 `u32RtspChnCnt` 就是这样）。

- **必需**项直接保留，不需要问；
- **可裁剪**项逐项问用户 `keep` 还是 `prune`；
- 用户的选择写进 `ppl_design.md` 的 `pruning.pre_decisions`；
- **只裁剪用户明确说 prune 的项**；用户没表态的保留，并在报告里注明“未决策，保留”。

### Step 3 复制、裁剪、生成 ini

按 `templates/scene_skeleton.md`：

1. `apply_params.py` 或复制最接近的 ini，生成新 ini；不改现有 ini，也不改
   `Makefile.dynamic` 的 `INSTALL_ETC`（安装走 tmp 临时脚本，见第 2 节第 12 条）。
2. `cp -r src/media_front_ppl src/media_<name>`。
3. **按 pre 决策裁剪**：只删除用户在 Step 2.5 确认 prune 的 baseline 函数/线程/CMD 分支；
   六个固定文件保留；未使用的大文件可按用户决定缩成可编译桩。
   把删除清单和 keep/prune 决策写进 `ppl_design.md` 的 `pruning`。
4. 先编译一次，确认骨架完整：

```bash
make p=<BUILD_PROJECT> PPL_SCENARIO=<name> clean all -j$(nproc)
```

> 若 `plan.build.skipped=true`，**跳过这条编译**，并在 `ppl_design.md` 的 `build.skipped`
> 记录“用户选择跳过编译”。<BUILD_PROJECT> 取 0.1b 检测到的型号或用户选择的型号。

### Step 4 按 recipe 改码

按 `plan.md` 的 `code_delta` 顺序改，每项都能在 `recipes/<id>.md` 找到前置条件：

- `media_cfg` → `media_flow` → 线程 → CMD → `hal_add`（写进 6 个固定文件，不新增 `.c`）→
  临时 ini 安装脚本（不改 Makefile）；
- 只调用头文件里能追溯的 SDK API；
- `hal_add` 风格的 opaque handle + setup/run/release/teardown（`templates/hal_add.*.tmpl` 是片段模板，
  内容写进固定文件，不单独编译）；
- 新能力先做 PoC，再接入主流程；`unverified` 的 recipe 不要宣称已验证。

### Step 4.5 生成后裁剪决策（用户决定）

代码已经生成、能编译之后，再扫描一次实际残留：

```bash
python3 data/skills/ppl-create/scripts/prune_report.py \
        --stage post --scene <name>
```

报告会列出仍然存在于场景代码里、但当前数据流不需要的功能（双目、IMU、IVES、
拼接、抓拍、UVC、音频、RGN、NT 等），并给出命中文件和行数。

- 逐项问用户 `keep` 还是 `prune`；
- 用户的选择写进 `ppl_design.md` 的 `pruning.post_decisions`；
- **只删除用户确认 prune 的项**；删除后重新跑 `check_plan.py`、`verify_change.sh` 和编译；
- 用户选择 keep 的项保留，并在交付报告里写明原因。

**不要**因为“看起来没用”就自动删代码；生成前和生成后都必须由用户决策。

### Step 5 验证

```bash
python3 data/skills/ppl-create/scripts/check_plan.py --plan out/<scene>/plan.json
bash data/skills/ppl-create/scripts/verify_change.sh <name>
python3 data/skills/ppl-create/scripts/preflight.py --scene <name> \
        --plan out/<scene>/plan.json
make p=<BUILD_PROJECT> PPL_SCENARIO=<name> clean all -j$(nproc)
```

> 若 `plan.build.skipped=true`，跳过上面的 `make`，只跑静态检查，并在报告写“未编译”。
> `<BUILD_PROJECT>` 取 0.1b 检测到的型号或用户选择的型号；
> AX637 的构建键用 `make PLAT=ax637_demo_only_emmc ...`，以 `platforms/ax637/rules.md` 为准。
> 不要把其他平台的构建键或产物路径带进来。

- `check_plan.py` 检查 plan ↔ 代码 ↔ ini ↔ Makefile（只读比对，不要求改 Makefile）；
  动态代码无法静态确认的项会报 WARN；
- `verify_change.sh` 检查骨架、构建文件未被修改、只读层指纹、跨场景引用、生命周期、死函数、契约，
  并在末尾自动调用 `check_plan.py`；
- **`preflight.py` 是上板前的最后一道确定性检查**，专治“编译通过但开机崩溃/静默失效”：
  - 被裁模块的指针解引用是否有 NULL 守卫（SIGSEGV 类）；
  - 被跳过的 init 曾负责的运行时字段是否有替代赋值（如 `u32RtspChnCnt`）；
  - ini 启用的 `[sensorN]` 数量是否等于 `sensor_num`；
  - sensor 时序是否与同型号基线一致（如 OG02C10 的 `sdrDataRate` 必须 1499）；
  - grid tile / 画布几何是否只有单一来源。
  **`preflight.py` 有 FAIL 时不要上板**——这些问题上板后只会以“黑屏/全 0/崩溃”的形式出现，
  排查成本远高于此时修一处代码。
- `check_plan.py` 还做四类静态一致性检查（都对应历史踩坑）：
  §9 表长宏与遍历上界、§10 用户态取帧通道的叠加级是否 out-of-place、
  §11 线程启动条件是否引用了已禁用的通道类型、§12 新增 IVPS 功能是否有 `status` 名称。
- **上板第一轮只做 `ppl_design.md` 的 `verification.first_experiment`**：只开最高风险的
  那条链路（例如「IVPS tap → JPEG 出帧」「叠加是否只作用于目标通道」），拿到信号后再铺开其余链路。
  不要一次点亮全部功能，否则失败时分不清是配置、是平台限制还是数据流错误。
- 有板时按 `plan.runtime_checks` 做闭环；可以交给 `ax650-flex-vision-debug` / `auto-debug`，
  但要显式传工程路径、构建命令、启动命令和验收标准。

### Step 5.5 上板闭环（可选，推荐）

代码生成、编译、裁剪完成后，问用户：

> “是否借助 board_ai_test 上板闭环测试？如果要，请给板子 IP，并确认验收项。”

若需求阶段已确认上板并给出了板子 IP，直接复用那个 IP，只确认验收项，不要重复问 IP。

**用户确认上板后，默认且只用同级的 `board_ai_test` skill 操作板子**——不要自己拼
`telnet`/`nc`/`expect` 命令，也不要重复实现连接逻辑。该 skill 的入口是
`<skill_dir>/../board_ai_test/device.py`（`<skill_dir>` = 本 skill 目录，通常是
`<flex_vision>/data/skills/ppl-create`），它封装了**自动连接**：先 telnet，失败自动
fallback 到 ssh。

#### 5.5.1 自动连接（由 board_ai_test 完成）

先做一次前置检查：

```bash
DEV=<skill_dir>/../board_ai_test/device.py
python3 -c "import telnetlib; print('telnetlib ok')" || echo "缺 telnetlib（需 python<3.13）"
timeout 3 bash -c "echo > /dev/tcp/<board_ip>/23" && echo "telnet 23 通" || echo "telnet 不通"
which sshpass >/dev/null && echo "sshpass ok" || echo "无 sshpass（ssh fallback 不可用）"
```

连接参数（命令行 > 环境变量 > 默认值）：

| 参数 | 命令行 | 环境变量 | 默认 |
|---|---|---|---|
| 主机 | `--host <ip>` | `TELNET_HOST` | 无，**必须由用户提供** |
| 用户 | `--user` | `TELNET_USER` | `root` |
| 口令 | `--pass` | `TELNET_PASS` | 无（必填） |
| 端口 | `--port` | `TELNET_PORT` | `23` |

```bash
python3 "$DEV" --host <board_ip> run "uname -a; free | head -3"
```

- **不要猜 IP**：没有 `--host` 时脚本以退出码 2 退出，必须先问用户。同一会话记住该 IP，
  用户说“换到 x.x.x.x 了”再覆盖。
- 口令通过 `TELNET_PASS=` 或 `--pass` 提供；**不把密码写进任何会被提交的文件**。
- 板子 IP 只在本次会话使用，不要写进仓库文件。

#### 5.5.2 部署铁律（来自 board_ai_test）

- **启动前先清理残留**：上一次若是 OOM/SIGSEGV 结束的，内核池会残留，下次启动报
  `create_comvb failed (0x80000004)`。每次启动前跑一次（幂等）：
  ```bash
  python3 "$DEV" --host <board_ip> script <skill_dir>/../board_ai_test/scripts/board_reset.sh flex_vision
  ```
  脚本按「杀进程 → 卸载媒体模块并重载 ax_pool → reboot」逐级升级；干净时直接返回 `clean`。
- **NFS 只挂 `/mnt`，程序必须从 `/opt/data` 这类本地盘运行**；不要把 NFS 挂到 `/tmp`，
  否则 reboot 时 `umount -r` 失败、`hard` 挂载无限重试会卡死整机。
- 拷完立即 `umount /mnt`；reboot 前务必确认 `mount | grep nfs` 为空。
- 板端只有 busybox，脚本避免依赖 bash 特性与 `grep -P`。

#### 5.5.3 采集与判定

```bash
bash "$SKILL_DIR/scripts/board_probe.sh" <board_ip> \
     --scene <scene> --tag after_start
```

`board_probe.sh` 内部调用 `board_ai_test/device.py`，不要绕过它直接连板。

默认验收项：

- `cat /proc/ax_proc/vin/statistics`：dev/pipe/chn 计数持续增长；`InFrmDrop=0`、`LostCnt=0`。
  link 路径上的 `OutFrmDrop` 可能是 `OutFrmCnt-1` 的计数语义，实际丢帧以 `InFrmDrop`/`LostCnt`/
  VENC `DropCnt` 为准；
- `cat /proc/ax_proc/ivps`：grp/chn 输出计数正常；
- `cat /proc/ax_proc/venc`：chn0..N 帧率/DropCnt/编码尺寸正常；`jenc` 存在时一并检查；
- **VENC 出图正常**：每个 RTSP stream 抓一帧，用 `scripts/check_frames.py` 检查非黑/白/纯色/绿屏，
  并人工看 1~2 张确认画面和 OSD；
- SKEL：回调/目标计数持续增长，`QUEUE_FULL` 只在限速范围内；
- NPU（用了 SKEL 时）：`echo 1 > /proc/ax_proc/npu/enable`，看 `top` 的 utilization、
  `top_sum` 的 handle 数和单次推理耗时、`top_detail` 的 waiting/runing time；
- RTSP：`ffprobe rtsp://<ip>:8554/axstreamN` 可拉流。

失败就按 `references/board-test.md` 的闭环修：看 `run.log` / `dmesg` → 定位 → 改代码/ini → 重新编译部署 → 再采集，直到通过或明确 blocked。

### Step 6 交付报告

按 `templates/adapt_report.md` 输出 `src/media_<name>/ppl_agent_adapt.md`，必须包含：

- 需求、数据流、变更清单；
- plan 摘要与 `check_plan.py` 结果；
- ini 计划（新文件、模板、改动的已有键、硬编码参数）；
- 编译结果与板端证据（无板写“未验证”）；
- `sync_baseline.sh` 的差异/回灌清单；
- 裁剪清单（删除的函数/线程/CMD/桩文件 + `rg` 无残留证据）；
- 模块化改进建议与 L3 回灌申请（如有）。

---

## 5. 五道门

| 门 | 时机 | 通过条件 | 失败处理 |
|---|---|---|---|
| **G1 事实** | 写契约前 | 引用的路径/符号/头文件都能 `rg` 到；platform key 存在；**每条链路在 `references/verified-paths.md` 都有证据等级，主链路不得是 `unsupported`** | 停止，列出缺口；`unsupported` 换方案，`unverified` 补最小实验与降级路径 |
| **G2 计划** | 写代码前 | 卡已确认（`<card>.confirmed` 的 sha256 与当前 YAML 匹配）+ plan 数据流闭环、资源/编号/ini/配方完整；**pre 裁剪决策已记录**；T2/T3 用户确认 | 重新确认卡 / 修 plan / 补 pre 决策 |
| **G3 一致性** | 每次改完 | `check_plan.py` 无 FAIL；`verify_change.sh` 无 FAIL；只读层指纹匹配；**post 裁剪决策已记录**，prune 项无残留 | 修代码/ini、登记回灌、补 post 决策 |
| **G4 构建** | 交付前 | 真实平台 `clean all` 通过；`Makefile` / `Makefile.dynamic` 未被修改；ini 安装由 tmp 脚本完成 | 修到通过或如实报告 |
| **G5 运行** | 有板时 | `plan.runtime_checks` 与 `board_probe.sh` 采集到的 VIN/IVPS/VENC/SKEL/RTSP 全部满足 | 无板写“未验证”；有板失败按 `references/board-test.md` 闭环 |

---

## 6. 按需加载

| 阶段 | 读什么 |
|---|---|
| 开始 | `scripts/detect_build.py`（构建状态门）、**`platform-constraints.<chip>.md`（先读）**、`project.json`、`feature-inventory.md`、`link-matrix.md`、`invariants.md`、`verified-paths.md` |
| 归一化 | `input/README.md`、`input/requirement.yaml`、`validate_input.py` |
| 计划 | `compile_plan.py`、`templates/ppl_design.md` |
| 改码 | `recipes/index.md`、对应 recipe、`integration-seams.md`、`layer-rules.md` |
| 新能力 | `playbooks/`、`feature-inventory.md`、对应 recipe 的 PoC 清单 |
| 裁剪 | `prune_report.py`、`layer-rules.md`、`ppl_design.md` 的 `pruning` |
| 上板 | `references/board-test.md`、`scripts/board_probe.sh`、`board_ai_test` |
| 排障 | `pitfalls.md`（按 ID） |
| 交付 | `templates/adapt_report.md`、`check_plan.py` |

### 6.1 规则分层（通用 / 平台 / 传感器）

| 层 | 放什么 | 位置 |
|---|---|---|
| 通用规则 | 共享源码、Makefile、生命周期、线程、裁剪、生成流程 | `SKILL.md`、`layer-rules.md`、`integration-seams.md`、`templates/`、`pitfalls.md`/`invariants.md` 的 `all` 行 |
| 平台参数 | compress/level/stride、池模型、通道上限、构建/部署 | `data/skills/platforms/<chip>/profile.json` 的 `constraints`/`capabilities` + `platform-constraints.<chip>.md` |
| 传感器事实 | setting index ↔ fps ↔ lane rate、模型/调优 bin | `sensor-adapt` 产出与 `sensors.resolved`；不要手写进通用脚本 |
| 路径证据 | verified/unverified/unsupported | `verified-paths.md`、`link-matrix.md`（均带平台列） |

使用规则：

1. **通用脚本不得出现任何单平台数值默认值**；profile 缺失或平台为 `unknown` 时只 WARN，
   不得 FAIL，也不得编造推荐值。
2. 规则条目的平台列不是当前平台时按 `unknown` 处理；`supported=unsupported` 才 FAIL。
3. 新增平台事实的顺序：`profile.constraints`（机器）→ `platform-constraints.<chip>.md`（人读）
   → 规则表平台列 → 才改代码/脚本。

---

## 7. 新能力协议（没有现成 recipe 时）

不要直接开始写代码。按下面顺序，每步都要留下证据：

1. **找头文件**：`rg -n '<关键词>' msp/out/include/ax_*_api.h header/external/ax_*_api.h`；
2. **找 sample**：在 `msp/sample/` 找调用序列，记录 init 顺序、buffer 归属、线程模型、错误码；
3. **分类**：已有 `sdk_hal_*` 能组合 → T1；需要场景内新路径 → T2；多模块新组合 → T3；
4. **写 PoC**：最小可运行，先离线/单帧，再接实时；每步记录命令和结果；
5. **写 recipe**：把前置条件、代码锚点、验收、陷阱写进 `recipes/`，标 `unverified` 或 `blocked`；
6. **再集成**：PoC 通过后才接主流程；失败就保留 `blocked` 和实验清单。

---

## 8. 停止/拒绝条件

1. 需要的 SDK 能力在任何头文件/sample 里都找不到（G1 失败）。
2. 命中 `pitfalls.md` 的未解决阻塞（如 AVS `0x80160229`）且没有 workaround。
3. 需求必须改 `sdk_hal`/`common` 但无法走受控回灌（没有影响面/验证方案）。
4. 资源预算明显超限（IVPS/VENC/RGN/线程/VB/link）。
5. 验收标准无法确认。
6. 客户要求“先出图再验证”的假实现（例如把 tile compose 说成 AVS 拼接）。

---

## 9. 与同级 skill 的边界

| Skill | 负责 | 本 skill 不做什么 |
|---|---|---|
| `sensor-adapt` | sensor 驱动/tuning/setting index/sensor ini | 不做 sensor 适配 |
| `modify-ini` | 新增 INI **解析字段** 的完整链路 | 不新增 parser key；需要时走回灌申请 |
| `ax650-flex-vision-debug` | flex_vision 构建/部署/上板/采集 | 不内置 SSH/scp/NFS/板 IP；只传四要素 |
| `board_ai_test` | **上板默认入口**：自动连接（telnet→ssh fallback）、执行命令、上传脚本、采集 `/proc`、板端日志 | 不重复实现连接；先用 `scripts/board_probe.sh`，需要自定义命令时直接调 `<skill_dir>/../board_ai_test/device.py` |
| `auto-debug` | 通用“构建-部署-判定-迭代” | 不重复实现判定引擎 |
| `telnet-device-debug` / `nfs100` | 连接与挂载 | 不直接调用；交给调试 skill |
| `bitstream-analysis` | 码率/帧数/去封装 | 只在验收需要客观码流指标时调用 |

---

## 10. 代码规范硬性要求（生成/修改代码必须遵守）

1. **头文件顺序**：宏定义 → 枚举 → 结构体 → 函数声明，不要交叉排列；每一类定义都要有注释，重要成员写清含义、单位、取值范围。
2. **命名**：
   - 结构体成员用 `stXxx`（如 `SDK_HAL_IVPS_RECT_S stRect`）；
   - 指向结构体的指针用 `pstXxx`（如 `SDK_HAL_LINK_TABLE_S *pstLinkTable`）；
   - 整数用宽度前缀 `u8/u16/u32/s8/s16/s32/u64/s64`；禁止用 `nXxx` 表示数量（`nPointNum` → `u8PointNum`，`nEncoderType` → `s32EncoderType`）。
3. **函数参数不超过 5 个**；超过时定义 `XXX_ARGS_S` 参数结构体并传 `const XXX_ARGS_S *pstArgs`（参考 `COM_RVL_DEPTH_ARGS_S`）。
4. **路径集中**：所有数据/资源绝对路径统一定义在 `src/common/com_path.h`（由 `com_define.h` 引入），模块头文件不得新增路径宏。
5. **枚举与常量**：枚举值逐个注释；宏的单位、默认值、取值范围写在注释里。
6. **自检命令**：

   ```bash
   bash data/tools/lint/check_coding_style.sh
   python3 data/tools/lint/check_header_layout.py src
   ```

   `check_header_layout.py` 检查声明顺序；注释完整性和命名由代码评审把关。
