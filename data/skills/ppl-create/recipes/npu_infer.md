# recipe: npu_infer

> 平台适用：AX637（AX_ENGINE 直连）；AX650 优先使用 SKEL。

- 客户意图：一路 NPU 智能检测 / 目标检测，但平台没有 SKEL
- 分级：**T3**（新能力组合：IVPS tap + AX_ENGINE + 软件前后处理）
- 状态：**verified**（AX637 实测板，IMX273 640x480@15 tap，2026-12-03）
- 平台：
  - **AX637**：无 SKEL，但有 AX_ENGINE（`platform.mk` 已 `-lax_engine`）→ 用本 recipe；
  - AX615/AX650：优先用 `skel_infer`；确认目标模型与 AX_ENGINE 版本后再评估本 recipe。
- 证据：本地 PoC `media_imx273_tri_out`（未入库，目录已删除；`sdk_hal_add_npu_*` 当时合并在其 `media_thread_base.c`）

## 结论先说

**AX637 的“没有 SKEL”不等于“没有 NPU”。** 只是缺少 SKEL 中间件；`AX_ENGINE` 运行时、
`ax_engine_api.h` 和 `libax_engine.so` 都在，yolov5s 可以直连。代价是预处理、解码、
NMS 都要自己写，并且**必须自己处理帧内存**。

## 前置条件

1. 分析输入必须是**非 link** 的 IVPS `func=user` tap（link 通道的帧由硬件消费）。
2. `nOutFifoDepth >= 1`；线程按目标 fps 限速（I-09/I-10）。
3. 模型路径与输入尺寸固定；模型 IO 必须校验：
   - 1 个输入，`nSize == W*H*3`；
   - 3 个输出（yolov5s），每个 `nSize >= (W/stride)^2 * 3 * 85 * 4`。
4. **帧像素读取不能假设 `u64VirAddr` 有效**。AX637 主 VB 池没有 `AX_POOL_MmapPool`，
   `sdk_hal_ivps_getFrame()` 返回的帧 `u64VirAddr[0..1] = 0`；必须用
   `AX_SYS_Mmap(u64PhyAddr, stride*height)` 映射，处理完 `AX_SYS_Munmap`（PC-637-10）。
5. 目标场景需要真实目标才能验证检测框；空场景只能验证“推理在跑”。

## 拓扑

```text
VIN chn0 -> IVPS grp0
  chn0: main 1440x1080@60 -> VENC link
  chn2: npu  640x480@15   -> func=user tap -> tri_out_npu 线程
```

## 代码增量

| 文件 | 函数 | 锚点 | 改动 |
|---|---|---|---|
| `media_cfg.c` | `media_cfg_ivps_init_paths` | `COM_CFG_PATH_FUNC_USER` | 记录 func=user tap（grp/chn/W/H/fps） |
| `media_cfg.h` | — | `MEDIA_<SCENE>_NPU_*` | 模型路径/输入尺寸/fps/阈值/心跳间隔，登记 unsupported_params |
| `media_thread_base.c` | `sdk_hal_add_npu_create` | `AX_ENGINE_CreateHandle` | 读模型、建 context、校验 3 个输出张量、一次性分配 IO |
| `media_thread_base.c` | `sdk_hal_add_npu_preprocess` | `u64VirAddr` | NV12 letterbox 到 640x640；vir=0 时 `AX_SYS_Mmap`/`Munmap` |
| `media_thread_base.c` | `sdk_hal_add_npu_run` | `AX_ENGINE_RunSync` | 推理 + stride 8/16/32 解码 |
| `media_thread_base.c` | `sdk_hal_add_npu_postprocess` | `qsort proposals` | **在 letterbox 坐标内做 NMS**，再做坐标反变换 |
| `media_thread_base.c` | `media_<scene>_npu_thread` | `new thread` | 取帧→推理→释放；每 N 次打心跳（`objs=0` 也打） |
| `media_flow.c` | `media_flow_setup/teardown` | VENC start / worker stop | 线程启停在 VENC 之后、teardown 最前 |

> 本 checkout 的 `Makefile.dynamic` 没有 `sdk_hal_add_*.c` wildcard（见
> `project.json.build_surface.scene_extra_sources`）。若为 `false`，把实现合并进 6 个固定文件，
> 不要改构建文件。

## 模型 IO 与后处理要点

1. 输入：uint8 HWC，640x640x3；预处理是 **letterbox**（等比缩放 + 居中黑边），不是拉伸。
2. 输出：3 个 float 张量，stride 8/16/32，每个 anchor 85 个值（4 box + 1 obj + 80 cls）。
3. 解码阈值：obj logit 先与 `-ln(1/p - 1)` 比较，再做 sigmoid；类别取 argmax。
4. **NMS 必须在 letterbox 坐标系完成**，再映射回源图；混用两套坐标会让 IoU 面积错误。
5. 坐标反变换：`(x - pad_left) * src_w / resize_w`，最后 clamp 到源图边界。

## 生命周期/线程

- 线程在 IVPS/VENC/sensor 启动之后创建；teardown 先停线程，再 `sdk_hal_add_npu_destroy`。
- `sdk_hal_add_npu_destroy` 释放 IO、`AX_ENGINE_DestroyHandle`，若本模块调用过
  `AX_ENGINE_Init` 再 `AX_ENGINE_Deinit`。
- 一帧一取一放；任何失败路径都要 `sdk_hal_ivps_releaseFrame`，否则 VB 池耗尽。

## 验收

- 启动日志：`npu: yolov5s ready, input 640x640, 3 output(s)`；
- 首帧日志：`npu: frame 640x480 ... vir=0x0/0x0 phy=0x...`（确认走了 mmap 回退）；
- 心跳：`tri_out npu: infer=N objs=0` 持续增长；
- 有目标时：`top=<class>(id) score=... box=[x,y wxh]`，框位置与源图一致；
- 主码流/JPEG 不受影响：VENC `FrmDrop=0`，IVPS `Fail1/Fail2=0`。

## 陷阱

- **PC-637-10**：直接解引用 `u64VirAddr` 会在首帧 SIGSEGV；用板端 gdb 可看到
  `sdk_hal_add_npu_run` 读 Y 平面。
- 压缩帧（FBC）不能用 memcpy/mmap 直接读；tap 必须 `fbc=0`。
- `AX_SYS_Mmap` 的大小按 `stride * height`（UV 为 `stride * h/2`）计算，漏了 header size
  会读到越界。
- 模型缺失时不要让整个媒体流启动失败：记录错误并跳过 NPU 线程。
- 实测性能：IMX273 640x480 输入、yolov5s，约 **6.7fps**（配置 15fps）。瓶颈是 CPU
  预处理 + 解码/NMS；需要更高帧率时先减输入或优化后处理，不要只调大 fps 宏。

## PoC 清单（新平台/新模型先做）

1. 只开 NPU 一条 tap，前台启动并拿退出码：`./flex_vision -p <ini>; echo EXIT=$?`；
2. 确认首帧日志里的 `vir/phy` 与映射回退；
3. 用固定图片或真实目标验证框位置；
4. 通过后再接 JPEG/主码流。

## 参考实现

- 历史 PoC `media_imx273_tri_out/media_thread_base.c`（未入库且已删除；`sdk_hal_add_npu_*`、`sdk_hal_add_npu_class_name` 需在新场景内重新实现）
- `msp/sample/npu/sample_yolov5s`（算法流程与 anchors 来源）
- `data/skills/ppl-create/references/platform-constraints.ax637.md`（PC-637-10）
