# AX650 平台规则

> 数值型能力以 `src/sdk_hal/platform/ax650/platform_caps.h` 为准；本文是它的可读投影与操作手册。
> 构建、运行路径的事实来源：`Makefile.dynamic`、`build/config.mak`、`data/test/smoke_test_3platform.md`。

## 1. 构建

| 项 | 值 |
|---|---|
| 默认构建键 | `AX650_emmc`（其它：`AX650_nand` / `AX650_nor` / `AX650_master` / `AX650_slave` / `AX650_card` / `AX650_lp` / `AX650_ssd`） |
| 构建入口 | `build/config.mak` |
| 工具链 | `aarch64-none-linux-gnu-`，glibc，64 位 |
| 命令 | `make p=AX650_emmc PPL_SCENARIO=front_ppl clean all -j$(nproc)` |
| 产物 | `msp/out/bin/flex_vision` |
| ini 安装目录 | `msp/out/etc` |

- `PLATFORM` 由 `PROJECT` 前缀推导为 `ax650`；不要手工再传 `-DPLATFORM_*`。
- 切换 `PPL_SCENARIO` 必须 `make clean`（`OBJS` 按 `notdir` 扁平化）。

## 2. 部署与运行

| 项 | 值 |
|---|---|
| 程序 | `/opt/bin/flex_vision` |
| ini | `/opt/etc/` |
| 运行库 | `/soc/lib`（SDK）+ `/opt/lib`（第三方） |
| 启动 | `LD_LIBRARY_PATH=/soc/lib:/opt/lib /opt/bin/flex_vision -p /opt/etc/<ini>` |
| 调试连接 | telnet 优先，失败 fallback ssh（`board_ai_test/device.py`） |

- 可用 NFS，但程序与日志放本地 `/opt/data`，不要直接在 NFS 上执行。
- 启动前确认没有旧进程；异常退出后建议重启板子，否则 SDK 资源残留会报 `media_flow_setup failed ret=0x80000004`。
- 内核 `CONFIG_HZ=250`（`device.py` 会在板端实测，不写死）。

## 3. 能力

| 能力 | 状态 |
|---|---|
| SKEL / IVES | 有 |
| Stereo（GDC Work） | 有 |
| SerDes | 有（`libax_serdes`，仅 AX650 链接） |
| TCM sync / VSYNC ctrl | 有（`ax_ftc.ko` / `ax_vsync_ctrl.ko`） |
| IMU | 有（BMI088 / ICM45686 等） |
| VENC | H.264 / H.265 / MJPEG |
| 通道上限 | 8 相机 / 16 VIN chn / 64 VENC chn |
| `/proc/ax_proc` | 有（`device.py proc` 可用） |

## 4. Sensor 适配

| 项 | 路径 |
|---|---|
| 驱动 | `msp/component/isp_proton/sensor/<vendor>_<model>/`（**无 `driver/` 层级**） |
| tuning bin 源 | `.../params_file/ax650/custom/*.bin` |
| tuning bin 产物 | `msp/out/etc/*.bin` |
| AI-ISP model | `.../aiisp_model/{sdr,hdr}/*.axmodel` → `msp/out/etc/models/aiisp/` |
| model 后缀 | `<model>_*_AX650.axmodel` |
| INI 编码约定 | 共享 `[Encode]`（`nEncoderType`/`enRcMode`/`u32Bitrate`），**不是** AX615 的 `[EncodeChn0..3]` |

- AX650 没有 `sensor/driver/`、`tuning_param/` 层级；不要抄 AX615 的路径。
- `_settings.h` 的枚举顺序不按模式排序，必须读枚举体，不能按索引猜 SDR/HDR。
- 双摄 demo 板每路 4-lane（RX0 + RX4）；HDR 2x 要求 dev4→pipe2。

## 5. INI 与约束

- 统一数据驱动 `[pathN]`；旧格式 ini 仍可解析，但新场景按 `[pathN]` 生成。
- `AX_SYS_Link` 要求两端模块已存在，link 在模块创建之后注册。
- `AX_ID_JENC` link 不支持（`0x800b0314`）；JPEG 抓拍走软件 `SendFrame` + `GetStream`。
- MJPEG 不接受 FBC 输入（`SDK_HAL_VENC_JPEG_FBC_MODE=REJECTED`），JPEG 路径 `fbc=0`。
- IVPS VPP 上限 3840x4096；非 link tap 的 `nOutFifoDepth >= 1`。
- VIN crop 宽 16 对齐；FBC stride 256、非 FBC 16。
- 8 摄 + SKEL/IVES + IMU 同时开启会饿死 IMU 线程；目标 ini 显式 `[Skel]/[Ives] enable=0`。

## 6. 冒烟验证

```bash
make p=AX650_emmc PPL_SCENARIO=front_ppl clean all install -j$(nproc)
# 部署 msp/out/bin/flex_vision + data/ini/ax650/cfg_og02c10_8cam_2lan_bmi088_irq.ini
LD_LIBRARY_PATH=/soc/lib:/opt/lib ./flex_vision -p /opt/etc/cfg_og02c10_8cam_2lan_bmi088_irq.ini
```

判据：

- 日志出现一次 `media_flow_setup done`；
- grid=1 时只出合成通道 `axstream8`（H.265 2880x2160@30）；
- VENC `RUNNING`、`fail=0`；`PTS Sync` 为 `SYNCED`；
- IMU 持续有数据、`drops=0`。

## 7. 未验证 / 待补

- 无。新增约束时在此登记日期、板子、错误码。
