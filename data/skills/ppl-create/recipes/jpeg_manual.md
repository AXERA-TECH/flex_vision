# recipe: jpeg_manual

- 客户意图：手动抓拍、按命令存 JPEG、事件触发抓图
- 分级：T1（基线已实现，复用）
- 状态：**verified**
- 证据：`media_cfg.h:343-356`、`media_thread_base.h:285`、`media_cmd.c` 的 `capjpeg`

## 结论先说

**这不是"从零新增"的能力。** 基线已经有：

- `MEIDA_IVPS_CHN_FUNC_JPEG_MANUAL`：每相机一路非 link 抓拍 tap；
- `MEDIA_CFG_JPEG_MANUAL_S` + `media_jpeg_manual_start/stop/trigger`；
- `capjpeg` 命令；`AX_VENC_JpegEncodeOneFrame()` 不需要 VENC 通道。

所以这个需求通常只需要"保留/接线"，而不是写新模块。

## 前置条件

1. 抓拍 tap 必须是**非 link** 的 IVPS chn。
2. 需要至少一路 IVPS group；没有 IVPS 时无法挂 tap（RGN/抓拍都依赖 IVPS）。
3. 抓拍尺寸/质量在 `media_cfg.h` 里配置（`MEDIA_JPEG_MANUAL_FPS/Q`）。
4. 文件落盘路径要可写；注意 `MEDIA_JPEG_SAVE_FRAMES` 的轮转。

## 拓扑要求

- 在 `media_cfg_ivps_init` 里追加一路 `eFunc = MEIDA_IVPS_CHN_FUNC_JPEG_MANUAL`。
- `media_cfg_jpeg_manual_init` 填充 `pstMediaCfg->pstJpegManual`。
- `media_jpeg_manual_trigger()` 由 CMD/事件线程调用。

## 代码增量

| 文件 | 函数 | 锚点 | 改动 |
|---|---|---|---|
| `media_cfg.c` | `media_cfg_ivps_init` | `eFunc` | 追加 `JPEG_MANUAL` tap |
| `media_cfg.c` | `media_cfg_jpeg_manual_init` | 已有函数 | 填抓拍尺寸/质量/grp/chn |
| `media_flow.c` | `media_flow_setup` | 线程启动段 | 启动 `media_jpeg_manual_start` |
| `media_cmd.c` | `media_cmd_handle` | `capjpeg` | 保留/改名并更新 help |
| `media_thread_base.c` | `media_jpeg_manual_trigger` | 已有函数 | 复用；事件触发时调用它 |

## 生命周期/线程

- 抓拍线程常驻，但只在 trigger 时编码一帧；不要按帧轮询。
- 抓拍 tap 的 fps 只是下限（默认 1），不要为它单独提高 IVPS 负载。

## 验收

- 执行 `capjpeg` 后当前目录出现 JPEG；分辨率/质量符合配置。
- 连续触发不丢帧、不泄漏 pool；`status` 能看到抓拍 tap。
- 事件触发抓拍时，时间戳与事件对齐（需要时把场景 PTS 一起记录）。

## 陷阱

- P-04：如果抓拍和 SKEL 共用 tap，注意 RGN handle 连续。
- P-23：非 link tap depth ≥ 1。
- P-27：teardown 先停抓拍线程再拆 IVPS。

## 参考实现

- `media_cfg.h` 的 `MEDIA_CFG_JPEG_MANUAL_S`
- `media_thread_base.c` 的 `media_jpeg_manual_*`
- `media_cmd.c` 的 `capjpeg`
