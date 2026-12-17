# recipe: avs_stitch

> 平台适用：AX650 实测 blocked（`AX_AVS_StartGrp` 0x80160229）；AX637 无 AVS；AX615 未验证。

- 客户意图：多摄拼接、AVS、全景/环视、无缝拼接
- 分级：T2
- 状态：**blocked**
- 平台：**AX637 无 Stereo/AVS，禁止使用本 recipe**（见 `references/platform-constraints.ax637.md`）。
- 证据：`AX_AVS_StartGrp` 返回 `0x80160229`（P-28）；`playbooks/video-compose.md`

## 结论先说

AVS 不是"多铺几块 tile"：它需要**标定 mesh/mask + 融合/接缝处理**，
和 `sdk_hal_multigridedisp` 的 tile compose 是两回事。当前工程未打通，先不要承诺。

## 前置条件

1. 每路输入的标定文件（mesh/mask）必须与**实际分辨率、镜头、安装角度**匹配。
2. 每路需要独立的输入 user pool；不能只依赖公共 pool。
3. AVS group/channel 编号不能与现有 IVPS/VENC 冲突。
4. 输出画布尺寸/帧率要满足下游 VENC。
5. 板端必须能做标定/验证；纯代码无法判断拼接质量。

## 代码增量（移植路径）

| 文件 | 函数 | 锚点 | 改动 |
|---|---|---|---|
| `media_thread_base.c` | `media_avs_setup/sendFrame/getFrame/releaseFrame/teardown`（写在固定文件内） | 新函数 | 移植 `msp/sample/avs`：输入 pool + `CreateGrp → SetChnAttr → EnableChn → StartGrp` |
| `media_cfg.c` | `media_cfg_ivps_init` | AVS taps | 输入按标定分辨率出帧；不缩放 |
| `media_cfg.c` | `media_cfg_mem_init` | pool | AVS 输入/输出 pool 单独规划 |
| `media_flow.c` | `media_flow_setup` | 下游模块 | AVS 在输入之后、VENC 之前创建 |
| `Makefile` / `Makefile.dynamic` | — | — | **只读**：不改 `CLIB`（`-lax_avs` / `-lax_avscali` 已链接）；额外文件只用 `sdk_hal_add_*.c` |

## 先做 PoC（必须）

1. 用 `msp/sample/avs` 原样跑通，确认 `StartGrp` 是否仍返回 `0x80160229`。
2. 如果复现：对照 sample 的 user pool 配置逐项比较（pool 数量/块大小/格式）。
3. 如果 sample 能跑通而场景不能：优先怀疑 pool/编号/时序，不要先改算法。
4. 记录每一步的错误码和日志；不要生成"看起来能编译"的半成品。

## 验收

- `CreateGrp/StartGrp` 成功；输出流可拉取。
- 标定文件与输入分辨率匹配；拼接处无明显错位/接缝。
- 多路 PTS 同步在容差内（I-16：100us）。
- 带宽/CMM 在预算内。

## 阻塞处理

- 如果根因未解决，交付报告写 `blocked`，附：
  - 复现命令；
  - `0x80160229` 的调用栈/日志；
  - 已排除的项（pool、编号、格式、时序）；
  - 下一步实验清单。
- **不要**为了"能出图"把 AVS 降级成 tile compose 却宣称是拼接。

## 参考实现

- `msp/sample/avs/`、`msp/sample/avs_multi/`
- `references/playbooks/video-compose.md`
- `doc/major_task_execution_report.md` 的 AVS 记录
