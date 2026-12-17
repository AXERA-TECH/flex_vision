# recipe: scale_ivps

- 客户意图：改输出分辨率、放大/缩小、4K 转 1080p
- 分级：T1
- 状态：**verified**
- 证据：`media_front_ppl` IVPS 主/子码流；P-07/P-08

## 前置条件

1. IVPS 通道的 `u32DstFps <= group u32SrcFps`；要提帧率必须另建 group 或改源帧率。
2. VENC 的 `u32SrcFrameRate` 必须等于上游实际输出帧率（P-08）。
3. FBC 输出 stride 256 对齐，非 FBC 16 对齐（I-06）。
4. 同一 group 的 chn 必须 0..N-1 连续（I-01）。

## 拓扑要求

- 每个输出分辨率对应一个 IVPS chn；同一源可以 fanout 多路（见 `fanout_ivps.md`）。
- 需要 OSD 的通道使用 filter `[SCL, VGP]`；普通缩放用 `[SCL]`。
- 需要 FBC 时 `fbc: true`；软件取帧的 tap 建议非 FBC。

## 代码增量

| 文件 | 函数 | 锚点 | 改动 |
|---|---|---|---|
| `media_cfg.c` | `media_cfg_ivps_init` | `pIvpsChn[idx].stIvpsFilter[0].u32Width` | 设置通道输出宽高、`u32DstFps`、`bFbcCompress` |
| `media_cfg.c` | `media_cfg_venc_init` | `u32SrcFrameRate` | 设为 IVPS 的 `u32DstFps` |
| `media_cfg.c` | `media_cfg_mem_init` | `MEDIA_ADD_POOL` | 按新的几何追加 VB pool（去重） |
| `media_cfg.h` | 宏区 | `MEDIA_*` | 如需硬编码尺寸，新增宏并登记 |

## 生命周期/线程

- link 模式由 VENC 的 GetStream 线程消费；非 link 模式需要独立的取帧/送帧线程。
- 运行期改分辨率复用 `media_cmd_switchResolution` 的顺序（stop 线程 → stop/destroy 下游 → 改 IVPS → 重建 → 重启）。

## 验收

- `/proc/ax_proc/venc` 的 `EncW/EncH` 等于目标尺寸；`FrmEnc/StrmGet` 增长，`DropCnt=0`。
- `status` 的 `cam-dev-pipe-chn-ivpsgrp-ivpschn-downstream` 链路正确。
- RTSP 分辨率/帧率符合预期。

## 陷阱

- P-07/P-08：fps 不匹配会导致丢帧或 JPEG 25 秒一帧。
- P-02：每个新几何都要有独立 pool，否则小块占用大 block。
- P-18：拼接画布按实际 tile 数分配，不要按最大 tile 数。

## 参考实现

- `src/media_front_ppl/media_cfg.c` `media_cfg_ivps_init`
- `playbooks/encode-pipeline.md`
