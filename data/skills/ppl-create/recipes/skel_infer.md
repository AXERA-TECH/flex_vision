# recipe: skel_infer

> 平台适用：AX650/AX615 可用；AX637 无 SKEL 库。模型路径由平台宏决定。

- 客户意图：加一路 NPU 智能检测、SKEL、目标检测
- 分级：T1/T2
- 状态：**conditional**（基线有完整实现，但当前 `media_front_ppl` 把它提前关掉了）
- 平台：**AX637 无 SKEL 库，禁止使用本 recipe**（见 `references/platform-constraints.ax637.md`）。
- 证据：
  - `media_cfg.c` 的 `media_cfg_skel_init()` 一开始就设置 `u32ChnCnt = 0` 并 `return`，后面的完整实现不可达
  - `media_cfg.h`：`MEDIA_SKEL_CHN_WIDTH/HEIGHT/FPS`、`MEDIA_SKEL_MODEL_WIDTH/HEIGHT`
  - `APP_SKEL_MODEL_PATH = "/opt/etc/skelModels"`（`com_define.h`）
  - `sdk_hal_skel.h`：`sdk_hal_skel_setup/sendFrame/_destroy/_creat`

## 结论先说

**不是“从零新增”，但也不是“加一路 tap 就完事”。**  
基线里 SKEL 的完整代码还在，只是 `media_cfg_skel_init()` 提前返回空配置。新场景需要：

1. 在 IVPS 加一路非 link 的 SKEL tap；
2. 删除 `media_cfg_skel_init()` 的提前返回，启用后面的 legacy 实现；
3. 配置 model path / 输入尺寸 / fps；
4. 启动 SKEL 取帧线程，处理 `QUEUE_FULL` 背压；
5. `status` 增加 SKEL 计数。

## 前置条件

1. SKEL tap 必须是**非 link** IVPS chn；link 通道的帧拿不到。
2. 非 link tap 的 `nOutFifoDepth >= 1`；线程按 fps 限速（P-13）。
3. SKEL 模型路径必须是叶子目录 `<root>/<W>x<H>/{full|part}`（P-09）。
4. 当前基线默认 model 是 `1024x576`，输入源 `3840x2160@12`；用 OG02C10 时可按需改成 `640x360@10`（需确认模型目录存在）。
5. `AX_SKEL_SendFrame` 返回 `0x80140123 (QUEUE_FULL)` 是正常背压：丢帧 + 限速打印，不要当硬失败（P-12/P-26）。
6. 如果要把检测框画到主码流，RGN handle 必须连续，且目标 IVPS 通道带 VGP（P-04/P-34）。

## 拓扑要求

```text
VIN chn0 -> IVPS grp
   chn0: main 1600x1200@30 -> VENC link
   chn1: skel 640x360@10  -> SKEL frame (non-link)
```

## 代码增量

| 文件 | 函数 | 锚点 | 改动 |
|---|---|---|---|
| `media_cfg.c` | `media_cfg_ivps_init` | `MEIDA_IVPS_CHN_FUNC_SKEL` | 追加非 link SKEL tap，设 `u32Width/Height/DstFps` |
| `media_cfg.c` | `media_cfg_skel_init` | `pSkelArgs->u32ChnCnt = 0;` | **删除提前返回**，启用后面的 legacy 块；`u32ChnCnt=cam_cnt`，每通道 W/H/FPS 用卡里的值（legacy 宏是 3840x2160@12） |
| `media_cfg.c` | `media_cfg_skel_init` | `s32GrpMain = c * 3 + 1` | legacy 按“每相机 3 个 group”算 RGN 目标；本场景是“每相机 1 个 group”，改成 `group=c`、`chn=0`，并同步调整 RGN handle 索引 |
| `media_cfg.c` | `media_cfg_skel_init` | `snprintf(szSkelModelPath...)` | 确认模型目录 `<root>/<W>x<H>/full` 存在；按实际模型改 W/H |
| `media_thread_base.c` | `media_skel_ivps_chn_getFrameStart` | 每通道一个线程 | 取帧 → `sdk_hal_skel_sendFrame`；`QUEUE_FULL` 丢帧 + 限速日志 |
| `media_cfg.c` | `media_cfg_mem_init` | `MEDIA_ADD_POOL` | 追加 SKEL tap 几何的 pool |
| `media_cmd.c` | `media_cmd_printStatus` | SKEL 段 | 输出 SKEL 通道和结果计数 |
| `Makefile` / `Makefile.dynamic` | — | — | **只读**：不改 `SRCS`；新代码写进上面这些固定文件，场景内 L3 补充用 `sdk_hal_add_*.c` |

## 生命周期/线程

- SKEL setup 在 IVPS setup 之后；teardown 先停取帧线程，再 destroy SKEL。
- SKEL 回调里不要做重活；只记录结果/更新 RGN。
- 多个 SKEL 通道可以共用一个 `SKEL_HANDLE`，但每通道独立 sendFrame。

## 验收

- 启动日志：SKEL 通道创建成功，无 `AX_SKEL_Init` 的 `AX_UNEXIST`。
- SKEL 回调计数持续增长；`QUEUE_FULL` 只在限速范围内出现。
- 主码流帧率/分辨率不受影响；`/proc/ax_proc/venc` `DropCnt=0`。
- 如果画框：抓帧能看到框，且框位置与画面一致。

## 陷阱

- P-09：模型路径不是叶子目录会返回 `AX_UNEXIST`。
- P-12/P-26：`QUEUE_FULL` 是正常背压，不要判死。
- P-13：取帧线程必须限速。
- P-04/P-34：RGN handle 连续；OSD 需要 VGP/filter1。
- 当前基线 SKEL 被关掉；只加 tap 不会出结果，必须改 `media_cfg_skel_init`。

## 参考实现

- `src/media_front_ppl/media_cfg.c` `media_cfg_skel_init`（legacy 块）
- `src/media_front_ppl/media_thread_base.c` `media_skel_ivps_chn_getFrameThread`
- `src/sdk_hal/sdk_hal_skel.{h,c}`
- `references/playbooks/npu-infer.md`

## 变体：VIN chn 直接取帧（不过 IVPS）

当 SKEL 的输入可以直接用 VIN sub channel（chn1）、由 SKEL 库内部缩放到模型尺寸时，不需要 IVPS：

```text
VIN pipe(c)/chn0 -> VENC(c)（link）
VIN pipe(c)/chn1 -> GetYuvFrame -> AX_SKEL_SendFrame（frame，非 link）
```

前提与写法：

1. chn1 必须是**非 link** 通道，`u32Depth >= 1`（本工程取 2），压缩模式用 `AX_COMPRESS_MODE_NONE`。
2. `SDK_HAL_SKEL_CHN_CFG_S.u32Width/u32Height` 填 **VIN chn1 的输出尺寸**（源帧），不是模型尺寸；
   模型由 `<APP_SKEL_MODEL_PATH>/<W>x<H>/full` 决定，库内部完成缩放。
3. 取帧/送帧调用序列：
   ```c
   sdk_hal_sensor_get_yuv_frame(hSensor, pipe, AX_VIN_CHN_ID_SUB1, &stImg, 500);
   sdk_hal_skel_sendFrame(hSkel, chn, &stImg.tFrameInfo.stVFrame);
   sdk_hal_sensor_release_yuv_frame(hSensor, pipe, AX_VIN_CHN_ID_SUB1, &stImg);
   ```
4. **线程上下文中必须存 `SENSOR_HANDLE *phSensor = &pstMediaCtx->hSensor`**，循环内判空并解引用。
   线程在 sensor 之前启动（Step 9.1 vs Step 12），存值会一直拿到 NULL（P-41，I-21）。
5. 删掉 IVPS 后，必须清除所有复用函数里对 `pIvpsChnCfg` / `u32IvpsChnCnt` 的**非空前置检查**，
   否则 `media_flow_setup` 直接以 `0x80000002` 失败（P-40，I-22）。

证据：`src/media_8cam_dualchn_skel`（2026-11-20，x.x.x.x，8 路 1600x1200@60，chn1 取帧 60fps）。
