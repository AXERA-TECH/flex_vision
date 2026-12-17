# playbook：npu-infer（SKEL / AX_ENGINE）

## 适用需求

- 新增目标检测/分类通道
- 更换模型、调整输入尺寸，或为检测结果增加画框
- 把现有 NPU 结果接到新的下游（RGN/encoding/file 录制）

## 关键事实

- 头文件：`ax_skel_api.h`、`ax_engine_api.h`
- 现有封装：`sdk_hal_skel`（`sdk_hal_skel_setup` / `sendFrame` / 回调）
- SKEL 是用户态库，需要**非 link** 的 IVPS tap，并由应用取帧后再发送
- 模型路径必须是叶子目录：`<root>/<W>x<H>/{full|part}`（P-09）

## 改造路径

1. `media_cfg_skel_init()`：增加通道配置（源帧尺寸、模型尺寸、NPU 类型）。
2. `media_cfg_ivps_init()`：增加一路非 link、不压缩的 tap；`u32DstFps` 与发帧节奏一致。
3. `media_thread_base.c`：新增/复制 `media_skel_*_getFrameThread`，按帧周期限速（P-13）。
4. 结果消费：
   - 画框 → `sdk_hal_rgn`（句柄必须连续，P-04）；
   - 文件录制/上报 → 新线程，或在已有线程中处理。
5. `media_flow.c`：线程启动在 IVPS setup 之后；teardown 先停线程，再拆 RGN/SKEL。

## 必须验证

- `AX_SKEL_SendFrame` 返回 `0x80140123`（QUEUE_FULL）属于正常背压：丢帧并限制打印频率（P-12/P-26）。
- `sdk_hal` 是否抹平了错误码；若抹平，调用方将无法区分背压和硬失败（P-12）。
- teardown 时先把 RGN 回调中的 `hRgn` 清为 `NULL`（P-27）。
- NPU 并发：不要从多个线程并发向同一句柄发送帧。

## 验收信号

- 日志出现 `SKEL cb: frameId=... objNum=...`，且持续递增。
- `status` 显示 NPU 通道。
- 若开启画框：抓帧中可见框（注意首帧灰帧，P-19）。
- 无持续 `ERROR`；`QUEUE_FULL` 只应以有限频率出现。

## 参考实现

- `src/sdk_hal/sdk_hal_skel.{h,c}`
- `src/media_front_ppl/media_cfg.c` 中的 `media_cfg_skel_init()`
- `msp/sample/npu/`（直接使用 engine）
