# 上板闭环测试（借助 board_ai_test）

代码生成、编译、裁剪完成后，如果用户允许上板，**默认且只用**本目录下的
`data/skills/board_ai_test/` skill 做“连接 → 部署 → 采集 → 对比 → 修改 → 重跑”的闭环。
不要自己拼 `telnet` / `nc` / `expect`，也不要重复实现连接与上传。

## 0. 自动连接（board_ai_test）

入口：

```bash
DEV=<skill_dir>/../board_ai_test/device.py     # <skill_dir> = data/skills/ppl-create
```

`device.py` 先尝试 telnet（23），失败自动 fallback 到 ssh（22，需本机有 `sshpass`）。
它**故意不设默认 IP**：缺 `--host` 时以退出码 2 退出，必须先问用户。

| 参数 | 命令行 | 环境变量 | 默认 |
|---|---|---|---|
| 主机 | `--host <ip>` | `TELNET_HOST` | 无（必填） |
| 用户 | `--user` | `TELNET_USER` | `root` |
| 口令 | `--pass` | `TELNET_PASS` | 无（必填） |
| 端口 | `--port` | `TELNET_PORT` | `23` |

```bash
# 连通性 + 环境探查
python3 "$DEV" --host <ip> run "uname -a; free | head -3; ls /opt /mnt"

# 自定义采集
python3 "$DEV" --host <ip> run "cat /proc/ax_proc/vin/statistics; cat /proc/ax_proc/venc"
```

首连前检查一次：`python3 -c "import telnetlib"`（Python ≥3.13 已移除，需 <3.13）、
`/dev/tcp/<ip>/23` 是否可连、`which sshpass`（决定 ssh fallback 是否可用）。

口令通过 `TELNET_PASS=` 或 `--pass` 提供。**不把口令写进任何会被提交的文件**，
板子 IP 也只在本次会话使用。

部署遵守 board_ai_test 的铁律：**NFS 只挂 `/mnt`，程序从 `/opt/data` 本地盘运行**，
拷完立即 `umount /mnt`；不要把 NFS 挂到 `/tmp`。

**启动前先清理残留**（幂等；上一次 OOM/SIGSEGV 后内核池未释放时，新进程会报
`create_comvb failed 0x80000004`）：

```bash
python3 "$DEV" --host <ip> script <skill_dir>/../board_ai_test/scripts/board_reset.sh flex_vision
```

脚本按「杀进程 → 卸载媒体模块并重载 ax_pool → reboot」逐级升级，干净时直接输出 `clean`。

## 1. 先问用户

用一句自然语言问：

> “是否要借助 `board_ai_test` 上板闭环测试？如果要，请给板子 IP，并确认验收项：
>  VIN dev/pipe/chn 计数、IVPS chn 计数、VENC/JENC 计数、RTSP、SKEL 回调是否正常。”

默认验收项（用户没补充时按这个）：

| 项 | 采集命令 | 期望 |
|---|---|---|
| VIN | `cat /proc/ax_proc/vin/statistics` | 每个 dev/pipe/chn 的 `InFrmCnt` / `OutFrmCnt` 持续增长，`InFrmDrop=0`、`LostCnt=0`；link 路径上的 `OutFrmDrop` 可能是 `OutFrmCnt-1` 的计数语义，实际丢帧看 `InFrmDrop`/`LostCnt`/VENC `DropCnt` |
| IVPS | `cat /proc/ax_proc/ivps` | 每个 grp/chn 输出帧计数持续增长；本场景 8 grp × 2 chn |
| VENC | `cat /proc/ax_proc/venc` | chn0..7 约 30fps，`DropCnt=0`，编码尺寸 1600x1200 |
| JENC | `cat /proc/ax_proc/jenc`（存在时） | JPEG 通道计数正常；本场景无 JPEG 通道，可忽略 |
| SKEL | `status` / 日志 `grep -i skel` | 结果/目标计数持续增长，`QUEUE_FULL` 只在限速范围内 |
| RTSP | `ffprobe rtsp://<ip>:8554/axstreamN` | N 路可拉流，分辨率/帧率正确，无花屏 |
| VENC 出图 | 抓一帧后用 `check_frames.py` 检查 | 非黑/白/纯色/绿屏；尺寸正确 |

## 1.1 首轮最小拓扑冒烟（强制）

全量 8 路一次启动会把“配置错误”和“性能不足”混在一起。首次上板先只开 1 路：

1. 复制场景 ini，把 `[sensorN] enable` 除 sensor0 外全部置 0（其余键不动）；
2. 启动后检查：
   - VIN pipe0 的 chn0 **和 chn1** 计数都在增长（两个通道都要有帧）；
   - VENC chn0 出帧、`DropCnt=0`；
   - SKEL 线程日志出现、NPU handle 增加；
3. 四项都正常后再换回全量 ini。

这一步能在 10 秒内暴露两类结构性问题：

- 残留的模块 NULL 前置检查（启动即 `0x80000002`，P-40）；
- 线程拿不到后期才创建的句柄（chn1 计数不动、`OutBufCnt` 停在上限，P-41）。

## 2. 一键探针

```bash
bash data/skills/ppl-create/scripts/board_probe.sh <board_ip> \
     --scene <scene> --tag after_start
```

它会调用 `../board_ai_test/device.py`，一次采集 uname / vin / ivps / venc / jenc / 进程，
并保存到 `out/<scene>/board_<tag>.log`。

密码通过 `TELNET_PASS` 或 `--pass` 提供，不要把密码写进仓库文件。

## 2.1 VENC 出图正常校验

拉流开始时的 `non-existing PPS 0 referenced` 通常是首帧时序问题；等 IDR 后可以正常解码。
建议每个 stream 抓一帧，再用脚本做启发式检查：

```bash
mkdir -p out/<scene>/frames
for n in 0 1 2 3 4 5 6 7; do
  timeout 30 ffmpeg -hide_banner -loglevel error -rtsp_transport tcp \
    -analyzeduration 10000000 -probesize 10000000 \
    -i "rtsp://<ip>:8554/axstream$n" -frames:v 1 \
    -y "out/<scene>/frames/ax$n.jpg"
done
python3 data/skills/ppl-create/scripts/check_frames.py out/<scene>/frames/
```

`check_frames.py` 会把黑屏、白屏、纯色、绿屏标成 `SUSPECT`；退出码非 0 时按下面的首轮失败表排查。
人工可再打开 1~2 张图确认画面内容和 OSD 时间戳。

## 2.2 NPU 负载查询（使用了 SKEL/NPU 时）

```bash
# 打开统计（proc 文件虽然显示 r--，但写 handler 是可用的）
echo 1 > /proc/ax_proc/npu/enable

cat /proc/ax_proc/npu/top          # 当前利用率、采样周期
cat /proc/ax_proc/npu/top_sum      # 每核 buffered/runned、每模型运行时间、handle 数
cat /proc/ax_proc/npu/top_detail   # 最近任务的 waiting/runing time
cat /proc/ax_proc/npu/clk          # NPU 频率
cat /proc/ax_proc/npu/version      # NPU 版本
```

判读：

- `top`：`utilization:14%` 是驱动给出的窗口利用率；`core:vnpu-Non` 表示没有开 vNPU。
- `top_sum`：`Models handles used` 是当前模型 handle 数；每个 `subgraph_npu_0/N` 的 `avg` 是单次推理耗时。
- `top_detail`：`runing-time` 是单任务耗时，`waiting-time` 是排队时间；两者都在 ms 以下说明没有明显堆积。
- 本场景 8 路 SKEL、10fps、640x360：8 个 handle，单次约 1.75ms；8 路同步导致每 100ms 来一批 8 个任务，
  约 14ms/100ms → **NPU 约 14%**，core1 空闲。这是预期值。
- 如果 `utilization` 接近 100%、`waiting-time` 持续增大，说明 NPU 打满，需要降 SKEL 帧率/分辨率或分核。

## 3. 部署（board_ai_test 的硬性规则）

- NFS 只挂 `/mnt`，**不要把服务器目录挂到 `/tmp`**；
- 程序、ini、依赖库先复制到板端本地盘（如 `/opt/data/<scene>/`），从本地盘运行；
- 日志也写本地盘；reboot 前必须卸载 NFS；
- 换库/换文件可用 HTTP 下载，不必重启整机。

## 4. 闭环

```text
部署 binary + ini
  -> 启动 ./flex_vision -c /opt/etc/cfg_<scene>.ini > run.log 2>&1 &
  -> board_probe.sh 采集
  -> 与验收项对比
       ├─ 通过：记录到 ppl_agent_adapt.md 6.2，结束
       └─ 失败：看 run.log / dmesg
             -> 定位是配置、拓扑、SKEL 模型路径、pool、fps 还是链接
             -> 改代码/ini
             -> 重新编译、部署、采集
             -> 直到通过或明确 blocked
```

## 5. 常见首轮失败

| 现象 | 优先检查 |
|---|---|
| VIN 无帧 | sensor 型号/驱动、同步模式、MIPI lane、`[sensorN]` 是否 enable |
| IVPS 无输出 | group/chn 是否连续、`u32DstFps` 是否 ≤ src、link 两端尺寸 |
| VENC 0fps | `u32SrcFrameRate`、FBC/stride、link 表、VIN chn 是否出帧 |
| SKEL 无结果 | `/opt/etc/skelModels/<W>x<H>/full` 是否存在、`media_cfg_skel_init` 是否还提前返回 |
| RTSP 拉不到 | 端口 8554、RTSP 通道数、VENC 是否出流 |
| 花屏/绿边 | crop 16 对齐、pool 几何、画布是否非 FBC |

## 6. 记录

把以下内容写进 `ppl_agent_adapt.md` 第 6.2 节：

- 板子 IP、镜像/二进制 md5；
- 使用的 ini；
- 每个验收项的实测值；
- 失败→修复的轮次；
- 最终结论（通过 / 部分通过 / blocked）。
