# recipe: sw_sendframe

- 客户意图：取帧后软件送编码器、自定义转发、VIN 不能直连 VENC 时的替代方案
- 分级：T1
- 状态：**verified**
- 证据：`input/example/user_flow1.yaml`（5×OG05B10，1952x1944@30fps，板端通过）

## 前置条件

1. 源必须是**非 link** 的 VIN/IVPS tap；link 通道的帧拿不到。
2. tap 的 `nOutFifoDepth >= 2`（取帧 + 送帧之间需要缓冲）。
3. VENC 必须是 **UNLINK**；不要建 link 表项（P-14/P-16）。
4. `SendFrame` 成功后**立即 Release**源帧；不释放会耗尽公共 pool，表现为编码几帧后停止。
5. 线程必须按帧周期限速（I-10）。

## 拓扑要求

- `links: [{from: vinX.Y, to: sw:send, mode: frame}, {from: sw:send, to: vencN, mode: sendframe}]`
- 一个 sw 可以送多个 VENC；每个 VENC 通道独立。
- 画布尺寸 = VENC 尺寸；如果多路输入尺寸不同，必须先 CropResize 到统一画布。

## 代码增量

| 文件 | 函数 | 锚点 | 改动 |
|---|---|---|---|
| `media_cfg.c` | `media_cfg_sensor_init` / `media_cfg_ivps_init` | `pc[0].u32Depth` | tap 改非 link，depth ≥ 2 |
| `media_thread_base.c` | 新增 `media_*_sendFrameThread` | `new thread` | `GetYuvFrame` → `SendFrame` → `ReleaseYuvFrame`，`usleep(1e6/fps)` |
| `media_cfg.c` | `media_cfg_venc_init` | `enLinkMode` | VENC UNLINK；无 link 表项 |
| `media_cfg.h` | 线程上下文 | `MEDIA_CONTEXT_S` | 保存 tap 的 pipe/chn 和 VENC chn |
| `Makefile` / `Makefile.dynamic` | — | — | **只读**：线程写进 `media_thread_base.c`，额外文件只用 `sdk_hal_add_*.c` |

## 生命周期/线程

- start：创建线程；stop：`bRunning=0` + `join`。
- 取帧超时/队列满按背压处理，限速打印。
- teardown 顺序：停线程 → 停 CMD → 拆 link → 拆模块。

## 验收

- `/proc/ax_proc/venc` 帧率稳定，`DropCnt=0`；`GetStream` 无连续失败。
- `/proc/ax_proc/vin/statistics` 的 `OutFrmCnt` 增长，`OutFrmDrop=0`。
- RTSP 画面正常；连续跑 10 分钟不出现“编码几帧后停止”。

## 陷阱

- P-15：自管理内存的帧送 VENC 前要自己填 PTS。
- P-23：非 link 通道 depth ≥ 1（这里建议 ≥ 2）。
- P-32：送帧画布不能是 FBC。

## 参考实现

- `input/example/user_flow1.yaml` notes[2]
- `src/media_front_ppl/media_thread_base.c` 的 VENC 送帧线程
