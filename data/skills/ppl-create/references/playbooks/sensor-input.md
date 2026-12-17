# playbook：sensor-input（VIN / stereo / 同步）

## 适用需求

- 增加/裁剪相机路数
- 调整 VIN dev/pipe/chn 映射
- 双目左右眼与深度
- 多相机硬件同步

## 关键事实

- 头文件：`ax_vin_api.h`、`ax_isp_api.h`、`ax_mipi_rx_api.h`
- 现有封装：`sdk_hal_sensor` + `common_sdk_hal`
- 现有 INI 键：`[sensor_top] sensor_num/sync_mode/sync_fps`、`[sensorN] nDevId/nPipeId/...`
- 多相机链路：**OFFLINE dev + MODE0 pipe + USER 传帧**，并跳过 `AX_VIN_SetDevBindMipi`（P-24）
- 多相机需要 1 路 PWM 对 N 路同步；否则拼图 PTS 会超出容差（P-25）

## 改造路径

1. 先确认硬件接线：在 `/proc/ax_proc/vin/statistics` 中逐个 dev 查看 `InFrmCnt`。
2. 用**新生成的场景 ini** 表达相机路数和逐路参数（全部使用已有键）：从
   `cfg_og02c10_{5,6,7,8}cam_2lan.ini` 等模板复制，并调整 `sensor_num`、`[sensorN]` 和同步键。
   不修改现有 ini；不添加解析器不识别的键。ini 无法表达的参数硬编码为 `media_cfg.h` 宏。
3. `media_cfg_sensor_init()`：从 `u8CamCnt` 生成 sensor/VIN 配置。
4. `media_cfg_link_init()`：VIN chn → IVPS grp；pipe 编号必须来自同一个事实来源（P-10）。
5. 多 pipe 场景：检查残留的单 pipe 分支是否会清掉 `bChnEnable`（P-22）。
6. 双目：使用已有的 `[StereoDepth]` 键；`media_stereo.c` 直接取 VIN raw 帧，不经过 IVPS。

## 必须验证

- `tPipeInfo` 的两套索引约定（P-21）。
- VIN chn 数量与 IVPS group 数量一一对应；不要隐式复用。
- 每个 sensor 的 `nDevId`/`nRxDev`/lane 映射不冲突。
- 同步模式下所有从机的 `eMasterSlaveSel=3`。

## 验收信号

- `/proc/ax_proc/vin/statistics`：每个 dev 的 `OutFrmDrop=0`、`OutBufCnt=0`，帧率稳定。
- IVPS group 有输入帧。
- 双目：`processed` 递增，`pts_warn` 接近 0。

## 参考实现

- `src/sdk_hal/sdk_hal_sensor.c`
- `src/media_front_ppl/media_cfg.c` 中的 `media_cfg_sensor_init()`
- `doc/front_ppl_debug_notes.md` 问题 26~28
- `data/ppl/media_front_ppl.md` 6.2 节
