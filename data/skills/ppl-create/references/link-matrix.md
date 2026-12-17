# link-matrix — 连接合法性与前置条件

> 这不是一张"允许/不允许"的平表。每一行都带**平台**、**前置条件**和**实测状态**；
> 只有条件全部满足时才可以直接照抄。`compile_plan.py` 会把前置条件写进 plan，
> `check_plan.py` 会按 `platforms/<chip>/profile.json` 的 `constraints` 检查代码。
>
> **平台列**：
> - `all`：路径/约束对三个平台通用；具体数值（压缩 level、stride、池块数）以
>   `platforms/<chip>/profile.json` 和 `platform-constraints.<chip>.md` 为准；
> - `ax650`：AX650 专属实测结论（证据版本 V3.16，实测板）；
> - 本表证据默认来自 AX650 V3.16；AX615/AX637 未实测的同一路径视为
>   `unverified`，只能做首轮实验。

状态含义：

| 状态 | 含义 |
|---|---|
| `verified` | 本工程/板端实测通过 |
| `conditional` | 只有满足前置条件才通过；不满足时必须换方案 |
| `broken` | 实测失败，不要用 |
| `unverified` | 头文件/样例存在，但本工程没有打通；先做 PoC |
| `blocked` | 已知 SDK 阻塞，必须先解决根因 |

## 1. 硬件 link（AX_SYS_Link）

| 源 → 目的 | 平台 | 模式 | 前置条件 | 状态 | 证据 |
|---|---|---|---|---|---|
| VIN chn0 → IVPS grp | all | link | 尺寸一致；VIN 压缩模式与 IVPS 期望一致 | verified | `media_cfg_link_init`；8 目基线 |
| VIN chn0 → VENC | ax650 | link | **chn0(MAIN)**；**FBC LOSSY4**；**VIN stride 256 对齐**；VENC 尺寸=VIN 输出 | conditional | `references/evidence/aij_multi_cam_direct.md`（60fps 通过）；`user_flow1.yaml` 的 SUB1/未压缩路径花屏 |
| VIN chn1(SUB1) → VENC | ax650 | link | — | broken | `input/example/user_flow1.yaml:82,119` 实测花屏 |
| IVPS chn → IVPS grp | all | link | 级联尺寸匹配；只用于 filter stage 1；级联前一路必须已配置 | verified | `media_cfg.c` 级联自检 |
| IVPS chn → VENC | all | link | 尺寸一致；`u32DstFps <= group src fps`；VENC `u32SrcFrameRate` 等于上游实际帧率 | verified | P-07/P-08 |
| VIN/IVPS → VO | all | link | 需要 `sdk_hal_add_vo`；VO 时序/分辨率单独配置 | unverified | `playbooks/video-compose.md` |
| VDEC → IVPS / VO | all | link | 需要 `sdk_hal_add_vdec`；解码格式与下游一致 | unverified | `playbooks/video-decode.md` |

## 2. 用户态取帧（frame）

| 源 → 目的 | 平台 | 模式 | 前置条件 | 状态 | 证据 |
|---|---|---|---|---|---|
| VIN chn → SKEL/IVES | all | frame | 目的端非 link；VIN chn 是独立非 link 通道；`nOutFifoDepth >= 1`；线程按帧周期限速 | verified | P-23/P-13 |
| IVPS chn → SKEL/IVES | all | frame | 同上；IVPS 通道非 link、非 FBC | verified | P-12/P-26 |
| VIN chn → sw composer | all | frame | 独立非 link tap；depth >= 1；取帧后必须 Release | verified | `user_flow1.yaml` |
| IVPS chn → sw composer | all | frame | 同上；多个输入时画布尺寸必须显式定义 | verified | `references/evidence/aij_multi_cam_direct.md` |

## 3. 软件送帧（sendframe）

| 源 → 目的 | 平台 | 模式 | 前置条件 | 状态 | 证据 |
|---|---|---|---|---|---|
| sw → VENC | all | sendframe | VENC 必须是 **UNLINK**；不要建 link 表项；画布尺寸=VENC 尺寸；**画布必须非 FBC**；送帧后立即 Release | verified | P-14/P-15/P-16/P-32；`references/evidence/aij_multi_cam_direct.md` 实测：FBC 画布 VENC 不出流/码率暴涨 |
| sw(JPEG) → 文件 | all | sendframe | 使用 `AX_VENC_JpegEncodeOneFrame`，不需要 VENC 通道 | verified | `media_cfg.h` JPEG_MANUAL |

## 4. 组合能力

| 需求 | 平台 | 可用路径 | 状态 | 说明 |
|---|---|---|---|---|
| 多路平铺/拼接画布 | all | `sdk_hal_multigridedisp`（tile compose） | verified | 只做 tile 摆放，不做融合/校缝 |
| AVS 拼接 | ax650 | `sdk_hal_add_avs`（移植 `msp/sample/avs`） | blocked | `AX_AVS_StartGrp` 返回 `0x80160229`，P-28 |
| 双摄画中画（PIP） | ax650 | `AX_IVPS_AlphaBlendingTdp/Vgp` + 非 FBC 画布 | verified | 基线无 PIP 模块，需现做；ax650 已实测（PC-104），其余平台未验证（P-35） |
| 电子变倍（e-zoom） | all | A：L3 暴露 IVPS crop；B：frame 路径 CropResize+SendFrame；C：VIN chn crop | unverified | IVPS crop 当前被 `sdk_hal_ivps.c` 写死为 `bCrop=FALSE`（P-33） |
| ITS 爆闪帧 | all | `AX_VIN_SetLightSyncInfo/SetStrobeTimingAttr/EnableStrobe` + shutter FLASH_SNAP | unverified | SDK 有一等公民 API；`ax_vin_api.h:116,157,329-374,780-786` |
| 手动抓拍 | all | `MEIDA_IVPS_CHN_FUNC_JPEG_MANUAL` + `capjpeg` | verified | 基线已实现，复用即可（见 `recipes/jpeg_manual.md`） |

## 5. 使用规则

1. **先查本表，再写 links。** 表里没有的组合，先在 `references/feature-inventory.md` 找头文件，
   再按 `playbooks/` 做 PoC；不要直接假设合法。
2. `conditional` 行必须在 `ppl_design.md` 的 `risks` 里引用，并在交付报告里记录前置条件是否满足。
3. `broken` 行不要出现在新场景里；如果客户坚持，先解释实测现象并给出替代方案。
4. `unverified` 行可以生成代码，但报告必须写"未上板验证"，并列出验证命令。
5. **平台列不是装饰**：`all` 行的具体数值仍要读当前平台 profile；`ax650` 行在
   AX615/AX637 上只能作为 `unverified` 参考，不能直接照抄。
6. 本表是**唯一事实源**；`SKILL.md`、`input/README.md`、`validate_input.py` 只引用本表，不重复定义。
