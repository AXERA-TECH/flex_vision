# ppl-create 使用方法

> 本文是使用流程说明文档。

> **路径约定**：文中 `out/<scene>/...` 实际位于 `<skills>/tmp/ppl-create/<scene>/`
> （`<skills>` = `<flex_vision>/data/skills`，可用 `PPL_TMP_ROOT` 覆盖）。
> `tmp/` 是临时目录，可整体删除。

核心链路：

```text
意图卡 → validate_input.py → compile_plan.py → plan.md
      → 按 recipe 改码 → check_plan.py → verify_change.sh → 上板验收
```

## 8.1 最短上手

**事实生成（factgen）由 Agent 自动完成，不需要用户自己执行。**

两种启动方式，行为一致：

- **带工程路径**：把工程内 skill 目录或工程根告诉 Agent，例如
  `data/skills/ppl-create`（相对工程根）；
- **本地（全局）安装的 skill**：直接说需求即可；Agent 判断不出工程根时会问你一次 flex_vision 路径。

Agent 会自动完成：解析工程根 → 执行 `factgen.sh` → 校验 `references/project.json` → 进入下面的卡/计划流程。

之后的步骤（人工执行或交由 Agent）：

```bash
# 1) 生成卡（二选一）
#    a) 跟 Agent 说需求，由 Agent 生成 input/demo.yaml
#    b) 命令行向导：
python3 data/skills/ppl-create/scripts/new_intent.py
# 编辑 demo.yaml（如果走 Agent 生成，通常不需要手工改）

# 2) 校验 + 用户确认 + 生成计划
python3 data/skills/ppl-create/scripts/validate_input.py \
        data/skills/ppl-create/input/demo.yaml
python3 data/skills/ppl-create/scripts/confirm_intent.py \
        data/skills/ppl-create/input/demo.yaml
python3 data/skills/ppl-create/scripts/compile_plan.py \
        data/skills/ppl-create/input/demo.yaml
```

需要人工复现 factgen 时（CI、排查路径问题）：

```bash
cd <flex_vision>
bash data/skills/ppl-create/scripts/factgen.sh
# 或指定工程根，避免依赖当前目录：
FLEX_VISION_ROOT=<flex_vision> bash data/skills/ppl-create/scripts/factgen.sh
```

然后对 Agent 说：

> **“按 `data/skills/ppl-create/input/demo.yaml` 生成场景，按 `out/demo/plan.md` 执行。”**

如果客户端没有自动加载该 skill，直接说：

> **“请阅读 `data/skills/ppl-create/SKILL.md` 并严格按它执行，输入卡是 `input/demo.yaml`。”**

## 8.2 先选输入形式

| 你的情况 | 用哪个入口 | 说明 |
|---|---|---|
| **客户只给一段需求（推荐）** | 自然语言 → Agent 生成意图卡 | 客户先自由描述需求，Agent 解析后只问缺口；客户不需要懂 YAML/recipe |
| 意图卡（Agent 生成） | `input/intent_template.yaml` 字段 | 中间产物，不是客户作业 |
| 已经能写精确拓扑（vin/ivps/venc/links） | `input/requirement.yaml` | 完整卡；校验器会做真实约束检查 |
| 只有自然语言模板 | `input/feature_request.md` | Agent 先归一化成意图卡 |
| 旧版拓扑表 | `input/ppl_des_template.md` | 兼容；建议转 YAML |
| 简化卡（`scenarios` + `goal`） | 仍用 `validate_input.py` 校验 | `compile_plan.py` 不会自动展开自然语言；Agent 必须先写出完整 vin/links |

意图卡示例：

```yaml
scene: pip_demo
platform: AX650_emmc
sensors:
  board: AX650_emmc
  cameras: [{model: os08a20, count: 2}]
goal: "cam0 主画面 1080p 编码；cam1 缩放到 640x360 叠加在左上角"
features:
  - {id: pip, recipe: pip_alpha, params: {main: cam0, overlay: cam1}}
  - {id: snap, recipe: jpeg_manual}
outputs:
  - {kind: rtsp, source: pip_out, path: axstream0}
constraints: {fps: 30, board_verify: true}
accept: ["axstream0 1920x1080 30fps", "左上角小窗可见"]
```

`recipe` 的取值查 `data/skills/ppl-create/recipes/index.md`。

## 8.3 四类需求怎么走

| 需求类 | 客户说法 | 机制 | 入口 |
|---|---|---|---|
| 值 | 改分辨率、码率、压缩/非压缩、帧率 | `apply_params.py` + `invariants.md` | 只改已有 ini 键 |
| 形 | 加通道、子码流、link/非link、chn 连接 | `validate_input.py` + `compile_plan.py` | 完整卡 |
| 算 | VIN/IVPS crop、缩放、多路分流、VIN→VENC 直通 | `recipes/` | `features` 或完整拓扑 |
| 控 | 抓拍、e-zoom、画中画、ITS 爆闪、AVS | `recipes/` + `hal_add` + PoC | `features` |

**只改配置**：

```bash
python3 data/skills/ppl-create/scripts/apply_params.py \
    --card data/skills/ppl-create/input/demo.yaml \
    --ini data/ini/ax650/cfg_og02c10_8cam_2lan.ini \
    --out data/ini/ax650/cfg_demo_og02c10_nostitch.ini \
    --dry-run
```

- 只改已有键；未知键会被拒绝。
- `nWidth/nHeight` 会检查 16 对齐；编码、码率、同步模式有范围校验。
- 输出流分辨率、FBC、crop 不能只靠 ini；它们属于“形/算”。

**改通道数 / link / chn 连接**：

1. 用完整卡写 `vin/ivps/venc/links`（`chn` 可省略）。
2. 运行 `validate_input.py`。
3. 运行 `compile_plan.py`，打开 `out/<scene>/plan.md`。

`plan.md` 重点看：

- **Nodes**：脚本分配的 grp/chn；
- **Links**：每条连接的 mode 和 preconditions；
- **Resources**：IVPS/VENC/线程/VB pool/link 数；
- **INI plan**：模板、新 ini、要改的键；
- **Code delta**：按 recipe 给出的文件/函数/锚点；
- **Runtime checks**：上板要采什么。

**加 crop / 缩放 / 分流 / VIN→VENC 直通**：

| 需求 | recipe | 状态 |
|---|---|---|
| VIN 裁剪 | `crop_vin_dev` | verified |
| 缩放/改输出分辨率 | `scale_ivps` | verified |
| 一路输入多路输出 | `fanout_ivps` | verified |
| VIN 直连 VENC | `vin_venc_direct` | conditional（chn0 + FBC + stride 256） |
| 取帧后软件送编码器 | `sw_sendframe` | verified |
| 多路平铺/宫格 | `grid_compose` | verified |

**全新能力**：

| 需求 | recipe | 当前状态 | 怎么做 |
|---|---|---|---|
| 手动抓拍 | `jpeg_manual` | verified（基线已有） | 复用 `MEIDA_IVPS_CHN_FUNC_JPEG_MANUAL` + `capjpeg` |
| 双摄画中画 | `pip_alpha` | unverified | 先做单帧 AlphaBlend PoC，再接实时 |
| e-zoom | `ezoom` | unverified | 先走 frame 路径 PoC；要低延迟再申请 L3 crop 回灌 |
| ITS 爆闪帧 | `flash_snap` | unverified | 先配 strobe timing + shutter FLASH_SNAP，再接抓拍 |
| AVS 拼接 | `avs_stitch` | blocked | 先复现 `0x80160229`，只输出实验清单，不生成半成品 |

注意：`pip_alpha`、`ezoom`、`flash_snap`、`avs_stitch` 的 recipe 里写的是前置条件、代码锚点和 PoC 顺序，不是“已支持”的承诺。

## 8.4 标准工作流

**Step 0 读事实（Agent 自动执行，用户无需操作）**：

Agent 已在启动时完成 `probe_proj.sh` → `factgen.sh`。人工复现：

```bash
FLEX_VISION_ROOT=<flex_vision> bash data/skills/ppl-create/scripts/factgen.sh
```

必读：`references/project.json`、`references/feature-inventory.md`、`references/link-matrix.md`、`references/invariants.md`、`references/pitfalls.md`、`data/ppl/media_front_ppl.md`、`references/repo-map.md`。

**Step 1 需求采集与校验**：

先让客户自由描述原始需求（功能/数据源/链路结构/处理/输出/约束/验收），Agent 输出
结构化解析 + 拓扑草图 + 缺口列表，只对缺口逐项确认；缺口清零后再生成卡。
详见 `SKILL.md` 第 3 节与 `input/NL_INTAKE.md` 第 1~4 节。

> 需求阶段一旦确认上板（`constraints.board_verify: true`），必须在同一轮拿到可用板子 IP，
> 不要留到上板步骤再问。

```bash
python3 data/skills/ppl-create/scripts/validate_input.py input/<scene>.yaml
```

`[ERROR]` 先改卡；`[WARN]` 写进契约的 `risks`。

**Step 1.5 选择执行模式**：

`input/<scene>.yaml` 生成并通过 `validate_input.py` 后，**立即**问用户（早于 confirm_intent）：

- **单步确认模式**：plan → pre 裁剪 → 代码/编译 → post 裁剪 → 上板 → 报告，每步停下给用户检查，确认后再下一步；
- **连贯模式**：先告知“是否裁剪、是否上板、期望结果”三项，然后连续执行，只在决策点停。

**Step 2 生成计划并确认**：

先让用户确认卡；确认标记匹配后才允许生成 plan：

```bash
python3 data/skills/ppl-create/scripts/confirm_intent.py \
        input/<scene>.yaml
python3 data/skills/ppl-create/scripts/compile_plan.py input/<scene>.yaml
```

产出 `out/<scene>/plan.json`、`plan.md`。T2/T3（画中画、e-zoom、爆闪、AVS 等）必须先让用户确认 plan。
如果用户指出卡有问题，先改 YAML、重新确认，**不要**改 plan/代码。

生成前还要做一次裁剪决策：

```bash
python3 data/skills/ppl-create/scripts/prune_report.py \
        --stage pre --plan data/skills/ppl-create/out/<scene>/plan.json
```

Agent 把 stereo/IMU/IVES/拼接/抓拍/UVC/音频/RGN/NT 等“必需 / 可裁剪”项列给用户，
逐项确认 keep/prune；只删用户确认 prune 的项，结果写进 `ppl_design.md` 的
`pruning.pre_decisions`。

**Step 3 建场景、生成 ini、裁剪、首编译**：

```bash
# 生成 ini（推荐）
python3 data/skills/ppl-create/scripts/apply_params.py \
    --card input/<scene>.yaml \
    --ini data/ini/<platform>/<closest>.ini \
    --out data/ini/<platform>/cfg_<scene>_<sensor>_<topology>.ini

# 复制场景
cp -r src/media_front_ppl src/media_<scene>

# 把计划放进场景
cp data/skills/ppl-create/out/<scene>/plan.json \
   src/media_<scene>/ppl_plan.json

# 先裁剪再改功能：删掉数据流不可达的 baseline 函数/线程/CMD；七个固定文件（含 media_tsync）保留
# 记录到 ppl_design.md 的 pruning

# 首编译
make p=AX650_emmc PPL_SCENARIO=<scene> clean all -j128
```

**Step 4 按 plan.md 改代码**：

顺序为 `media_cfg` → `media_flow` → 线程 → CMD → `media_tsync` → `hal_add`（写进 7 个固定文件）→ 临时 ini 安装脚本。每个改动点看 `Code delta`；前置条件看 `recipes/<id>.md`；新底层能力用 `templates/hal_add.*.tmpl` 的代码风格写进固定文件；`Makefile` / `Makefile.dynamic` 只读，新 ini 由 `data/skills/tmp/ppl-create/<scene>/install_scene_ini.sh` 安装。

代码能编译后，做生成后裁剪决策：

```bash
python3 data/skills/ppl-create/scripts/prune_report.py \
        --stage post --scene <scene>
```

把仍然残留但不属于数据流的功能（双目、IMU、IVES、拼接、抓拍、UVC、音频、RGN、NT 等）
再列给用户，逐项确认；结果写进 `pruning.post_decisions`。只删用户确认 prune 的项，
删除后重新跑 `check_plan.py`、`verify_change.sh` 和编译。

上板闭环（可选，推荐）：

**确认上板后默认使用同级的 `board_ai_test` skill 操作板子**（自动连接：telnet → ssh fallback），
不要自己拼连接命令。入口与参数见 `references/board-test.md` 第 0 节。

```bash
# 标准采集（内部调用 board_ai_test/device.py）
bash data/skills/ppl-create/scripts/board_probe.sh <ip> \
     --scene <scene> --tag after_start

# 需要自定义命令时直接用 device.py（口令通过 TELNET_PASS 或 --pass 提供）
python3 data/skills/board_ai_test/device.py --host <ip> run "uname -a; free"
```

默认检查 VIN dev/pipe/chn、IVPS chn、VENC/JENC 计数，以及 SKEL 回调和 RTSP。
失败按 `references/board-test.md` 闭环修到通过或 blocked。
部署遵守铁律：NFS 只挂 `/mnt`，程序从 `/opt/data` 运行，reboot 前卸载。

**Step 5 验证**：

```bash
python3 data/skills/ppl-create/scripts/check_plan.py \
        --plan data/skills/ppl-create/out/<scene>/plan.json

bash data/skills/ppl-create/scripts/verify_change.sh <scene>

# 上板前必跑：编译通过但开机崩溃/静默失效的问题在这里拦
python3 data/skills/ppl-create/scripts/preflight.py --scene <scene> \
        --plan data/skills/ppl-create/out/<scene>/plan.json

make p=AX650_emmc PPL_SCENARIO=<scene> clean all -j128
```

- `[FAIL]` 必须修；`preflight.py` 有 FAIL 时**不要上板**；
- `[WARN]` 需要人工确认（例如“VENC 数量是动态计算的，无法静态确认”）；
- 有板时按 `plan.runtime_checks` 采集 `/proc/ax_proc/*`、RTSP、日志。

**Step 6 交付报告**：

输出 `src/media_<scene>/ppl_agent_adapt.md`（按 `templates/adapt_report.md`），包含需求/数据流/变更清单、plan 与 `check_plan.py` 结果、ini 计划、编译与板端证据、裁剪清单、`sync_baseline.sh` 差异、模块化建议与 L3 回灌清单。

## 8.5 产物在哪

| 产物 | 路径 |
|---|---|
| 计划（机器） | `data/skills/ppl-create/out/<scene>/plan.json` |
| 计划（人读） | `data/skills/ppl-create/out/<scene>/plan.md` |
| 设计契约 | `src/media_<scene>/ppl_design.md` |
| 计划副本 | `src/media_<scene>/ppl_plan.json` |
| 交付报告 | `src/media_<scene>/ppl_agent_adapt.md` |
| 新 ini | `data/ini/<platform>/cfg_<scene>_<sensor>_<topology>.ini` |
| 事实快照 | `references/project.json`、`repo-map.md`、`feature-inventory.md` 等 |

`out/` 是生成物，已在 `.gitignore` 中忽略。

## 8.6 常见报错与处理

| 报错 | 处理 |
|---|---|
| `IVPS group ... channels must be contiguous` | 让 `compile_plan.py` 自动分配；不要手写稀疏 chn |
| `VENC group ... mixes H26x and JPEG` | JPEG 从 `2*cameras+3` 起，或换组 |
| `crop width ... is not 16-aligned` | crop 宽改 16 的倍数（1944 会花屏） |
| `sendframe ... canvas ... does not match` | `sw.<name>.canvas` 必须等于 VENC 尺寸 |
| `VIN->VENC link ... only chn0 + FBC ... verified` | 改用 `sw_sendframe`，或满足全部前置条件 |
| `unknown ini key`（check_plan） | 该键基线不存在；改用已有键或走回灌申请 |
| `fact fingerprint ... mismatch` | 在正确工程根重跑 `factgen.sh` |
| `VENC count is computed dynamically` | WARN；上板后用 `status` 确认 |
| `plan has no skel path, but ... includes sdk_hal_skel.h` | 裁剪未使用的 baseline 模块 |

## 8.7 只读层需要改时

不要静默修改 `sdk_hal/common`，按 `references/layer-rules.md`：

1. 先确认能否用 `hal_add` 绕过；
2. 在 `ppl_design.md` 写 `backport_requests`；
3. 在 `references/readonly-allowlist.txt` 登记路径 + 原因；
4. 在 `references/backports/` 放最小 patch；
5. 交付报告第 7 节列出影响面和验证方法；
6. 回灌单独提交、单独验证。

典型例子：VIN FBC 需要 stride 256（P-38）；IVPS 通道 crop 被 HAL 写死为 `bCrop=FALSE`（P-33）。

## 8.8 维护这个 skill

- **新增能力**：写 `recipes/<id>.md` → 加入 `recipes/index.md` → 在 `compile_plan.py` 的 `RECIPE_STEPS` 加代码增量（可选）→ 在 `input/example/` 加一张 `t*.yaml` 回归卡 → 跑 `run_corpus.sh`。
- **更新事实**：拉新代码后由 Agent 在下一次会话自动重跑 `factgen.sh`（见 8.1），无需手动操作；
  人工复现同上；只读层基线变化时才用 `--refresh-readonly`。
- **回归**：`bash data/skills/ppl-create/scripts/run_corpus.sh`。
- **与英文版关系**：中文版在 `data/skills/ppl-create/`，英文版在 `data/skills/ppl-create/`；两者共享工程事实，但中文版包含计划编译、配方库和一致性门。
