# ppl_des.md — 新的 PPL 场景描述（旧版拓扑表）

> 兼容输入。建议优先转成 `input/intent_template.yaml` 或完整的 YAML 需求卡，
> 这样 `validate_input.py` / `compile_plan.py` 才能自动编号和做约束检查。
> 本表仍可用于需要精确控制 grp/chn 的场景。
> 填写方法：把 `<...>` 占位符替换为实际值，整行删除不需要的行。

---

## 1. 基本信息

| 项目 | 内容 |
|------|------|
| PPL 场景名称 | `<n9>` |
| PPL 场景功能 | `<N9 典型 IPC 场景功能说明>` |

## 2. Sensor 配置

> Sensor 配置使用 ini 文件指定的配置（参见 `cfg_template.ini`）。

| 项目 | 配置 |
| Sensor 数量 | `<1 或 2>` |


## 3. 业务拓扑

> 填写说明：
> - **Sensor**：数据来源（sensor0 / sensor1）
> - **通道名**：业务名称（主码流、抓图、NPU、子码流、IVES 等）
> - **Filter 链**：`SCL`（缩放）、`VGP`（OSD 叠加），级联使用 `SCL cascade→`
> - **IVPS Grp/Chn**：目标 IVPS Group 与 Channel ID
> - **Link**：`link`=Link 模式 / `nolink`=Frame 模式
> - **FBC**：`FBC`=帧压缩 / `non-FBC`=不压缩
> - **SwLowMem**：低内存模式行数（`128`，填 `-` 表示不使用）
> - **下游模块**：`VENC0~3`、`JENC`、`NPU`、`IVES`
> - **分辨率/FPS**：`max`=主相机原始分辨率，或具体值 `1280x720@10fps`
> - 整行删除不需要的行

| Sensor | 通道名 | Filter 链 | IVPS Grp/Chn | Link | FBC | SwLowMem | 下游模块 | 分辨率/FPS |
|--------|--------|-----------|-------------|------|-----|----------|---------|-----------|
| `<sensor0>` | `<主码流>` | `<SCL→>` | `<0/0>` | `<link>` | `<FBC>` | `<128>` | `<VENC0>` | `<max@30fps>` |
| `<sensor0>` | `<抓图>` | `<SCL→>` | `<0/0>` | `<link>` | `<FBC>` | `<128>` | `<JENC1>` | `<max@1fps>` |
| `<sensor0>` | `<NPU>` | `<SCL→>` | `<0/1>` | `<nolink>` | `<FBC>` | `<->` | `<NPU>` | `<1280x720@10fps>` |
| `<sensor0>` | `<子码流>` | `<SCL→VGP→>` | `<0/2>` | `<link>` | `<FBC>` | `<->` | `<VENC2>` | `<1280x720@30fps>` |
| `<sensor0>` | `<第二路子码流>` | `<SCL cascade→VGP→>` | `<0/3>` | `<link>` | `<FBC>` | `<->` | `<VENC3>` | `<720x576@30fps>` |
| `<sensor0>` | `<IVES>` | `<SCL cascade→>` | `<0/4>` | `<nolink>` | `<non-FBC>` | `<->` | `<IVES>` | `<256x128@5fps>` |
| `<sensor1>` | `<主码流>` | `<SCL→>` | `<1/0>` | `<link>` | `<FBC>` | `<128>` | `<VENC3>` | `<max@30fps>` |

> **参考拓扑图**（由表格自动推导）：
> ```text
> sensor0 → ai-isp → Grp0GDC ★分发┐
>                               ├─ SCL→chn0(link FBC SwLowMem 128)→VENC0(max@30fps)
>                               ├─ SCL→chn0(link FBC SwLowMem 128)→JENC1(max@1fps)
>                               ├─ SCL→chn1(nolink FBC)→NPU(1280x720@10fps)
>                               ├─ SCL→VGP→chn2(link FBC)→VENC2(1280x720@30fps)
>                               ├─ SCL cascade→VGP→chn3(link FBC)→VENC3(720x576@30fps)
>                               └─ SCL cascade→chn4(nolink non-FBC)→IVES(256x128@5fps)
> sensor1 → ai-isp → Grp1GDC ★分发 → chn0(link FBC SwLowMem 128) → VENC3(max@30fps)
> ```


## 4. 附加功能选项（填写）

- 是否需要 Audio AI 采集与编码 `<是/否>`
- 是否需要 Audio AO 播放 `<是/否>`
- 是否需要 RTSP 推流 `<是/否>`
- 是否需要 NT 调试服务 `<是/否>`
- 是否需要 RGN/OSD 时间戳叠加 `<是/否>`
- 是否需要运行期切换分辨率（CMD switch_res） `<是/否>`
- 是否需要运行期 SDR/HDR 切换（CMD switch_hdr） `<是/否>`
- 是否需要 VIN 旋转（CMD switch_rot） `<是/否>`
- 其他：`<请描述>`

## 5. 特殊功能说明

> 在此描述上述选项未覆盖的特殊需求。

- `<功能名称>`：`<描述>`
