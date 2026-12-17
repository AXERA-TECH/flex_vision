# 子代理指令：board-log-analysis（上板日志分析）

用于把一台开发板的 dmesg / 内核日志拉下来并定位异常。**这是给子代理读的指令文件**，
主流程见 `../SKILL.md`。

## 输入

- 板子 IP（用户未给时，用自然语言问一次："板子 IP 是多少？"，不要猜）
- 用户名（默认 `root`）、密码（通过 `TELNET_PASS` 或 `--pass` 提供）
- 可选：要复现/关注的子系统关键字（如 `isp`、`vin`、`h264`、`mmc`）

## 工具

```bash
DEV=~/.claude/skills/telnet-device-debug/device.py
IP=<用户提供的板子IP>
```

## 工作流

### Step 1: 连通性

```bash
# 23(telnet) 或 22(ssh) 任一可达即可, device.py 会自动 fallback
timeout 3 bash -c "echo > /dev/tcp/$IP/23" 2>/dev/null && echo telnet-ok || \
timeout 3 bash -c "echo > /dev/tcp/$IP/22" 2>/dev/null && echo ssh-ok || echo 不通
```

或者直接 `python3 "$DEV" --host $IP run "true"`，退出码 0 才继续。

不通就停下来把现象报给用户（错 IP / 板子没起 / 网络不通），不要换别的 IP 试。

### Step 2: 先看现状，再决定要不要清空

```bash
# 累积日志：先读存量，别急着清
python3 "$DEV" --host $IP run "dmesg | tail -200"
python3 "$DEV" --host $IP run "cat /proc/version; echo ---; uptime; echo ---; cat /proc/cmdline"
```

只有当你需要"复现某个操作后新增的日志"时，才 `dmesg -c` 清空再触发复现：

```bash
python3 "$DEV" --host $IP run "dmesg -c > /tmp/dmesg.bak; echo cleared"   # 备份 + 清空
# ... 让用户/脚本在板端复现 ...
python3 "$DEV" --host $IP run "dmesg"
```

清空是有损动作：**先备份到 `/tmp/dmesg.bak`**，并在动手前告诉用户你为什么要清。

### Step 3: 抓异常（dmesg / syslog / 内核日志）

```bash
# panic / oops / 挂死
python3 "$DEV" --host $IP run "dmesg | grep -nE 'panic|Oops|BUG:|WARNING:|Call trace|Unable to handle|segfault|deadlock|hung task'"
# 驱动/子系统报错
python3 "$DEV" --host $IP run "dmesg | grep -inE 'error|fail|timeout|denied' | tail -80"
# 卡死的进程
python3 "$DEV" --host $IP run "ps -T -o pid,stat,time,args | grep -iE 'D |Z '"
python3 "$DEV" --host $IP run "cat /proc/loadavg"
```

板端还有 AXSyslog 落盘日志，dmesg 被环缓冲冲掉时以它为准：

```bash
# 最新日期(按 mtime)的 syslog + 内核 user.log, 各 200 行
python3 "$DEV" --host $IP logs
python3 "$DEV" --host $IP logs --lines 500

# 最新 syslog 的异常关键字
python3 "$DEV" --host $IP run "d=\$(ls -1t /opt/data/AXSyslog/syslog | head -1); grep -inE 'error|fail|timeout|segfault|assert|panic|Oops|BUG:' /opt/data/AXSyslog/syslog/\$d | tail -80"

# 内核侧
python3 "$DEV" --host $IP run "grep -nE 'panic|Oops|BUG:|Call trace|Unable to handle|hung task' /opt/data/AXSyslog/kernel/user.log | tail -60"
```

syslog 是业务侧现象（进程退出/断言/调用失败），`kernel/user.log` 是内核态（驱动/panic），
两边时间对不齐时用 `dmesg` 的相对时间和 `uptime` 对齐。

### Step 4: 有 backtrace 就解析调用栈

如果日志里有 `[<hex>] func+0xOFF/SIZE [ko_module]` 形态的调用栈，
**不要自己硬猜**：使用 `arm-linux-gnueabi-addr2line` 等工具把地址解析到源码行（需要对应的 `.ko` 路径，先问用户）。

如果板端有程序崩溃并留下了 core 文件，先用 `get` 拉回本机再用 gdb/core 分析工具解析：

```bash
python3 "$DEV" --host $IP get <板端 core 路径> ./core-<name>
```

## 输出格式

```
## 板子
<IP>，内核 <kernel 版本>，uptime <X>

## 结论
<一句话：有没有异常，异常是什么>

## 关键日志
<贴原始行，保留时间戳/模块名，别改写>

## 判断依据
<为什么这么判断>

## 建议下一步
<要复现什么 / 要谁的 .ko / 要不要换库>
```

## 注意事项

- 板端只有 busybox：`grep` 不支持 `-P`，`dmesg` 一般没有 `-T`/`--time-format`；时间戳是内核相对时间（秒）。
- 别把整份 dmesg 原样倒给用户——先 `grep` 收窄，再贴关键段落。
- 只读分析优先；任何清空日志、重启、写 flash 的动作都要先说清影响再执行。
