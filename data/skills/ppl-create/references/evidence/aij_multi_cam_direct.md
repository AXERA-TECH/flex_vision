# 历史实测证据：aij_multi_cam_direct

> 该场景是早期本地生成的 `src/media_aij_multi_cam_direct/`，**不在当前 flex_vision
> 仓库里**。这里保留它的关键实测结论，供 `link-matrix.md`、`pitfalls.md` 和
> `recipes/` 引用。原始场景的 `ppl_design.md` / `ppl_agent_adapt.md` 见当时的
> 交付记录。

## 1. 场景与拓扑

- 4/6/8 目，OG02C10，30/60fps；FBC LOSSY4。
- 不拼接的相机：VIN chn0 → VENC **直连**（不走 IVPS）。
- 拼接的相机：VIN chn0 → composer（`AX_IVPS_CropResizeVpp`）→ 非 FBC 画布 → VENC（UNLINK）。
- 拼接源不建 IVPS group；composer 直接取 VIN 帧，VIN chn depth=3。

## 2. VIN→VENC 直连（可用）

- 4 路直连：`VIN -> VENC` link，`59.61~60.58 fps`，带宽 5181 MB/s。
- 6 路直连：`59.62~60.58 fps`，带宽 7878 MB/s。
- 8 路 30fps：`29.81 fps`，带宽 5263 MB/s。
- 前提：**chn0(MAIN) + FBC LOSSY4 + VIN stride 256 + 尺寸一致**。
- 同一场景里 4 路原尺寸拼接（6400x1200）也能 59.61fps。

## 3. FBC 画布（不可用于拼接输出）

| 方案 | 合成引擎 | 画布 | 帧率 | 带宽 | 结论 |
|---|---|---|---:|---:|---|
| 基线 | VIN→IVPS(TDP)→VPP | 非 FBC | 59.62 | 9628 MB/s | 可用 |
| C | VIN→VPP | **FBC** | **0** | 67 MB/s | **不可用**：合成正常但 VENC 无流，`100 consecutive GetStream failures` |
| A | VIN→VPP | 非 FBC | **59.61** | **8997 MB/s** | **最优，已采用** |
| B | VIN→TDP | **FBC LOSSY4** | 40.38 | 8497 MB/s | 可用但帧率不达标；码率 18→478 Mbps |
| — | VIN→TDP | **FBC LOSSLESS** | — | — | `AX_VENC_SendFrame` 被拒：`0x8007020a` |

**结论：拼接输出必须是非 FBC 画布。**

## 4. VIN stride 回灌

- 原 `sdk_hal_sensor.c` 把 VIN chn stride 对齐到 128；VENC 收帧但 **0fps**
  （`EncStat=102004`）。
- 改为 **256 对齐**后 VIN→VENC 直连可出流。
- 这是只读层改动，属于受控回灌；当前 skill 用 `references/readonly-allowlist.txt` 管理。

## 5. 其他实测事实

- `AX_IVPS_CmmCopyTdp` 只支持连续内存拷贝，不能处理 canvas stride（6400）与源 stride
  （1792）不一致；应使用 `AX_IVPS_CropResizeVpp`（无缩放、1:1）。
- 该场景把 `MEDIA_GRIDDISP_PTS_TOL_US` 调到 `20000`（一个 60fps 帧周期），
  因为 TDP 输出可能差一帧；这与 `media_front_ppl` 的 100us 默认值不同。
- 实测文件 md5：`b27d6f9b7e692f8740518d934a83a318`。

## 6. 引用方式

在其他文档中引用本文件，而不是引用已不存在的 `src/media_aij_multi_cam_direct/`。
