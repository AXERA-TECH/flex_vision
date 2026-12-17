# flex_vision 定制 DFX（board_ai_test 子代理指令）

> 适用条件：被调试的工程是 **flex_vision**（目录含 `src/media_front_ppl/` 与 `Makefile.dynamic`，
> 且 `data/skills/` 存在）。其它工程不要套用本章的 `-c` / ini / driver 路径约定。

本章的检查都通过同一个脚本（`$DEV` 是本 skill 的 `device.py`，用于板端执行）：

```bash
DEV=data/skills/board_ai_test/device.py
FV=data/skills/board_ai_test/scripts/fv_doctor.py
```

---

## A. 运行态：`flex_vision -c status`

`flex_vision` 带 `-c` 时不再加载 ini，而是把一条命令发到**本机 CMD 端口 9090**，
由已在运行的进程执行并回显。所以：

- **必须先有进程在跑**（`/opt/bin/flex_vision -p ...`）；
- **不需要 `-p`**；
- 板端执行即可，脚本会经 telnet/ssh 调起。

```bash
python3 "$FV" status --host <IP>              # 解析并给判据
python3 "$FV" status --host <IP> --show       # 额外打印完整 status
python3 "$FV" status --host <IP> --min-fps 25 # 链路低于该帧率时 WARN
```

`status` 的关键段落与读法：

| 段 | 含义 | 异常信号 |
|---|---|---|
| `STREAM Channels` | 每行一条物理链路：`cam-dev-pipe-chn-ivpsgrp-ivpschn-下游` + `vin WxH -> ivps WxH@fps (link\|user)` | 段为空；某条 `@fps` 明显低于预期；`ivps` 尺寸与需求不符 |
| `Threads` | 各取流/合成/AI 线程的 loop/fail/timeout | `fail` 持续增长 |
| `VIN` | 旋转角、每路 camera 的 res/fps | res/fps 与 ini 不符 |
| `Sensor` | 每路的 sensor 型号、mode、lane、settingIndex、tuning bin | settingIndex 与驱动枚举不符；bin 路径为空 |
| `Public VB Pools` / `VIN RAW Private Pools` | 池几何、块数、压缩模式 | 缺某几何的池（帧申请失败→通道 0fps） |
| `VENC PTS Sync` | 多摄 PTS 同步判定 | `OUT_OF_SYNC`、`insufficient channels yet` 长时间不消失 |

失败排查顺序（脚本会打印原始输出尾部）：

1. 进程没起 → 先 `board_reset.sh` + 重新 `-p <ini>`；
2. 进程起了但 `-c` 连不上 → 端口被占 / 上一条命令卡住 / 用了另一个 `flex_vision` 副本；
3. 命令返回 `Unknown command` → 该场景裁剪过 `media_cmd.c`，用 `-c help` 看实际支持的命令。

> 其它常用单命令：`-c "help"`、`-c "status"`、场景自定义命令（如 `-c "capjpeg"`、`-c "ezoom 2"`）。
> `-c` 是单次命令；连续调试用 `run` + 循环，或直接看日志。

---

## B. 代码差异：与 git 仓库原版比对

flex_vision **本身是一个 git 仓库**（`git -C <flex_vision> rev-parse --show-toplevel` = 工程根），
SDK 的其它目录（`msp/component`、`build/`）可能在仓库之外。脚本按这个事实工作：

```bash
python3 "$FV" diff                          # 工作区 vs HEAD（默认）
python3 "$FV" diff --rev <upstream-rev>     # 与指定提交/分支比对
python3 "$FV" diff --readonly               # 额外检查只读层是否被动过
python3 "$FV" diff --proj <flex_vision>     # 不在工程目录内执行时显式指定
```

输出三部分：

1. `git diff --stat <rev>`：相对目标版本改了哪些文件、增删行数；
2. `git status --porcelain`：未提交/未跟踪项（排查"板上跑的是旧二进制"时必看）；
3. `--readonly`：`src/sdk_hal/`、`src/common/`、`data/ini/` 是否被改 —— 应用 skill
   （ppl-create / modify-ini / sensor-adapt）都假设这三处只读，被改即 `FAIL`。

判读建议：

- **只读层有改动**：先确认是否是受控回灌（`ppl-create/references/readonly-allowlist.txt` 登记）；
  未登记的回灌会让 ppl-create 的 `readonly.sha256` 全量 FAIL；
- **只改了场景目录**（`src/media_<scene>/`）属正常；
- **`data/ini/` 有改动**：既有 ini 是兼容基线，修改会让 `verify_change.sh` 报 FAIL；
  新场景应生成新 ini，而不是改旧文件。

---

## C. Sensor 一致性：ini 配置 vs 驱动树

`ini` 里写的是"我要用哪个 sensor、什么分辨率、哪个寄存器组"，驱动树里写的是"实际支持什么"。
两者对不上时，典型现象是启动阶段 `AX_VIN_CreateDev` / `COMMON_ISP_RegisterSns` 失败或画面异常。

```bash
python3 "$FV" sensor                                  # 扫 data/ini/*/cfg_*.ini
python3 "$FV" sensor --ini <cfg.ini>                  # 只查一个
python3 "$FV" sensor --ini <cfg.ini> --host <IP>      # 额外核对板端部署物
```

检查项（逐 sensor）：

| 检查 | 失败含义 |
|---|---|
| `nSensorLibName` → 驱动目录名匹配 | 找不到 `msp/component/isp_proton/sensor/<vendor>_<model>` |
| `*_settings.h` 存在 + `sdrSettingIndex` 范围 | index 越界（驱动枚举没那么多档）；`0` 表示驱动自动匹配 |
| `nWidth x nHeight` 出现在 settings.h | 几何与驱动支持的档位不符 |
| `msp/out/lib/libsns_<model>.so` 存在 | 驱动没编译（进驱动目录 `make -f Makefile.dynamic p=<PROJECT>`） |
| `sdrSensorTuningBinName` 能在 `out/etc` 或驱动树找到 | tuning bin 缺失，AI-ISP/画质会退回默认 |
| `eLaneNum` | 与硬件接线（2/4 lane）一致性，需人工确认 |

常见组合问题：

- **改 lane 数**（2↔4）：`nDataLaneMap` / `nClkLane` 必须按实际接线重写，否则 I2C/MIPI 起不来；
- **settingIndex 抄了别的 sensor**：不同 sensor 的枚举顺序不同，必须从本 sensor 的 settings.h 取；
- **多摄时 dev/rx/i2c 冲突**：`nDevNode`、`nRxDev`、MIPI lane map 不能重复。

板端核对（`--host` 时自动执行）：

- `/opt/bin/flex_vision`、`/opt/etc/*.bin`、`/opt/lib/libsns_*.so`（或 `/soc/lib/`）是否齐全；
- **板端 `/opt/etc/<cfg>.ini` 与工程内同名 ini 的 sha256/md5 是否一致** —— 不一致说明板上跑的是
  旧 ini，此时 `status` 的配置与本地代码/ini 对不上，优先同步 ini 再排查。


---

## D. 一次跑完（推荐顺序）

```bash
IP=<板子IP>
python3 "$FV" diff --readonly              # 先确认代码/基线没跑偏
python3 "$FV" sensor --ini <板上用的 ini>  # 再确认 sensor 配置与驱动一致
python3 data/skills/board_ai_test/scripts/board_reset.sh   # 清残留（若需重启程序）
# 启动程序后
python3 "$FV" status --host "$IP"          # 最后看运行态
# 不出流时
python3 "$FV" novideo --host "$IP" --ini <cfg.ini>
```

结论落点：`status` 异常 → 看 `--show` 与板端日志（syslog/`user.log`）；
`sensor` FAIL → 修 ini 或补编驱动；`diff --readonly` FAIL → 回退只读层或按受控回灌登记。

---

## E. sensor 不出流：分层排查（I2C → MIPI → VIN → VENC）

现象：`AX_VIN_CreateDev` / `COMMON_ISP_RegisterSns` 失败、`vin/statistics` 的 Dev 计数为 0、
或 `status` 里某路 `@0fps`。**不要一上来改代码**，按 E1→E5 自上而下排，每层有明确判据
（E1 通讯 → E2 PHY → E3 出流 → E4 配置自洽 → E5 通道/下游）。

一键采集（推荐先跑，再按输出逐层看）：

```bash
python3 "$FV" novideo --host <IP> --ini <板上用的 ini>
```

### E1. I2C：sensor 是否被"看见"

```bash
python3 "$DEV" --host $IP run "for b in 0 1 2 3; do echo == i2c-\$b; i2cdetect -y -r \$b; done"
```

读法：

- 表中出现 sensor 的 7bit 地址（OG02C10 常为 `0x36`，其它型号按驱动确认）→ 通讯层通过；
- `UU` 表示该地址已被内核驱动占用，也算"存在"；
- **整条总线全 `--`**：优先查供电/复位（`GPIO` 复位脚）、MCLK、排线；`lsmod | grep sns` 看驱动是否加载；
- 地址不对（表里有 0x36 但 ini/驱动配成别的）→ 改驱动地址或换 sensor 型号；
- 多摄时每路应出现在自己那条总线；同一条总线上出现多个相同地址会冲突。

> `i2cdetect` 是只读探针，但在少数从设备上可能触发总线恢复；板子在跑关键业务时先说明再扫。

### E2. MIPI：PHY/lane 是否收到数据

```bash
python3 "$DEV" --host $IP run "cat /proc/ax_proc/mipi_rx/attr; echo ---; cat /proc/ax_proc/mipi_rx/status"
```

`attr` 对照 ini：

| attr 字段 | ini 字段 | 不一致的后果 |
|---|---|---|
| `LaneNum` | `eLaneNum` | PHY 打不开或只收一半数据 |
| `DataRate` | `u32SdrDataRate`（/`nDataRate`） | 误码、丢帧 |
| `DataLaneMap` | `nDataLaneMap` | 数据错位/花屏 |
| `ClkLane` | `nClkLane` | 无时钟，`PhyStatus=0` |

`status` 每个 `[MIPIDEV n]`：

- `PhyStatus=1` 且 `DataLaneStatus` 全为 `1` → MIPI 侧正常；
- `CtrlLaneStatus=0`/lane 为 `0`：先看该 dev 是否真的在出流（见 E3）。**正在出流的 dev 可能瞬时读到 `0,0`**，以 VIN dev 帧计数为准，别据此判死；
- `ErrorStatus0/1` 保留原始值上报，不同 SDK 位定义不同，不要只按"非 0 就错"下结论。

### E3. VIN：Dev 有没有帧

```bash
python3 "$DEV" --host $IP run "cat /proc/ax_proc/vin/statistics | sed -n '/VIN DEV STATISTICS/,+12p'"
```

- `OutFrmCnt` 不增长、`OutFps=0` → **sensor 没出流**：回到 E1/E2；再看
  `sensor` 段（E4）的 settingIndex 是否与驱动枚举匹配、MCLK 是否给对、复位时序是否正确；
- `OutFrmCnt` 增长但 `CHN` 段为 0 → 通道层（见 E4 的 chn 部分）。

### E4. Sensor 配置与驱动：参数是否自洽

```bash
python3 "$FV" sensor --ini <ini>
```

- `settingIndex` 越界/写错（抄了别的 sensor 的枚举）；
- `nWidth x nHeight` 不在 `*_settings.h` 的枚举里；
- `libsns_*.so` 没编译、tuning bin 缺失（`null.bin` 属正常，表示用驱动默认 ISP）；
- 换 lane 数（2↔4）后 `nDataLaneMap`/`nClkLane` 未按接线重写。

### E5. VIN chn / 下游：有帧但不出图

```bash
python3 "$DEV" --host $IP run "cat /proc/ax_proc/vin/statistics | sed -n '/\[CHN\]/,+10p'"
python3 "$FV" status --host <IP>
```

- Dev 有帧、CHN 全 0：**通道尺寸/压缩模式与公共 VB 池不匹配**（例：chn 改 `NONE` 但池仍是
  `LOSSY`，帧申请失败，通道 0fps，见 PC-122）；也可能是 crop/缩放引擎选错（TDP 不缩放、带 crop 不出帧）；
- CHN 有帧、VENC 0：看 IVPS 组/通道、`link_table`、VENC 通道是否 `STARTED`；
- VENC 有帧但 RTSP 拉不到：看 `com_rtsp` 会话、`axstream<N>` 与 VENC 通道号是否对应。

### E6. 常见组合速查

| I2C | MIPI | VIN dev | 结论 |
|---|---|---|---|
| 无设备 | — | 0 | 供电/复位/接线/驱动未加载 |
| 有设备 | lane 0 / phy 0 | 0 | lane map、时钟 lane、data rate、sensor 未进入出图模式 |
| 有设备 | 正常 | 0 | settingIndex / MCLK / 复位时序 / sensor 初始化失败 |
| 有设备 | 正常 | 有帧 | 看 chn 与下游（E5） |

---

### E7. 帧率不足 / 声明了 60fps 但只有 0~1 帧

现象：ini 写 `sync_fps=60`，`status` 显示 fps=60，但 `/proc/ax_proc/vin/statistics` 的
`OutFrmCnt` 恒为 0 或只有 1；DEV 的 `UndoneCnt` 增长；日志里**没有任何 ERROR**。

排查顺序（先改配置，不要先怀疑硬件）：

1. **三元组是否成组**（最常见）：`sync_fps` / `sdrSettingIndex` / `sdrDataRate` 必须对应同一档位。
   - OG02C10：30fps = index 6 / rate 1499；**60fps = index 10 / rate 799**。
   - 只把 `sync_fps` 改成 60、沿用 1499 → 就是 0~1 帧且无报错。
   ```bash
   python3 "$FV" sensor --ini <cfg.ini>          # 60fps 会对比 data/ini 里已验证的 rate
   python3 data/skills/sensor-adapt/scripts/fps_matrix.py --driver <driver> --fps 60
   ```
2. **板端 sensor .so 是否含 60fps 表**：镜像自带库可能不支持（旧库 4343984B），
   用本地编译库（4371432B，含 60fps 变更）替换后核对 md5：
   ```bash
   python3 "$DEV" --host $IP run "ls -l /soc/lib/libsns_*.so /opt/lib/libsns_*.so 2>&1; md5sum /soc/lib/libsns_og02c10.so"
   md5sum <local>/msp/out/lib/libsns_og02c10.so
   ```
3. **PWM 同步模式已被弄坏**：dmesg 出现 `PWM device already freed` 后，任何配置都会
   `create_comvb failed 0x80000004`；此时**必须重启板子**再试，不要继续换参数。
4. **重启时机**：`pkill` 后约 10 秒内重启也会 `create_comvb failed`（AX_POOL 未释放完），
   先 `board_reset.sh` 或等待 ≥10s。
5. 以上都对仍 0 帧 → 回到 E1~E5（I2C/MIPI/DEV/CHN）逐层看。

> 结论模板：`fps 声明 60 / 实际 0 帧` 先查三元组，再看 so 版本，最后看 PWM 是否被弄坏；
> 三次都确认无误才考虑 sensor/ISP 能力问题。
