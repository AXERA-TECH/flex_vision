---
name: ax650_mem_bw_test
description: AX650/AX615 板端内存与 DDR 带宽统计。当用户要求统计、采集或测试板子的内存占用/DDR 带宽，需要为 DDR 选型提供数据，或提到 ax_perf_monitor、/proc/ax_proc/bw/bw、mem_cmm_info、CMM 内存、OS 内存、带宽占用、内存占用、总带宽时使用。即使用户没有明说"统计"，只要是要跑一次内存/带宽数据采集，也应触发。也覆盖 AX650A/N 的 DDR 拓扑判定与理论峰值计算（读 0x450F084 得到 1/2 颗，峰值随颗数翻倍，可用带宽按 0.55 折算）。Make sure to use this skill whenever the user mentions AX650 内存、DDR 带宽、ax_perf_monitor、bw_record、CMM、带宽占用、内存占用、几颗 DDR、DDR 峰值带宽, even if they don't explicitly ask for a "skill".
---

# 内存 / DDR 带宽统计（AX615 / AX650）

在 AX615/AX650 板端采集 10 秒 DDR 带宽和当前内存占用，算平均值、波动和总计，输出可直接填报告的汇总表。

## 0. 平台选择（强制）

本 skill 的采集命令通用，但 **DDR 拓扑（颗数/理论峰值）只适用于 AX650A/N**。

1. 平台来源：用户显式给出（`ax615`/`ax650`）> `FV_PLATFORM` > 问一次；
2. 读 `data/skills/platforms/<platform>/rules.md` 与 `profile.json`（`runtime.lib_paths`、`kernel_hz`）；
3. AX615：只做带宽 + 内存，**跳过** DDR 拓扑（`0x450F084` 不适用）；
4. AX637：尚未验证 `ax_perf_monitor` / `/proc/ax_proc/bw/bw` 是否可用，先按 `run` 探测，探测不到就明确告知用户；
5. 不要默认 AX650，也不要从板子 IP 猜。

## 输入（先问清楚）

1. **板子 IP**（必填）。拿不到就问一句「板子 IP 是多少？」，不要猜。
2. **目标平台**（`ax615` / `ax650`），决定是否做 DDR 拓扑。
3. 用户名 / 密码：用户名为 `root`，密码通过 `TELNET_PASS` 或 `--pass` 提供。
4. DDR 频率与**颗数**（仅 AX650）：先自动读（`scripts/ddr_topology.py`），读不到再用 4266 / 单颗。
   AX650A/N 的颗数由寄存器 `0x450F084` 的 bit[1:0] 决定：`0` = 1 颗，`3` = 2 颗。

同一会话里多步操作不要反复追问 IP 和平台。

## 连接方式

复用 `~/.claude/skills/telnet-device-debug/device.py`：

```bash
DEV=~/.claude/skills/telnet-device-debug/device.py
python3 "$DEV" --host <IP> run "<命令>"
```

telnet 不通时该脚本会自动 fallback 到 ssh（需要本机 sshpass）。

## 前置检查（首次执行）

```bash
python3 "$DEV" --host <IP> run "ls -l /soc/ko/ax_perf_monitor.ko; cat /sys/class/devfreq/soc:ddr_dfs/cur_freq"
# 仅 AX650：DDR 拓扑（颗数 + 理论峰值 + 0.55 可用带宽）；AX615 跳过本节
python3 <skill>/scripts/ddr_topology.py --host <IP> --platform ax650
```

- **AX615 不要跑 `ddr_topology.py`**：`0x450F084` 的颗数定义只对 AX650A/N 有效；AX615 只按实测频率做带宽占比（单颗 32-bit）。
- 模块不存在 → 告知用户该固件没有带宽监控模块，停止带宽部分，仍可采内存。
- 读到的 DDR 频率（如 `4266`）**优先于默认值**，insmod 的 `freq` 必须用它，否则占比会算错。
- `ddr_topology.py` 会打印颗数、单颗/总峰值（十进制 GB/s 与 GiB/s）和 0.55 可用带宽；
  **采集带宽时 `width` 必须传 `32 × 颗数`（单颗 32 / 双颗 64）**，模块只接受这两个值，
  且它内部的占比分母就是 `width × freq ÷ 8`。

## 一、带宽采集

```bash
python3 "$DEV" --host <IP> run "
  rmmod ax_perf_monitor 2>/dev/null
  insmod /soc/ko/ax_perf_monitor.ko bw_period=1000 record_points=10 freq=<实际DDR频率> width=<32×颗数>
  sleep 10
  cat /proc/ax_proc/bw/bw > /opt/data/bw_record.xls
  wc -l /opt/data/bw_record.xls
  rmmod ax_perf_monitor
"
```

要点：

- `bw_period` 单位是 **ms**，`1000` = 每 1 秒采一次；`record_points=10` = 采 10 个点。
- `width`：单颗 32、双颗 64（AX650A/N 读 `0x450F084` 得知）；填错会让模块自算的占比差一倍。
- `sleep 10` 后再读，保证 10 个点都填满。
- 采完必须 `rmmod`，恢复板子原状。
- 把 `/opt/data/bw_record.xls` 拉回本机分析；也可以直接在板端用下面的统计脚本。

拉回：

```bash
export SSHPASS='<板端口令>'
sshpass -e scp -o StrictHostKeyChecking=no root@<IP>:/opt/data/bw_record.xls /tmp/bw_record.xls
```

## 二、带宽统计

用 `scripts/analyze_bw.py`（纯标准库，板端/本机都能跑）：

```bash
python3 ~/.claude/skills/ax650_mem_bw_test/scripts/analyze_bw.py /tmp/bw_record.xls \
        --freq 4266 --width 32 --ddr-count 2      # 双颗；单颗用 --ddr-count 1
```

输出每个通道的平均 (KB/s)、最小、最大、波动 `(max-min)/avg`，以及总带宽的平均/波动/占峰值。也可传 `--json` 输出机器可读结果。

脚本规则：

- 跳过表头，按空白切分；每行 1 个 index + 10 个通道值（5 通道 × rd/wr）。
- `bw_period=1000` 时每行是该 1 秒累计的 **KB**，`MB/s = 值 / 1024`。
- **总带宽 = 10 列之和**，再对 10 个点求平均和波动。
- 环形缓冲可能回绕（index 不是 0~9），**不要按 index 排序，直接对所有数据行统计**。
- 峰值 = `width × 颗数 × freq × 1000 / 8`（KB/s）；例如单颗 32 × 4266 / 8 = 17.06 GB/s，
  双颗（32 × 2）34.13 GB/s。`analyze_bw.py` 的 `--width` 是**单颗位宽**，`--ddr-count` 是颗数。

## 三、内存采集

### CMM 内存

```bash
python3 "$DEV" --host <IP> run "
  echo '=== CMM 总量 ==='
  grep -E 'nbytes\(' /proc/ax_proc/mem_cmm_info | head -1
  echo '=== CMM 按模块汇总 ==='
  grep 'name=' /proc/ax_proc/mem_cmm_info | sed -r 's/.*length=([0-9]+)KB.*name=\"([^\"]+)\".*/\2 \1/' | awk '{a[\$1]+=\$2} END{for(k in a) printf \"%8d KB  %s\n\", a[k], k}' | sort -rn
"
```

### OS 内存

```bash
python3 "$DEV" --host <IP> run "free -m; grep -E 'MemTotal|MemFree|MemAvailable|Buffers|^Cached|Slab|VmallocUsed' /proc/meminfo"
```

`free` 的 `used` 就是 OS 侧已用（不含可回收的 buff/cache）。需要更准确时用 `MemTotal - MemFree`，两者都给出来。

### 进程占用（可选）

```bash
PID=$(pidof <业务进程>); grep -E 'VmRSS|VmSize' /proc/$PID/status
```

## 四、汇总输出

按这个模板输出，不要省略（**AX615 不输出「DDR 拓扑」表**，只保留带宽与内存；AX637 先确认采集项可用）：

```markdown
## DDR 拓扑

| 项目 | 数值 |
|---|---:|
| 芯片 / 板型 | AX650A_CHIP / ... |
| `0x450F084` | 0x00030103（bit[1:0]=3） |
| DDR 颗数 | 2 |
| 频率 / 单颗位宽 | 4266 MT/s / 32 bit |
| 单颗峰值 | 17064 MB/s（17.06 GB/s，16.66 GiB/s） |
| **总峰值** | **34128 MB/s（34.13 GB/s，33.33 GiB/s）** |
| 可用带宽（×0.55） | 18770 MB/s（18.77 GB/s） |

## DDR 带宽（10 个 1 秒采样点）

| 通道 | 平均 (KB/s) | 平均 (MB/s) | 最小 | 最大 | 波动 |
|---|---:|---:|---:|---:|---:|
| cpu_com_deb_rd | ... | ... | ... | ... | ...% |
| ... | | | | | |
| **总带宽** | **...** | **...** | **...** | **...** | **...%** |

总带宽平均：X MB/s，波动 Y%，占峰值（Z GB/s）W%

## 内存

| 项目 | 数值 |
|---|---:|
| CMM 已用（含 VB Pool） | X MB |
| CMM 中 VB Pool | X MB |
| OS used | X MB |
| **合计 DDR 占用** | **X MB**（CMM + OS used） |
```

## 统计口径（容易错，必须记住）

1. **`bw_period=1000` 时每行单位是 KB/秒**，不是 KB/ms。`MB/s = 值 ÷ 1024`。
2. `bw_period=1`（1ms）时数值才近似 MB/s；1ms 采样会与帧周期（16.7/33ms）打架，单点能冲到超过理论峰值，**报告用 1000ms 这组**。
3. **VB Pool 是 CMM 的子集**：`mem_cmm_info` 里的 `comm_pool_*` 就是 VB pool，统计时不能在 CMM 之外再加 VB。
4. **总 DDR 占用 = CMM 已用 + OS used**：CMM 是 reserved 区，Linux 看不到，两者互斥，可以相加。
5. 峰值公式用**实际 DDR 频率**：`width × freq × 1000 / 8`；32bit @4266 = 17.06 GB/s，@3733 = 14.93 GB/s。
6. 板端只有 busybox：用 `awk`/`sed -r`，不要用 `grep -P`、`bash` 数组等 GNU 特性。
7. **AX650A/N 的带宽峰值随 DDR 颗数翻倍**：`0x450F084[1:0]` 为 `3` 是两颗（64bit），`0` 是一颗（32bit）。
   单颗 4266 MT/s × 32bit ÷ 8 = 17.06 GB/s；双颗 = 34.13 GB/s；按 0.55 折算可用带宽 =
   峰值 × 0.55（双颗 18.77 GB/s）。`insmod` 的 `width` 与统计脚本的 `--ddr-count` 必须一致。
8. 十进制与 1024 口径都要报：17.06 GB/s（十进制）= 16.66 GiB/s；34.13 GB/s = 33.33 GiB/s。

## 常见问题

| 现象 | 处理 |
|---|---|
| `insmod` 报 already exists | 先 `rmmod ax_perf_monitor` |
| `/proc/ax_proc/bw` 不存在 | 模块没加载成功，检查路径和 dmesg |
| 输出全 0 或行数不足 10 | 采样期间业务没跑或 sleep 不够，重采 |
| index 不是 0~9 | 环形缓冲回绕，直接按行统计 |
| 占比超过 100% | freq 填错，或用了 1ms 采样单点；用实际频率 + 10 个 1 秒点平均 |
| 板子 DDR 频率读不到 | 默认 4266，并在报告里注明假设 |
| `devmem 0x450F084` 不可用 | 板上无 `/sbin/devmem` 或 `/dev/mem` 受限：U-Boot 下 `md 0x450f084`（`0450f084: 00030103` → 两颗），或让客户提供颗数后用 `--ddr-count` |
| 寄存器 bit[1:0] 不是 0/3 | 非 AX650A/N 或不适用；按单颗处理并在报告注明，或用 `--ddr-count` 覆盖 |
| 带宽占比接近 50% 而业务正常 | `width` 只填了 32 但板子是两颗：改为 64（或统计时 `--ddr-count 2`） |

## 原始数据归档

采集到的 `bw_record.xls`、CMM/OS 文本、`summary.json` 默认归档到：

```bash
data/skills/tmp/mem_bw_test/out/<YYYYMMDD>[-<标签>]/
```

`tmp/` 可整体删除；正式内容只有 `SKILL.md` / `scripts/` / `evals/`。

## 完成后

- 确认已 `rmmod ax_perf_monitor`，板子恢复原状。
- 报告里写清：采样时间、freq、业务场景（几路/分辨率/帧率）、是否开 FBC。
- 数据可直接填 `AX650A多路数采内存带宽测试报告.xlsx` 的「测试数据」Sheet；占峰值分母用实际频率对应的峰值。
