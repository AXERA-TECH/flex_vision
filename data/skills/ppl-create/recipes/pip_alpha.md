# recipe: pip_alpha

- 客户意图：双摄画中画、小窗叠加、主画面 + 一路小画面
- 分级：T2（需要新的场景内低层路径）
- 状态：**unverified**（SDK 有 API，本工程未打通）
- 证据：
  - 基线没有 PIP 实现：原 `MEDIA_PIP_*` 预留结构体已于 2026-12-10 删除（P-35）
  - SDK 有 `AX_IVPS_AlphaBlendingTdp/Vgp`：`header/external/ax_ivps_api.h:367-406`
  - 拼接画布不能是 FBC：`references/evidence/aij_multi_cam_direct.md` §3（P-32）

## 实现路径

推荐用**帧路径 + 软件合成**，不要试图改 sdk_hal：

```text
cam0 -> VIN -> IVPS(ch0, main 1920x1080, non-link) --frame--> hal_add_pip
cam1 -> VIN -> IVPS(ch0, overlay 640x360, non-link) --frame--> hal_add_pip
hal_add_pip: CropResize(overlay -> rect) -> AlphaBlending(main, overlay, offset, alpha) -> canvas
canvas --sendframe--> VENC(UNLINK, 1920x1080)
```

## 前置条件

1. 两路 tap 必须是非 link；主/辅分辨率可以不同。
2. 画布必须**非 FBC**（P-32）。
3. 画布尺寸必须等于 VENC 尺寸。
4. 输出 VENC 必须 UNLINK；不要建 link 表项。
5. 合成线程按帧周期限速；送帧后立即 Release 源帧。
6. 主/辅帧的 PTS 要同源；不同步时按 `MEDIA_GRIDDISP_PTS_TOL_US` 丢弃整轮（I-16）。

## 代码增量

| 文件 | 函数 | 锚点 | 改动 |
|---|---|---|---|
| `media_cfg.c` | `media_cfg_ivps_init` | `eFunc` | 主/辅各一路非 link tap；辅路缩放到 overlay 尺寸 |
| `media_cfg.c` | `media_cfg_mem_init` | `MEDIA_ADD_POOL` | 画布 pool（非 FBC）+ 主/辅 tap pool |
| `media_thread_base.c` | `media_pip_setup/run/teardown`（写在固定文件内） | 新函数 | 取两帧 → CropResize 辅路 → `AX_IVPS_AlphaBlendingTdp` 到画布 → 返回画布 |
| `media_thread_base.c` | 新增合成线程 | `new thread` | 取主/辅帧 → 合成 → SendFrame → Release |
| `media_flow.c` | `media_flow_setup` | 下游模块 | IVPS 之后创建 PIP；teardown 反序 |
| `Makefile` / `Makefile.dynamic` | — | — | **只读**：不改 `CLIB`（`-lax_ivps` 已链接）；额外文件只用 `sdk_hal_add_*.c` |

## 验收

- RTSP 主画面 1920x1080@30fps，左上角小窗可见、边缘无绿边。
- 合成计数持续增长；无持续 `GetFrame` 超时。
- 拔掉辅摄时主画面仍可用（降级，不崩）。
- 带宽/CMM 在预算内（多一路 1080p 读 + 画布写）。

## 先做 PoC（未验证项）

1. 只做单帧离线合成：读两帧，AlphaBlend 到画布，存 JPEG，确认 API 和 alpha 语义。
2. 再接实时线程；确认 VENC 接受非 FBC 画布。
3. 最后做异常/降级和 teardown。

## 陷阱

- P-32：FBC 画布 VENC 不出流；先用非 FBC 跑通。
- P-15：画布送 VENC 前自己填 PTS。
- P-13：合成线程必须限速。
- P-35：基线没有 PIP 实现（`MEDIA_PIP_*` 预留结构体已删除），必须按本 recipe 从零封装 `hal_add`。

## 参考实现

- `header/external/ax_ivps_api.h` `AX_IVPS_AlphaBlendingTdp/Vgp`
- `msp/sample/multi_cam_uvc`（合成/画布生命周期）
- `references/evidence/aij_multi_cam_direct.md`（非 FBC 画布 + 送帧）
