# 平台画像（platforms）

`data/skills/` 下所有 skill 共用的**单一事实源**。一个 skill 启动时先确定平台，再读本目录下对应平台的
`profile.json`（脚本用）与 `rules.md`（Agent 用），后续的构建命令、产物路径、板端运行路径、能力开关、
sensor 目录布局、INI 约定和验证判据都以画像为准，不再写死在 SKILL.md 里。

## 目录

```text
data/skills/platforms/
├── README.md            # 本文件
├── resolve.py           # 平台解析器（脚本/Shell 共用）
├── ax615/
│   ├── profile.json     # 机器可读字段
│   └── rules.md         # 规则/约束/方法/验证判据
├── ax650/
│   ├── profile.json
│   └── rules.md
└── ax637/
    ├── profile.json
    └── rules.md
```

## 平台解析优先级

1. 用户本轮显式给出：`ax615` / `ax650` / `ax637`，或 `AX615_nand`、`AX650_emmc`、`ax637_demo_only_emmc` 这类构建键；
2. 环境变量 `FV_PLATFORM`；
3. 工程构建配置（`build/projects/`、`build/platforms/`，由调用方传给 `resolve.py --project`）。

**无法唯一确定时必须问用户一次，不要默认 AX650，也不要从板子 IP 猜。**
同一会话内已经确定过平台时，后续步骤直接复用，不要反复追问。

## 用法

```bash
# 人/Agent 阅读
python3 data/skills/platforms/resolve.py --platform ax615        # 摘要
python3 data/skills/platforms/resolve.py --project AX615_nand    # 从构建键推导
python3 data/skills/platforms/resolve.py --list                  # 列出平台

# Shell 消费（注意用 eval）
eval "$(python3 data/skills/platforms/resolve.py --platform ax615 --export)"
echo "$PLATFORM $PROJECT $BUILD_CMD $BINARY $LIB_PATH $SMOKE_INI"

# 脚本消费
python3 data/skills/platforms/resolve.py --platform ax615 --json
```

`--export` 输出：

| 变量 | 含义 |
|---|---|
| `PLATFORM` | `ax615` / `ax650` / `ax637` |
| `PLATFORM_PROFILE` | `profile.json` 的绝对路径 |
| `PROJECT` | 默认构建键（如 `AX615_nand`） |
| `BUILD_CMD` / `INSTALL_CMD` | 构建/安装命令 |
| `OUT_DIR` / `BINARY` | 产物目录与可执行文件 |
| `LIB_PATH` | 板端运行时库路径（`:` 分隔） |
| `SMOKE_INI` | 冒烟 ini 文件名 |
| `KERNEL_HZ` | 预期内核 HZ（以 `device.py` 实测为准） |

退出码：`0` 解析成功；`2` 未给出或无法唯一确定（此时 skill 必须问用户）。

## profile.json 字段

| 段 | 内容 |
|---|---|
| `platform` / `display_name` / `aliases` | 规范名与所有可接受的别名、构建键 |
| `build` | `project_keys`、`default_project`、`command`、`install_command`、工具链、架构、libc、位宽、`out_dir`、`binary`、`etc_dir` |
| `runtime` | 板端 `bin_dir` / `etc_dir` / `lib_paths`、`kernel_hz`、网络限制 |
| `capabilities` | SKEL / IVES / Stereo / SerDes / TCM / Vsync / IMU、H.264/H.265/JPEG、通道上限、`proc_ax_proc` |
| `sensor` | 驱动根目录、tuning bin 根目录、AI-ISP model 目录、model 后缀、INI 编码约定 |
| `smoke` | 冒烟 ini、预期链路与拉流地址 |
| `quirks` / `open_questions` | 已知坑与尚未验证的项 |

数值型能力以 `src/sdk_hal/platform/<chip>/platform_caps.h` 为准；画像只是它的可读投影，两者冲突时以代码为准。

## 新增平台

1. 复制一个最接近的平台目录，改 `profile.json` 的 `platform` / `aliases` / `build` / `runtime` / `capabilities` / `sensor`；
2. 写 `rules.md`：构建、部署、能力、sensor 路径、INI 约定、平台专属约束、冒烟判据、未验证项；
3. 跑 `python3 resolve.py --platform <新平台>` 确认可解析；
4. 在 `src/sdk_hal/platform/<chip>/` 补齐 `platform.mk` 与 `platform_caps.h`（构建门禁
   `data/sh/check_platform_consistency.sh` 会检查）；
5. 更新需要接线的 skill 的 Step 0（照抄现有 skill 的“平台选择”段即可）。

## 维护规则

- 平台相关的**命令、路径、能力**只写在本目录；SKILL.md 不再新增具体的 `p=AX...`、`/soc/lib`、`arm_uclibc` 等字面量。
- SKILL.md 中标 `[AX650]` 的段落是 AX650 的参考实现，其他平台以画像为准。
- 改动 `platform_caps.h` 或构建布局后，同步更新对应 `profile.json` 并在 `rules.md` 记日期与板端证据。
