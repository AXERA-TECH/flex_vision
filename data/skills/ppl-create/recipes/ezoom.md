# recipe: ezoom

- 客户意图：电子变倍、e-zoom、数字放大、PTZ 的数字部分
- 分级：T2
- 状态：**unverified**（有 3 条可选路径，需 PoC）
- 证据：
  - IVPS 通道 crop 未暴露：`sdk_hal_ivps.c:274,302,339` 写死 `bCrop=FALSE`（P-33）
  - VIN chn crop 头文件存在：`ax_vin_api.h:869 AX_VIN_SetChnCrop`
  - frame 路径的 CropResize 可用：`ax_ivps_api.h` `AX_IVPS_CropResizeVpp/Tdp`
  - 动态重配的参考顺序：`media_cmd_switchResolution`

## 三条路径

| 路径 | 做法 | 优点 | 代价/风险 |
|---|---|---|---|
| A（推荐长期） | 给 `SDK_HAL_IVPS_FILTER_CFG_S` 增加 crop 字段，HAL 透传；运行期改 IVPS crop rect | 性能最好，link 路径可用 | 需要一次 **L3 受控回灌**（见 layer-rules） |
| B（不改 L3） | 全尺寸非 link tap → `hal_add_ezoom` CropResize 到输出尺寸 → SendFrame | 完全在场景内 | 多一次读写；帧率/带宽有上限 |
| C（快速验证） | `AX_VIN_SetChnCrop` 改 VIN chn crop | 改一行就能验证效果 | 会改变下游输入尺寸；IVPS group 输入是固定的，通常不可行 |

**先用 B 做 PoC，确认效果和性能；如果客户要求低延迟/高帧率，再走 A 的受控回灌。**

## 前置条件

1. 需要一个稳定的全尺寸 tap（非 link）或可动态改 crop 的 IVPS 通道。
2. 输出尺寸固定（VENC 尺寸不变）；zoom 只改源区域。
3. 线程按帧周期限速；不要每帧都调用重配 API。
4. 运行期命令要与 `switch_res` 一样串行化：停线程 → 停下游 → 改 crop → 重建 → 重启。

## 代码增量（路径 B）

| 文件 | 函数 | 锚点 | 改动 |
|---|---|---|---|
| `media_cfg.c` | `media_cfg_ivps_init` | `eFunc` | 增加全尺寸非 link tap |
| `media_thread_base.c` | `media_ezoom_set_rect/apply`（写在固定文件内） | 新函数 | 保存 zoom rect；`CropResizeVpp` 到输出尺寸；返回帧 |
| `media_thread_base.c` | 新增 zoom 线程 | `new thread` | 取帧 → apply → SendFrame → Release |
| `media_cmd.c` | `media_cmd_handle` | `switch_res` | 增加 `zoom <x> <y> <w> <h>` / `zoom <factor>`；更新 help |
| `media_flow.c` | `media_flow_setup` | 下游模块 | 创建/销毁 zoom 模块 |

## 验收

- `zoom 2.0` 后画面中心放大 2 倍，无花屏、无绿边；`zoom 1.0` 恢复。
- 连续变倍 100 次不泄漏 pool；帧率不明显下降。
- RTSP 输出尺寸不变。
- 变倍到边界时坐标被正确 clamp。

## 陷阱

- P-33：不要直接改 `media_cfg.c` 的 `stIvpsFilter` 就以为 crop 生效；HAL 会覆盖。
- P-15：自管理画布送 VENC 要填 PTS。
- P-13：合成/缩放线程限速。
- P-01：改完后切换场景要 `make clean`。

## 参考实现

- `media_cmd.c` `media_cmd_switchResolution`（动态重配顺序）
- `header/external/ax_vin_api.h:869` `AX_VIN_SetChnCrop`
- `header/external/ax_ivps_api.h` `CropResizeVpp/Tdp`
