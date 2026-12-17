# recipe: grid_compose

> 平台适用：AX650 verified；AX615 grid OSD 不可用（0x800d010a）；AX637 未验证。

- 客户意图：多路平铺/宫格/拼接画布、多画面合成一路输出
- 分级：T1（基线有 `sdk_hal_multigridedisp`）
- 状态：**verified**（`media_front_ppl` 多摄基线；非 FBC 画布已由 aij 实测）
- 证据：`media_griddisp_thread`；P-17/P-18/P-25/P-32；`references/evidence/aij_multi_cam_direct.md`

## 与 AVS 的区别

grid 只是把每路缩放到自己的格子，**不做标定、融合和接缝处理**；
AVS 是另一回事（见 `avs_stitch.md`，当前 blocked）。不要把 grid 说成 AVS。

## 前置条件

1. 每个输入必须是**非 link** tap（VIN 或 IVPS），且 depth ≥ 1。
2. 画布尺寸必须按**实际 tile 数**计算，不能按最大 tile 数（P-18）。
3. 画布必须初始化为 NV12 黑（`Y=0, U=V=128`），不能 `memset(0)`（P-17）。
4. 画布必须**非 FBC**，否则 VENC 不出流或码率暴涨（P-32）。
5. 输出 VENC 必须 UNLINK；画布尺寸=VENC 尺寸。
6. 多摄需要硬件同步；否则 PTS 展布超限会丢整轮（P-25/I-16）。
7. 合成线程按帧周期限速；送帧后立即 Release 源帧。

## 拓扑要求

```yaml
sw:
  grid:
    kind: grid
    canvas: 3840x2160          # 例如 2x2 tiles of 1920x1080
links:
  - {from: ivps0.1, to: sw:grid, mode: frame}
  - {from: ivps1.1, to: sw:grid, mode: frame}
  - {from: sw:grid, to: venc_grid, mode: sendframe}
```

## 代码增量

| 文件 | 函数 | 锚点 | 改动 |
|---|---|---|---|
| `media_cfg.c` | `media_cfg_griddisp_init` | `SDK_HAL_MULTIGRIDEDISP_CFG_S` | 设 canvas/tile/columns/tileCount；按实际 tile 数算画布 |
| `media_cfg.c` | `media_cfg_mem_init` | `MEDIA_ADD_POOL` | 画布 pool：2~3 块轮转，非 FBC |
| `media_cfg.c` | `media_cfg_venc_init` | `u32ChnCnt` / size | 追加 UNLINK VENC，尺寸=画布 |
| `media_thread_base.c` | `media_griddisp_thread` | `while (pstThread->bRunning)` | 取帧 → `sdk_hal_multigridedisp_compose` → OSD → PTS → SendFrame |
| `media_cmd.c` | `media_cmd_printStatus` | `multi-display` | 增加 compose/fail/timeout/PTS 统计 |

## 生命周期/线程

- 先启动 tap 线程/IVPS，再启动 composer；teardown 反序。
- composer 阻塞在 `GetFrame` 上，天然按 tap 帧率走；纯 stereo 无 tap 时要显式限速。
- PTS 取本轮输入的最大 PTS（捕获时间），不要用合成时刻。

## 验收

- `/proc/ax_proc/venc` 画布通道帧率稳定，`DropCnt=0`。
- 抓帧检查：每个格子内容正确，底部/边缘无绿边（P-17/P-18）。
- 多摄同步时 `status` 的 `last_spread/max_spread` 在 100us 内（I-16）。
- composer 日志 `composed frame[n]` 持续增长，无持续 `PTS out of sync`。

## 陷阱

- P-02/P-03：画布/tap 的 pool 按几何分别规划。
- P-13：composer 必须限速（纯 stereo 场景）。
- P-25：无硬件同步的 grid 会因 PTS 超限丢轮。
- P-32：FBC 画布不可送 VENC。

## 参考实现

- `src/media_front_ppl/media_thread_base.c` `media_griddisp_thread`
- `src/media_front_ppl/media_cfg.c` `media_cfg_griddisp_init`
- `src/sdk_hal/sdk_hal_multigridedisp.{h,c}`
- `references/playbooks/video-compose.md`
