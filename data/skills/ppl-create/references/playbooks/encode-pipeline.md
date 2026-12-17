# playbook：encode-pipeline（IVPS → VENC / JPEG）

## 适用需求

- 新增/调整主码流、子码流或抓图通道
- 修改分辨率、帧率、码率或编码类型
- 把某路 IVPS tap 从用户态取帧改为 link 编码（或反向）

## 关键事实

- 头文件：`msp/out/include/ax_venc_api.h`、`ax_ivps_api.h`
- 现有封装：`sdk_hal_venc`、`sdk_hal_ivps`（可直接复用）
- VENC 通道数上限：`MEDIA_VENC_CHN_NUM = APP_VENC_CHN_NUM = 3 * APP_MAX_CAMERA_NUM + 1`
- 定时 JPEG 通道已从 front_ppl 移除；按需抓图走 `AX_VENC_JpegEncodeOneFrame()`，不占 VENC 通道。
  若要重建定时 JPEG，历史基线是从 `2N+3` 起编号（VENC 按对分组，同一组内不能混 H26x 与 JPEG）

## 改造路径（形式 A：复制基线后修改）

1. `media_cfg_venc_init()`：追加 VENC 通道配置。
2. `media_cfg_ivps_init()`：追加/调整 IVPS 通道；确定 `bLinked`。
3. `media_cfg_link_init()`：link 模式下追加 `IVPS chn → VENC chn`。
4. `media_thread_base.c`：link 模式由 VENC 取流线程处理；UNLINK 模式需要发帧线程。
5. `media_cmd.c`：必要时在 `status` 中增加字段。
6. 构建：`Makefile` / `Makefile.dynamic` 只读；6 个固定文件由 `PPL_SCENARIO` 自动选择，不要新增 `.c`。

## 必须验证

- `u32SrcFrameRate`（VENC）与 IVPS `u32DstFps` 一致（P-08）。
- IVPS grp 的 `u32SrcFps` 等于上游实际帧率（P-07）。
- UNLINK VENC：`enLinkMode` 语义相反（P-14），发帧前设置 PTS（P-15），且不要创建 link 条目（P-16）。
- 非 link 的 IVPS 通道需要 `nOutFifoDepth >= 1`；link 通道使用 0（P-23）。
- 按编码几何拆分公共池（P-02）。

## 验收信号

- 启动日志：VENC 通道创建成功，无 `ERROR`。
- `status` 显示完整的 `cam-dev-pipe-chn-ivpsgrp-ivpschn-downstream`。
- `/proc/ax_proc/venc`：`FrmEnc` / `StrmGet` 持续增长，`DropCnt` 不增长。
- RTSP：`rtsp://<ip>:8554/axstreamN` 可拉流（注意 P-20）。

## 参考实现

- `src/media_front_ppl/media_cfg.c` 中的 `media_cfg_venc_init()` / `media_cfg_link_init()`
- `data/ppl/media_front_ppl.md` 第 3 节（编号推导）
