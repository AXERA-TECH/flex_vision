# playbook：audio（AI / AO / AENC / ADEC）

## 适用需求

- 音频采集 + 编码 + 推流
- 提示音/对讲播放
- 音频与视频在同一路码流中

## 关键事实

- 头文件：`ax_ai_api.h`、`ax_ao_api.h`、`ax_aenc_api.h`、`ax_adec_api.h`
- 现有封装：`sdk_hal_audio`（已涵盖 AI/AO/AENC/ADEC）
- 参考 sample：`msp/sample/audio/`
- 音频是**辅助链路**：setup 失败只告警，不阻塞视频（见 `media_flow.c` Step 6）

## 改造路径

1. `media_cfg_audio_init()`：从现有 ini 生成 AI/AO 参数。
2. `media_cfg_rtsp_nt_init()`：音频通道与 RTSP 的绑定沿用现有逻辑。
3. `media_thread_base.c`：AI 采集线程和 AO 推送线程按帧/包周期限速。
4. `media_flow.c`：AI/AO setup 放在下游模块阶段；teardown 放在 VENC/SKEL 之后。

## 必须验证

- 音频设备节点/声卡是否存在；缺失时应降级而不是带错误退出。
- 采样率、声道数、编码格式与 RTSP 封装一致。
- 线程退出顺序：先停止推流，再拆 AO/AI。
- 音频线程不得阻塞视频线程。

## 验收信号

- 日志：AI/AO 初始化成功，或给出明确的降级原因。
- RTSP 码流包含音轨（可用 `ffprobe` 查看）。
- 提示音可听（在板端）。
- 无持续 `ERROR`；缺少 codec 时只应告警。

## 参考实现

- `src/sdk_hal/sdk_hal_audio.{h,c}`
- `src/media_front_ppl/media_cfg.c` 中的 `media_cfg_audio_init()`
- `msp/sample/audio/`
- `data/res/welcome.g711a`
