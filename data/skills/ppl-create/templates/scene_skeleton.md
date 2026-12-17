# scene_skeleton — 新场景的复制与构建清单

## 1. 复制基线

```bash
cd <flex_vision>
cp -r src/media_front_ppl src/media_<name>
```

以下 6 组文件必须一起复制（`Makefile.dynamic` 按固定文件名选择，缺一不可）：

| 文件 | 用途 |
|---|---|
| `media_cfg.c/h` | 配置与资源规划 |
| `media_flow.c/h` | 生命周期编排 |
| `media_thread_base.c/h` | 各通道的取帧/取流线程 |
| `media_imu.c/h` | IMU 采集（`main.c` 直接引用这些符号） |
| `media_cmd.c/h` | TCP CMD / `-c` 命令 |
| `media_stereo.c/h` | 双目深度线程（`media_flow` 引用这些符号） |

> 不要只复制“增量”文件：`main.c` 和 `media_flow.c` 会直接引用上述符号，
> 而 `Makefile.dynamic` 只按 `media_$(PPL_SCENARIO)/<fixed file name>` 收集源文件。

## 2. 生成场景专用 ini

现有 `data/ini/*/*.ini` 是**只读**基线。每个新场景生成一个新的 ini，但**不再放进 `data/ini/`**：
新 ini 是运行期产物，统一生成到 `data/skills/tmp/ppl-create/<scene>/`（该目录已 gitignore）。
优先用 `apply_params.py`，它只改已有键并校验取值范围：

```bash
mkdir -p data/skills/tmp/ppl-create/<scene>
python3 <skill>/scripts/apply_params.py \
    --card input/<scene>.yaml \
    --ini data/ini/<closest existing ini> \
    --out data/skills/tmp/ppl-create/<scene>/cfg_<scene>_<sensor>_<topology>.ini
```

也可以手工复制后只改值：

```bash
mkdir -p data/skills/tmp/ppl-create/<scene>
cp data/ini/<closest existing ini> \
   data/skills/tmp/ppl-create/<scene>/cfg_<scene>_<sensor>_<topology>.ini
```

- 只调整 `COM_CFG_INI_S` 中已有键的值（分辨率、帧率、码率、相机路数、同步模式等）。
- 不要添加解析器不识别的键。
- 需求中 ini 无法表达的参数，硬编码进 `media_cfg.h`，并列入契约的 `unsupported_params`。
- `plan.ini_plan` 给出了模板、新文件名和 `changed_keys`；以它为准。
- **不要改 `Makefile.dynamic` 的 `INSTALL_ETC`**。需要让 ini 随 `make install` 落地时，
  单独生成临时安装脚本（`tmp/` 不进版本库）：

  ```bash
  mkdir -p data/skills/tmp/ppl-create/<scene>
  cp <skill>/templates/install_scene_ini.sh.tmpl \
     data/skills/tmp/ppl-create/<scene>/install_scene_ini.sh
  bash data/skills/tmp/ppl-create/<scene>/install_scene_ini.sh <scene>   # 在 make install 之后跑
  ```

## 3. 记录基线

把以下内容写入 `ppl_design.md`：

```yaml
baseline: media_front_ppl
baseline_version: <git commit or file hash at copy time>
```

## 4. 裁剪基线（强制）

首次编译通过后，根据数据流推导出本场景永远不会执行到的基线代码，并在功能改动**之前**删除：

- `media_cfg.c`：未使用的配置构建函数（IVPS/RGN/SKEL/IVES/grid/JPEG/UVC/stereo/link）及其辅助函数；
- `media_flow.c`：未使用的 setup/teardown 步骤；
- `media_thread_base.c`：未使用的线程实现及启停接口；
- `media_cmd.c`：未使用的命令、分发分支和命令辅助函数；
- 头文件：所有被删除符号的原型、文档注释和注释。

保留六个固定文件。若 `media_stereo.c/.h` 或 `media_imu.c/.h` 未使用，裁剪为最小可编译桩。
在 `ppl_design.md`（`pruning`）中记录被删除的符号；`verify_change.sh` 必须报告无死函数，
且 `rg` 找不到任何对被裁剪符号的引用。

## 5. 构建注册（构建文件只读）

- `Makefile` / `Makefile.dynamic` **不得修改**：不改 `SRCS`、不改 `CLIB`、不改 `INSTALL_ETC`。
- 6 个固定文件由 `PPL_SCENARIO=<name>` 自动选择，无需注册；**其文件名不得更改**。
- 场景目录额外只允许 **`sdk_hal_add_*.c`**（Makefile 已用 wildcard 收集，用于场景内 L3 补充）；
  其它 `.c` 不会被编译。basename 必须全局唯一（`OBJS` 按 `notdir` 扁平化）。
  轻量代码仍优先写进固定文件：线程/取流类放 `media_thread_base.c`，资源/配置类放 `media_cfg.c`。
- 需要新库时先查 `Makefile.dynamic` 现有 `CLIB`；没有则该需求按 `layer-rules.md` 的受控回灌处理，
  不要自己改构建文件。
- 每次切换场景前执行 `make clean`（P-01）。

## 6. 初始化契约

```bash
cp <skill>/templates/ppl_design.md src/media_<name>/ppl_design.md
cp <skill>/out/<name>/plan.json src/media_<name>/ppl_plan.json
```

填写完成后，先通过 G1/G2，再编写代码。`plan.json` 是编号/资源/ini 的唯一事实源；
`ppl_design.md` 的 `dataflow` 必须与 `plan.links` 一致。

## 7. 复制后立即验证

```bash
make p=<PROJECT> PPL_SCENARIO=<name> clean all -j$(nproc)
```

在任何功能改动之前，必须先编译通过，以确认基线骨架完整。
生成 ini 后可以先跑一次：

```bash
python3 <skill>/scripts/check_plan.py --plan <skill>/out/<name>/plan.json
```

此时 `check_plan.py` 报的代码项可能还是 WARN（代码未改完），但 ini/骨架项应当先通过。

## 8. 收尾

```bash
python3 <skill>/scripts/check_plan.py --plan <skill>/out/<name>/plan.json
bash <skill>/scripts/verify_change.sh <name>
bash <skill>/scripts/sync_baseline.sh <name>
```

- `check_plan.py` 必须无 FAIL；动态代码无法静态确认的项会报 WARN，需人工确认。
- `verify_change.sh` 必须全部通过（只读层指纹与构建文件、对称性、契约、plan 一致性）。
- 把 `sync_baseline.sh` 得到的差异列表写入交付报告，并提醒维护者后续回合。
