# platform-constraints.ax615 — AX615 平台设计约束

> 本文件只写 AX615 的事实；通用流程见 `SKILL.md`，机器可读取值见
> `data/skills/platforms/ax615/profile.json` 的 `constraints`。
> 状态等级与 `platform-constraints.ax650.md` 相同（verified / conditional /
> unsupported / unverified）。
>
> **注意**：本文件中的 `unverified` 条目在静态检查里只产生 WARN，不能当作
> AX650 的结论直接套用。

## A. VIN / link

| ID | 约束 | 状态 | 证据 |
|---|---|---|---|
| AX615-01 | Link 走 **low-memory** 模式（ring 128 行），池按 **2 块/相机** 规划 | verified | `data/skills/platforms/ax615/profile.json` quirks；与 AX650 的公共池公式不同 |
| AX615-02 | VIN 源池 FBC **LOSSY level=4**；level 10 会让 1080p 底部 chroma 行出现噪声 | verified | 同上 |
| AX615-03 | VIN→VENC 直连（chn0 + FBC + stride 对齐）**本工程未实测** | unverified | 本文件无板端记录；使用前必须做首轮最小实验，并预写 `frame+sendframe` 降级 |
| AX615-04 | 非 FBC 与 FBC 的 stride 对齐要求与平台实现一致，具体值以 `sdk_hal_sensor.c` 的 AX615 分支为准 | unverified | 代码分支；不要套用 AX650 的 128/256 结论 |

## B. 构建 / 运行

| ID | 约束 | 状态 | 证据 |
|---|---|---|---|
| AX615-10 | 32 位 ARM + uClibc：产物在 `msp/out/arm_uclibc`，禁止假设 aarch64/LP64 | verified | profile quirks |
| AX615-11 | 无 Stereo / GDC Work / SerDes / TCM sync / VSYNC ctrl；相关 HAL 返回 `APP_ERR_NOT_SUPPORT` | verified | profile capabilities |

## C. IVPS / RGN / 编解码

| ID | 约束 | 状态 | 证据 |
|---|---|---|---|
| AX615-20 | 开启 grid 时 `AX_IVPS_DrawOsd` 返回 `0x800d010a`，grid OSD 不可用（缺省关闭 grid） | verified | profile quirks |
| AX615-21 | MJPEG 接受 FBC 输入；IVPS 支持 SCL type 与 cascade | verified | profile quirks |
| AX615-22 | 旧 INI 的 `[EncodeChn0..3]` 未映射为 sub/JPEG 通道时，只按 data-driven 规则生成主码流 | verified | profile quirks |

## D. 池 / 内存

| ID | 约束 | 状态 | 证据 |
|---|---|---|---|
| AX615-30 | low-memory 模式下公共池不是 AX650 的“depth + VENC FIFO”模型；**禁止套用 AX650 的 10 块/相机** | verified | profile quirks |
| AX615-31 | 需要新增池时，按 low-memory ring 与 2 块/相机为起点，合同里逐项推导 | conditional | 同上 |

## E. 生成阶段检查映射

- `check_plan.py` 的 §13/§14/§15 读取 `profile.constraints`：
  - `vin_to_venc_link.supported = unknown` → **WARN**，要求首轮实验；
  - `vb_pool` 缺 FIFO/队列参数 → **WARN**，不得编造块数；
  - `nt.present = true` → 只检查“启用 NT 就必须有 VENC→pipe 注册”，与芯片无关。
- `verify_change.sh` 的 `FV_PLATFORM=ax615` 分支继续使用 profile 的能力与构建键。
