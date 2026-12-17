# AX615 平台规则

> 数值型能力以 `src/sdk_hal/platform/ax615/platform_caps.h` 为准；本文是它的可读投影与操作手册。
> 构建、运行路径的事实来源：`Makefile.dynamic`、`build/projects/common.mak`、
> `build/projects/AX615_nand/project.mak`、`data/test/smoke_test_3platform.md`。

## 1. 构建

| 项 | 值 |
|---|---|
| 默认构建键 | `AX615_nand`（其它：`AX615_nor` / `AX615_emmc` / `AX615_fastnand` / `AX615_fastnor` / `AX615_nand_ddr64` / `AX615_nor_ddr64` / `AX615_haps`） |
| 构建入口 | `build/config.mak` |
| 工具链 | `arm-rel-linux-uclibcgnueabihf-`，uClibc，**32 位 ARM** |
| 命令 | `make p=AX615_nand clean all install -j$(nproc)` |
| 产物 | `msp/out/arm_uclibc/bin/flex_vision` |
| ini 安装目录 | `msp/out/arm_uclibc/etc` |

- 产物路径由 `ARCH=arm` + `LIBC=uclibc` 决定（`build/projects/common.mak` 的 `MSP_OUT_DIR=arm_uclibc`）。
- 不要假设 aarch64/LP64：指针与 `long` 是 32 位；物理地址需要 64 位时显式用 `APP_U64`。
- 切换 `PPL_SCENARIO` 必须 `make clean`。

## 2. 部署与运行

| 项 | 值 |
|---|---|
| 程序 | `/opt/bin/flex_vision` |
| ini | `/opt/etc/` |
| sensor 驱动 | `/opt/lib/libsns_*.so` |
| tuning bin | `/opt/etc/` |
| 运行库 | `/opt/lib`（SDK 与第三方都在这里） |
| 启动 | `LD_LIBRARY_PATH=/opt/lib /opt/bin/flex_vision -p /opt/etc/<ini>` |

- busybox **缺 `tee` / `wget` / `nc`**：不能用脚本里的 `wget` 部署；大文件分块 base64 写入（每行 ≤ 2 KB）。
- `/opt/lib` 必须有 `libstdc++.so.6`，否则链接 `libax_skel.so` 的程序无法启动。
- 内核 `CONFIG_HZ=100`（`device.py` 会在板端实测，不写死）。

## 3. 能力

| 能力 | 状态 |
|---|---|
| SKEL / IVES | 有 |
| Stereo（GDC Work） | **无**，HAL 桩返回 `APP_ERR_NOT_SUPPORT` |
| SerDes | **无**（不链接 `libax_serdes`） |
| TCM sync / VSYNC ctrl | **无**（`ax_tcm` 库可链接，但 `AX_TCM_SetSyncPowerAttr` / `ax_ftc.ko` 不可用；`sync_mode` 必须为 0） |
| IMU | 有 |
| VENC | H.264 / H.265 / MJPEG |
| 通道上限 | 4 相机 / 16 VIN chn / 16 VENC chn |
| `/proc/ax_proc` | 有（`device.py proc` 可用） |

## 4. Sensor 适配

| 项 | 路径 |
|---|---|
| 驱动 | `msp/component/isp_proton/sensor/driver/<vendor>_<model>/` |
| tuning bin 源 | `msp/component/isp_proton/sensor/tuning_param/<vendor>_<model>/` |
| AI-ISP model | 由 `build/projects/AX615_*/project.mak` 的 `aiispmodel_part` 打包 |
| model 后缀 | `<sensor>_*_AX615.axmodel` |
| INI 编码约定 | 旧格式 `[EncodeChn0]` ~ `[EncodeChn3]` |

- AX615 有 `sensor/driver/` 与 `sensor/tuning_param/` 层级；**不要**套用 AX650 的 `params_file/ax650/` 路径。
- 已验证的冒烟 sensor：`sc438hai`；常用：`mis20s1`、`sc850sl`、`sc450ai`、`imx678` 等。
- 旧 ini 的 `[EncodeChn1..3]` 目前未映射为 sub/JPEG 通道；只按 data-driven 规则生成主码流（+grid，如果显式开启）。

## 5. INI 与约束

- 支持数据驱动 `[pathN]` 与旧 `[EncodeChn0..3]`；新场景优先按统一 `[pathN]` 生成。
- `[multiGrideDisplay]` 缺省为 0（显式 `enable=1` 才开）；AX615 上开 grid 时 `AX_IVPS_DrawOsd` 返回 `0x800d010a`，grid OSD 不可用。
- VIN/源池 FBC **LOSSY level=4**；level 10 会让 1080p 底部 chroma 行出现噪声（52.6MB CMM 仍有裕量）。
- Link 走 low-memory：`SDK_HAL_LINK_MEMORY_MODE=LOW`，ring 128 行、2 块/相机。
- MJPEG **接受** FBC 输入（`SDK_HAL_VENC_JPEG_FBC_MODE=ALLOWED`）。
- IVPS 支持 `SCL type` 与 `cascade`（与 AX650 相反）。
- CMM 预算约 86MB，池规划要按 AX615 的 ring/tile 规则。
- VIN crop 宽 16 对齐；FBC stride 256、非 FBC 16。

## 6. 冒烟验证

```bash
make p=AX615_nand clean all install -j$(nproc)
file msp/out/arm_uclibc/bin/flex_vision | grep 'ELF 32-bit.*ARM'
# 部署 msp/out/arm_uclibc/bin/flex_vision + data/ini/ax615/cfg_sc438hai_single_4lan.ini
LD_LIBRARY_PATH=/opt/lib ./flex_vision -p /opt/etc/cfg_sc438hai_single_4lan.ini
```

判据：

- 日志出现 `media_flow_setup done` / `Main Loop Starting`；
- CAMERA0 2688x1520@30；
- `VENC_CHN` / `SKEL_CHN` / `IVES_CHN` / `AUDIO` 全部 `RUNNING fail=0`；
- RTSP `axstream0`：`hevc 2688x1520` + `pcm_alaw`；
- 无内核 panic/oops。

## 7. 未验证 / 待补

- VO / VDEC 通路未纳入统一树；产品若依赖，需单独评估（2026-12-02 记录）。
- AX615 上 grid OSD 的适配方式待定（`0x800d010a`）。
- 更多 ini（`cfg_mis20s1_single_2lan.ini`、`cfg_sc850sl_*` 等）已回补到 `data/ini/`，但本轮未上板复测。
