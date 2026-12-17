# recipe: vin_venc_direct

> 平台适用：AX650 verified（V3.16）；AX615 low-memory link、AX637 未验证。阈值读 `platforms/<chip>/profile.json` 的 `constraints.vin_to_venc_link`。

- 客户意图：VIN 直接接编码器、不过 IVPS、最低延迟
- 分级：T1
- 状态：**conditional**（只验证过一种配置）
- 证据：
  - 可用：`references/evidence/aij_multi_cam_direct.md`，VIN chn0 → VENC，60fps
  - 失败：`input/example/user_flow1.yaml:82,119`，VIN chn1(SUB1)/未压缩 → 花屏
- 适用示例：`input/example/` 请以 aij 场景为参考，不要直接照抄 user_flow1 的 SUB1 路径

## 前置条件（缺一不可）

1. 源必须是 **VIN chn0 (MAIN)**；SUB1/SUB2 实测花屏。
2. VIN 通道必须是 **FBC LOSSY4**（`AX_COMPRESS_MODE_LOSSY`，level 4）。
3. VIN 通道 **stride 必须 256 对齐**（`sdk_hal_sensor.c` 当前可能需要回灌，P-38）。
4. VENC 尺寸必须等于 VIN 输出尺寸（link 不能缩放）。
5. 不建 UNLINK 送帧线程；VENC 用 LINK 模式。
6. 多摄同步场景下 VIN 走 OFFLINE+MODE0+USER，并跳过 `AX_VIN_SetDevBindMipi`（P-24）。

## 拓扑要求

- `links: [{from: vinX.0, to: vencN, mode: link}]`
- 不再建 IVPS group；`ivps` 段删除。
- 如需同时保留一路给 NPU/软件取帧，在 VIN 上再开一个**非 link** 的 chn1，但不要把它和 VENC 直连混用。

## 代码增量

| 文件 | 函数 | 锚点 | 改动 |
|---|---|---|---|
| `media_cfg.c` | `media_cfg_sensor_init` | `pc[0].enCompressMode` | 设为 `AX_COMPRESS_MODE_LOSSY`、level 4；确认 stride 256 |
| `media_cfg.c` | `media_cfg_link_init` | `astLinks` | 追加 VIN chn0 → VENC 表项 |
| `media_cfg.c` | `media_cfg_venc_init` | `enLinkMode` | VENC 使用 LINK；不要 UNLINK |
| `media_cfg.c` | `media_cfg_ivps_init` | 整个函数 | 本场景无 IVPS；如保留空 handle，按基线约定处理 |
| `media_cfg.c` | `media_cfg_mem_init` | `MEDIA_ADD_POOL` | pool 按 VIN/VENC 的 FBC 几何配置 |

## 生命周期/线程

- 只有 VENC 的 GetStream 线程；没有 send-frame 线程。
- 清空 link 表的场景不要残留 IVPS/VENC link 项（P-16）。

## 验收

- `/proc/ax_proc/venc` 输出帧率 = VIN 帧率，`DropCnt=0`，画面无花屏。
- `status` 显示 `cam-dev-pipe-chn0 -> VENCN (link)`。
- 若出现花屏，先退回 `sw_sendframe` 方案（VIN frame + SendFrame），不要把问题归因于编码器。

## 陷阱

- P-31：条件不满足时一定花屏/不出流；`validate_input.py` 会对此打 WARN。
- P-14/P-16：UNLINK 枚举语义相反；不要给 UNLINK VENC 建 link 项。
- P-38：stride 128 时 VENC 收帧但 0fps。

## 参考实现

- `references/evidence/aij_multi_cam_direct.md`（VIN→VENC 直连）
- `input/example/user_flow1.yaml`（反例：SUB1/未压缩）
- `references/link-matrix.md` §1
