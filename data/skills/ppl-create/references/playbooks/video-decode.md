# playbook：video-decode（VDEC → IVPS → VENC / VO）

## 适用需求

- 文件/网络码流回放
- 解码后重新编码或显示
- 把解码通道作为第二路输入源

## 关键事实

- 头文件：`ax_vdec_api.h`
- 现有封装：**无**（`src/sdk_hal` 中没有 vdec）
- 参考 sample：
  - `msp/sample/vdec_ivps_venc/`（解码→处理→编码）
  - `msp/sample/vdec_ivps_vo/`（解码→处理→显示）
  - `msp/sample/video_convert/`（解码/转换）
- 结论：需要 `media_<name>/hal_add_vdec.{c,h}`（T2）

## 改造路径

1. 先读参考 sample，并记录：
   - 码流来源（file/memory/callback）；
   - `AX_VDEC_CreateGrp → SetChnAttr → StartRecvStream` 的调用顺序；
   - 输出帧是送到 IVPS link，还是在用户态取帧。
2. `hal_add_vdec` 提供：`setup / sendStream / getFrame / releaseFrame / teardown`。
3. `media_cfg_*`：增加 VDEC 配置和输出几何；若接到 IVPS，则分配对应的 VB 池。
4. `media_flow`：VDEC 在 IVPS 之前创建；teardown 顺序相反。
5. 构建：`Makefile` / `Makefile.dynamic` 只读；VDEC 代码写进 6 个固定文件。`CLIB` 当前**没有** `-lax_vdec`，
   该需求按 `layer-rules.md` 的受控回灌申请，不能自己改构建文件。

## 必须验证

- 解码输出格式（NV12/NV21）与下游 IVPS/VENC 的格式一致。
- 帧来自池块还是用户内存；归还路径必须明确（谁分配谁归还）。
- 码流输入线程必须限速，不能忙等（P-13）。
- 若与实时 VIN 链路共存，确认资源编号和 VB 池不冲突。

## 验收信号

- 日志：VDEC group 创建成功，且首帧解码成功。
- `/proc/ax_proc/vdec` 状态正常。
- 下游 `/proc/ax_proc/venc` 或 VO 有图像。
- 退出时没有未归还的块，也没有 `ERROR`。

## 参考实现

- `msp/sample/vdec_ivps_venc/sample_vdec_ivps_venc.c`
- `msp/sample/vdec_ivps_vo/sample_vdec_ivps_vo.c`
- `msp/sample/video_convert/ppl.c`
