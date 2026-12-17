---
name: telnet-device-debug
description: >
  通过 telnet(不通时自动 fallback 到 ssh) 连接嵌入式开发板(AX615/AX620/AX650 等)做远程调试：
  执行命令、上传并运行脚本、采样 CPU user/sys 分布、查看内存/进程/线程/负载、拉取 dmesg 与内核日志定位 panic、
  在板端与本机之间传文件(core/日志/.ko/ini)。
  Use this skill whenever the user wants to connect to a board over telnet, run a command on a
  device, ask for a board's CPU/memory/process/thread usage, pull kernel logs, or debug a board
  remotely — even if they don't say "telnet". 触发词：连板子 / 上板 / 板子 IP / telnet 连接设备 /
  开发板调试 / 跑个命令到板子上 / 看板子 CPU 占用 / 分析进程线程 / 拉 dmesg / 板子日志 /
  拉 core / 从板子拷文件 / 传文件到板子。
  被调试工程是 flex_vision 时，还提供定制 DFX：`flex_vision -c status` 运行态、
  与 git 原版的代码差异、ini sensor 配置与驱动树的一致性检查（见 `agents/flex_vision-dfx.md`）。
  触发词：flex_vision 状态 / flex_vision status / 比对代码差异 / sensor 配置和驱动不一致 /
  ini 与实际 sensor 不符。
---

# Telnet 设备调试（telnet-device-debug）

通过 `telnet` 连接开发板，自动登录后执行命令 / 上传脚本 / 采样分析。
**telnet 连接不上时自动改用 `ssh` 登录**（需本机装有 `sshpass`，密码走 `SSHPASS` 环境变量，不落 argv/文件）。

封装脚本（本 skill 已安装时的实际路径）：

```
~/.claude/skills/telnet-device-debug/device.py
```

安装：工程内可用 `bash data/skills/install.sh`（按 SKILL.md 的 `name` 安装/软链，
默认安装本 skill）。手工安装时，目录名要用 `telnet-device-debug`，不要用 `board_ai_test`。

## 平台画像（可选，平台相关行为）

本 skill 的连接/执行是通用的；只有 `/proc` 采集布局、预期内核 HZ、运行时库路径与平台有关。
用户给出目标平台（`ax615` / `ax650` / `ax637`）时：

```bash
python3 <flex_vision>/data/skills/platforms/resolve.py --platform <p>     # 画像摘要
python3 <flex_vision>/data/skills/board_ai_test/device.py --platform <p> platform
python3 .../device.py --platform <p> --host <ip> proc                    # 仅画像支持时
```

- 平台来源优先级：用户显式给出 > `FV_PLATFORM` > 不指定（保持通用行为）。
- **不要从板子 IP 推断平台**；拿不准就问一次“目标板是 AX615 / AX650 / AX637？”。
- 平台能力、运行路径、平台专属坑以 `data/skills/platforms/<p>/profile.json` 与 `rules.md` 为准。
- `proc` 子命令在画像 `capabilities.proc_ax_proc=false` 时会被拒绝，改用 `run "cat /proc/..."`。

## 连接流程（关键：板子 IP 用自然语言问用户）

`device.py` **故意不设默认 IP**：拿不到 IP 时它直接以退出码 2 退出，不会猜、不会去连别的板子。
这是刻意的设计——一个会话里同时存在多台板子是常态，猜错 IP 会把命令打到错误的设备上，
所以拿不准就**问**。

因此当用户让你"连板子/上板跑个命令"但没给 IP 时：

1. 用自然语言问一次，例如：**"板子 IP 是多少？"**（可以顺带确认用户名，默认 root）。
2. 拿到 IP 后，后续所有调用都带 `--host <ip>`（或导出 `TELNET_HOST=<ip>`）。
3. 同一会话内多步操作**不要反复追问** IP——记住用户给的地址，直到用户换板子。
4. 用户会自然地说"换到 x.x.x.x 了"之类的话，按新 IP 覆盖即可。

口令由用户通过 `--pass` 或环境变量 `TELNET_PASS` 提供，默认不内置。
**不要把密码写进任何会被提交的文件。**

## 前置检查（首次连接前做一次）

```bash
python3 -c "import telnetlib; print('telnetlib ok')" 2>/dev/null || echo "缺 telnetlib(需 python<3.13)"
timeout 3 bash -c "echo > /dev/tcp/<设备IP>/23" 2>/dev/null && echo "23端口通" || echo "不通/超时"
which sshpass && echo "sshpass ok(用于 telnet 不通时的 fallback)" || echo "无 sshpass(ssh fallback 不可用)"
```

- 脚本不依赖 Python 的 `telnetlib`：`telnetlib` 在 Python 3.13 已移除，脚本会自动退回内置的
  socket telnet 实现（`_MiniTelnet`，含 IAC 协商处理），**3.13+ 也能直接用**。
- 本机没有 `telnet` 客户端也无妨——脚本用 Python 原生 socket 实现 telnet，不依赖系统 `telnet` 命令。
- 没有 `sshpass` 也不影响 telnet 主流程，只是 telnet 不通时无法 fallback 到 ssh。

## 退出码与超时

- **远端退出码会透传**：`run`/`script`/`cpu`/`mem`/`ps`/`uptime` 执行完后，device.py 以板端命令的
  退出码退出（可在 `$?` 里判断成功与否）；超时为 **124**，连接失败为 **3**。
- `--timeout <秒>` 控制超时，默认 `run=40 / script=60 / get=300 / put=120 / cpu=interval+150`。
- 超时被截断时，输出尾部会带 `[TIMEOUT after Ns, output truncated]`，不会静默返回半截结果。

## 连接参数（优先级：命令行 > 环境变量 > 默认值）

| 参数 | 环境变量 | 默认值 |
|------|----------|--------|
| `--host` | `TELNET_HOST` | **无**（必填，缺失即退出码 2） |
| `--user` | `TELNET_USER` | `root` |
| `--pass` | `TELNET_PASS` | **无**（必填，缺失即退出码 2） |
| `--port` | `TELNET_PORT` | `23`（telnet 端口） |

> ssh fallback 固定用 22 端口，用户名/密码复用 `--user`/`--pass`；密码经 `SSHPASS` 环境变量传给 `sshpass -e`，不进命令行。

## 用法

```bash
DEV=~/.claude/skills/telnet-device-debug/device.py
IP=x.x.x.x          # 由用户提供

# 1) 执行单条/多行命令
python3 "$DEV" --host $IP run "df -h"
python3 "$DEV" --host $IP run "cat /proc/cmdline; echo ---; uname -a"
python3 "$DEV" --host $IP run "dmesg | tail -30"

# 2) 上传本地脚本执行
python3 "$DEV" --host $IP script /tmp/xxx.sh arg1 arg2

# 3) CPU user/sys 分布(两次采样, 默认间隔5s, 输出进程+线程 Top)
python3 "$DEV" --host $IP cpu --interval 5

# 4) 内存概况
python3 "$DEV" --host $IP mem

# 5) 进程/线程快照(可过滤关键字)
python3 "$DEV" --host $IP ps "ax_isp"
python3 "$DEV" --host $IP ps

# 6) 负载/运行时间/进程数
python3 "$DEV" --host $IP uptime

# 7) 从板端拉文件(core dump / .ko / 日志 / 截图)
python3 "$DEV" --host $IP get /opt/data/650_demo/run.log ./run.log
python3 "$DEV" --host $IP get /opt/data/core-flex_vision ./core-flex_vision

# 8) 上传文件到板端(覆盖 ini / 库 / 脚本)
python3 "$DEV" --host $IP put ./cfg_og02c10_8cam_2lan.ini /opt/data/650_demo/cfg.ini

# 9) 平台 /proc 一站式采集(AX650 布局; 需画像 proc_ax_proc 支持)
python3 "$DEV" --host $IP proc

# 10) 最近一次异常的日志(最新日期 syslog + 内核 user.log)
python3 "$DEV" --host $IP logs
python3 "$DEV" --host $IP logs --lines 500
```

> 传输方式：ssh 连接时直接走 `scp`；telnet 连接时在板端 `gzip | base64` 后经终端回传解码。
> 大文件（core dump、大日志）在 telnet 下较慢，优先让板子开 ssh 或改用 HTTP。

## 板端自动化调试铁律：NFS 只挂 `/mnt`，程序从 `/opt/data` 运行

**禁止把服务器目录挂到板子的 `/tmp`（或任何会被进程 cwd/日志占用的路径）。**

原因（已实际踩坑）：板子 `/tmp` 挂成 `hard` NFS 后，reboot 时关机脚本先停网络，
`umount -r` 因挂载点被进程占用而失败（`umount: can't remount ... read-only`），
随后内核在 `hard` 挂载上无限重试（`nfs: server ... not responding, still trying`），
`The system is going down NOW!` 之后彻底卡死，只能断电。

### 标准流程

```bash
# 1) 板端：NFS 挂到 /mnt（不要挂 /tmp）
mkdir -p /mnt
mount -t nfs -o nolock x.x.x.x:/data/user_home/user /mnt

# 2) 把程序、ini、依赖库从共享目录复制到本地盘（/opt/data 可写且不占 NFS）
#    （用 /opt/data/650_demo 或直接放 /opt/data 均可，关键是本地盘执行）
mkdir -p /opt/data/650_demo
cp /mnt/share/650_demo/flex_vision /mnt/share/650_demo/*.ini /opt/data/650_demo/
# 若板端 rootfs 缺少第三方库，也一并拷到本地（示例）
cp -a /mnt/share/650_demo/lib /opt/data/650_demo/ 2>/dev/null || true

# 3) 从本地盘运行，日志也写本地盘
cd /opt/data/650_demo
./flex_vision -p cfg_og02c10_8cam_2lan.ini > /opt/data/650_demo/run.log 2>&1 &

# 4) 拷贝完成后尽量立刻卸载；至少 reboot 前必须卸载
cd /
umount /mnt 2>/dev/null || umount -l /mnt
```

### 硬性要求

- 应用的 cwd、日志、临时文件**不得**落在 NFS 挂载点上；不要 `cd /mnt/...` 后启动进程。
- reboot 前检查并清理占用：
  ```bash
  cd /
  mount | grep nfs
  fuser -vm /mnt 2>/dev/null
  umount /mnt || umount -l /mnt
  ```
- 若某板子 `/tmp` 已被历史脚本挂成 NFS：先 `mount | grep nfs` 确认，不要再用它跑程序；
  能卸载就 `umount /tmp`，不能卸载就避开 `/tmp`，并优先用 `reboot -f` 或
  `echo b > /proc/sysrq-trigger` 强制重启（测试板）。
- 必须保留 NFS 在线访问时，使用 `soft` 而不是 `hard`，并缩短超时：
  `mount -t nfs -o nolock,soft,timeo=100,retrans=3 ...`。
- 拷到 `/opt/data` 后如需更新程序：重新挂 `/mnt` → 覆盖 `/opt/data/650_demo` → 卸载 `/mnt` → 重启应用。

## 启动前清理：残留进程与通道资源（必做）

上一次运行如果是被 **OOM kill** 或 **SIGSEGV** 结束的，`teardown` 不会执行，内核里可能还留着
VB 池 / 通道资源。下一次启动会在 `sdk_hal_base_create_comvb` 处失败（现象：
`ERROR: sample check failed: (AX_SUCCESS != s32Ret), ret=0x80000004`），与业务配置无关。

**每次启动新程序前先跑一次清理脚本**（幂等，干净时立即返回）：

```bash
DEV=~/.claude/skills/telnet-device-debug/device.py     # 工程内为 <skill>/device.py
python3 "$DEV" --host $IP script <skill>/scripts/board_reset.sh flex_vision
```

处理顺序（脚本内实现，逐级升级）：

1. `pidof` 找到进程 → `TERM`，2s 后仍在则 `KILL`；
2. 仍检测到内核池残留 → 卸载媒体模块（venc/ivps/proton/vpp/vgp/tdp/jenc/... → `ax_pool`）
   再 `modprobe`/`insmod ax_pool` 重载；
3. 仍不干净 → `sync; reboot -f`（测试板可断电重启）。

判据是 `/proc/ax_proc/pool` 的池条目数（`^id isComm ...`）。干净时输出 `clean` 并退出 0。
**不要在看都没看的情况下直接 reboot**：先让脚本判断，能清掉就不必重启。

> 注意：脚本只卸载媒体模块，不动 `ax_cmm/ax_sys/ax_base`（这几个是系统内存与基础层，
> 卸载重载风险高）。所以它能处理"媒体池残留"，处理不了"基础层损坏"，后者直接 reboot。

## flex_vision 工程定制检查（工程名匹配时启用）

**判定**：被调试工程目录含 `src/media_front_ppl/` 与 `Makefile.dynamic`，且 `data/skills/` 存在。
命中后，除通用调试外还跑下面四项（脚本：`scripts/fv_doctor.py`，细则见 `agents/flex_vision-dfx.md`；D 仅在不出流时使用）：

```bash
FV=data/skills/board_ai_test/scripts/fv_doctor.py
python3 "$FV" status --host $IP            # A. 运行态：flex_vision -c status（进程须已在跑）
python3 "$FV" diff --readonly              # B. 与 git 原版比对（含只读层漂移）
python3 "$FV" sensor --ini <cfg.ini>       # C. ini sensor 配置 vs 驱动树/已编译 .so/tuning bin
python3 "$FV" novideo --host $IP --ini <cfg.ini>   # D. 不出流分层排查：I2C -> MIPI -> VIN
```

- **A 运行态**：`-c` 走本机 CMD 端口 9090，不需要 `-p`；解析 `STREAM Channels`（每行一条
  `vin -> ivps@fps (link|user)` 链路）、`VENC PTS Sync`、`Sensor`、VB 池，链路低于 `--min-fps` 或
  `OUT_OF_SYNC` 时告警。失败先区分：进程没起 / 端口被占 / 命令被裁剪。
- **B 代码差异**：flex_vision 自身是 git 仓库；默认对比 `HEAD`，`--rev <rev>` 对比上游，
  `--readonly` 单独检查 `src/sdk_hal/`、`src/common/`、`data/ini/` 是否被动过（应用 skill 假设只读）。
- **C sensor 一致性**：逐 sensor 核对 `nSensorLibName` → 驱动目录、`*_settings.h` 与
  `sdrSettingIndex` 范围、`nWidth x nHeight` 是否在枚举里、`libsns_*.so` 是否已编译、
  tuning bin 是否找得到；`--host` 时再核对板端 `/opt/bin`、`/opt/etc/*.bin`、`/opt/lib|/soc/lib` 的部署物。
- **D 不出流排查**：一次采集 `i2cdetect -y -r 0..3`、`mipi_rx/attr`、`mipi_rx/status`、
  `vin/statistics`、相关 ko，按 I2C→MIPI→VIN dev→VIN chn→VENC 逐层给判据
  （细则见 `agents/flex_vision-dfx.md` 的 E 节）。

推荐顺序：`diff` → `sensor` →（清残留、启动）→ `status`；起不来/不出流时先跑 `novideo` 再回头核对 ini 与驱动。

## 子代理指令

`agents/` 目录放的是给子代理用的指令文件，本 skill 正文按需引用：

- `agents/board-log-analysis.md` — 上板拉取 dmesg / syslog / 内核日志并定位 panic、oops、驱动异常，
  必要时用 `addr2line` 等工具解析 backtrace，或用 gdb/core 分析工具解析 core dump。
- `agents/flex_vision-dfx.md` — flex_vision 三项定制检查（status / git diff / sensor 一致性）的
  命令、字段含义、异常判据与常见故障对照。

## 常用调试动作速查（直接 `run` 命令）

```bash
# 启动日志 / 内核日志
python3 "$DEV" --host $IP run "dmesg | tail -50"
python3 "$DEV" --host $IP run "dmesg -c"          # 读取并清空, 便于复现问题
# 挂载与存储
python3 "$DEV" --host $IP run "df -h; echo ---; mount"
# 网络
python3 "$DEV" --host $IP run "ifconfig; echo ---; cat /proc/net/dev"
# 某个进程的线程明细
python3 "$DEV" --host $IP run "for t in /proc/<PID>/task/*; do echo -n \${t##*/} ' '; cat \$t/comm; done"
# 中断/软中断热点
python3 "$DEV" --host $IP run "cat /proc/interrupts; echo ---; cat /proc/softirqs"
# flex_vision 定制 DFX（详见 agents/flex_vision-dfx.md）
FV=data/skills/board_ai_test/scripts/fv_doctor.py
python3 "$FV" status --host $IP                   # 运行态：-c status 解析
python3 "$FV" diff --readonly                     # 与 git 原版差异 + 只读层
python3 "$FV" sensor --ini data/ini/<cfg>.ini     # ini sensor 配置 vs 驱动树
python3 "$FV" novideo --host $IP --ini data/ini/<cfg>.ini   # 不出流分层排查
```

## /proc 关键项速查（AX650）

> 本表是 AX650 的采集布局。AX615 的 `/proc/ax_proc` 项基本同名，但以 `platforms/ax615/rules.md` 为准；
> AX637 尚未验证（画像 `proc_ax_proc=null`），先 `run "ls /proc/ax_proc"` 探测再采集。

| 目的 | 路径 |
|------|------|
| VIN 配置与状态 | `/proc/ax_proc/vin/statistics`、`/proc/ax_proc/vin/attr` |
| MIPI 配置/状态 | `/proc/ax_proc/mipi_rx/attr`（dev/mode/lane/rate/lane map）、`/proc/ax_proc/mipi_rx/status`（phy/lane 锁定与错误位） |
| Sensor 注册信息 | `/proc/ax_proc/sensor` |
| I2C 设备扫描 | `i2cdetect -y -r 0/1/2/3`（只读探针，`UU` 表示已被驱动占用） |
| IVPS 配置与状态 | `/proc/ax_proc/ivps` |
| VENC 配置与状态 | `/proc/ax_proc/venc` |
| JENC 配置与状态 | `/proc/ax_proc/jenc` |
| 业务间 link 属性 | `/proc/ax_proc/link_table` |
| VB 内存消耗 | `/proc/ax_proc/pool` |
| CMM 内存消耗 | `/proc/ax_proc/mem_cmm_info` |
| NPU 使能、占用 | `/proc/ax_proc/npu/*` |

一轮往返采集全部（只读）：

```bash
python3 "$DEV" --host $IP proc
# 输出按 "=== /proc/ax_proc/<name> ===" 分段, 缺失项打印 "(not present)" 而不是整段静默
```

判读要点：

- `vin/statistics`：看 Dev/Pipe/Chn 的帧计数是否在增长；多通道场景 chn0、chn1 都要有帧。
- `venc`：看各通道出帧与 `DropCnt`；出帧为 0 或 DropCnt 持续增长都不是正常态。
- `jenc`：JPEG 编码通道的输入/输出帧计数，不用 JPEG 时可忽略。
- `link_table`：确认业务间 src→dst 的绑定关系是否符合预期（改拓扑后必看）。
- `pool`：VB 池条目与占用；**异常退出后残留的池条目**会阻塞下次启动（先跑
  `scripts/board_reset.sh`，见上文）。
- `mipi_rx/status`：每个 `[MIPIDEV n]` 看 `PhyStatus=1` 与 `DataLaneStatus` 全 1；
  `ErrorStatus0/1` 保留原始值（不同 SDK 的位定义不同，不要只按"非 0 即错"判断）。
  正在出流的 dev 可能读到瞬时 `0,0`，以 `vin/statistics` 的 dev 帧计数为准。
- `mipi_rx/attr`：`LaneNum`/`DataRate`/`DataLaneMap`/`ClkLane` 必须与 ini 的
  `eLaneNum`、`u32SdrDataRate`、`nDataLaneMap`、`nClkLane` 一致。
- `sensor`：确认每路 sensor 的型号/模式/lane/settingIndex 与 ini 一致。
- `i2cdetect`：某路 sensor 的 I2C 地址应出现在其总线（`UU` 也算存在）；整条总线为空通常是
  上电/复位/接线问题。address 因 sensor 而异（OG02C10 常见 0x36），不要硬套。
- `mem_cmm_info`：CMM 总量/已用量，排查 OOM 与内存泄漏。
- **帧率不足**：ini 声明 60fps 但 VIN `OutFrmCnt` 为 0~1 时，先查
  `sync_fps` / `sdrSettingIndex` / `sdrDataRate` 三元组（OG02C10：60fps = index 10 / rate 799），
  再核对板端 `libsns_*.so` 是否含 60fps 表，最后看 dmesg 是否有 `PWM device already freed`
  （有则必须重启板子）。详见 `agents/flex_vision-dfx.md` E7。
- `npu/*`：`top`（利用率）、`top_sum`（每核/每模型耗时与 handle 数）、`top_detail`、
  `clk`、`version`。**采样统计需要先使能**：

  ```bash
  python3 "$DEV" --host $IP run "echo 1 > /proc/ax_proc/npu/enable; cat /proc/ax_proc/npu/top; echo ---; cat /proc/ax_proc/npu/top_sum"
  ```

  `proc` 子命令本身只读，不会替你写 enable。

## 异常后的日志：syslog 与内核 user.log

板端 AXSyslog 落盘位置：

- `/opt/data/AXSyslog/syslog/` — 按日期命名的业务侧 syslog，**取最新日期/最新 mtime 的那个**；
- `/opt/data/AXSyslog/kernel/user.log` — 内核日志落盘。

```bash
# 最新 syslog + kernel/user.log, 各 200 行(--lines 可调)
python3 "$DEV" --host $IP logs
python3 "$DEV" --host $IP logs --lines 500

# 只看最新 syslog 里的异常关键字
python3 "$DEV" --host $IP run "d=\$(ls -1t /opt/data/AXSyslog/syslog | head -1); grep -inE 'error|fail|timeout|segfault|assert|panic|Oops|BUG:' /opt/data/AXSyslog/syslog/\$d | tail -80"

# 内核侧异常
python3 "$DEV" --host $IP run "grep -nE 'panic|Oops|BUG:|Call trace|Unable to handle|hung task|segfault' /opt/data/AXSyslog/kernel/user.log | tail -60"

# 需要完整文件就拉回本机
python3 "$DEV" --host $IP get /opt/data/AXSyslog/kernel/user.log ./user.log
```

- syslog 反映业务层现象（进程退出、调用失败、断言），user.log 反映内核态（驱动报错、panic）；
  两边时间戳对不齐时，用 `dmesg` 的相对时间/`uptime` 对齐。
- 日志里有 `[<hex>] func+0xOFF/SIZE [ko]` 形态的栈 → 用 `addr2line` 等工具解析调用栈；
  有 core 文件 → 先 `get` 回本机再用 gdb/core 分析工具解析。

## 解读要点

- **CPU 采样**基于 `/proc/stat` + 每个进程/线程 `/proc/[pid]/task/[tid]/stat` 的 utime/stime 差值。
  - 1 jiffy 的时长由内核 `CONFIG_HZ` 决定（AX615=100，AX650=250），**不要按固定 10ms 换算**。
    `cpu` 子命令会在板端用 `/proc/uptime` + `/proc/stat` 实测 HZ 并打印在汇总标题行；
    实测失败时只保证百分比，绝对时间不做换算。
  - `user%`/`sys%` 是**该进程/线程自身 CPU 时间内部的 user 态 vs 内核态占比**，不等于总体 CPU 占比。
  - 总体 user/sys 占比看开头的 `汇总` 行（来自 `/proc/stat` 聚合，覆盖所有核）。
  - 纯内核线程（如 `kworker/*`、`isp_irq_task_*`、`vin_nor_sch_*`、`H26xEnc0Kt`）会显示 100% sys，属正常。
- **注意**：/proc 采样有"双计"风险——多核上进程级 CPU 时间会跨核累计，而 `/proc/stat` 的 idle 是各核之和，故进程 user/sys 之和可能超过聚合值。做归因时以**聚合行 + 线程相对排序**为准，不要拿进程 jiffies 直接除以聚合 total 算占比。

## 实现说明（改脚本时参考）

- telnet 客户端优先用标准库 `telnetlib`；Python 3.13+ 没有该模块时自动退回内置
  `_MiniTelnet`（socket + IAC 协商剥离，对 WILL/DO 统一回 WONT/DONT）。
  登录串依次匹配 `login:` → `Password:` → `#`（root 提示符）。
- **连接 fallback**：`connect()` 先 `_try_telnet()`，失败（连接拒绝 / 超时 / 无 login 提示）再 `_try_ssh()`，两者都失败才抛错。ssh 探测用一次 `echo __SSH_PROBE__` 验证登录。
- ssh 模式每次执行单独建连（`sshpass -e ssh … sh`），脚本经 stdin 直传远端 `sh`，无需 heredoc 包装；`--host` 走 telnet 端口 `--port`，ssh 固定 22。
- 执行采用"写入完整 shell 脚本 + 末尾 `__DEVDBG_RC=$?` / `echo __DEVDBG_RC__$__DEVDBG_RC` 哨兵"
  （telnet 模式），读循环捕获 `socket.timeout` 直到哨兵出现，适配设备上 `sleep`/长命令不超时；
  哨兵行同时用于取回远端退出码，解析后会从输出中剔除。超时无哨兵时追加截断标记并置 rc=124。
- `cpu` 采样在**设备端一次性完成两次快照 + awk 差值**，避免多次往返的缓冲错位；timeout 给到 `interval+150`，因 AX650 上遍历 `/proc/[pid]/task` 逐 stat `cat`+`sed` 较慢（单次快照可达 30–40s）。
- 复杂脚本用 heredoc `cat > /tmp/xxx.sh << 'EOFUPL'` 上传，规避引号转义问题（telnet/ssh 通用）。
- telnet 模式的 `put` 把 base64 **按 512 字符分行**写入（`PUSH_CHUNK`），不能整份塞一行：
  板端 tty 是 canonical 模式，单行约 4096 字符上限，超长行会被静默截断（表现为上传"成功"但
  文件只有几 KB）。写完后在板端 `md5sum` 与本地比对，不一致直接报错，不会返回损坏的文件。
- 缺 `--host` 时校验发生在 `main()` 里，早于任何网络动作，所以误用不会打到别的板子上。
- `scripts/fv_doctor.py` 是独立的 flex_vision DFX 脚本（不 import device.py）：
  - `status` 通过 `device.py run` 在板端执行 `flex_vision -c status`，再按 `--- 段 ---` 切分解析；
  - `diff` 的 git 根由 `git -C <flex_vision> rev-parse --show-toplevel` 决定（flex_vision 自身是仓库，
    SDK 其它目录不一定在仓库内），不能用 `build/projects` 上溯出的 SDK 根；
  - `sensor` 的驱动树根则相反，按 `msp/component/isp_proton` 或 `build/projects` 上溯（SDK 根）；
  - 两者根不同是刻意的：代码差异看 git，驱动/sensor 看 SDK 树。
- `novideo` 的判据顺序：I2C（解析 `i2cdetect` 表格，`UU` 视为存在）→ MIPI（`attr` 与 ini 的
  lane/rate/map 对照；`status` 的 phy/lane）→ VIN dev 帧计数 → VIN chn。MIPI lane 读到 `0` 但
  VIN dev 在出帧时按正常处理（采样瞬态），避免误报。

## HTTP 下载部署到板端（换库/换文件，不重启）

开发机用 HTTP 托管 SDK 根目录，产物目录下的文件板端可直接 wget。
产物目录按平台画像 `OUT_DIR` 取值：AX615 = `msp/out/arm_uclibc`，AX650 / AX637 = `msp/out`。

```bash
# 1) 开发机：把要部署的文件复制到 HTTP 托管目录
cp /path/to/libax_proton.so <HTTP_ROOT>/<OUT_DIR>/lib/

# 2) 板端：wget 下载到 /opt/lib（库）/ /opt/data（工具），不要放 /tmp
python3 "$DEV" --host $IP run "mkdir -p /opt/data/tools && wget -q http://<HTTP_HOST>:<PORT>/<OUT_DIR>/lib/libax_proton.so -O /opt/lib/libax_proton.so && md5sum /opt/lib/libax_proton.so"
```

> HTTP 主机/端口按你当前开发机的实际情况替换；换库后 kill + 重启应用进程即可，**不重启整机**（快速 A/B）。

## 注意事项

- 设备端仅 busybox，避免依赖 `bash`/`grep -P`/`awk` 之外的 GNU 特性。
- 命令输出超过会话缓冲时仍会完整收集（哨兵机制），无需担心截断。
- 采样期间设备会额外占用极小 CPU（sh/awk 自身），已在差值中体现，可忽略。
- 连接是交互式会话，若提示符不是 `#`（如非 root 的 `$`），需在脚本 `connect()` 里调整 `read_until(b"#")`。
