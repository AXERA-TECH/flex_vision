# recipe: fanout_ivps

- 客户意图：一路输入出多路、加子码流、加 NPU/IVES 通道、同一画面多种分辨率
- 分级：T1
- 状态：**verified**
- 证据：`media_front_ppl` 每相机 7 路 IVPS；P-12/P-23/P-26

## 前置条件

1. 每路输出必须是同一 IVPS group 的独立 chn，chn 号 **0..N-1 连续**，N ≤ 5（I-01）。
2. 只有**非 link** 的 tap 才能被用户态取帧；link 通道的帧由硬件直连消费。
3. 非 link tap 的 `nOutFifoDepth >= 1`，link 通道为 0（I-09）。
4. 每个不同的几何都要有独立 VB pool 条目（I-02/P-02）。
5. 软件消费线程必须按帧周期限速（I-10）。

## 拓扑要求

- 一个 group 的 `u32SrcFps` 是共享的；每路 `u32DstFps <= u32SrcFps`。
- 主/子码流走 link；SKEL/IVES/合成走 frame。
- 需要 OSD 的那一路使用 `[SCL, VGP]`。

## 代码增量

| 文件 | 函数 | 锚点 | 改动 |
|---|---|---|---|
| `media_cfg.c` | `media_cfg_ivps_init` | `pIvpsChn[idx].stIvpsFilter[0].bChnEnable` | 为每个下游追加一路 chn，设置 `eFunc`、尺寸、fps、`bLinked`、`bFbcCompress` |
| `media_cfg.c` | `media_cfg_venc_init` | `u32ChnCnt` | 追加对应 VENC 通道 |
| `media_cfg.c` | `media_cfg_link_init` | `astLinks` | 只为 link 通道建表项；frame tap 不建 link |
| `media_thread_base.c` | `media_*_getFrameThread` | `while (pstThread->bRunning)` | 每个非 link tap 一个线程，`usleep(1e6/fps)` |
| `media_cfg.c` | `media_cfg_mem_init` | `MEDIA_ADD_POOL` | 按新几何追加 pool |

## 生命周期/线程

- 线程在 IVPS setup 之后创建；teardown 先停线程再拆模块（P-27/P-29）。
- `QUEUE_FULL` 是正常背压：丢弃当前帧、限速打印，不要当硬失败（P-12/P-26）。

## 验收

- `status` 能看到每一路 `ivps grp/chn -> downstream`。
- `/proc/ax_proc/ivps` 每路输出帧率符合预期。
- SKEL/IVES 回调持续增长；没有持续 ERROR。
- 抓帧检查：多路画面内容对应正确的源。

## 陷阱

- P-10/P-11：pipe/chn 只能有一个编号来源，禁止手写 slot→SDK 索引表。
- P-22：多 pipe 场景不要被单 pipe 分支清掉 `bChnEnable`。
- P-04：RGN handle 必须连续 0..N-1。

## 参考实现

- `src/media_front_ppl/media_cfg.c` `media_cfg_ivps_init`
- `playbooks/encode-pipeline.md`、`playbooks/npu-infer.md`
