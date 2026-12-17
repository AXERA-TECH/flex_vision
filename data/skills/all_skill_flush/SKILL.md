---
name: all_skill_flush
description: >
  Refresh the three application skills (modify-ini / ppl-create / sensor-adapt) in this flex_vision
  project after the baseline code changes, so their paths, function names, INI keys and templates
  match the current tree again. Use this skill whenever the user says the baseline changed / was
  upgraded / merged a patch and the application skills must be refreshed, e.g. "刷新 skill"、
  "基线变更了，更新 ppl-create"、"代码升级后 skill 不兼容"、"flush skills"、"sync skills with baseline"、
  "重新生成 repo-map / capability-matrix"，or right after a merge/rebase/cherry-pick that touched
  src/sdk_hal, src/common, src/media_front_ppl, data/ini or the sensor driver tree.
  It snapshots the baseline facts the skills depend on, diffs them against the previous snapshot,
  reports the impact per skill, applies the mechanical refreshes and lists the edits that need
  judgement, then verifies every path/function/key the skills cite still exists.
---

# flex_vision 基线变更 → 刷新应用 skill

## 0. 这个 skill 解决什么问题

`data/skills/{modify-ini,ppl-create,sensor-adapt}` 里写死了大量"当前基线的事实"：文件路径、
`media_cfg_*` / `com_cfg_parse_*` / `sdk_hal_*` 的函数名与签名、INI 段与键、sensor driver
目录布局、模板 ini 的字段。基线一旦变更（改名、增删函数/结构体字段、调整 ini 键、换 driver
目录），这些 skill 会**静默失效**——照它操作会引用不存在的文件或函数。

本 skill 把"基线事实"做成可比对的快照，变更后一键：

1. **快照**：首次运行创建 `state/snapshot.json`；再次运行先把旧的复制到
   `state/backup/<timestamp>/`，再写新的；
2. **差异 + 影响分析**：文件/函数/结构体字段/INI 键/路径五类差异，映射到受影响的 skill；
3. **刷新**：能机械重生成的就重生成（ppl-create 的两份 references），其余给出精确改点；
4. **校验**：三个 skill 里引用的路径、函数名、INI 键逐个在当前树里重新查找，缺失即报；
5. **总结**：`state/report-<timestamp>.md` 写清改了什么、为什么、还剩什么需要人工判断。

> 只刷新 skill 资产，**不改** `src/sdk_hal/`、`src/common/`、`data/ini/*/*.ini`、
> `Makefile*` 等只读层。快照与报告都在 `state/` 下，不进入业务代码。

## 1. 定位项目根（必须先做）

按以下顺序解析，命中即停（与 ppl-create 的 `resolve_proj_root` 一致）：

1. 本轮用户给出的路径（项目根，或 `<root>/data/skills/<skill>`：上溯三层）；
2. 当前工作目录逐级上溯；
3. 本 skill 所在目录上溯（仅项目内安装有效）。

判定条件：目录内同时存在 `src/media_front_ppl/` 与 `Makefile.dynamic`。
`NOT_FOUND` 时只问一句：flex_vision 工程根路径是多少（须含上述两项）。

```bash
ROOT=$(cd <候选> && pwd)
test -d "$ROOT/src/media_front_ppl" && test -f "$ROOT/Makefile.dynamic" && echo OK
```

下文命令都约定 `SK=<ROOT>/data/skills/all_skill_flush`。

## 2. 工作流

### Step 1 生成/更新基线快照

```bash
python3 "$SK/scripts/snapshot.py" --root "$ROOT" --write
```

行为：

- 采集 `git rev-parse HEAD` 与 branch（无 git 时记 `unknown`，不影响其余项）；
- 对"skill 依赖面"做 sha256：`src/sdk_hal/*.h|*.c`、`src/common/com_cfg_parse.*`、
  `src/media_front_ppl/media_cfg.c|media_cfg.h`、`data/ini/*/*.ini`、
  三个 skill 的 `input/*.ini` 模板；
- 提取符号：`media_cfg_*`、`com_cfg_parse_*`、`sdk_hal_*` 的函数签名，`SDK_HAL_*_S` /
  `COM_CFG_*_S` 结构体及其字段；
- 提取 INI 面：模板 ini 的 `[section]` → key 列表；
- 提取 sensor 面：`component/isp_proton/sensor/*/` 目录名、`*_settings.h` 是否存在、
  `out/lib/libsns_*.so` 列表；
- 首次运行：生成 `state/snapshot.json` 并打印 `created`；
  已存在：先 `cp` 到 `state/backup/<timestamp>/snapshot.json`，再写新文件，打印 `updated (backup: ...)`。

快照是"单一真相"，**不要手改**；需要补充采集项时改 `scripts/snapshot.py` 并升 `schema`。

### Step 2 差异与影响分析

```bash
python3 "$SK/scripts/diff_report.py" --root "$ROOT"
```

输出 `state/report-<timestamp>.md`，包含：

| 段 | 内容 |
|---|---|
| A. 版本 | 旧/新 `git_rev`，`git log --oneline old..new`（有 git 时，最多 20 条） |
| B. 文件 | 新增 / 删除 / 修改（按"依赖面"分组：sdk_hal、common、media_front_ppl、ini、模板） |
| C. 符号 | 函数新增/删除/签名变化；结构体字段新增/删除 |
| D. INI | 段/键新增或删除（逐模板） |
| E. 路径 | sensor driver 目录与 `settings.h` 的增删 |
| F. 影响矩阵 | 每条差异 → 受影响 skill + 具体文件与章节 + 建议动作（自动/人工） |
| G. 校验结果 | 三个 skill 现存引用的失效清单（路径/函数/键），见 Step 4 |

影响映射是内置规则（`scripts/diff_report.py` 顶部的 `IMPACT_RULES`），例如：

- `com_cfg_parse.h` 结构体字段变化 → `modify-ini`（Step 1/2/4）+ `ppl-create`（资源限额）；
- `media_cfg_*` 函数增删改名 → `ppl-create`（`references/repo-map.md`、`integration-seams.md`）；
- `sdk_hal_*.h` 结构/接口变化 → `ppl-create`（`capability-matrix.md`）+ `modify-ini`（Step 3）；
- `data/ini` 或模板 ini 键变化 → `modify-ini` + `sensor-adapt`（Step 5 字段映射）；
- sensor 目录/`settings.h` 变化 → `sensor-adapt`（Step 1/4 路径与枚举示例）；
- 任意 `.c/.h` 路径变化 → 三个 skill 的路径表。

### Step 3 机械刷新（可自动化的部分）

```bash
bash "$SK/scripts/apply_refresh.sh" "$ROOT"
```

只做"重生成即正确"的项，默认包括：

1. `ppl-create/scripts/scan_repo.sh --refresh-readonly`（重建 `references/repo-map.md`、
   `readonly.sha256`、`project.json`）；
2. `ppl-create/scripts/scan_capabilities.sh`（重建 `capability-matrix.md` 等）；
3. 三个 skill 的 `input/` 模板 ini 若与 `data/ini/` 基线同名模板漂移，报告提示但**不覆盖**
   （模板可能被 skill 有意裁剪过）。

脚本对每步打印 `[SKIP] / [RUN] / [FAIL]`，任一 `FAIL` 不中断后续项，最后统一返回非零。

### Step 4 引用校验（本 skill 的核心门禁）

```bash
python3 "$SK/scripts/flush_verify.py" --root "$ROOT"
```

扫描三个 skill 的 `SKILL.md`、`USAGE.md`、`scripts/*`、`references/*.md`、`templates/*`，
提取并逐个在当前树中验证：

- 形如 `src/...`、`data/ini/...`、`component/isp_proton/sensor/...` 的路径；
- `media_cfg_*` / `com_cfg_parse_*` / `sdk_hal_*` / `media_*` 的**函数名**（带 `(` 的形式）；
- 反引号中的 `SDK_HAL_*_S` / `COM_CFG_*_S` 结构体名；
- 模板 ini 的 `[section]` 与 key。

退出码：0 全部命中；1 有失效引用（打印 `skill:file:line -> 引用`）。
允许白名单：`references/readonly-allowlist.txt`（每行一个正则），以及 `flush_verify.py` 的
`ALLOWLIST`（如历史示例路径、外部 SDK 头文件）。

> 校验失败时**不要**为了让门禁变绿而删引用；先判断是"基线真的删了"还是"skill 写错了"，
> 再改 skill 或在报告中说明。

### Step 5 需要判断的修改

按报告 F 段逐条处理。典型动作：

| 差异 | 动作 |
|---|---|
| 函数改名/签名变化 | 改 `SKILL.md`、`references/repo-map.md` 生成逻辑、脚本里的函数名；保留旧名映射注释 |
| 结构体字段增删 | 改 `modify-ini` 的 Step 1/2 示例与 `sensor-adapt` 的字段映射表 |
| INI 键增删 | 改三个 skill 的模板与字段说明；同步 `platform-constraints` 中的示例键 |
| 路径/目录变化 | 改路径表与脚本常量；更新 `references/project.json` 的 `skill_dir` |
| 平台约束变化 | 只在 `platform-constraints.md` 增条目，不要回改 `sdk_hal`/`common` |

改完后重跑 Step 4；全绿后再跑一次 Step 2 生成最终报告。

### Step 6 输出总结

报告 `state/report-<timestamp>.md` 的 H 段（`flush_apply` 结束时写入）必须回答：

1. 基线从哪个 rev 到哪个 rev；
2. **改动了哪些 skill 文件**（路径 + 一句话原因）；
3. 哪些差异**未处理**（为什么，例如需要用户确认的新 ini 键语义）；
4. 校验结果：0 失效，或剩余的失效清单及处理计划；
5. 下一步：需要用户跑什么（例如重新生成某个场景做回归）。

## 3. 硬约束

1. 不修改只读层：`src/sdk_hal/`、`src/common/`、`data/ini/*/*.ini`、`Makefile`、`Makefile.dynamic`；
2. 快照与报告只写 `$SK/state/`，备份不可覆盖（时间戳目录）；
3. 不凭记忆断言"基线没变"：一切结论来自 `snapshot.json` 与 `flush_verify.py` 的实际输出；
4. 无板子也能跑完整流程（本 skill 不依赖板端）；
5. `state/` 加入 `.gitignore`（`scripts/apply_refresh.sh` 首次运行时补写），避免把本机路径与
   快照提交进库。

## 4. 目录

```text
data/skills/all_skill_flush/
├── SKILL.md
├── scripts/
│   ├── snapshot.py          # 采集/写快照（自动备份）
│   ├── diff_report.py       # 差异 + 影响矩阵 + 校验汇总
│   ├── flush_verify.py      # 引用存在性门禁
│   └── apply_refresh.sh     # 机械刷新（调用 ppl-create 的扫描脚本）
├── references/
│   └── fingerprint-schema.md # 快照字段定义与扩展方式
└── state/                   # 运行时生成：snapshot.json / backup/ / report-*.md
```
