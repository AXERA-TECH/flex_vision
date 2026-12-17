# ppl_des.md — new PPL scenario description

> This document is the `ppl-create` skill input template. After the user finishes filling it in, tell the Agent:
> **"add PPL scenario, scenario description file: <path to this file>"** to automatically complete PPL scenario code generation.
>
> How to fill in: Replace `<...>` placeholders with actual values, delete unnecessary rows entirely.
>
> **Incomplete PIP example:** generation requires a readable compositor/frame-pump reference and a complete §5 input/output plan. The VENC destination and composed output are unspecified; this example cannot be generated/deployed as supplied.

---

## 1. Basic Information

| Item | Content |
|------|------|
| PPL scenario name | `<pip>` |
| PPL scenario function | `<used to build dual-camera picture-in-picture>` |

## 2. Sensor configuration

> Sensor configuration comes from the user-provided INI; supply its actual path and confirm the sensor/mode fields. This example does not provide a `cfg_template.ini`.

| Item         | configuration |
| ------------ | ------------- |
| Sensor count | `<2>`         |

## 3. Business Topology

> Filling Instructions:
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

| Sensor | channel name | Filter chain | IVPS Grp/Chn | Link | FBC | SwLowMem | downstream module | resolution/FPS |
|--------|--------|-----------|-------------|------|-----|----------|---------|-----------|
| `<sensor0>` | `<main stream>` | `<SCL→>` | `<0/0>` | `<nolink>` | `<FBC>` | `<->` | `<->` | `<max@30fps>` |
| `<sensor1>` | `<main stream>` | `<SCL→>` | `<1/0>` | `<nolink>` | `<FBC>` | `<->` | `<->` | `<max@30fps>` |

> **Intended topology — custom implementation required**:
> ```text
> sensor0 → ISP → IVPS Grp0/Chn0 (nolink, FBC) ─┐
>                                            ├→ custom compositor / frame pump → VENC (unspecified)
> sensor1 → ISP → IVPS Grp1/Chn0 (nolink, FBC) ─┘   acquire/compose/release        slot/payload/size/FPS TBD
> ```
>
> `-` on each input row means no standard downstream edge, not an implicit encoder. The custom
> pump must consume both inputs; §5 must specify its implementation, buffer handling and output.


## 4. Additional Feature Options (fill in)

- Need Audio AI capture and encoding `<yes>`
- Need Audio AO playback `<no>`
- Need RTSP streaming `<yes>`
- Need NT debugging service `<no>`
- Need RGN/OSD timestamp overlay `<yes>`
- Need runtime resolution switching (CMD switch_res) `<no>`
- Need runtime SDR/HDR switching (CMD switch_hdr) `<no>`
- Need VIN rotation (CMD switch_rot) `<no>`
- Other: `<please describe>`

## 5. Special Feature Description

> Describe any special requirements not covered by the options above here.

- **Reference implementation (required)**: `<absolute readable path to the compositor/frame-pump reference; validate it within the allowed L2 scope>`
- **Inputs and pump**: one pump thread reads IVPS `(0,0)` and `(1,0)`; specify `<acquisition order, synchronization/timestamp policy, queue/timeouts and scheduling>`.
- **Frame ownership**: `<release every acquired input/output on success, SendFrame failure, timeout and stop; define output-buffer lifetime>`.
- **Composition**: `<layout/crop/scale, pixel format, FBC conversion/compatibility and supported SDK operations from the reference>`.
- **Output (required)**: `<VENC slot 0..3, payload, composed width/height/FPS/format, enabled INI EncodeChn settings, VB sizes/counts and simultaneous lifetimes>`.
- **VENC input**: the pump sends composed frames in user frame-sending mode; specify `<validated SendFrame path, ownership and backpressure behavior>`.
- **VENC output**: a separate stream retrieval/release thread pushes to RTSP; specify `<thread lifecycle and stream release/error handling>`.
- **RGN/OSD**: `<overlay target/filter in the custom composition path, handle lifecycle and reference implementation>`.
- **Setup/teardown**: `<pump/encoder/sensor start ordering, error unwind, stop/join and frame release before VB destruction>`.

Every placeholder above is a required decision for this active PIP path. `none` for the reference,
an unspecified destination or a partial plan blocks code generation; a descriptive diagram is
permitted while the implementation gate remains blocked.
