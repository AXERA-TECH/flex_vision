# recipe: crop_vin_dev

- 客户意图：裁掉边缘、只看 ROI、只要画面中间一块
- 分级：T1（已有 sdk_hal 能力，只改 L2 配置）
- 状态：**verified**
- 证据：`input/example/user_flow1.yaml` notes[1]；板端 x.x.x.x 实测 1952x1944
- 适用示例：`input/example/`（可复制 user_flow1 的 VIN 段）

## 前置条件

1. 裁剪发生在 **VIN DEV/pipe/chn**，不是 IVPS（IVPS crop 当前未暴露，见 P-33）。
2. 裁剪宽度必须 **16 对齐**。实测 1944 宽会花屏；1952 正常。
3. 裁剪后的尺寸必须等于下游 link 的目的尺寸（link 不能缩放）。
4. 裁剪起点 + 宽高不能超出 sensor 输出。

## 拓扑要求

- `vin.channels[].crop = {w, h, anchor}`；`anchor=center` 时由代码计算起点。
- 如果同时要缩放，VIN 先 crop，再把 crop 后的尺寸作为 IVPS group 的输入。

## 代码增量

| 文件 | 函数 | 锚点 | 改动 |
|---|---|---|---|
| `media_cfg.c` | `media_cfg_sensor_init` | `pc[0].u32Depth` | 填 `pDst->stDevAttr.u32StartX/u32StartY/u32Width/u32Height`；`pc[0].u32Width/u32Height` 改为 crop 尺寸 |
| `media_cfg.c` | `media_cfg_ivps_init` | `u32SrcWidth` | IVPS group 的输入尺寸改为 crop 后的尺寸 |
| `media_cfg.h` | 宏区 | `MEDIA_*` | 新增 `MEDIA_<SCENE>_CROP_X/Y/W/H`，登记到 `unsupported_params` |

## 生命周期/线程

- 无新增线程；crop 是 VIN 配置，初始化时生效。
- 运行期不要用 `AX_VIN_SetChnCrop` 改尺寸（下游 IVPS 的 group 输入是固定的）；需要动态裁剪走 e-zoom recipe。

## 验收

- `/proc/ax_proc/vin/statistics` 的输出尺寸 = crop 尺寸。
- RTSP/抓拍分辨率 = crop 尺寸，画面无花屏、无绿边。
- 多路时每路的 crop 起点正确（用 OSD 或测试图确认）。

## 陷阱

- P-05：不要用 `SDK_HAL_RGN_IVPS_GRP_CHN = -1` 当“未配置”。
- P-23：crop 后如果是非 link tap，depth 要 ≥ 1。
- P-31：crop 后 VIN→VENC 直连仍需 chn0 + FBC + stride 256。

## 参考实现

- `src/media_front_ppl/media_cfg.c` `media_cfg_sensor_init`
- `input/example/user_flow1.yaml` notes[1]
- `src/sdk_hal/sdk_hal_sensor.c`（`tDevImgRgn` 映射）
