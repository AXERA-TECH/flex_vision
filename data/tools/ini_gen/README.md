# PC 端测试工具

`flex_pc.py` 是 flex_vision 的主机侧测试脚本，提供两个子命令：

| 子命令 | 作用 |
|---|---|
| `probe` | 读取 RTSP 的 SDP 声明（编码、分辨率、声明帧率），并用 `ffmpeg` 实测真实帧率 |
| `relay` | 把 RTSP 转发成 MPEG-TS over TCP；每个客户端单独起一个 ffmpeg |

## 为什么需要 relay

部分实验室/企业网络限制 UDP，直接 `ffplay rtsp://...` 拉流不通。relay 用普通 TCP
把码流重新吐出来，客户端按 `tcp://127.0.0.1:<port>` 拉流即可。

注意不要用单个常驻的 `ffmpeg -listen 1` 转发：没有客户端时它会阻塞，进而反压板端
VENC（表现为 `RecvBsCnt/BsFrmCnt` 不再增长）。本工具采用“每客户端一个 ffmpeg”，
空闲时不占用板端连接。

## 用法

板子 IP 重启后会变，所有命令都显式传 `--board`（或直接传 `--url`）。

```sh
# 探测 3 路（2 主码流 + 拼接）的格式和真实帧率
python3 data/tools/ini_gen/flex_pc.py probe --board x.x.x.x --streams 3

# 转发 3 路：本地 9000/9001/9002 -> axstream0/1/2
python3 data/tools/ini_gen/flex_pc.py relay --board x.x.x.x --streams 3 --base-port 9000

# 只转发某一路（自定义 URL 和端口）
python3 data/tools/ini_gen/flex_pc.py relay \
    --url rtsp://x.x.x.x:8554/axstream2 --port 9002

# 播放
ffplay -i tcp://127.0.0.1:9000
```

`probe` 输出示例：

```
rtsp://x.x.x.x:8554/axstream0
  codec        = hevc
  resolution   = 1920x1080
  avg_frame_rate(SDP) = 30/1
  measured fps = 29.81 (238 frames / 8.0s)
```

SDP 里的 `avg_frame_rate` 只是声明值，是否真的跑满要看 `measured fps`。

依赖：主机安装 `ffmpeg` / `ffprobe`（PATH 中可找到）。

## ini 配置生成器（网页工具）

`config_generator.html` 是一个离线自包含的网页，在 PC 浏览器里填表生成 `cfg_*.ini`：

- 预设方案：mis20s1 双摄 / imx678 四摄 / os08a20 双摄，一键填充；
- 可改全局（tuning bin 路径、编码格式/码率、RTSP/UVC）、模块开关（拼接 / SKEL / IVES / IMU / StereoDepth）、每路 sensor（I2C 总线、复位脚、MCLK、RX/Dev/Pipe、MIPI lane、分辨率、RAW 位深等）；
- 点「生成 ini」实时预览，可「下载 .ini」或「复制」。

直接用浏览器打开该文件即可，无需联网或安装依赖。生成结果与仓库 `data/ini/` 的 section 结构一致，
板端 `flex_vision -p <生成的 ini>` 可直接加载。
