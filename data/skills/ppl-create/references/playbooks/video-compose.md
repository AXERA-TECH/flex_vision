# playbook：video-compose（拼图 / AVS / VO）

## 适用需求

- 把多路视频合成到一块画布（拼图）
- 多相机拼接（AVS）
- 本地显示（VO / HDMI）

## 关键事实

| 能力 | 现有封装 | 参考 sample | 结论 |
|---|---|---|---|
| 拼图合成 | `sdk_hal_multigridedisp` | `msp/sample/multi_cam_uvc/` | 直接复用（T1） |
| AVS 拼接 | **未封装** | `msp/sample/avs/`、`avs_multi/` | 需要 `hal_add_avs`（T2） |
| VO 显示 | **未封装** | `msp/sample/vo/`、`vin_vo/`、`vdec_ivps_vo/` | 需要 `hal_add_vo`（T2） |

## 拼图（现有能力）

1. `media_cfg_griddisp_init()`：按实际拼图块数计算画布（P-18）。
2. 每路输入都是**非 link** 的 IVPS tap；由 `media_griddisp_thread` 取帧。
3. 合成后由 `sdk_hal_venc_sendFrame` 送给 UNLINK VENC。
4. 用 `Y=0, U=V=128` 初始化画布（P-17）；送编码器前设置 PTS（P-15）；线程必须限速（P-13）。

## AVS（hal_add）

1. 先读 `msp/sample/avs/avs_sample.c`，重点关注：
   - `PoolInit()`：除公共池外，sample 还使用了**输入帧 user 池**；
   - `AX_AVS_CreateGrp → SetChnAttr → EnableChn → StartGrp`；
   - mesh/mask 文件必须与输入分辨率的标定一致。
2. `hal_add_avs.{c,h}`：不透明句柄 + `setup/sendFrame/getFrame/releaseFrame/teardown`。
3. 资源归属：AVS 输入帧池、输出池和 grp 通道号均归 hal_add 所有，并写入契约。
4. 已知阻塞项：`AX_AVS_StartGrp` 返回 `0x80160229`，尚未解决（P-28）。若能复现，先标记 `blocked`，
   不要产出半成品；按重大任务报告的排障顺序，对比 sample 的 user 池。

## VO（hal_add）

1. 先读 `msp/sample/vo/sample_vo.c` 和 `vin_vo/`。
2. 确认输入来自 VIN、IVPS link 还是 VDEC；VO 的时序和分辨率配置见 sample。
3. 显示链路通常不经过 VENC；`media_flow` 的 setup 顺序必须把 VO 放在输入源之后。
4. 板端验收必须截图或读取 VO 状态；不要仅凭日志判断。

## 验收信号

- 拼图：`/proc/ax_proc/venc` 持续编码；抓帧没有绿边（P-18）。
- AVS：`CreateGrp/StartGrp` 成功；输出码流可拉；标定匹配。
- VO：屏幕有图像；`/proc/ax_proc/vo` 状态正常。

## 参考实现

- `src/sdk_hal/sdk_hal_multigridedisp.{h,c}`
- `src/media_front_ppl/media_thread_base.c` 中的 `media_griddisp_thread`
- `doc/major_task_execution_report.md`（拼图/AVS 现场记录）
