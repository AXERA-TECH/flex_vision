# flex_vision 三平台冒烟测试（board_ai_test 规则）

- 最后更新：2026-12-16
- 适用工程：`msp/sample/flex_vision`（AX650 / AX615 / AX637 三平台共用同一份源码）
- 规则来源：`data/skills/board_ai_test`（`SKILL.md`、`agents/flex_vision-dfx.md`、
  `agents/board-log-analysis.md`）、`data/skills/platforms/<p>/{profile.json,rules.md}`
- 目的：改完公共代码后，用最小成本确认三个平台都能编译、启动、出流，且没有把 SDK 根目录或
  sensor 配置搞错。

## 0. 红线（先看这里）

1. **三个平台共用同一份源码**：各平台 SDK 根目录下的 `msp/sample/flex_vision` 为同一份源码。
   修改前确认目标平台的工程路径，避免误改或误用其它平台的 SDK。
2. **编译必须在各自平台的 SDK 根目录下执行**。GNU make 的 `CURDIR`/`$(shell pwd)` 使用物理路径；
   确保当前目录属于目标平台 SDK，避免误用其它平台的 SDK。
3. **启动前必须清残留**（`board_reset.sh`）。上一次异常退出（OOM/SIGSEGV）残留的 VB 池/通道
   会让下一次启动在 `sdk_hal_base_create_comvb` 处失败，报 `ret=0x80000004`，与 ini 无关。
4. **NFS 只能挂 `/mnt`**，程序、cwd、日志、临时文件必须放板子本地盘（`/opt/data`）。
   `/tmp` 挂 NFS 会导致 reboot 时 `umount -r` 失败并卡死。
5. **不要把板子密码写进本文件或任何会提交的文件**；`device.py` 的密码通过 `TELNET_PASS`
   （或 `--pass`）提供。
6. **先比代码再改代码**：`src/sdk_hal/`、`src/common/`、`data/ini/` 是只读层。
   改动前跑 `fv_doctor.py diff --readonly`，被改即 FAIL，除非属于受控回灌。

## 1. 共享代码布局与校验

| 平台 | 工程路径（从该路径编译/执行） | 说明 |
|---|---|---|
| AX637 | `msp/sample/flex_vision` | 相对 SDK 根目录 |
| AX650 | `msp/sample/flex_vision` | 相对 SDK 根目录 |
| AX615 | `msp/sample/flex_vision` | 相对 SDK 根目录 |

校验文件一致性：

```sh
stat -Lc '%i %n' msp/sample/flex_vision/Makefile.dynamic
md5sum msp/sample/flex_vision/src/main.c
```

## 2. 测试输入与硬件

| 平台 | 板子 / 访问方式 | 冒烟 ini | 预期拓扑 |
|---|---|---|---|
| AX650 | `x.x.x.x`，telnet 优先、失败 fallback ssh | `data/ini/ax650/cfg_og02c10_8cam_2lan_bmi088_irq.ini` | 8×OG02C10 2-lane、`sync_mode=2`、30fps；grid=1 → **只出合成通道 VENC8 / `axstream8`**，3×3 tile → 2880×2160@30；BMI088 IRQ IMU 持续采样；SKEL/IVES 关闭 |
| AX615 | `x.x.x.x`，telnet 优先、失败 fallback ssh | `data/ini/ax615/cfg_sc438hai_1cam_5path.ini` | 1×SC438HAI 4-lane SDR 2688×1520@30，输出 **IVPS 五路流**：<br>1. `IVPS chn0 → VENC0`（H.265 2688×1520@30，`axstream0` 主码流）<br>2. `IVPS chn2 → VENC1`（H.264 720×576@30，`axstream1` 子码流）<br>3. `IVPS chn1 → VENC2`（JPEG 2688×1520@1fps 定时抓拍，`rtsp=0`）<br>4. `IVPS chn3 → SKEL`（1280×720@10 NPU 智能检测）<br>5. `IVPS chn4 → IVES`（256×128@5 移动检测）；无 grid |
| AX615（串口） | AX615 开发板，串口控制台（LAN IP `x.x.x.x`，以实测为准） | `data/ini/ax615/cfg_sc438hai_1cam_5path.ini` | 同上（SC438HAI 单摄，AX615QV1.1 / SPI NOR / 256MB DDR，输出 IVPS 五路流：2 路 VENC 流 `axstream0`/`axstream1` + 1 路 JPEG 定时抓拍 + 1 路 SKEL NPU 智能检测 + 1 路 IVES 检测；无 grid） |
| AX637 | AX637 开发板（串口控制台，实装 OG05B10 单摄） | `data/ini/ax637/` 下全部 3 份 OG05B10 ini（必跑）：<br>1. `cfg_og05b10_2lan_master.ini`<br>2. `cfg_og05b10_2lan_sync_slave_local.ini`<br>3. `cfg_og05b10_2lan_sync_slave_wireless_sync.ini` | 1×OG05B10 2-lane MIPI SDR 2592×1944@30（SPI NAND / 128MB DDR），`[path0]` → VENC0 / `axstream0`，H.264 2592×1944@30；依次覆盖 Master 自驱、本地 LPWM 触发、TSF 无线同步触发；无 SKEL/IVES；IMU 关闭 |

补充：

- AX650 的 grid 编码参数由 `[multiGrideDisplay]` 独立决定，**不继承 `[Encode]`**。
  当前 ini 为 `nEncoderType = 0` → **H.264**（`[Encode]` 里的 H.265 只作用于主码流，而 grid=1 时
  不创建各相机主码流）。改这个键后按新的实际编码格式拉流。
- AX650 grid 的 tile 几何：1600×1200 → tile 960×720（代码固定 960/1600 缩放），3×3 拼成
  2880×2160；VENC 通道号 = 相机数 = 8，所以是 `axstream8`。
- AX615 冒烟统一使用数据驱动 5 路配置 `data/ini/ax615/cfg_sc438hai_1cam_5path.ini`（`[path0..4]`），
  完整覆盖 **IVPS 五路流**：2 路 VENC 流（`IVPS chn0 → VENC0` H.265 2688×1520@30 `axstream0`、
  `IVPS chn2 → VENC1` H.264 720×576@30 `axstream1`）、1 路 JPEG 定时抓拍流（`IVPS chn1 → VENC2` `PT_JPEG` 2688×1520@1fps，`rtsp=0` 不走 RTSP，由 `JPEG` 线程持续取帧且支持 `-c dumpjpeg` 抓拍落盘）、
  1 路 SKEL NPU 智能检测（`IVPS chn3` 1280×720@10）和 1 路 IVES 移动检测（`IVPS chn4` 256×128@5）。
  其中 VENC 通道号由自动规划器按硬件 pair（`pair = chn/2`，同 pair 不能混放 H.26x 与 JPEG）分配为 `main=VENC0 / sub=VENC1 / jpeg=VENC2`；
  仅首路 VENC0 走 HSK lowmem ring，VENC1/VENC2 启动日志打印 `HSK unavailable, using offline` 属预期行为（不影响出流）。
- AX615 开发板（AX615QV1.1，SPI NOR + 256MB DDR，SC438HAI 单摄）
  与实验室板 `x.x.x.x` 共用同一份 AX615 产物（`msp/out/arm_uclibc/bin/flex_vision`）和 `cfg_sc438hai_1cam_5path.ini`；
  默认经串口操作，网口可达时也可按实测 IP 走 NFS 或 PC 侧 RTSP 拉流。
- AX637 板子网络与开发机/NFS 隔离，实测 eth0 无 DHCP 地址，不能 scp/NFS；二进制只能走串口。
- AX637 开发板（SPI NAND + 128MB DDR，`sensor_config` 标 `IMX273`）实际挂载的是 OG05B10 单摄（2-lane MIPI，2592×1944@30），不要误用 `cfg_imx273_8lan_path.ini`。
- AX637 VENC **不接受 H.265**；OG05B10 冒烟固定 H.264。`sdrSettingIndex=1`（master）/ `2`（sync_slave）、
  `sdrDataRate=960`、`sync_fps=30` 必须成组。**每次对 AX637 执行本冒烟测试，必须依次跑完 `data/ini/ax637/` 下的全部 3 份 OG05B10 ini**：
  1. `cfg_og05b10_2lan_master.ini`（Sensor Master 自驱，验证硬件基线通路）；
  2. `cfg_og05b10_2lan_sync_slave_local.ini`（SyncSlave + 本地 LPWM0_08 触发）；
  3. `cfg_og05b10_2lan_sync_slave_wireless_sync.ini`（SyncSlave + TSF + `/opt/ko/ax_frame_pulse.ko` 自动加载/卸载，默认 `ref=ptp` 依赖 `/dev/ptp0`）。
  切换 ini 之间必须 `kill -TERM` 优雅退出并冷却 ≥10 s（确认 VB 池归 0 且 `ax_frame_pulse` 已自动卸载），详细步骤见 7.5 节。

## 3. 前置检查（每次回归）

### 3.1 工具与连通性

```sh
# 在对应平台的 flex_vision 目录下执行
DEV=data/skills/board_ai_test/device.py
FV=data/skills/board_ai_test/scripts/fv_doctor.py
RESET=data/skills/board_ai_test/scripts/board_reset.sh

# 平台画像（可选，平台相关 /proc、HZ、运行库路径）
python3 data/skills/platforms/resolve.py --platform ax650
python3 "$DEV" --platform ax650 platform

# 连通性（退出码 0 才继续；3=连接失败，124=超时）
python3 "$DEV" --platform ax650 --host x.x.x.x run "true"
python3 "$DEV" --platform ax615 --host x.x.x.x run "true"
```

- `device.py` **没有默认 IP**；拿不到 IP 就停下来问，不要猜、不要换别的板子试。
- 平台以用户显式给出为准，**不要从 IP 推断平台**。
- telnet 不通自动走 ssh（需要本机 `sshpass`），用户名默认 `root`，密码走 `TELNET_PASS`。

### 3.2 串口板（AX637 / AX615）

```text
1) 找到目标 SoC 的串口句柄：
   - AX637：AX637 开发板（实装 OG05B10 单摄）
   - AX615：AX615 开发板（SC438HAI 单摄）
2) 获取最新串口地址（不要写死）
3) 连接串口
4) 探测板端环境
```

- 已有环境直接复用，不要重新部署/烧录。
- 串口命令通道按小包发送，**大文件不要走逐条命令通道**；用串口控制台/直连串口桥分块写入。
- AX637 的 `/proc/ax_proc` 采集项未验证：先 `ls /proc/ax_proc`，有再 `cat`。
- AX615 板 busybox 缺 `setsid`，后台启动改用 `nohup ... < /dev/null &`；其 `/proc/ax_proc` 可正常读取。

### 3.3 编译门禁

编译会先跑 `data/sh/check_platform_consistency.sh` 与 `data/sh/check_layer_rules.sh`，
必须看到 `RESULT: PASS`。`check_layer_rules.sh` 已使用 `find -L` 以支持 `src` 软链接。

## 4. 编译

```sh
# AX650
cd msp/sample/flex_vision
make p=AX650_emmc PPL_SCENARIO=front_ppl clean all -j$(nproc)

# AX615
cd msp/sample/flex_vision
make p=AX615_nand clean all -j$(nproc)

# AX637
cd msp/sample/flex_vision
make PLAT=ax637_demo_only_emmc clean all -j$(nproc)
```

| 平台 | 产物 | 校验 |
|---|---|---|
| AX650 | `msp/out/bin/flex_vision` | 64 位 aarch64/glibc |
| AX615 | `msp/out/arm_uclibc/bin/flex_vision` | **32 位 ARM/uClibc**（`file` 确认 `ELF 32-bit.*ARM`） |
| AX637 | `msp/out/bin/flex_vision` | 64 位 aarch64/glibc |

- 切换 `PPL_SCENARIO` 必须 `clean`（目标文件名按 `notdir` 扁平化，会互相覆盖）。
- 日常小改可只 `all`；合入前建议 `clean all`。
- 用户态 `flex_vision` 二进制不区分 SPI NOR / SPI NAND / eMMC 启动介质，AX615（SPI NOR）与 AX637（SPI NAND）均直接使用对应平台默认构建键产物即可。

## 5. 部署

通用规则：

- 覆盖 `/opt/bin/flex_vision` 前先停进程（`Text file busy`）。
- 部署程序 + ini 后都要比 md5；板端 ini 与本地不一致时，`-c status` 的配置会和代码对不上。
- 只改应用时不需要换 SDK 库；换库按平台放到对应目录。

### 5.1 AX650 / AX615（网络）

```sh
# AX650
python3 "$DEV" --platform ax650 --host x.x.x.x \
  put msp/out/bin/flex_vision /opt/bin/flex_vision
python3 "$DEV" --platform ax650 --host x.x.x.x \
  put data/ini/ax650/cfg_og02c10_8cam_2lan_bmi088_irq.ini /opt/etc/

# AX615
python3 "$DEV" --platform ax615 --host x.x.x.x \
  put msp/out/arm_uclibc/bin/flex_vision /opt/bin/flex_vision
python3 "$DEV" --platform ax615 --host x.x.x.x \
  put data/ini/ax615/cfg_sc438hai_1cam_5path.ini /opt/etc/
```

板端路径约定：

| 平台 | 程序 | ini | sensor 驱动 | tuning bin | 运行库 |
|---|---|---|---|---|---|
| AX650 | `/opt/bin/flex_vision` | `/opt/etc/` | `/soc/lib` 或 `/opt/lib` 下的 `libsns_*.so` | `/opt/etc/` | `/soc/lib`（SDK）+ `/opt/lib`（第三方） |
| AX615 | `/opt/bin/flex_vision` | `/opt/etc/` | `/opt/lib/libsns_*.so` | `/opt/etc/` | `/opt/lib` |
| AX637 | `/opt/bin/flex_vision` | `/opt/etc/` | `/opt/lib/libsns_*.so` | `/opt/etc/` | `/opt/lib` |

AX615 特别注意：

- busybox **缺 `tee` / `wget` / `nc`**：不要用 `wget` 部署；大文件用 `put`（分块 base64）或 scp。
- `/opt/lib` 必须有 `libstdc++.so.6`，否则链接 `libax_skel.so` 的程序起不来。

### 5.2 串口部署（AX637 / AX615）

1. 压缩 + base64：

   ```sh
   xz -9e -c msp/out/bin/flex_vision > /tmp/fv.xz
   base64 -w76 /tmp/fv.xz > /tmp/fv.b64
   wc -c /tmp/fv.b64
   ```

2. 板端经串口写入（`stty -echo; cat > /tmp/fv.b64`，每行 ≤2 KB，末尾 Ctrl-D）。
   接收端用 `head -c <字节数>` 精确读取，避免 tty 行缓冲截断。

3. 解压、校验、安装：

   ```sh
   base64 -d /tmp/fv.b64 | xz -d > /tmp/flex_vision.new
   md5sum /tmp/flex_vision.new          # 必须与本地一致
   chmod +x /tmp/flex_vision.new
   killall flex_vision
   mv -f /tmp/flex_vision.new /opt/bin/flex_vision
   sync; md5sum /opt/bin/flex_vision
   ```

ini 与本地同名文件同样要比 md5。传输失败/截断时不要反复重发，先核对字节数。

两块串口板产物与空间注意：

- AX637（SPI NAND / 128MB DDR）：同步部署 `msp/out/bin/flex_vision`（→ `/opt/bin/`）、`data/patch/ax637/ko/ax_frame_pulse.ko`（→ `/opt/ko/`）以及全部 3 份 OG05B10 ini（`cfg_og05b10_2lan_master.ini`、`cfg_og05b10_2lan_sync_slave_local.ini`、`cfg_og05b10_2lan_sync_slave_wireless_sync.ini` → `/opt/etc/`），并全部校验 md5。若板端网口可达开发机，也可用一次性 HTTP `wget` 拉取后校验 md5。
- AX615（SPI NOR / 256MB DDR）：传 `msp/out/arm_uclibc/bin/flex_vision` 与 `data/ini/ax615/cfg_sc438hai_1cam_5path.ini` 到 `/opt/bin/` 与 `/opt/etc/`（同时满足冒烟 5 路流与 7.4 节含 JPEG 通道 `switch_res 1` 的完整单摄回归）。SPI NOR 分区空间有限时可先落到 `/dev/shm` 或确认 `/opt/bin` 余量，网口可达时也可按 5.3 节走 NFS 中转，同样必须比对二进制与 ini 的 md5。

### 5.3 NFS 铁律（AX650/AX615 需要时）

```sh
# 只挂 /mnt，绝不挂 /tmp
mkdir -p /mnt
mount -t nfs -o nolock x.x.x.x:/data/user_home/user /mnt

# 程序/ini/依赖复制到本地 /opt/data 后再运行
mkdir -p /opt/data/650_demo
cp /mnt/.../flex_vision /mnt/.../*.ini /opt/data/650_demo/
cd /opt/data/650_demo
./flex_vision -p cfg_xxx.ini > /opt/data/650_demo/run.log 2>&1 &

# reboot 前必须卸载
cd /
umount /mnt || umount -l /mnt
```

- 应用 cwd、日志、临时文件不得落在 NFS 挂载点；不要 `cd /mnt/...` 后启动。
- 必须保持 NFS 在线时用 `soft,timeo=100,retrans=3`，不要用 `hard`。
- 历史遗留把 `/tmp` 挂成 NFS 的板子：先 `mount | grep nfs` 确认，避开 `/tmp`，
  必要时 `reboot -f` / `echo b > /proc/sysrq-trigger`（仅测试板）。

## 6. 启动前清理（必做）

```sh
python3 "$DEV" --platform ax650 --host x.x.x.x script "$RESET" flex_vision
python3 "$DEV" --platform ax615 --host x.x.x.x script "$RESET" flex_vision
# AX637 与 AX615 经串口执行同一个脚本（板端上传后 sh board_reset.sh flex_vision）
```

脚本升级顺序（幂等，干净时直接 `clean` 退出 0）：

1. `TERM` → 2 s → `KILL` 应用进程；
2. 仍有 VB 池条目 → 卸载媒体模块 → 重载 `ax_pool`；
3. 仍不干净 → `sync; reboot -f`。

判据是 `/proc/ax_proc/pool` 的池条目数。**不要在看都没看的情况下直接 reboot**。

注意：

- AX615 缺 `tee`，`board_reset.sh` 的输出会丢失，但清理动作仍执行；
  可用 `run "pidof flex_vision; cat /proc/ax_proc/pool"` 复核。
- `pkill` 后约 10 秒内重启也会 `create_comvb failed`，等待 ≥10 s 或让脚本处理。
- dmesg 出现 `PWM device already freed` 后，任何配置都会失败；**必须重启板子**再试。

## 7. 启动与采集

### 7.1 启动

```sh
# AX650（grid + IMU）
cd /opt/bin
LD_LIBRARY_PATH=/soc/lib:/opt/lib ./flex_vision \
  -p /opt/etc/cfg_og02c10_8cam_2lan_bmi088_irq.ini \
  > /opt/data/fv_ax650.log 2>&1 &

# AX615（单摄 SC438HAI，IVPS 五路流；后台启动需用 nohup ... < /dev/null &）
LD_LIBRARY_PATH=/opt/lib nohup /opt/bin/flex_vision \
  -p /opt/etc/cfg_sc438hai_1cam_5path.ini \
  > /opt/data/fv_ax615.log 2>&1 < /dev/null &

# AX637（单摄 OG05B10，经串口；双 fork setsid 避免阻塞）
# 注意：每次 AX637 回归必须依次测试全部 3 份 OG05B10 ini，完整顺序与判据见 7.5 节
(cd /opt/data && LD_LIBRARY_PATH=/opt/lib setsid /opt/bin/flex_vision \
  -p /opt/etc/cfg_og05b10_2lan_master.ini \
  </dev/null >/opt/data/fv_ax637_master.log 2>&1 &) >/dev/null 2>&1 </dev/null
```

日志优先写本地盘（`/opt/data`），不要写 NFS 挂载点。

- 同步与 IMU 的内核模块（`ax_vsync_ctrl.ko`、`ax_bmi088_spi.ko` 等）由程序按 ini 在
  `sdk_hal_base_init()` 中自动加载，退出时自动卸载。**不要手动 `insmod`/`rmmod`**：手动预加载会让
  驱动在等待期间累积 fifo 数据，启动时表现为 kfifo overrun。

### 7.2 采集

```sh
# 运行态（进程必须在跑；-c 不需要 -p）
python3 "$FV" status --host x.x.x.x
python3 "$FV" status --host x.x.x.x

# 原始日志
python3 "$DEV" --platform ax650 --host x.x.x.x \
  run "grep -E 'media_flow_setup done|Main Loop Starting|VENC|IMU|ERROR' /opt/data/fv_ax650.log | tail -30"

# /proc 一站式（AX650/AX615 画像支持；AX637 先 ls）
python3 "$DEV" --platform ax650 --host x.x.x.x proc
python3 "$DEV" --platform ax615 --host x.x.x.x proc

# 关键项
cat /proc/ax_proc/vin/statistics
cat /proc/ax_proc/venc
cat /proc/ax_proc/pool
cat /proc/ax_proc/mem_cmm_info
```

AX637 与 AX615 经串口执行等价命令：

```sh
LD_LIBRARY_PATH=/opt/lib /opt/bin/flex_vision -c status
cat /proc/ax_proc/vin/statistics
sed -n '/VENC STATUS/,+2p' /proc/ax_proc/venc
cat /proc/ax_proc/pool
```

### 7.3 RTSP

```sh
# AX650 / AX615：PC 侧（AX615 网口可达时替换为实测 IP）
ffprobe -v error -show_streams rtsp://x.x.x.x:8554/axstream8   # AX650 grid
ffprobe -v error -show_streams rtsp://x.x.x.x:8554/axstream0   # AX615 主码流 VENC0 (H.265 2688x1520@30)
ffprobe -v error -show_streams rtsp://x.x.x.x:8554/axstream1   # AX615 子码流 VENC1 (H.264 720x576@30)

# AX637 及网络隔离时的 AX615：在板端回环验证
# （AX615 需对 axstream0 与 axstream1 分别验证 DESCRIBE 200）
bash -c 'exec 3<>/dev/tcp/127.0.0.1/8554; \
  printf "DESCRIBE rtsp://127.0.0.1:8554/axstream0 RTSP/1.0\r\nCSeq: 1\r\nAccept: application/sdp\r\n\r\n" >&3; \
  timeout 2 cat <&3'
```

URL 规则：`rtsp://<ip>:8554/axstream<VENC chn>`。**grid=1 时只有 `axstream8`（8 摄），
`axstream0..7` 不存在**；AX615 5-path 配置中 JPEG 定时抓拍通道（`VENC2`，`rtsp=0`）不走 RTSP，
通过 `-c status`（`JPEG RUNNING`）、`/proc/ax_proc/venc`（chn2）或 `-c dumpjpeg` 验证。

### 7.4 AX615 单摄功能回归测试（参考 `ut/flex_vision`）

参考 `ut/flex_vision/` 下的 `flex_vision_single_test.sh`（单摄，安装路径 `/opt/bin/flex_vision_single_test.sh`）、`flex_vision_dual_test.sh`（双摄，安装路径 `/opt/bin/flex_vision_dual_test.sh`）及循环压测脚本 `run_flex_vision_stress.sh`。

**硬件支持范围**：当前 AX615 测试硬件均为 SC438HAI 单摄，**仅支持 `flex_vision_single_test.sh` 对应的单摄用例（Case 1~5）**；`flex_vision_dual_test.sh`（默认 `cfg_sc438hai_sc438hai_dual_2lan.ini`，含 cam1 的 `switch_hdr 1`、cam1 主码流 `switch_res 5` 及 3 路 VENC 校验）仅列于下表对照，待具备双摄硬件后再执行。

#### 单摄 5 项核心用例（Case 1~5）

| Case | 用例 ID / 名称 | 测试步骤（单摄可执行） | 期望响应 / 判据 | 双摄脚本扩展（当前硬件不支持） |
|---|---|---|---|---|
| 1 | `FLEXVISION_SINGLE_0001` (`start`) | 启动 `flex_vision -p <ini>`，等待就绪后稳定 2s，再 `kill -TERM` 优雅退出（≤20s） | 10s 内日志出现 `Main Loop Starting`，进程存活不异常退出；退出日志含 `Stopping media flow` 且 `/proc/ax_proc/pool` 无残留 | 同左（使用 `cfg_sc438hai_sc438hai_dual_2lan.ini`） |
| 2 | `FLEXVISION_SINGLE_0002` (`status`) | 启动后持续观察 IVPS 五路流与编码出流 | `-c status` 显示 5 路 STREAM Channels（`VENC0` / `JENC2` / `VENC1` / `SKEL` / `IVES`）与线程 `VENC_CHN`×2 / `JPEG` / `SKEL_CHN` / `IVES_CHN` 全部 `RUNNING fail=0`；`/proc/ax_proc/ivps` 5 路均按预期分辨率与帧率输出；`/proc/ax_proc/venc` 中 `chn0`（H.265 2688×1520@30）、`chn1`（H.264 720×576@30）均 `STARTED` 且 `FrmDrop=0`、`ErrorCnt=0`（可附验 `-c dumpjpeg` 落盘；原 UT 轮询日志 `Chn0/Chn2: GetStream frame[10] OK`，见下方差异） | 额外校验第 3 路编码通道 `Chn3` |
| 3 | `FLEXVISION_SINGLE_0003` (`switch_hdr`) | `flex_vision -c "switch_hdr 0 2"` → 等 2s → `flex_vision -c "switch_hdr 0 1"` → 复验出流 | 返回 `switch_hdr cam=0 mode=2 OK` 与 `switch_hdr cam=0 mode=1 OK`，切换后 VENC 持续出流且无丢帧/报错 | 额外对 cam1 执行 `switch_hdr 1 2` / `switch_hdr 1 1` |
| 4 | `FLEXVISION_SINGLE_0004` (`switch_res`) | 主码流 `switch_res 0 1280 720` → 等 2s → `switch_res 0 2688 1520`；JPEG 定时抓拍 `switch_res 1 1280 720` → 等 2s → `switch_res 1 2688 1520`；子码流 `switch_res 2 640 360` → 等 2s → `switch_res 2 720 576` → 复验出流 | 每次返回 `switch_res chn=<N> <W>x<H> OK`，切换及恢复后 3 路编码通道持续出流且分辨率匹配 | 额外对 cam1 主码流执行 `switch_res 5 1280 720` ↔ `2688 1520` |
| 5 | `FLEXVISION_SINGLE_0005` (`switch_rot`) | `switch_rot 90` → 等 2s → `switch_rot 0` → 复验出流 | 返回 `switch_rot 90 OK` 与 `switch_rot 0 OK`（90° 应转置为 1520×2688），恢复后持续出流 | 同左 |

#### 执行方法 A（推荐：统一命令行逐步执行，兼容网口板与串口板）

```sh
# 0) 准备环境（在板端 shell 或 env_exec 执行；先按第 6 节清残留）
export LD_LIBRARY_PATH=/opt/lib
APP=/opt/bin/flex_vision
INI=/opt/etc/cfg_sc438hai_1cam_5path.ini   # IVPS 五路流（2 路 VENC + 1 路 JPEG 定时抓拍 + 1 路 SKEL + 1 路 IVES）
LOG=/opt/data/fv_ax615_ut.log

# 1) Case 1 (start): 启动并等待 10s 内出现 Main Loop Starting（busybox 无 setsid，统一用 nohup）
rm -f "$LOG"
nohup "$APP" -p "$INI" > "$LOG" 2>&1 < /dev/null &
APP_PID=$!
i=0
while [ "$i" -lt 10 ]; do
  grep -q "Main Loop Starting" "$LOG" 2>/dev/null && break
  sleep 1
  i=$((i + 1))
done
grep -q "Main Loop Starting" "$LOG" && sleep 2

# 2) Case 2 (status): 核对活动 VENC 通道持续出流
"$APP" -c status
cat /proc/ax_proc/venc

# 3) Case 3 (switch_hdr): cam0 SDR <-> HDR 切换
"$APP" -c "switch_hdr 0 2"   # 期望: switch_hdr cam=0 mode=2 OK
sleep 2
"$APP" -c "switch_hdr 0 1"   # 期望: switch_hdr cam=0 mode=1 OK
sleep 2
"$APP" -c status

# 4) Case 4 (switch_res): 主码流 chn0、JPEG 通道 chn1 与子码流 chn2 分辨率切换
"$APP" -c "switch_res 0 1280 720"    # 期望: switch_res chn=0 1280x720 OK
sleep 2
"$APP" -c "switch_res 0 2688 1520"   # 期望: switch_res chn=0 2688x1520 OK
sleep 2
# JPEG 定时抓拍通道 chn1（对应 JENC2）分辨率切换
"$APP" -c "switch_res 1 1280 720"    # 期望: switch_res chn=1 1280x720 OK
sleep 2
"$APP" -c "switch_res 1 2688 1520"   # 期望: switch_res chn=1 2688x1520 OK
sleep 2
# 子码流通道 chn2（对应 VENC1，默认 720x576）分辨率切换
"$APP" -c "switch_res 2 640 360"     # 期望: switch_res chn=2 640x360 OK
sleep 2
"$APP" -c "switch_res 2 720 576"     # 期望: switch_res chn=2 720x576 OK
sleep 2
"$APP" -c "dumpjpeg"                 # 可选：抽验定时 JPEG 通道触发落盘 OK
"$APP" -c status

# 5) Case 5 (switch_rot): 90° <-> 0° 运行时旋转切换
"$APP" -c "switch_rot 90"    # 期望: switch_rot 90 OK（1520x2688）
sleep 2
"$APP" -c "switch_rot 0"     # 期望: switch_rot 0 OK（2688x1520）
sleep 2
"$APP" -c status
cat /proc/ax_proc/venc

# 6) 优雅退出（必须等 teardown 释放 pool/vb/chn，最长 20s）并复核退出日志与池状态
kill -TERM "$APP_PID"
i=0
while kill -0 "$APP_PID" 2>/dev/null && [ "$i" -lt 20 ]; do
  sleep 1
  i=$((i + 1))
done
sed -n '/Stopping media flow/,$p' "$LOG"
cat /proc/ax_proc/pool
```

#### 执行方法 B（板端直接调用 UT 脚本与循环压测）

```sh
# 单项用例（case: 1/start, 2/status, 3/switch_hdr, 4/switch_res, 5/switch_rot）
LD_LIBRARY_PATH=/opt/lib sh /opt/bin/flex_vision_single_test.sh 1 /opt/etc/cfg_sc438hai_1cam_5path.ini

# 多轮循环压测（mode=1 单摄，loop_count=3；当前硬件不要传 mode=2）
LD_LIBRARY_PATH=/opt/lib sh /opt/bin/run_flex_vision_stress.sh 1 3 /opt/etc/cfg_sc438hai_1cam_5path.ini
```

#### 现行统一树与原 `ut/flex_vision` 脚本的差异注意

1. **INI 与通道映射**：AX615 统一使用 `cfg_sc438hai_1cam_5path.ini`（IVPS 五路流：`IVPS chn0`→`VENC0` 主码流 H.265 2688×1520@30、`IVPS chn1`→`JENC2` JPEG 定时抓拍 2688×1520@1fps、`IVPS chn2`→`VENC1` 子码流 H.264 720×576@30、`IVPS chn3`→`SKEL` 1280×720@10、`IVPS chn4`→`IVES` 256×128@5），同时完整覆盖 `switch_res 0`（主码流）、`switch_res 1`（JPEG 通道）与 `switch_res 2`（子码流）。
2. **`check_stream_frame10` 日志默认关闭且通道号不同**：现行 `src/media_front_ppl/media_thread_base.c`（`#if 0`）默认不打印 `Chn%d: GetStream frame[10] OK`，且 5-path 子码流位于 `VENC1`（原脚本查 `Chn2`）。因此原脚本的 Case 2~5 会在 `check_stream_frame10` 超时，现行统一树应使用方法 A（`-c status` + `/proc/ax_proc/venc`）验收，或仅在临时开启逐帧诊断日志且通道号匹配时使用原脚本。
3. **库路径与优雅退出**：脚本内未显式导出 `LD_LIBRARY_PATH=/opt/lib`，执行时需在命令行前缀传入；用例间必须等待 `kill -TERM` 优雅退出（≤20s）完成 teardown 释放 VB/pool，不可直接 `kill -9`。

### 7.5 AX637 OG05B10 三配置全量回归（必跑）

每次针对 AX637 执行冒烟回归时，**必须按以下顺序测完 `data/ini/ax637/` 下的全部 3 份 OG05B10 配置**（推荐先跑 `master` 确认硬件基线通路，再依次验证本地触发与 TSF 无线同步触发）：

| 顺序 | INI 文件（`/opt/etc/`） | 触发模式 | 关键参数（`sdrSettingIndex` / `eMasterSlaveSel` / `wireless_sync`） | `ax_frame_pulse` 预期 | `-c status` 关键判据 |
|---|---|---|---|---|---|
| 1 | `cfg_og05b10_2lan_master.ini` | Sensor Master 自驱 | `1` / `0` / `enable=0` | 未加载 | `CAMERA0 setting=1 (sdr=1, hdr=0)`，`Wireless Sync (TSF)` 为 `State: DISABLED` |
| 2 | `cfg_og05b10_2lan_sync_slave_local.ini` | SyncSlave + 本地 LPWM0_08 | `2` / `3` / `enable=0` | 未加载 | `CAMERA0 setting=2 (sdr=2, hdr=0)`，`Wireless Sync (TSF)` 为 `State: DISABLED` |
| 3 | `cfg_og05b10_2lan_sync_slave_wireless_sync.ini` | SyncSlave + TSF 无线同步（`ref=ptp`） | `2` / `3` / `enable=1` | 运行期自动加载且**引用计数 ≥ 1**；退出后自动卸载 | `CAMERA0 setting=2 (sdr=2, hdr=0)`，`Wireless Sync (TSF)` 为 `State: RUNNING`、`rate≈30.00Hz`、`trigger=1`、`ref_lost=0`、`fault=0`、`Diag: OK (pulses active)` |

#### 板端顺序执行模板（串口环境）

对上述 3 份 INI 依次执行同一套「启动 → 稳态采集 → RTSP 验证 → 优雅退出与冷却」闭环（将 `INI_NAME` 依次替换为三份文件名）：

```sh
# 依次取：
#   1) cfg_og05b10_2lan_master.ini
#   2) cfg_og05b10_2lan_sync_slave_local.ini
#   3) cfg_og05b10_2lan_sync_slave_wireless_sync.ini
INI_NAME=cfg_og05b10_2lan_master.ini
LOG="/opt/data/fv_ax637_${INI_NAME%.ini}.log"

# 1) 启动（双 fork setsid，确保 env_exec 正常返回）
rm -f "$LOG"
(cd /opt/data && LD_LIBRARY_PATH=/opt/lib setsid /opt/bin/flex_vision \
  -p "/opt/etc/$INI_NAME" </dev/null >"$LOG" 2>&1 &) >/dev/null 2>&1 </dev/null
sleep 12

# 2) 采集状态、模块与 /proc（12s 后 TSYNC 至少输出 2 条 5s 周期监控日志）
echo "=== PID ==="; pidof flex_vision
echo "=== MOD ==="; lsmod | grep -E "ax_frame_pulse|ax_lpwm" || true
echo "=== STATUS ==="; LD_LIBRARY_PATH=/opt/lib /opt/bin/flex_vision -c status 2>&1
echo "=== VIN ==="; cat /proc/ax_proc/vin/statistics
echo "=== VENC ==="; sed -n '/VENC STATUS/,+2p' /proc/ax_proc/venc
echo "=== LOG_KEY ==="; grep -E "wireless_sync|TSYNC|media_flow_setup|Media flow|Main Loop|ERROR|FAIL|consecutive" "$LOG" | tail -30

# 3) RTSP 验证（网口可达时优先开发机 ffprobe；否则板端回环 DESCRIBE）
bash -c 'exec 3<>/dev/tcp/127.0.0.1/8554; \
  printf "DESCRIBE rtsp://127.0.0.1:8554/axstream0 RTSP/1.0\r\nCSeq: 1\r\nAccept: application/sdp\r\n\r\n" >&3; \
  timeout 2 cat <&3'

# 4) 切下一份 INI 前优雅退出并冷却 >=10s（最后一份如需保持运行供检查可跳过此步）
PID=$(pidof flex_vision 2>/dev/null || true)
[ -n "$PID" ] && kill -TERM "$PID"
for i in 1 2 3 4 5 6 7 8 9 10; do
  pidof flex_vision >/dev/null 2>&1 || break
  sleep 1
done
sleep 10
echo "POST_PID=$(pidof flex_vision 2>/dev/null || true)"
echo "POST_POOL=$(grep -cE '^[0-9]+[[:space:]]+[01][[:space:]]' /proc/ax_proc/pool 2>/dev/null || true)"
echo "POST_MOD=$(lsmod | grep -E 'ax_frame_pulse|ax_lpwm' || true)"
```

- 切 ini 判据：每轮退出后必须确认 `POST_PID=` 为空、`POST_POOL=0`，且第 3 项退出后 `ax_frame_pulse` 已自动从 `lsmod` 消失；`dmesg` 无 panic / oops / `PWM device already freed`。

## 8. 判定标准

| 检查项 | AX650 | AX615 | AX637 |
|---|---|---|---|
| 启动日志 | `media_flow_setup done` + `Media flow started successfully` | 同左 | 同左 |
| STREAM Channels | 8 路 VIN → grid VENC8 | 1 路 VIN → IVPS 5 路：`VENC0`（主）+ `VENC1`（子）+ `VENC2`（JPEG 定时抓拍）+ `SKEL` + `IVES` | 1 路 VIN → VENC0 |
| 输出 | grid：H.264 2880×2160@30（以 ini `[multiGrideDisplay] nEncoderType` 为准） | 主码流 H.265 2688×1520@30 + 子码流 H.264 720×576@30 + JPEG 定时抓拍 2688×1520@1fps + SKEL NPU 1280×720@10 + IVES 256×128@5 | H.264 2592×1944@30 |
| VENC | chn8 `STARTED`，`OutFps≈30`，`FrmDrop=0`，`EncFail=0` | `/proc/ax_proc/venc`：`chn0`（H.265, `OutFps≈30`）、`chn1`（H.264, `OutFps≈30`）均 `STARTED`、`ErrorCnt=0`；JPEG（`JENC2`, `1fps`）由 `-c status` `JPEG RUNNING` + `/proc/ax_proc/ivps` chn1 + `snapshot_chn2_*.jpg`/`dumpjpeg` 验证 | chn0 `STARTED`，`OutFps≈30`，`FrmDrop=0`，`EncFail=0` |
| RTSP | `axstream8` DESCRIBE 200，SDP 含 H264 | `axstream0` DESCRIBE 200（H265 + PCMA）且 `axstream1` DESCRIBE 200（H264）；JPEG 通道 `rtsp=0` 不走 RTSP | `axstream0` DESCRIBE 200，H264 |
| 线程 | `VENC_CHN fail=0`；`multi-display State=RUNNING`，`Compose fail=0` | `VENC_CHN` / `JPEG` / `SKEL_CHN` / `IVES_CHN` / `AUDIO` 全部 `RUNNING fail=0` | `VENC_CHN RUNNING fail=0` |
| IMU | `State=RUNNING`，`errors=0`，`total` 持续增长 | ini `enable=0`（DISABLED，正常） | ini `enable=0`（DISABLED，正常） |
| Wireless Sync (TSF) | 当前 HAL 过滤（不要求） | 当前 HAL 过滤（不要求） | `master` / `sync_slave_local`：`State=DISABLED`、`ax_frame_pulse` 未加载；`sync_slave_wireless_sync`：`ax_frame_pulse` 引用计数 ≥ 1、`State=RUNNING`、`rate≈30.00Hz`、`trigger=1`、`ref_lost=0`、`fault=0`、`Diag: OK (pulses active)`，优雅退出后自动卸载 |
| 内核 | 无 panic/oops；VIN/MIPI 无持续报错 | 同左 | 同左 |

判读注意：

- **AX650 grid 模式不要用 `VENC PTS Sync` 判断同步**：主码流通道 0..7 未创建，该段读到的是 0；
  看 `multi-display` 段的 `State=RUNNING`、`Compose fail=0` 和 `Dropped` 是否稳定。
- AX615 / AX637 单摄时 `VENC PTS Sync` 显示 `insufficient channels yet (1)` 属正常。
- `FrmDrop` / `EncFail` 应保持 0；`OutFps` 允许小幅波动（±1）。
- `media_flow_setup done` 只出现一次；重复出现说明重启了整条流。
- AX615 单摄功能回归（7.4 节）需满足 `switch_hdr` / `switch_res` / `switch_rot` 全部返回 `OK`，切换及恢复后活动 VENC 通道持续出流且 `FrmDrop=0`、`EncFail=0`，优雅退出后 `/proc/ax_proc/pool` 无残留。
- AX637 OG05B10 冒烟（7.5 节）须 **3 份 ini 全部 PASS**（`master`、`sync_slave_local`、`sync_slave_wireless_sync` 均稳定出流 H.264 2592×1944@30、`FrmDrop=0`、`EncFail=0`，且 `sync_slave_wireless_sync` 满足上表 TSF 判据及退出自动卸载 `ax_frame_pulse`）。

## 9. DFX 顺序与判据

推荐顺序：`diff --readonly` → `sensor` →（清残留、启动）→ `status`；
不出流时先 `novideo`，再回头核对 ini 与驱动。

### 9.1 代码差异（在 AX637 的 git 仓库跑）

```sh
cd msp/sample/flex_vision
python3 "$FV" diff --readonly
# 或显式指定项目
python3 "$FV" diff --readonly --proj msp/sample/flex_vision
```

- AX650/AX615 目录不是 flex_vision 自己的 git 仓库（会落到 SDK 的 sample 仓库），
  `diff` 必须在 AX637 目录执行或传 `--proj`。
- `--readonly` 检查 `src/sdk_hal/`、`src/common/`、`data/ini/` 是否被改；被改即 FAIL。

### 9.2 Sensor 一致性（在各自平台目录跑，用各自 SDK 驱动树）

```sh
# AX650
cd msp/sample/flex_vision
python3 "$FV" sensor --ini data/ini/ax650/cfg_og02c10_8cam_2lan_bmi088_irq.ini \
  --host x.x.x.x

# AX615（网络不可达时不要加 --host）
cd msp/sample/flex_vision
python3 "$FV" sensor --ini data/ini/ax615/cfg_sc438hai_1cam_5path.ini \
  --host x.x.x.x

# AX637（网络不可达时不要加 --host；3 份 OG05B10 ini 均校验）
cd msp/sample/flex_vision
for ini in cfg_og05b10_2lan_master.ini \
           cfg_og05b10_2lan_sync_slave_local.ini \
           cfg_og05b10_2lan_sync_slave_wireless_sync.ini; do
  python3 "$FV" sensor --ini "data/ini/ax637/$ini"
done
```

逐项检查：`nSensorLibName` 驱动目录、`*_settings.h` 与 `sdrSettingIndex` 范围、几何是否在枚举里、
`libsns_*.so` 是否已编译、tuning bin 是否存在、`eLaneNum/nDataLaneMap/nClkLane` 是否与接线一致。
`null.bin` 表示用驱动默认 ISP，属正常。

### 9.3 不出流分层排查（E1→E5）

```sh
python3 "$FV" novideo --host <IP> --ini <cfg.ini>
```

| 层 | 命令 | 通过判据 |
|---|---|---|
| E1 I2C | `i2cdetect -y -r 0..3` | sensor 地址出现（`UU` 也算存在）；整条总线全空查供电/复位/接线/驱动 |
| E2 MIPI | `cat /proc/ax_proc/mipi_rx/attr|status` | `LaneNum/DataRate/DataLaneMap/ClkLane` 与 ini 一致；出流 dev 的 lane 可能瞬时读 0，以 VIN 帧计数为准 |
| E3 VIN dev | `vin/statistics` 的 DEV 段 | `OutFrmCnt/OutFps` 增长 |
| E4 配置 | `fv_doctor.py sensor` | settingIndex/几何/驱动/tuning 全部匹配 |
| E5 VIN chn / 下游 | `vin/statistics` 的 CHN 段、`status` | CHN 有帧 → IVPS/VENC/RTSP 逐级对应 |

帧率不足（声明 60fps 但 0~1 帧）先查三元组：`sync_fps` / `sdrSettingIndex` / `sdrDataRate`
必须同一档位；再核对板端 `libsns_*.so` 是否含该帧率表；最后看 `PWM device already freed`
（有则必须重启）。AX637 的 OG05B10 冒烟三元组是 `30 / 1(master) 或 2(sync_slave) / 960`（旧 IMX273 硬件为 `60 / 3 / 600`）。

#### 无线同步（`[wireless_sync] enable=1`）无流 3 步快速定界

1. **5 秒看 `-c status`**：执行 `LD_LIBRARY_PATH=/opt/lib /opt/bin/flex_vision -c status`，直接看 `--- Wireless Sync (TSF) ---` 段：
   - `State: SKIPPED` → 当前平台未启用 TSF（或 `PLATFORM_TSF` 未生效）；
   - `State: OPEN_FAILED (open_ret=...)` → 查 `/dev/ax_frame_pulse`、参考源节点（`/dev/ptp0` / `/dev/ttyS3` / `/dev/aic_tsf`）或 `peer`/`listen_port` 配置；
   - `State: EXITED` / `fault!=0` / `bad>0` → 查 `[TSYNC]` 异常日志、`fault_errno` 与 `dmesg`；
   - `State: RUNNING` 但 `trigger=0` 或 `frames=0` 或 `ref_lost=1` → 查对端 `controller` 是否起发、`auto_start` 或参考时钟锁存状态；
   - 日志出现 `100 consecutive GetStream failures` 时，紧随其后也会自动打印一行 `[wireless_sync] state=... frames=... trigger=... ref_lost=... fault=...` 摘要。
2. **核查内核与参考源**：`lsmod | grep ax_frame_pulse` 确认引用计数 ≥ 1（`0` 表示没有任何进程打开 `/dev/ax_frame_pulse`），同时确认参考设备（如 `/dev/ptp0`、`ptp4l`、`/dev/ttyS3`）存在且有数据。
3. **二分硬件通路 vs 脉冲链路**：若 `-c status` 显示 `Diag: OK (pulses active)` 且 `frames` 按目标帧率稳定递增但 VIN/VENC 仍 0 帧，先切同板 `cfg_og05b10_2lan_master.ini` 验证 Sensor→MIPI→VIN→VENC 硬件通路；master 有流则聚焦排查 LPWM0_08 引脚/pinmux/硬件连线与 SyncSlave 寄存器表（`sdrSettingIndex`）。

## 10. 日志与异常

```sh
# 内核
python3 "$DEV" --platform ax650 --host x.x.x.x run \
  "dmesg | grep -nE 'panic|Oops|BUG:|Call trace|Unable to handle|hung task'"
python3 "$DEV" --platform ax650 --host x.x.x.x run \
  "dmesg | grep -inE 'error|fail|timeout|denied' | tail -80"

# AXSyslog：最新日期 syslog + 内核 user.log
python3 "$DEV" --platform ax650 --host x.x.x.x logs --lines 500
python3 "$DEV" --platform ax650 --host x.x.x.x run \
  "d=\$(ls -1t /opt/data/AXSyslog/syslog | head -1); \
   grep -inE 'error|fail|timeout|segfault|assert|panic|Oops|BUG:' /opt/data/AXSyslog/syslog/\$d | tail -80"
python3 "$DEV" --platform ax650 --host x.x.x.x run \
  "grep -nE 'panic|Oops|BUG:|Call trace|Unable to handle|hung task' \
   /opt/data/AXSyslog/kernel/user.log | tail -60"
```

- syslog 是业务侧（进程退出/断言/调用失败），`kernel/user.log` 是内核态；时间对不齐时用
  `dmesg` 相对时间 + `uptime` 对齐。
- 有 `[<hex>] func+0xOFF/SIZE [ko]` 栈 → 用 `addr2line` 等工具解析调用栈；
  有 core → 先 `get` 回本机，再用 gdb/core 分析工具解析。
- `dmesg -c` 是有损动作：先备份到 `/tmp/dmesg.bak` 并说明原因。

## 11. 常见问题

| 现象 | 原因 / 处理 |
|---|---|
| 启动失败 `ret=0x80000004` | 上次异常退出的 VB 池/通道残留：`board_reset.sh`；仍不干净则重启 |
| AX650 拉 `axstream0` 无流 | grid=1 只创建合成通道 `axstream8`，主码流不存在 |
| AX650 grid 实际是 H.264 而文档写 H.265 | 以 ini `[multiGrideDisplay] nEncoderType` 为准（当前 0=H.264），与 `[Encode]` 无关 |
| AX650 IMU 无数据 | 先确认 ini `[IMU] enable/chip_type/mode` 与 `/dev/ax_imu`；对应的 `.ko` 由程序自动加载，不要手动 insmod。旧进程残留则干净重启 |
| AX650 启动瞬间 `Get dev raw frame failed` / `af_stat Pointer is null` | 启动瞬态；确认 8 路 VIN 的 `OutFrmCnt` 持续增长、`OutFrmDrop=0` 即可，不要据此改配置 |
| AX615 程序起不来 / 链接失败 | `/opt/lib` 缺 `libstdc++.so.6`（`libax_skel.so` 依赖） |
| AX615 无法 `wget`/`tee`/`nc` | busybox 未编入这些 applet；用 `put`/scp，清理脚本输出会丢失但动作仍执行 |
| AX615 `setsid: applet not found` | 该 busybox 未编入 setsid；后台启动改用 `nohup ./flex_vision ... &` |
| AX615 `fv_doctor.py sensor` 报 `no driver dir matching` | 工具未适配 AX615 的 `sensor/driver/<vendor>_<model>` 布局；人工确认 `driver/smartsens_sc438hai` 与板端 `libsns_sc438hai.so` 即可，实际可正常出流 |
| AX650 `/dev/ax_imu` 启动前不存在 | 正常：程序按 `[IMU]` 自动 `insmod /soc/ko/ax_bmi088_spi.ko`，退出时自动 `rmmod`；**不要手动加载/卸载** |
| AX637 串口传二进制被截断 | tty 行缓冲：分块 ≤2 KB，接收端 `head -c <字节数>`，传完比 md5 |
| AX637 / AX615 串口连不上 | 确认串口可用，重新获取最新串口地址，不要复用旧地址 |
| AX637 跑 IMX273 ini 不出流 | 板端实装 OG05B10 单摄，应使用 `cfg_og05b10_2lan_master.ini`（或对应 `sync_slave` ini） |
| AX637 `/proc/ax_proc` 不存在 | 画像未验证；先 `ls /proc/ax_proc`，改用日志/`-c status` |
| 声明 60fps 但 0~1 帧且无报错 | 先查 `sync_fps`/`sdrSettingIndex`/`sdrDataRate` 三元组，再查板端 `.so`，最后查 PWM 是否被弄坏（必须重启） |
| `layer rules` 报 `com_cfg_parse.c count = 0` | `src` 是软链接而脚本用了 `find`（未加 `-L`）；当前脚本已修为 `find -L`，若回退代码注意保留 |
| `repo sync` 与 AX650 `msp/sample/flex_vision` 冲突 | 该路径现在是普通目录（非独立 repo 项目），sync 前先确认是否需要改用 AX637 的仓库 |

## 12. 回归记录模板

| 项 | AX650 | AX615 | AX637 |
|---|---|---|---|
| 编译结果 / 产物 md5 | | | |
| 部署 md5 一致 | | | |
| `media_flow_setup done` | | | |
| VENC 通道 / OutFps / FrmDrop / EncFail | | | |
| RTSP 通道 / 编码 / 分辨率 | | | |
| 线程 fail / timeout | | | |
| IMU（适用时） | | | |
| AX615 单摄功能切换（`switch_hdr` / `switch_res` / `switch_rot`） | 不适用 | | 不适用 |
| AX637 OG05B10 三配置（`master` / `sync_slave_local` / `sync_slave_wireless_sync`） | 不适用 | 不适用 | |
| 内核异常（panic/oops） | | | |
| 结论（PASS/FAIL） | | | |

## 13. 2026-12-03 基线结果

- 代码：`HEAD=d262117`，工作区额外改动 `data/sh/check_layer_rules.sh`、本文档
- 产物 md5：
  - AX650 `ff326040e0cd95801d54ab4bcfe69b1d`（574472 B）
  - AX615 `5aa65916417341ea531d32dd1b779029`（382588 B）
  - AX637 `788ac3bfeaebe893672a5976d3b28e69`（582952 B）
- ini md5 与本地一致：`6ce100c9…`（AX650）/ `868c8558…`（AX615）/ `87439df6…`（AX637）
- 进程保持运行：AX650 pid 1330、AX615 pid 7881、AX637 pid 16589
- 日志：`/opt/data/fv_ax650_baseline.log`、`/opt/data/fv_ax615_baseline.log`、
  `/opt/data/fv_ax637_baseline.log`
- 注：AX650 为验证 IMU 驱动自动加载做过一次干净重启，pid 与首轮不同，其余结果不变。

| 项 | AX650 | AX615 | AX637 |
|---|---|---|---|
| 编译 | RC=0，门禁 PASS | RC=0，门禁 PASS | RC=0，门禁 PASS |
| 部署 md5 | 一致 | 一致 | 一致 |
| `media_flow_setup done` | 有 | 有 | 有 |
| VENC 通道 / FPS | chn8，29.81fps，~3.7Mbps | chn0，Send2FwFps 29.8 | chn0，59.9fps |
| 丢帧 / 编码失败 | EncStat=2，线程 fail=0 | DropBs=0，ErrorCnt=0，TimeOut=0 | FrmDrop=0，EncFail=0 |
| RTSP | `axstream8`，H.264 2880×2160@30 + PCMA；6 s 收 156 帧 | `axstream0`，H.265 2688×1520@30 + PCMA；6 s 收 160 帧 | `axstream0`，H.264 1440×1080；DESCRIBE 200 |
| 线程 | VENC fail=0（启动 timeout=6）、AUDIO fail=0 | VENC/IVES/SKEL/AUDIO fail=0 | VENC fail=0 |
| 其他 | multi-display RUNNING，启动 drop_rounds=1，之后 max_spread=1us | SKEL/IVES 工作（12/5fps tap） | SKEL/IVES/audio 按预期降级 |
| IMU | RUNNING，errors=0，399.37Hz；无 kfifo overrun（启动 `dropped 226 backlog frames` 属正常首帧 flush） | 不适用 | DISABLED（ini enable=0） |
| 内核异常 | 启动瞬间 ISP/VIN 有报错，随后稳定；无 panic/oops | 无 | 无；仅 boot 期 cipher/rpmsg 告警 |
| 结论 | **PASS（启动 VIN/ISP 瞬态 WARN）** | **PASS（sensor 工具误报 WARN）** | **PASS** |

非阻塞 WARN：

1. AX615 `fv_doctor.py sensor` 报驱动目录不存在，是工具未适配 `sensor/driver/` 布局；
   实际驱动目录为 `driver/smartsens_sc438hai`，板端 `libsns_sc438hai.so` 存在且出流正常。
2. AX615 busybox 没有 `setsid`，后台启动需用 `nohup`；清理脚本因缺 `tee` 无输出但动作执行。
3. AX650 启动瞬间（11:01:07~08）出现 14 次 `AX_VIN_GetDevFrame ... Get dev raw frame failed`
   和若干 `ax_isp_drv_af_stat_setup: Pointer is null!`；之后 8 路 VIN 全部 8805 帧、30.00fps、
   `OutFrmDrop=0`、`VErrCnt/HErrCnt/OverFlowCnt/UndoneCnt=0`，判定为启动瞬态，不计失败。

修正记录（2026-12-03）：

- 上一版基线错误地写成“AX650 需要手动 `insmod /soc/ko/ax_bmi088_spi.ko`”。实际程序在
  `sdk_hal_base_init()` 中按 ini `[IMU]` 调用 `com_hw_adapt_imu_prepare()` 自动加载，
  退出时 `com_hw_adapt_imu_release()` 自动 `rmmod`。
- 干净复测证据：启动日志出现 `insmod /soc/ko/ax_vsync_ctrl.ko loaded` 与
  `insmod /soc/ko/ax_bmi088_spi.ko loaded`；退出日志出现对应的 `unloaded`；退出后
  `/proc/modules` 无 `ax_bmi088_spi`、`/dev/ax_imu` 消失。
- 之前看到的 89718 次 kfifo overrun 是手动预加载造成驱动在等待期间累积数据；
  程序自动加载时 `grep -c 'kfifo OVERRUN'` 为 0。**不要手动 insmod/rmmod。**

