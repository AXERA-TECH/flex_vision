# layer-rules — 各层改动权限

| 层 | 路径 | 权限 | 说明 |
|---|---|---|---|
| L1 | `src/main.c` | 原则上不改 | 仅当生命周期/参数解析确实需要时修改，并在契约中说明原因 |
| L2 | `src/media_<name>/` | **可改** | 新场景目录；cfg/flow/thread/cmd 放在此处；场景内 HAL 补充写成 `sdk_hal_add_*.c`（Makefile wildcard 收集），也可写进 6 个固定文件 |
| L3 | `src/sdk_hal/`（含 `common_sdk_hal/`） | **只读** | 任何修改均属违规 |
| L4 | `src/common/` | **只读** | 任何修改均属违规 |
| 配置 | `data/ini/` | **完全只读**（含新增） | 场景专用 ini 生成到 `data/skills/tmp/ppl-create/<scene>/`，不写 `data/ini/` |
| 构建 | `Makefile`、`Makefile.dynamic` | **只读** | 不新增库/安装项；源文件只允许场景内的 `sdk_hal_add_*.c`（Makefile 已用 wildcard 收集）；场景 ini 安装走 tmp 临时脚本 |

## 需要新的底层能力时

1. 先查 `references/capability-matrix.md`：
   - 已有 `sdk_hal_*` 封装且够用 → 直接调用（T1）。
   - 未封装 → 在场景内直接调用 SDK（T2）。两种落地位置：
     - 线程/取流类轻量代码写进 `media_thread_base.c`，资源/配置类写进 `media_cfg.c`；
     - 需要成体系的 L3 补充（例如 VIN 多 pipe、SDK 控制面）时，**新增 `sdk_hal_add_<module>.c/.h`**：
       `Makefile.dynamic` 已用 `media_$(PPL_SCENARIO)/sdk_hal_add_*.c` wildcard 收集，
       不需要改构建文件。basename 必须全局唯一（`OBJS` 按 `notdir` 扁平化）。
2. 现有 `sdk_hal_*` 的配置/流程不满足需求时：
   - **不要修改 sdk_hal**；
   - 在固定文件内实现新的应用路径，或组合已有的公开接口；
   - 在报告的“模块化改进建议”中说明未来应如何上提。

## 需要新的配置参数时

1. 先看现有 ini 键能否表达；能表达就**生成新的 ini**（`data/skills/tmp/ppl-create/<scene>/cfg_<scene>_<sensor>_<topology>.ini`）
   并调整已有键的值。现有 ini 文件不修改。
2. 没有对应的 ini 键 → 硬编码为 `media_cfg.h` 常量：
   ```c
   /* 需求：xxx；ini 中没有对应的键，因此按用户需求硬编码 */
   #define MEDIA_<FEATURE>_WIDTH   1280
   #define MEDIA_<FEATURE>_FPS     15
   ```
3. 在 `ppl_design.md` 的 `ini_plan` / `unsupported_params` 以及 `ppl_agent_adapt.md` 中逐条列出。
4. **不要把解析器不识别的键写进 ini**：`com_cfg_parse` 只读，遇到未知键会静默忽略，
   表现为“配置了但不生效”。

## 构建层只读与 ini 安装

`Makefile`、`Makefile.dynamic` 是**只读**的：不改 `SRCS`、不改 `CLIB`、不改 `INSTALL_ETC`，
也不新增 target。原因：构建文件的改动会影响所有场景和 UT/CI，且容易把临时需求固化进工程。

- 新场景的源文件：6 个固定文件名始终被收集；此外 `media_$(PPL_SCENARIO)/sdk_hal_add_*.c`
  由 wildcard 自动收集。**除这两类之外不要新增 `.c`**，其它新代码写进固定文件。
- 新 ini 的安装：不改 `INSTALL_ETC`，按 `templates/install_scene_ini.sh.tmpl` 在
  `<flex_vision>/data/skills/tmp/ppl-create/<scene>/` 生成临时脚本，
  在 `make p=AX650_emmc install` 之后执行，把 `data/skills/tmp/ppl-create/<scene>/cfg_<scene>*.ini` 拷到
  `ROOTFS_TARGET_PATH`/`etc`（默认 `<flex_vision>/../../../msp/out/etc`）。
  `tmp/` 已在 `.gitignore` 中，脚本不进版本库、可随时删除。
- 确实需要新增链接库（例如 `-lax_vdec`）：先确认 `Makefile.dynamic` 的 `CLIB` 是否已包含；
  没有则按下面“只读层例外（受控回灌）”申请，由维护者单独改构建文件，场景提交里不含该改动。

## 裁剪复制来的基线（用户两阶段决策）

目标：新的 PPL 应当读起来就是*这一条* Pipeline 的代码。客户不应该还要自己去过滤掉本场景从不启动的
基线功能。但**裁不裁、裁哪些，由用户决定**，不要自动删除。

1. **生成前决策**：在复制场景之前运行
   `python3 scripts/prune_report.py --stage pre --plan out/<scene>/plan.json`。
   Agent 把“必需 / 可裁剪”列表给用户，逐项确认 `keep` 或 `prune`，
   写进 `ppl_design.md` 的 `pruning.pre_decisions`。
2. **只裁剪用户确认的项**：复制场景时只删除 `prune` 项；用户没表态的保留，
   并在契约/报告里写“未决策，保留”。
3. **生成后决策**：代码能编译后运行
   `python3 scripts/prune_report.py --stage post --scene <name>`。
   把仍然残留但不属于数据流的功能再次列给用户，逐项确认，
   写进 `pruning.post_decisions`；只删除确认项。
4. 范围：`media_cfg.c`、`media_flow.c`、`media_thread_base.c`、`media_cmd.c` 及其头文件。
   删除时不要留下 `#if 0` 或注释掉的代码。
5. 六个固定文件必须保留。若整个模块都未使用（`media_stereo.c/.h`、`media_imu.c/.h`），
   只有用户确认 prune 后才缩成最小可编译桩，并附一行说明。
6. 在 `ppl_design.md`（`pruning.pre_decisions` / `post_decisions` /
   `removed_functions` / `stubbed_files` / `removed_cmd`）和 `ppl_agent_adapt.md`
   中记录决策与裁剪符号。
7. 关卡：`verify_change.sh` 报告无死静态/导出函数，且 `rg` 在 `src/media_<name>/` 下找不到任何
   对已裁剪符号的引用。

## 只读层例外（受控回灌）

有些需求无法只在 L2 解决，例如：

- VIN FBC 输入要求 stride 256，而 `sdk_hal_sensor.c` 固定为 128；
- IVPS 通道 crop 被 `sdk_hal_ivps.c` 写死为 `bCrop = FALSE`；
- 新增参数确实需要 `com_cfg_parse` 认识新 key。

遇到这类情况，**不要静默违规，也不要直接停止**。按下面流程申请受控回灌：

1. 先确认是否能用 `hal_add` / 场景内组合绕过；能绕过就不改 L3/L4。
2. 在 `ppl_design.md` 增加 `backport_requests`，每项写清：文件、函数、最小改动、原因、影响面、验证方法。
3. 在 `references/backports/` 放一个 patch/diff 片段（可选，推荐）。
4. 在交付报告第 7 节列出回灌清单，并注明“本场景依赖该回灌”。
5. 把该文件路径加入 `references/readonly-allowlist.txt`（每行 `路径 # 原因`）。
   `verify_change.sh` 只对**未登记**的只读层改动报 FAIL；登记项降级为 WARN 并列出。
   构建层回灌（`Makefile` / `Makefile.dynamic`）同样通过这里登记，由维护者单独提交。
6. 回灌必须单独提交、单独验证；不要把 L3 改动混在场景提交里。

## 与 plan / check 的关系

- `compile_plan.py` 生成 `plan.json`（编号、资源、ini、代码增量、验收）；
- `check_plan.py` 检查 plan ↔ 代码 ↔ ini ↔ Makefile 是否一致；
- `verify_change.sh` 在末尾自动调用 `check_plan.py`；
- **不要**手工维护“计划”和“代码”两份事实；冲突时以 plan + 代码证据为准，并更新 plan。

## 禁止项（由 G3 检查）

- 修改 `src/sdk_hal/` 或 `src/common/`。
- 修改 `Makefile` / `Makefile.dynamic`（`SRCS` / `CLIB` / `INSTALL_ETC` / target 均不允许）。
- 修改 `data/ini/*/*.ini`（包括在其中新增场景 ini）。
- 跨 `media_*` 目录的 `#include` 或路径引用。
- 在场景目录新增 `sdk_hal_add_*.c` 之外的 `.c`（Makefile 不会编译它）。
- 在 `.c` 文件中散落魔法数字（应统一收敛为宏）。

## 允许的“新增”

- 在 `media_<name>/` 内新增头文件（`.h`）、新增 `sdk_hal_add_*.c/.h`，或把新代码写进 6 个固定文件；
  其它 `.c` 不要新增。
- 在 `data/skills/tmp/ppl-create/<scene>/` 中生成场景专用 ini，只使用已有键（不写 `data/ini/`）。
- 在 `<flex_vision>/data/skills/tmp/ppl-create/<scene>/` 新增临时安装/部署脚本（不进版本库）。

## 经验法则

> 能复用就复用；不能复用时，把差异限制在 `media_<name>/` 内；
> 无法限制的部分写入“模块化改进建议”，不要触碰下层。
