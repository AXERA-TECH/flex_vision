# 基线快照字段定义（fingerprint schema 1）

`state/snapshot.json` 是"应用 skill 依赖的基线事实"的单一真相。**不要手改**；
需要新增采集项时改 `scripts/snapshot.py` 并把 `schema` 加一。

## 1. 顶层字段

| 字段 | 含义 | 用途 |
|---|---|---|
| `schema` | 快照格式版本 | 比对新旧快照前先校验，不一致时提示重建 |
| `generated_at` | 生成时间（本地时区） | 报告标题、备份目录 |
| `project_root` / `repo_root` | 工程根 / 代码仓库根（相对路径：`project_root` 相对 `repo_root`，`repo_root` 为 `.`） | 校验是否在同一棵树 |
| `git_rev` / `git_branch` | 版本锚点 | 报告 A 段、`git log old..new` |
| `read_only` | 只读层清单 | 刷新时禁止改动这些路径 |
| `files` | 依赖面文件的 sha256 | 文件增删改检测 |
| `symbols.functions` | `{name: {file, signature}}` | 函数增删/签名变化 |
| `symbols.structs` | `{name: {file, fields[]}}` | 结构体字段变化 |
| `ini` | `{ini_path: {section: [keys]}}` | INI 段/键变化 |
| `sensor` | driver 目录、`settings.h`、已编译 `.so` | sensor-adapt 路径与枚举 |
| `skills` | `data/skills/` 下的目录名 | 校验三个 skill 是否存在 |

## 2. 采集面（哪些文件进 `files`）

由 `snapshot.py` 的 `FILE_GLOBS` 定义：

- `src/sdk_hal/**/*.{h,c}`、`src/common/*.{h,c}`、`src/media_front_ppl/*.{h,c}`
- `data/ini/*/*.ini`
- `data/skills/modify-ini/input/*.ini`、`data/skills/sensor-adapt/input/*.ini`

新增依赖面（例如 `src/media_qizhen`）时，追加 glob 并重跑 Step 1。

## 3. 符号提取规则

- 函数：匹配 `返回类型 名字(参数) {`，名字前缀在
  `("media_cfg_", "com_cfg_parse_", "sdk_hal_", "media_")` 内；
  签名做空白归一化后存储（`a,\n b` → `a, b`）。
- 结构体：`typedef struct { ... } NAME;`，NAME 前缀在
  `("SDK_HAL_", "COM_CFG_", "MEDIA_CFG_", "MEIDA_CFG_", "AX_VENC_", "AX_IVPS_")` 内；
  字段取该 typedef 块内的 `type name;`（含数组声明，忽略嵌套 `{}` 内的成员）。
- 注释先剥离，避免注释里的示例函数被当成真实符号。

## 4. INI 提取规则

- 段：行首 `[name]`；
- 键：段内行首 `key =`（忽略 `;` 注释行）；
- 值不采集（值变化不影响 skill 的字段说明，只影响具体场景 ini）。

## 5. 差异与影响的对应

`diff_report.py` 产出 12 类差异，映射表在 `IMPACT_RULES`：

| 差异类别 | 主要受影响 skill |
|---|---|
| `file_*`（sdk_hal / common / media_front_ppl / data/ini / input） | ppl-create、modify-ini、sensor-adapt |
| `func_added` / `func_removed` | ppl-create（repo-map）、modify-ini（消费点） |
| `func_sig` | ppl-create（integration-seams）、modify-ini（解析示例） |
| `struct_added` / `struct_removed` / `struct_fields` | modify-ini、sensor-adapt、ppl-create |
| `ini_sec` / `ini_key` | modify-ini、sensor-adapt |
| `sensor_driver` | sensor-adapt |

## 6. 校验白名单

`flush_verify.py` 只检查"看起来是代码"的引用（反引号与 fenced code block）。白名单来源：

1. `ALLOWLIST`（脚本内）：模板占位符 `src/media_<name>`、`data/skills/tmp/`、
   `component/isp_proton/sensor/<vendor>`、用户自带的 `cfg_template.ini`；
2. `ppl-create/references/readonly-allowlist.txt`（若存在，逐行正则）。
   用于放"历史示例路径/外部 SDK 头文件"这类合法但不在树内的引用。

## 7. 扩展方式

1. 改 `snapshot.py` 的 `FILE_GLOBS` / 前缀元组 / 采集函数；
2. `SCHEMA += 1`；
3. 在本文件补字段说明；
4. 重跑 `snapshot.py --write`（会备份旧快照），再跑 `diff_report.py`。
   schema 变化会被记为一次大差异，属预期。
