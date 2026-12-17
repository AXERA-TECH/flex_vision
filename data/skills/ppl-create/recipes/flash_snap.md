# recipe: flash_snap

- 客户意图：ITS 智能交通的爆闪帧、闪光抓拍、外部触发帧、按触发时间取图
- 分级：T2/T3（VIN/ISP 控制面 + 抓拍业务）
- 状态：**unverified**（SDK 有一等公民 API，本工程未打通）
- 证据（全部来自头文件）：
  - `AX_ISP_FRAME_TYPE_FLASH_SNAP`：`header/external/ax_vin_api.h:116`
  - `AX_VIN_SHUTTER_MODE_FLASH_SNAP`：`ax_vin_api.h:329`
  - `AX_VIN_DEV_TRIGGER_NON_CONTINUE`：`ax_vin_api.h:85-89`
  - `AX_FTC_EVENT_INFO_T { nFlashId, nUserData, nTriggerPts }`：`ax_vin_api.h:145-147`
  - `AX_VIN_SetLightSyncInfo` / `SetStrobeTimingAttr` / `EnableStrobe`：`ax_vin_api.h:780-786`
  - `AX_VIN_POWER_SYNC_ATTR_T`（GPIO/同步/频差/strobe）：`ax_vin_api.h:366-376`

## 这不是纯媒体问题

爆闪帧的核心是**控制面**：外部触发/闪光同步 → sensor shutter 模式 → 在正确的帧上抓拍。
skill 的需求卡目前只有媒体节点；这个 recipe 需要 `io/trigger` 语义，建议在卡里加：

```yaml
features:
  - id: its_flash
    recipe: flash_snap
    trigger: {source: gpio, pin: 12, edge: rising}
    strobe: {index: 0, delay_us: 100, width_us: 500}
    shutter: flash_snap
```

## 前置条件

1. 硬件：闪光灯/频闪接到支持的 strobe GPIO；外部触发接到同步输入（具体引脚看板级 DTS/原理图）。
2. sensor 驱动支持 `FLASH_SNAP` shutter 模式（不是所有 sensor 都支持）。
3. 需要 `AX_VIN_SetLightSyncInfo` 的 VTS/HTS/曝光行数配置；参数必须与 sensor 的实际 timing 匹配。
4. 触发帧的 PTS 用 `nTriggerPts` 对齐，不要用应用收到帧的时间。
5. 抓拍输出可以复用 `jpeg_manual`（JPEG）或独立 VENC 通道。

## 代码增量

| 文件 | 函数 | 锚点 | 改动 |
|---|---|---|---|
| `media_cfg.c` / `media_thread_base.c` | `media_flash_setup/run/teardown`（写在固定文件内） | 新函数 | 配置 `AX_VIN_LIGHT_SYNC_INFO_T`、strobe timing、`SetLightSyncInfo`、`EnableStrobe` |
| `media_cfg.c` | `media_cfg_sensor_init` | `stPipeAttr` | 把 shutter/trigger 参数接入 VIN pipe；必要时用 `AX_VIN_SetPipeFrameSource` |
| `media_thread_base.c` | 新增 flash 抓拍线程 | `new thread` | 取带 `FLASH_SNAP` 标记的帧，按 `nTriggerPts` 记录/送编码 |
| `media_cmd.c` | `media_cmd_handle` | `capjpeg` | 增加触发/查询命令（可选） |
| 业务层 | — | — | 保存触发事件和帧的对应关系（`nTriggerPts` → 帧/文件） |

## 生命周期/线程

- flash 配置在 VIN 启动前完成；strobe 在 VIN 启动后 enable。
- 抓拍线程与主视频线程解耦；不要阻塞主码流。
- teardown 先停业务线程，再 disable strobe、拆 VIN。

## 验收

- 触发一次，产生一张/一组带 `FLASH_SNAP` 标记的帧；`nTriggerPts` 与触发信号一致。
- 曝光/增益（`AX_FRAME_EXP_INFO_T`）符合配置。
- 连续触发 100 次无丢帧、无 strobe 卡死。
- 主视频流不受影响（帧率/延迟）。

## 先做 PoC

1. 只配置 strobe timing，用示波器/逻辑分析仪确认输出脉冲。
2. 再配置 shutter `FLASH_SNAP`，确认帧类型标记。
3. 最后接抓拍落盘/上报；不要一开始就接业务。

## 陷阱

- 触发引脚/极性/延迟是板级强相关；不要凭头文件猜。
- `nTriggerPts` 与系统 PTS 的时钟域要确认；必要时做偏移校准。
- 该能力涉及 VIN 控制面，`hal_add` 只能操作自己创建的资源；如果必须改 `sdk_hal_sensor`，走 L3 受控回灌。

## 参考实现

- `header/external/ax_vin_api.h`（上述行号）
- `msp/sample/isp_3a`、`msp/sample/vin`（VIN/ISP 控制面用法）
- `references/feature-inventory.md` 的 `flash`/`strobe`/`shutter` 行
