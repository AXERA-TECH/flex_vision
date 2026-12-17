# AX637 / M57 平台规则

> 数值型能力以 `src/sdk_hal/platform/ax637/platform_caps.h` 为准；本文是它的可读投影与操作手册。
> 构建、运行路径的事实来源：`Makefile.dynamic`、`build/scripts/config.mk`、
> `data/test/smoke_test_3platform.md`。

## 1. 构建

| 项 | 值 |
|---|---|
| 构建键 | `ax637_demo_only_emmc`（`build/platforms/axera/` 下） |
| 构建入口 | `build/scripts/config.mk`（不是 `build/config.mak`） |
| 工具链 | `aarch64-none-linux-gnu-`，glibc，64 位 |
| 命令 | `make PLAT=ax637_demo_only_emmc clean all -j$(nproc)` |
| 产物 | `msp/out/bin/flex_vision` |
| ini 安装目录 | `msp/out/etc` |

- Ax637 的 SDK 构建布局与 AX650/AX615 不同：`Makefile.dynamic` 从 `build/scripts/` 取配置，
  `PLATFORM` 固定为 `ax637`，`OBJ_OUT_PATH` / `MSP_OUT_PATH` 由 SDK 提供。
- 切换 `PPL_SCENARIO` 必须 `make clean`。

## 2. 部署与运行

| 项 | 值 |
|---|---|
| 程序 | `/opt/bin/flex_vision` |
| ini | `/opt/etc/` |
| 运行库 | `/opt/lib` |
| 启动 | `./flex_vision -p /opt/etc/<ini>` |

- 板子网络与开发机/NFS **隔离**：二进制只能经串口控制台传输（`xz -9e` + `base64 -w76`，
  接收端用 `head -c <字节数>` 精确读取，传完比对 md5）。
- 串口地址每次会话都会变化，应通过环境接口获取最新地址，不要写死。
- 内核 `CONFIG_HZ` 未实测；需要 jiffies 换算时让 `device.py` 在板端实测。

## 3. 能力

| 能力 | 状态 |
|---|---|
| SKEL / IVES | **无**（SDK 没有对应头文件与库） |
| Stereo / GDC Work | **无** |
| SerDes | **无** |
| TCM sync / VSYNC ctrl | **无** |
| IMU | 冒烟 ini 关闭；不作为通用能力 |
| VENC | H.264 / MJPEG；**不接受 H.265** |
| 通道上限 | 4 相机 / 6 VIN chn / 8 VENC chn |
| `/proc/ax_proc` | 未验证（画像 `proc_ax_proc=null`） |

## 4. Sensor 适配

| 项 | 路径 |
|---|---|
| 驱动 | `msp/component/isp_proton/sensor/<model>/`（**无 `driver/` 层级**） |
| tuning / settings | `.../params_file/m57h/*.h` |
| AI-ISP model | 当前 `imx273` 无 aiisp_model 目录 |
| model 后缀 | `<model>_*_M57.axmodel`（如适用） |
| INI 编码约定 | 数据驱动 `[pathN]` |

- 已验证的冒烟 sensor：`imx273`（8-lane sub-LVDS，1440x1080@60）。
- IMX273 的 Dev 收 packed RAW10，Pipe 用 RAW16 私有池；不要按 AX650 的 unpacked RAW 处理。

## 5. INI 与约束

- `[pathN]` 是主模型；一个 path 对应一个 IVPS 输出通道。
- ADV-based IVPS 在 channel out-fifo=0 时会卡住：linked/unlinked 的 fifo depth 都保持 4。
- `AX_VENC_STREAM_T` 带调用方 pack 数组（`pstPack/u8PackNum`）；跨 ring 的帧会返回多个 pack，需要拼接。
- VPP 上采样输出依赖 VB 池块大小；超过 sensor 几何的 `[pathN]` 输出需要单独的非压缩池。
- 无 SKEL/IVES/Stereo 时，相关 `[Skel]/[Ives]/[StereoDepth] enable=1` 会被 caps 强制关闭并打印 WAR。
- 4 相机 / 6 VIN / 8 VENC 是硬件上限，ini 校验按此裁剪。

## 6. 冒烟验证

```bash
make PLAT=ax637_demo_only_emmc clean all -j$(nproc)
# 串口传输 msp/out/bin/flex_vision + data/ini/ax637/cfg_imx273_8lan_path.ini
./flex_vision -p /opt/etc/cfg_imx273_8lan_path.ini
```

判据：

- 日志出现 `media_flow_setup done`；
- 单 path H.264 1440x1080@60；
- VENC `RUNNING`、`fail=0`；
- RTSP 单 path 对应通道（当前 `axstream0`）可拉流。

## 7. 未验证 / 待补

- 内核 `CONFIG_HZ`、`/proc/ax_proc` 采集项未验证。
- SDK/板子资源有限，新增 sensor 或拓扑前先确认 `msp/component/isp_proton/sensor/<model>/params_file/m57h/` 是否有对应 settings。
- 实板串口地址见 `data/test/smoke_test_3platform.md`，不要复用旧地址。
