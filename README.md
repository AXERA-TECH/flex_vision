<p align="center"><strong>简体中文</strong> | <a href="README.en.md">English</a></p>

<p align="center">
  <a href="https://www.axera-tech.com"><img src="docs/assets/axera-logo.svg" width="230" alt="AXERA 爱芯元智" /></a>
</p>

<h1 align="center">flex_vision</h1>

<p align="center"><strong>AXERA 爱芯元智 · 统一媒体服务参考工程</strong></p>

<p align="center">统一媒体服务参考工程，提供从 Sensor 接入、图像处理、编码、AI 分析到 RTSP/UVC 输出的完整链路。</p>

<p align="center"><strong>适用平台：</strong>AX650 / AX615 / AX637 · <strong>当前基线 PPL：</strong><code>src/media_front_ppl</code>（<code>PPL_SCENARIO</code> 默认 <code>front_ppl</code>）</p>

---

## 1. 应用背景

`flex_vision` 是面向 AX650 / AX615 / AX637 的统一媒体服务参考工程。它用**一套 L1/L2/L4 代码**覆盖三颗 SoC，把平台差异收敛到 L3 HAL 与 `platform_caps`，提供从 Sensor 接入、图像处理、编码、AI 分析到 RTSP/UVC 输出的完整链路。

链路分两类：

- **视频主链路**：`Sensor / VIN -> IVPS（裁剪 / 缩放 / 多路 tap）`，IVPS 输出：
  - `VENC / JPEG -> RTSP / UVC`
  - `SKEL / IVES 分析`
  - `grid 拼接画布 -> VENC -> RTSP`
- **独立链路**：
  - Stereo Depth：GDC + NPU 深度计算，独立线程
  - IMU：内核驱动直连传感器 + 采样线程，不经过 IVPS
  - Audio：AI / AENC / ADEC / AO，独立音频通路

### PPL 链路结构图（AX650 / AX615 / AX637）

![flex_vision 三平台 PPL 链路结构图](docs/ppl_topology_3platform.svg)

> 图中展示三平台统一的 `Sensor → VIN/ISP → IVPS → VENC/分析/拼接 → RTSP/UVC` 主链路，以及各平台在相机数、IVPS/VENC 上限、AI 分析、Stereo、同步方式和源压缩策略上的差异。

### 使用场景

| 场景 | 说明 |
|---|---|
| 客户原型参考 | 用一份参考 ini 快速拉起 N 路 Sensor、编码、RTSP 预览、OSD、AI 分析或拼接，作为客户产品原型的起点 |
| 标杆对照 | 同一套场景与配置在平台 demo 板上运行，作为参考对照给客户提供标杆 |
| 平台评估 | 在标杆场景基础上增加关键指标评估测试，如内存、带宽、性能，快速出测试报告 |
| 生成定制 PPL | 用上位机 ini 工具快速搭数据驱动 `[pathN]` 拓扑；或用 `ppl-create` skill 新建独立业务场景 `src/media_<scene>/` |

## 2. 基线 PPL 支持的功能

### 2.1 功能清单

- **多路视频输入**：1 ~ N 路 Sensor（AX650 最多 8 摄、AX615/AX637 最多 4 摄），支持 MIPI 物理层、SDR/HDR、分辨率配置；AX650 额外支持 SerDes，AX637 支持 sub-LVDS（如 IMX273 8-lane）。
- **多摄同步**：AX650 支持 PWM / GPIO / TCM 硬件同步；AX615 走自由运行（`sync_mode=0`）；AX637 支持 **AX TSF 无线同步**（`[wireless_sync] enable=1`，`ax_frame_pulse.ko` 自动加载）、本地 `LPWM0_08` 触发或 Sensor Master 自由运行。
- **IVPS 处理**：每 Sensor 一个 IVPS group（AX650 8 grp × 5 chn、AX615 3 grp × 5 chn、AX637 4 grp × 6 chn），主码流、grid tap、SKEL/IVES tap、用户 tap 可独立配置分辨率与帧率；AX615 额外支持 SCL type / cascade 与 low-memory link（128 行 ring）；AX637 支持 VPP 上采样与 VIN 旋转（`switch_rot`）。
- **编码**：AX650 / AX615 支持 H.264 / H.265 / JPEG / MJPEG；AX637 支持 H.264 / JPEG / MJPEG（**不支持 H.265**）；支持 CBR / VBR / AVBR / CVBR / FIXQP、GOP、码率；MJPEG 是否接受 FBC 输入按平台（AX615/AX637 支持，AX650 拒绝，JPEG path 需 `fbc=0`）。
- **输出**：RTSP（端口 8554，`axstream<VENC chn>`）；UVC 输出路径由 `com_uvc` 提供，按板端 USB gadget 配置使用。
- **Grid 拼接**：多路 tile 拼成画布后送独立 VENC 通道输出；AX615 开启 grid 时 grid OSD 不可用（`AX_IVPS_DrawOsd` 返回 `0x800d010a`），其它平台按 OSD/RGN 配置支持。
- **AI 分析**：SKEL（目标检测）、IVES（运动检测）；AX650 / AX615 支持，AX637 无此能力（编译为空实现）。
- **Stereo Depth**：AX650 支持双目深度推理架构（VIN 取帧 → GDC Work → NPU）；AX615 / AX637 不支持。
- **IMU**：AX650 支持 BMI088 / ICM45686 等，AX615 支持（按板端驱动配置），AX637 `[IMU]` 默认关闭、不作为通用能力。
- **Audio**：三平台均提供 AI/AENC 与 ADEC/AO 辅助通路（best effort，失败不阻塞视频主链路）。
- **数据驱动拓扑**：`[pathN]` 一条 path = 一个 IVPS 输出通道，`func=venc/skel/ives/user/stitch_src`；编码器、IVPS 通道、公共 VB 池自动分配；AX637 VPP 上采样输出超过 sensor 几何时需独立非压缩 VB 池。
- **运行时 CMD**：`flex_vision -c status`、`-c help`，以及 `switch_res` / `switch_hdr` / `switch_rot` / `capjpeg` / `dumpjpeg` / `quit` 等场景命令（部分命令按平台能力支持或拒绝）。

#### 三平台能力概览

| 能力 | AX650 | AX615 | AX637 |
|---|---|---|---|
| 相机 / VIN 通道 | 8 / 16 | 4 / 16 | 4 / 6 |
| IVPS group / 每 group 通道 | 8 × 5 | 3 × 5 | 4 × 6 |
| VENC 上限 | 64 | 16 | 8 |
| 编码 | H.264 / H.265 / JPEG / MJPEG | H.264 / H.265 / JPEG / MJPEG | H.264 / JPEG / MJPEG（无 H.265） |
| SKEL / IVES | 支持 | 支持 | 不支持 |
| Stereo / GDC Work | 支持 | 不支持 | 不支持 |
| SerDes | 支持 | 不支持 | 不支持 |
| 同步 | PWM / GPIO / TCM | 自由运行 | TSF 无线同步 / 本地 LPWM0_08 / Sensor Master 自由运行 |
| IMU | 支持（BMI088 / ICM45686） | 支持（按板端驱动配置） | `[IMU]` 默认关闭，不作为通用能力 |
| 链接 / 内存特点 | 源压缩 NONE，Link 全帧模式 | 源 FBC LOSSY L4，low-memory link（128 行 ring） | 源压缩 NONE，Link 全帧模式；支持 VIN 旋转、VPP 上采样 |

## 3. 执行方法说明

### 3.1 构建

- 三平台共用同一份 `flex_vision` 源码，放置在各 SDK 的 `msp/sample/flex_vision` 下构建。
- 构建入口为 `Makefile` + `Makefile.dynamic`，按平台选择 `src/sdk_hal/platform/<chip>/platform.mk` 中的源文件、include 路径和链接库；默认 `SDK_ROOT` 为工程上三级（SDK 根目录），工程不在 SDK 树内构建时需显式传 `SDK_ROOT=<sdk_root>`。
- 工程内已提供对应平台的参考 ini（`data/ini/ax615` / `data/ini/ax650` / `data/ini/ax637`）和离线 ini 生成工具。

```bash
cd <sdk_root>/msp/sample/flex_vision

# 先确认当前 SDK 支持哪些编译型号，按目标设备选择匹配的型号
make plist

# AX650（示例：p=AX650_emmc，请以 make plist 输出的型号为准）
make p=AX650_emmc PPL_SCENARIO=front_ppl clean all -j$(nproc)
make p=AX650_emmc install

# AX615（示例：p=AX615_nand，请以 make plist 输出的型号为准）
make p=AX615_nand clean all -j$(nproc)
make p=AX615_nand install

# AX637（示例：PLAT=ax637_demo_only_emmc，请以 make plist 输出的型号为准）
make PLAT=ax637_demo_only_emmc clean all -j$(nproc)
make PLAT=ax637_demo_only_emmc install
```

- 编译型号（`p=` / `PLAT=`）不固定，随 SDK 和设备型号变化，必须先用 `make plist` 确认并与目标设备匹配。
- `PPL_SCENARIO` 默认 `front_ppl`；切换场景时必须 `make clean`（目标文件按 `notdir` 扁平化，同名目标会互相覆盖）。
- `install` 会按平台安装可执行文件、参考 ini、`data/res` 资源以及平台所需的 KO（如 AX637 的 `ax_frame_pulse.ko`）到 rootfs 目标路径。
- 运行态查询：`/opt/bin/flex_vision -c status`。
- RTSP 地址：`rtsp://<板端IP>:8554/axstream<VENC chn>`。

## 4. PPL 生成

PPL 生成有两条路径：**上位机 ini 工具**（快速搭/改拓扑，产出可运行 ini）和 **ppl-create skill**（新增独立业务场景源码）。两者都遵循现有 `data/ini` 只读、构建文件只读、`[pathN]` 数据驱动的约定。

### I. 上位机生成定制化 ini 工具说明

工具：`data/tools/ini_gen/data_driven_config_generator.html`

- 单文件、离线、自包含；用 Chrome / Edge 直接打开即可，无需起服务或联网。
- 支持 AX650 / AX615 / AX637 三平台能力校验、导入现有 ini、从零新建、`[pathN]` 拓扑编辑、三平台对比与导出。

工具初始界面：第 0 步选择 AX650 / AX615 / AX637，导入现有 ini 或新建空白配置。

#### 使用步骤

- **1. 选择目标平台**：第 0 步选择 AX650 / AX615 / AX637；平台决定生成的 ini 中的 `platform` 与 `[platform] PLAT_FORM`（运行时按 `[platform] PLAT_FORM` 校验平台匹配），以及校验用的通道/分辨率上限。
- **2. 导入现有 ini**：点击 `Choose File` 选择 `data/ini/<platform>/cfg_*.ini`，或把内容粘贴到下方文本框；先点「校验 ini」查看错误/告警/提示，再点「导入到表单」。
- **3. 从零新建**：点「新建空白配置」，到第 3 步用「+ 添加 path」逐条添加输出。
- **4. 全局参数（第 1 步）**：`tuning_bin_path`、`sns_drv_path`、`ppl_type`、`sync_mode`、`sync_fps`；通常保持默认。
- **5. Sensor（第 2 步）**：设置 `sensor_num`，逐路填写 sensor 字段；可用「把 sensor0 复制到其余路」，再改各路的硬件接线（`nDevNode / nResetGpio / nRxDev / nDevId / nPipeId` 等）。
- **6. 输出通道（第 3 步）**：用「+ 添加 path」选择类型：
  - 主码流（H.264/H.265 视频）
  - 子码流（较小分辨率视频）
  - MJPEG 抓拍（JPEG 编码）
  - 骨骼/车辆检测（SKEL）
  - 运动检测（IVES）
  - 用户自定义算法
  - 拼接画布源（STITCH_SRC）

  支持「复制末条 path」「随机生成」；下方 path 表会实时显示 sensor/grp/chn、分辨率、func、编码、link/FBC/OSD、RTSP 号，并绘制 PPL 链路图。

导入 ini 后，工具会显示校验结果和 path 表，并自动绘制 Sensor -> IVPS -> VENC/SKEL/IVES -> RTSP 的 PPL 链路。

path 表逐条显示 sensor/grp/chn、分辨率与帧率、func、编码、link/FBC/OSD、RTSP 号，以及 IVPS 引擎/滤波、VENC 组和内存估算等自动分配结果。

- **7. 校验（第 4 步）**：查看错误/告警；可展开「三平台通用性对比」，用同一份拓扑按 AX615/AX650/AX637 分别校验，提前发现平台能力越界。
- **8. 生成（第 5 步）**：点「生成 ini」，修改文件名后「下载 .ini」或「复制」。
- **9. 部署运行**：把 ini 放到板端 `/opt/etc/`，按第 3 章命令启动 `flex_vision -p /opt/etc/<cfg>.ini`。

### II. ppl-create skill 使用说明

工程内位置：`data/skills/ppl-create/`。用途是让 Agent 按自然语言需求，在 `src/media_<scene>/` 下生成一个独立 PPL 场景，并完成配置生成、编译检查和可选上板验证；**不改基线 `media_front_ppl`**。

#### 1. 获取 skill（二选一）

**方式 A：直接告诉 Agent skill 路径（不安装）**

在 flex_vision 工程根目录打开 Claude Code，直接对 Agent 说：

```text
请阅读并严格按 data/skills/ppl-create/SKILL.md 执行，
帮我新建一个 PPL 场景。
```

也可以给 skill 目录的绝对路径。若需要上板验证，再同时提供 `data/skills/board_ai_test/`。

**方式 B：安装到 Claude Code 全局 skills 目录（推荐长期使用）**

```bash
cd <sdk_root>/msp/sample/flex_vision

# 安装 ppl-create（按 SKILL.md 的 name 安装为 ppl-create）
# 同时安装 board_ai_test，便于后续上板验证
bash data/skills/install.sh board_ai_test ppl-create
```

脚本默认以软链接安装到 `~/.claude/skills/`；如需复制安装：

```bash
bash data/skills/install.sh --copy board_ai_test ppl-create
# 已有同名安装时覆盖（会先备份 .bak.<时间>）
bash data/skills/install.sh --force board_ai_test ppl-create
```

安装后确认：

```bash
ls ~/.claude/skills/
# 应包含 ppl-create 及 board_ai_test 对应目录
```

安装完成后，在 flex_vision 工程根目录打开 Claude Code，直接输入 `/ppl-create`，或说「用 ppl-create skill 新建一个 PPL 场景」。如果客户端未自动加载 skill，仍可直接说「阅读 `data/skills/ppl-create/SKILL.md` 并严格按它执行」。

#### 2. 启动前准备

- 在 flex_vision 工程根目录启动（即包含 `src/media_front_ppl/` 和 `Makefile.dynamic` 的目录）。
- 平台（AX615 / AX650 / AX637）和工程根由 Agent 自动解析；它还会自动执行事实生成和构建状态探测，**不需要用户手动跑 `factgen.sh` / `resolve.py`**。
- 如果无法确定平台或工程根，Agent 会只追问一次。
- Skill 的临时文件统一放在 `data/skills/tmp/ppl-create/<scene>/`（可用环境变量 `PPL_TMP_ROOT` 覆盖）。

#### 3. 用自然语言描述需求

不需要先写 YAML。直接描述业务意图，建议包含：

- **目标平台**：AX615 / AX650 / AX637（或构建键，如 `AX650_emmc`）
- **场景目的**：单摄 IPC、多摄同步、双摄画中画、e-zoom、拼接、抓拍等
- **Sensor**：型号、数量、接线方式（如已知）
- **输出链路**：主码流 / 子码流 / JPEG / SKEL / IVES / 用户自定义 tap 的数量与规格
- **分辨率、帧率、编码、码率**，以及连接方式（`link=1` 或 `link=0`）
- **输出方式**：RTSP / UVC、端口、通道号
- **约束与验收**：延迟、内存、OSD/RGN、同步方式、是否上板验证
- 不确定的项可以先不写，Agent 会追问补齐。

示例：

```text
用 ppl-create 新建一个 AX650 场景：
2 路 IMX678，4K30 H.265 主码流 + 1 路 SKEL 1280x720@15，输出 RTSP。
```

```text
用 ppl-create 新建一个 AX615 场景：
1 路 SC438HAI，2688x1520@30 H.265 主码流 + 720x576@30 H.264 子码流 + JPEG 抓拍，
输出 RTSP。
```

```text
用 ppl-create 新建一个 AX637 场景：
1 路 OG05B10，2592x1944@30 H.264 主码流，输出 RTSP。
```

> 注意各平台能力差异：AX637 不支持 SKEL / IVES / H.265 / Stereo / SerDes，且 VENC 上限为 8；AX615 不支持 Stereo / SerDes / TCM / PWM；AX650 能力最全。Agent 会按 `platform_caps` 自动校验并在需求越界时指出。

#### 4. Agent 解析并生成需求卡

1. Agent 检查需求是否闭环（数据源 → 处理 → 输出、平台能力、资源、连接方式），缺什么问什么。
2. 信息齐全后生成需求卡 YAML（`input/<scene>.yaml`），内容包括：
   - 平台 / 板型、工程根、构建状态
   - Sensor 数量、型号、接线（dev / pipe / RX / I2C / lane / master-slave）
   - 处理拓扑与每路输出规格
   - 输出方式与验收标准

需求卡是后续生成与验收的**统一确认基线**。

#### 5. 确认需求卡

你只需要检查并确认需求卡（或回复要修改的字段），重点看：

| 内容 | 用户确认什么 |
|---|---|
| Sensor | 数量、型号、接线（dev/pipe/RX/I2C/lane）、master/slave |
| 拓扑 | 每个 sensor 经过哪些处理、几路输出、link/frame 方式 |
| 输出 | RTSP/UVC、编码、分辨率、帧率、码率 |
| 约束 | 平台/板型、延迟、内存、同步、OSD/算法开关 |
| 验收 | 期望日志、/proc 计数、RTSP 可拉流、帧率/丢帧 |

确认后，Agent 严格按需求卡执行；后续如需调整，先改需求卡再重新生成。

#### 6. 确认后自动生成 PPL

Agent 自动完成：

1. 生成确定性计划（`data/skills/tmp/ppl-create/<scene>/plan.md` 等）
2. 生成场景代码：`src/media_<scene>/`（6 个固定文件 + 可选 `sdk_hal_add_*.c/h` + 场景文档）
3. 生成场景 ini 到临时目录（`data/skills/tmp/ppl-create/<scene>/`）
4. 静态检查、平台能力校验、一致性门禁
5. 编译：复用检测到的构建型号；若需要用户选择或跳过编译，会明确告知
6. 如提供板子 IP 并确认验收项，可调用 `board_ai_test` 自动上板运行 `flex_vision`，收集日志 / `/proc` 并回报结果
7. 失败时按需求卡与日志迭代，直到通过或明确阻塞原因

#### 7. 最终 PPL 形态与编译

```text
src/media_<scene>/
├── media_cfg.c/h
├── media_flow.c/h
├── media_thread_base.c/h
├── media_imu.c/h          # 未使用时为最小桩
├── media_cmd.c/h
├── media_stereo.c/h       # 未使用时为最小桩
├── sdk_hal_add_*.c/h      # 可选，场景内 L3 补充
├── ppl_design.md
└── ppl_agent_adapt.md
```

```bash
# 默认前端场景
make p=AX650_emmc clean all -j$(nproc)

# 新场景（平台构建键按实际修改；AX637 使用 make PLAT=ax637_demo_only_emmc ...）
make p=AX650_emmc PPL_SCENARIO=<scene> clean all -j$(nproc)
```

- `PPL_SCENARIO` 是唯一的场景选择开关，默认 `front_ppl`；切换场景必须 `clean`。
- 场景 ini 是运行期产物，放到板端 `/opt/etc/` 后通过 `flex_vision -p /opt/etc/<ini>` 加载。
- 6 个固定文件名不能改；额外源码只允许 `sdk_hal_add_*.c`。
- 不要直接修改 `src/media_front_ppl/`、`src/sdk_hal/`、`src/common/`、现有 `data/ini/`；新业务通过 skill 新建独立场景。

## 5. 兼容设计架构说明

### 5.1 分层架构

整体分为四层：L1 进程入口、L2 场景层、L3 SDK 适配层、L4 公共层；L1/L2/L4 三平台代码一致，L3 头文件一致、实现按平台宏区分。

![flex_vision 四层架构与代码组织图](docs/architecture_4layer.svg)

### 5.2 各层职责

| 层 | 目录 | 职责 | 跨平台一致性 | SDK/AX 耦合 |
|---|---|---|---|---|
| L1 | `src/main.c` | 进程入口、`-p/-c/-h` 参数、信号与生命周期 | 三平台代码一致 | 完全解耦 |
| L2 | `src/media_<scene>/` | 场景配置、flow 编排、线程、CMD、IMU / Stereo / TSF 同步（当前 `media_front_ppl`） | 三平台代码一致 | 只 include L3 公共头文件 |
| L3 | `src/sdk_hal/` | AX SDK 模块封装（base / sensor / ivps / venc / skel / ives / rgn / audio / stereo / multigridedisp / serdes / tsync），统一错误码 | `.h` 三平台一致；`.c` 按平台宏差异 | **唯一直接依赖 AX SDK 的层** |
| L4 | `src/common/` | INI、CMD、RTSP、UVC、NT、IMU、bitmap、RVL、硬件适配（`com_hw_adapt`）等公共能力 | 三平台代码一致 | 完全解耦（纯 C/POSIX） |

### 5.3 兼容性设计约束

- **1. 代码一致性**：L1、L2、L4 的代码三平台完全一致；L3 的 `.h` 完全一致；平台差异只在 L3 的 `.c`、`platform_caps.h` 与 `platform.mk`。
- **2. 头文件方向**：只允许 L1/L2/L3 -> L4 向下引用；禁止 L4 -> L3/L2/L1 反向引用。
- **3. SDK/AX 解耦**：L1/L2/L4 不包含 AX SDK 头文件、不出现 `AX_*` 类型、不直接调用 SDK；L3 的公共头文件也只暴露 `APP_*` / `SDK_HAL_*` 类型与不透明 handle。
- **4. 平台差异管理**：
  - `src/sdk_hal/platform/<chip>/platform_caps.h`：`PLAT_HAS_*`（SKEL/IVES/SerDes/TCM/VSYNC/Stereo/TSF/GDC Work）、`PLAT_MAX_*`（相机/VIN/IVPS/VENC 等；平台 VENC 上限同时由 `platform.mk` 的 `APP_MAX_VENC_CHN_NUM` 注入）、`PLAT_RGN_*`、`PLAT_VIN_ROTATION`、编码/FBC/链接内存等能力；
  - `platform.mk`：平台源文件、include 路径、链接库；
  - L3 `.c` 通过 `PLATFORM_AX615 / AX650 / AX637` 编译宏选择实现；HAL 边界把 `AX_ERR_*` 翻译为 `APP_ERR_*`。
- **5. 场景边界**：新业务只新建 `src/media_<scene>/`；不改 `media_front_ppl`、`src/sdk_hal/`、`src/common/`、现有 `data/ini/` 与 `Makefile*`。
- **6. 构建选择**：`Makefile.dynamic` 按平台选择 SDK 构建布局、源文件、include 与链接库；`PPL_SCENARIO` 选择 L2 场景，默认 `front_ppl`；切换场景必须 `make clean`。
- **7. 数据驱动优先**：新场景优先使用 `[pathN]`；legacy ini 继续兼容。平台能力通过 `PLAT_*` 宏判断，不在 L2 写平台 `#ifdef`。

### 5.4 如何阅读和修改代码

建议按调用方向阅读：

```text
src/main.c（L1）
  -> media_flow_setup()（L2）
     -> media_tsync_prepare()（L2，可选：AX637 TSF 无线同步）
     -> media_cfg_init() / media_cfg_*（L2 资源规划）
     -> sdk_hal_*_setup()（L3）
        -> common_sdk_hal / AX SDK（L3 内部）
  -> media_thread_base / media_imu / media_stereo / media_tsync / media_cmd（L2 线程与命令）
  -> sdk_hal_*_teardown() / media_flow_teardown()
```

修改边界：

- **加业务功能**：只改 `src/media_<scene>/` 的 6 个固定文件；用现有 `sdk_hal_*` API 组合。
- **加底层能力**：优先在 L3 增加不透明 handle + `setup/run/release/teardown` 封装；公共头文件保持 SDK 中性；更新平台 caps 与 `platform.mk`。L3/L4 是只读层，需按受控回灌流程评审。
- **只改配置**：优先在 ini 中改现有键（分辨率、帧率、码率、开关）；不要新增解析器不认识的键；ini 表达不了的参数写成 `media_cfg.h` 常量并记录。
- **新增场景**：走 `ppl-create`，不要直接在 `media_front_ppl` 上改。
