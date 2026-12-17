# ppl_des.md — new PPL scenario description

> This document is the `ppl-create` skill input template. After the user finishes filling it in, tell the Agent:
> **"add PPL scenario, scenario description file: <path to this file>"** to automatically complete PPL scenario code generation.
>
> How to fill in: Replace `<...>` placeholders with actual values, delete unnecessary rows entirely.

---

## 1. Basic Information

| Item                  | Content                                          |
| --------------------- | ------------------------------------------------ |
| PPL scenario name     | `<n9>`                                         |
| PPL scenario function | `<used for typical IPC N9 scenario functions>` |

## 2. Sensor configuration

> Sensor configuration comes from the user-provided INI; supply its actual path and confirm the sensor/mode fields. This example does not provide a `cfg_template.ini`.

| Item | configuration |
| --- | --- |
| Sensor count | `<1>` |

## 3. Business Topology

> Filling Instructions:
>
> - **Sensor**: data source (sensor0 / sensor1)
> - **channel name**: business name (main stream, snapshot, NPU, sub stream, IVES, etc.)
> - **Filter chain**: `SCL` (scaling), `VGP` (OSD overlay), use for cascade `SCL cascade→`
> - **IVPS Grp/Chn**: target IVPS Group and Channel ID
> - **Link**: `link`=Link mode / `nolink`=Frame mode
> - **FBC**: `FBC`=frame compression / `non-FBC`=not compressed
> - **SwLowMem**: low-memory mode line count (`128`, fill with `-`)
> - **downstream module**: explicit `VENC0..3` / `JENC0..3` destination slot, `NPU`, `IVES`; `-` means no standard downstream edge and requires an explicit no-output or validated frame-consumer plan in §5
> - **resolution/FPS**: `max`=main camera original resolution, or a specific value `1280x720@10fps`
> - Delete unnecessary rows entirely

| Sensor        | channel name      | Filter chain             | IVPS Grp/Chn | Link         | FBC           | SwLowMem  | downstream module | resolution/FPS       |
| ------------- | ----------------- | ------------------------ | ------------ | ------------ | ------------- | --------- | ----------------- | -------------------- |
| `<sensor0>` | `<main stream>` | `<SCL→>`              | `<0/0>`    | `<link>`   | `<FBC>`     | `<128>` | `<VENC0>`       | `<max@30fps>`      |
| `<sensor0>` | `<snapshot>`    | `<SCL→>`              | `<0/0>`    | `<link>`   | `<FBC>`     | `<128>` | `<JENC1>`       | `<max@1fps>`       |
| `<sensor0>` | `<NPU>`         | `<SCL→>`              | `<0/1>`    | `<nolink>` | `<FBC>`     | `<->`   | `<NPU>`         | `<1280x720@10fps>` |
| `<sensor0>` | `<sub stream>`  | `<SCL→VGP→>`         | `<0/2>`    | `<link>`   | `<FBC>`     | `<->`   | `<VENC2>`       | `<1280x720@30fps>` |
| `<sensor0>` | `<sub stream2>` | `<SCL cascade→VGP→>` | `<0/3>`    | `<link>`   | `<FBC>`     | `<->`   | `<VENC3>`       | `<720x576@30fps>`  |
| `<sensor0>` | `<IVES>`        | `<SCL cascade→>`      | `<0/4>`    | `<nolink>` | `<non-FBC>` | `<->`   | `<IVES>`        | `<256x128@5fps>`   |

> **Reference topology diagram** (automatically derived from the table):
>
> ```text
> sensor0 → ai-isp → Grp0GDC ★distribution┐
>                               ├─ SCL→chn0(link FBC SwLowMem 128)→VENC0(max@30fps)
>                               ├─ SCL→chn0(link FBC SwLowMem 128)→JENC1(max@1fps)
>                               ├─ SCL→chn1(nolink FBC)→NPU(1280x720@10fps)
>                               ├─ SCL→VGP→chn2(link FBC)→VENC2(1280x720@30fps)
>                               ├─ SCL cascade→VGP→chn3(link FBC)→VENC3(720x576@30fps)
>                               └─ SCL cascade→chn4(nolink non-FBC)→IVES(256x128@5fps)
> ```

## 4. Additional Feature Options (fill in)

- Need Audio AI capture and encoding `<yes>`
- Need Audio AO playback `<yes>`
- Need RTSP streaming `<yes>`
- Need NT debugging service `<yes>`
- Need RGN/OSD timestamp overlay `<yes>`
- Need runtime resolution switching (CMD switch_res) `<yes>`
- Need runtime SDR/HDR switching (CMD switch_hdr) `<yes>`
- Need VIN rotation (CMD switch_rot) `<yes>`
- Other: `<please describe>`

Runtime `switch_res` / `switch_rot` may remain globally enabled for verified independent outputs.
Operations affecting the shared `(0,0)` VENC0/JENC1 tuple must be rejected before any thread or
channel is stopped until transactional fan-out reconfiguration is validated; check every affected
tuple for group-wide operations. Do not disable verified independent switches globally.

## 5. Special Feature Description

- Shared `(Grp0, Chn0)` physical output: **30fps**. Every physical record for this tuple uses 30fps.
  VENC0 edge target: **30fps**; JENC1 edge target: **1fps**. The row FPS values are downstream targets.
  Supply a validated target-SDK encoder/consumer limiting path before claiming actual JPEG 1fps;
  that rate was not independently validated in the original fan-out bring-up. Do not use a
  nonexistent Link FPS attribute or overwrite the shared physical output with the JPEG target.

> Describe any special requirements not covered by the options above here.

- `<feature name>`: `<description>`
