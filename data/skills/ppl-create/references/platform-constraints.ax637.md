# platform-constraints.ax637 — AX637 平台设计约束

> **范围**：本文件只适用于 **AX637**；机器可读取值见 `data/skills/platforms/ax637/profile.json` 的 `constraints`。
> AX650 见 `platform-constraints.ax650.md`，AX615 见 `platform-constraints.ax615.md`。

> 数值型能力以 `src/sdk_hal/platform/ax637/platform_caps.h` 为准；
> 构建/部署以 `data/skills/platforms/ax637/rules.md` 为准。本文只列 **影响 PPL 方案设计** 的约束。

## 1. 资源上限

| 项 | 上限 | 说明 |
|---|---:|---|
| 相机 | 4 | `PLAT_MAX_CAMERA_NUM` |
| VIN 通道 | 6 | `PLAT_MAX_VIN_CHN_NUM`；每 pipe 只有 1 个 chn（`SDK_HAL_VIN_CHN_NUM=1`），共 6 个 pipe |
| VENC 通道 | 8 | 一组 8 通道；`group = chn/2`，H26x 与 JPEG 不能同组 |
| IVPS group | 4 | 每相机一个 group，实际按相机数创建 |
| IVPS 每 group 通道 | 6 | `PLAT_IVPS_MAX_CHN_PER_GRP`；应用层参数检查接受 `ivpsChn 0..4` |
| IVPS 输出 | 3840x4096 | VPP 上限；缩放范围 [1/16, 16] |
| 路径数 | 4 | `[pathN]` 与相机数绑定 |

对应校验：`validate_input.py` 会按平台画像覆盖 `APP_MAX_CAMERA_NUM` / VIN / VENC 上限；
`check_plan.py --plan` 会再核对生成计划。

## 2. 不支持的能力（硬约束）

| 能力 | 状态 | 影响 |
|---|---|---|
| SKEL | **无** | 禁止 `ai.skel`、`skel_infer` recipe；L2 的 SKEL 路径编译为空实现 |
| IVES | **无** | 禁止 `ai.ives`；无 MD 窗口 |
| Stereo / GDC Work | **无** | 禁止 `stereo` / `[StereoDepth] enable=1` / `avs_stitch` |
| SerDes | **无** | 无 `libax_serdes`；不要生成 SerDes 拓扑 |
| TCM sync / VSYNC ctrl | **无** | `sync_mode` 必须为 0 |
| H.265 | **不支持** | VENC 只接受 H.264 / MJPEG；`codec=h265` 会被校验拒绝 |
| 多核 VENC | **无** | 不要写 `AX_VENC_CHN_ENABLE_MULTICORE` |
| `/proc/ax_proc` 采集 | 未验证 | `device.py proc` 先探测再用 |

对应校验：`validate_input.py` 的 `validate_platform_capabilities()` / `_iter_codecs()`；
`check_plan.py` 的 `check_platform_caps()`。

## 3. 链路与内存

- **Link 模式**：`SDK_HAL_LINK_MEMORY_MODE=FULL`，不是 AX615 的 low-memory ring；不要生成 ring 池。
- **IVPS 是 ADV 架构**：channel out-fifo 为 0 时会卡住；linked/unlinked 的 fifo depth 都保持 **4**。
- **IVPS 不支持** SCL type、cascade（与 AX615 相反）。
- **VIN→VENC 直连**：仅在满足通用条件（chn0 + FBC LOSSY4 + stride 256 + 尺寸一致）时可考虑；AX637 未单独验证，优先用 IVPS→VENC link。
- **VENC 取流 pack 数组**：`AX_VENC_STREAM_T` 带调用方 pack 数组；跨 ring 的帧会返回多个 pack，必须拼接后计数/发送。
- **IVPS 取帧只有物理地址**（2026-12-03，实测板，IMX273 单摄三路场景实测）：
  `sdk_hal_ivps_getFrame()` 返回的帧 `u64VirAddr[0..1] = 0`，主 VB 池没有 `AX_POOL_MmapPool`；
  用户态要读像素（NPU/CPU 算法）必须对 `u64PhyAddr` 调 `AX_SYS_Mmap()`，用完 `AX_SYS_Munmap()`。
  直接解引用 `u64VirAddr` 会在首帧 SIGSEGV（`sdk_hal_add_npu_run` 读 Y 平面）。
- **AX_ENGINE 可用**：`platform.mk` 已链接 `-lax_engine`，`msp/out/include/ax_engine_api.h` 存在；
  AX637 只是没有 SKEL 中间件，不等于没有 NPU。2026-12-03 已验证 yolov5s 640x640 直连推理。
- **上采样输出**：超过 sensor 几何的 `[pathN]` 输出需要单独的非压缩 VB 池（`media_cfg_mem_init` 已按几何注册），不要假设 FBC 能兜底。
- **JPEG**：AX637 的 MJPEG **接受** FBC 输入；但 `fbc=0` 是保守默认值（实测 fbc=1 也可跑 60fps）。

## 4. Sensor / INI 差异

| 项 | AX637 |
|---|---|
| 驱动目录 | `msp/component/isp_proton/sensor/<model>/`（无 `driver/`） |
| settings | `params_file/m57h/*.h`，编译进 `libsns_<model>.so` |
| tuning bin | **无**，INI 写 `sdrSensorTuningBinName = null.bin`、`hdrSensorTuningBinName = null.bin` |
| AI-ISP model | 按 sensor 决定；IMX273 当前无 `aiisp_model/`，`bAiIspEnable=0` |
| INI 结构 | `[path]` + `[sensor_top]` + `[sensor0]` + `[pathN]`；**没有** `[Encode]` / `[EncodeChn0..3]` |
| settingIndex | `_settings.h` 的 `*_SETTING_SEL_E` 枚举值；0 表示驱动自动匹配，>0 才显式生效 |
| 已验证 sensor | IMX273 8-lane sub-LVDS：Dev 收 packed RAW10，Pipe 用 RAW16 私有池 |

## 5. 构建与验证

```bash
# flex_vision
make PLAT=ax637_demo_only_emmc clean all -j$(nproc)

# 单个 sensor（在 sensor 目录）
cd msp/component/isp_proton/sensor && make PLAT=ax637_demo_only_emmc <model>
```

冒烟：`data/ini/ax637/cfg_imx273_8lan_path.ini` → 单 path H.264 1440x1080@60 → `axstream0`。
上采样回归（已验证）：1920x1080 / 2560x1440 / 3840x2160，fbc=0，29.9fps，IVPS `Fail1=0`。

## 6. 约束编号（供后续静态检查引用）

| ID | 约束 |
|---|---|
| PC-637-01 | 相机数 ≤ 4 |
| PC-637-02 | VIN 通道 ≤ 6，且每 pipe 只有 1 个 chn |
| PC-637-03 | VENC 通道 ≤ 8；`group=chn/2`，H26x 与 JPEG 不同组 |
| PC-637-04 | 禁止 H.265，只允许 h264/jpeg |
| PC-637-05 | 禁止 SKEL / IVES / Stereo / AVS / SerDes |
| PC-637-06 | IVPS fifo depth 固定 4；不要生成 low-memory ring |
| PC-637-07 | VENC 取流必须处理多 pack 拼接 |
| PC-637-08 | 无 tuning bin，INI 用 `null.bin`；settingIndex 来自 `_settings.h` 枚举 |
| PC-637-09 | 板端串口传输，网络不可用 |
| PC-637-10 | IVPS/VIN 用户态取帧的 `u64VirAddr` 可能为 0；读像素前必须 `AX_SYS_Mmap(phy)`，用完 `Munmap` |
