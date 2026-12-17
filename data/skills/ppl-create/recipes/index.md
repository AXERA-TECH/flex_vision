# recipes — 客户意图到最小代码增量的配方库

先按客户说法查表，再读对应 recipe。配方只描述**最小改动**和**前置条件**；
完整的编号、资源和 ini 计划由 `compile_plan.py` 生成。

## 1. 按客户说法查找

| 客户说法 | recipe | 分级 | 状态 |
|---|---|---|---|
| 裁掉画面边缘 / ROI / 只要中间一块 | `crop_vin_dev.md` | T1 | verified |
| 改输出分辨率 / 缩放 / 大图转小图 | `scale_ivps.md` | T1 | verified |
| 一路输入出多路 / 加子码流 / 加 NPU 通道 | `fanout_ivps.md` | T1 | verified |
| VIN 直接接编码器 / 不过 IVPS | `vin_venc_direct.md` | T1 | conditional |
| 取帧后软件送编码器 / 自定义转发 | `sw_sendframe.md` | T1 | verified |
| 多路平铺 / 宫格 / 拼接画布 | `grid_compose.md` | T1 | verified |
| 加一路 NPU/SKEL 智能检测 | `skel_infer.md` | T1/T2 | conditional |
| 无 SKEL 平台的 NPU 检测（AX_ENGINE 直连） | `npu_infer.md` | T3 | verified |
| 手动抓拍 / 按命令存 JPEG | `jpeg_manual.md` | T1 | verified |
| 双摄画中画 / 小窗叠加 | `pip_alpha.md` | T2 | unverified |
| 电子变倍 / e-zoom / 数字放大 | `ezoom.md` | T2 | unverified |
| ITS 爆闪 / 闪光抓拍 / 触发帧 | `flash_snap.md` | T2/T3 | unverified |
| AVS 拼接 / 多摄融合 | `avs_stitch.md` | T2 | blocked |

## 2. 组合规则

1. 一张卡可以命中多个 recipe；按 `compile_plan.py` 输出的 `recipes` 顺序执行。
2. 两个 recipe 改同一个函数时，先做拓扑/配置，再做运行期行为（e-zoom/抓拍）。
3. `unverified` 的 recipe 允许生成代码，但交付报告必须写“未上板验证”，并给出验证命令。
4. `blocked` 的 recipe 只输出实验清单，不生成半成品。
5. 每个 recipe 的“代码增量”是**锚点**，不是完整代码；以当前 `media_front_ppl` 的真实代码为准。

## 3. 状态维护

- `verified`：本工程/板端实测通过，附场景和日期。
- `conditional`：满足前置条件才通过；条件写进 recipe。
- `unverified`：头文件/样例存在，本工程未打通。
- `blocked`：已知 SDK 阻塞（附错误码）。
- 每次上板结论回写到对应 recipe 的“证据”行；不要只写在报告里。

## 4. 平台适用性

| recipe | AX650 | AX615 | AX637 |
|---|---|---|---|
| `crop_vin_dev.md` | verified | 未验证 | 未验证 |
| `scale_ivps.md` | verified | 未验证 | 未验证（ADV IVPS 行为不同） |
| `fanout_ivps.md` | verified | 未验证 | 未验证 |
| `vin_venc_direct.md` | conditional（chn0+FBC LOSSY4+stride256） | 未验证（low-memory link） | 未验证 |
| `sw_sendframe.md` | verified | 未验证 | 未验证 |
| `grid_compose.md` | verified | 部分（grid OSD 不可用） | 未验证 |
| `skel_infer.md` | verified | verified | **✗ 无 SKEL** |
| `npu_infer.md` | 未验证（优先用 SKEL） | 未验证 | **✓**（AX_ENGINE） |
| `jpeg_manual.md` | verified | 未验证 | 未验证 |
| `pip_alpha.md` | unverified | unverified | unverified |
| `ezoom.md` | unverified | unverified | unverified |
| `flash_snap.md` | unverified | unverified | unverified |
| `avs_stitch.md` | **blocked**（0x80160229） | 未验证 | **✗ 无 AVS** |

- “未验证”只表示本工程没有该平台的实测证据，生成时必须写进 `plan.risks` 并先做单 path 最小实验。
- 具体阈值（compress level、stride、池块数、通道上限）从
  `data/skills/platforms/<chip>/profile.json` 的 `constraints` / `capabilities` 读取。
- `validate_input.py` 会按当前平台画像拒绝 `skel_infer` / `avs_stitch` / H.265；
  `check_plan.py` 会再核对 §13~§15（link 前置条件、池预算、服务注册）。
