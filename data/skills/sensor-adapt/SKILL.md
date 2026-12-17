---
name: sensor-adapt
description: The complete adaptation workflow for replacing or adding Sensor models on the AX615/AX650/AX637 platforms flex_vision — locate and build the Sensor Driver, find the Tuning Bin and aiisp_model, parse the Sensor Settings enums to obtain sdrSettingIndex/hdrSettingIndex, generate cfg_<sensor>_xxx.ini configuration files with the SDR/HDR x AI-ISP tuning-bin matrix, check implicit/explicit code adaptation, output the ai_adapt_<sensor>.md report, and generate artifacts plus an install.sh one-click install script under this skill's out/<sensor>/. Use this skill whenever the user mentions "change sensor type", "add sensor adaptation", or "switch sensor model" and provides a sensor model and board model (such as ax650 emmc), even if they did not explicitly say "do sensor adaptation"; it also applies to any task involving msp/component/isp_proton/sensor, tuning bin selection, cfg_template.ini, data/sensor/, the out/ output directory of sensor-adapt, or sensor-related tasks in media_cfg.c / com_cfg_parse.c / sdk_hal_sensor.c. Always resolve the target platform first and follow data/skills/platforms/<chip>/rules.md; never apply another platform's sensor path layout or INI convention.
---

# Sensor Adaptation (AX615 / AX650 / AX637 / flex_vision)

Replace or add Sensor models in the flex_vision project, producing deployable INI configuration, driver .so, tuning bin, ai-isp model and an adaptation report. The goal is to let the AI complete the whole adaptation using fixed, reproducible steps, without blocking later steps when resources are missing, and to honestly mark such cases.

**Platform first:** the driver/tuning/model directory layout and the INI encode convention differ per chip.
Determine `ax615` / `ax650` / `ax637` at startup (Step 0 Input 0), then read
`data/skills/platforms/<platform>/rules.md` and use its `sensor` section. The AX650 paths in this
document are the reference implementation; AX615 uses `sensor/driver/<vendor>_<model>/` +
`sensor/tuning_param/<vendor>_<model>/`, and AX637 uses `sensor/<model>/` + `params_file/m57h/`.

## Triggers and Inputs

User requests look like:

```text
Change sensor type, board model: <board_model>
```

- The user may optionally provide `<sensor_model>` (such as `os08a20`, `os04a10`, `imx678`), or omit it — when omitted it is collected interactively in Step 0.
- The user may omit lane count, SDR/HDR, resolution and other details — infer them from driver enums and the old INI; when they cannot be inferred, list them under "unconfirmed items" in the report.

After the skill is triggered, **first complete "Step 0: Interactive Input"** (platform root directory → board build model → camera count → sensor model for each camera), then execute Steps 1-7.

## Path Location (verify at runtime)

Relative paths in this document will shift across different checkouts, so **do not copy them verbatim**. Locate paths based on the platform root directory provided by the user in "Step 0: Interactive Input":

1. `<platform_root>` = the platform root directory entered by the user (e.g. `<sdk_root>`).
2. `<msp_root>` = `<platform_root>/msp/`; first verify that `<msp_root>/component/isp_proton/sensor/ov_os08a20/` exists.
3. `<flex_vision>` = `<msp_root>/sample/flex_vision/` (there may be multiple copies; use the most recently modified one or the one the user is currently in).
4. The remaining paths are derived from these two:

| Purpose | AX650 reference path |
|------|------|
| Sensor Driver source | `<msp_root>/component/isp_proton/sensor/<vendor>_<model>/` (no extra `driver/` level) |
| Tuning Bin source | `<msp_root>/component/isp_proton/sensor/<vendor>_<model>/params_file/ax650/custom/*.bin` |
| ai-isp model source | `<msp_root>/component/isp_proton/sensor/<vendor>_<model>/aiisp_model/{sdr,hdr}/*.axmodel` |
| Built sensor driver | `<msp_root>/out/lib/libsns_<model>.so` |
| Built tuning bin | `<msp_root>/out/etc/<model>_*.bin` |
| Built ai-isp model | `<msp_root>/out/etc/models/aiisp/*.axmodel` |
| INI template | `<skill_dir>/input/cfg_template.ini` |
| Reference INI (wiring) | `<msp_root>/out/etc/<model>_*_entry_*.ini` (SDK preinstalled, e.g. `os08a20_double_sdr_online_entry_AX650A_Demo.ini`) |
| Existing flex_vision INI | `<flex_vision>/data/ini/<platform>/cfg_<model>*.ini` |
| Artifact output directory | `<skill_dir>/out/<sensor>/` (see "Output Directory and Install Script" below) |
| Code check target | `<flex_vision>/src/media_front_ppl/media_cfg.c`, `<flex_vision>/src/common/com_cfg_parse.c`, `<flex_vision>/src/sdk_hal/sdk_hal_sensor.c` |

Before proceeding, use `ls`/`find` to confirm these directories exist; if not, use `find / -maxdepth 8 -type d -path '*isp_proton/sensor/ov_os08a20'` and the like to locate them — do not assume.

> **Other platforms:** the table above is the AX650 layout. For AX615/AX637 read
> `data/skills/platforms/<platform>/profile.json` → `sensor` (`driver_root`, `driver_layout`,
> `tuning_root`, `aiisp_model_dir`, `model_suffix`, `ini_encode_convention`) and
> `rules.md` §4. Do not copy AX650 paths into an AX615/AX637 workspace:
> - AX615: `sensor/driver/<vendor>_<model>/` + `sensor/tuning_param/<vendor>_<model>/`, legacy `[EncodeChn0..3]`;
> - AX637: `sensor/<model>/` + `params_file/m57h/`, data-driven `[pathN]`.

## Output Directory and Install Script

**All artifacts are output under the `out/` subdirectory of this skill**, organized by sensor model, and a one-click install script is generated.

- `<skill_dir>` = the directory where this skill lives (i.e. the parent directory of SKILL.md). At runtime derive it from the absolute path of SKILL.md: `<skill_dir> = dirname(SKILL.md)`, artifact directory = `<skill_dir>/out/`.
- **Subdirectory naming**: single camera uses the sensor model (e.g. `os08a20`); dual camera uses `<main camera>_<secondary camera>` (e.g. `os08a20_os04a10`).
- Before each adaptation, run `mkdir -p <skill_dir>/out/<sensor>/`.

All artifacts are placed inside the subdirectory:

```text
out/<sensor>/
├── cfg_<sensor>_*.ini          # INI configuration (dual camera: a single file containing sensor0/sensor1)
├── libsns_<sensor0>.so         # sensor driver (dual camera: two .so for main/secondary camera)
├── *_sdr_*.bin  *_hdr_*.bin    # SDR / HDR tuning bin (AX650/AX615 only; AX637 has none)
├── *_AX650.axmodel             # ai-isp model (optional; not every sensor has one)
├── ai_adapt_<sensor>.md        # adaptation report
└── install.sh                  # one-click install script (executable)
```

**After adaptation completes, `install.sh` must be generated**, with the content fixed to the following template (using relative file names; the script runs inside the sensor subdirectory):

```bash
#!/bin/sh
# One-click install: ini + (optional) tuning bin -> /opt/etc, sensor so -> /opt/lib,
# (optional) ai-isp model -> /opt/etc/models/aiisp. AX637 has no *.bin/*.axmodel.
set -e
echo ">>> copy INI to /opt/etc/"
cp -f *.ini /opt/etc/
for f in *.bin; do [ -e "$f" ] || continue; cp -f "$f" /opt/etc/; done
echo ">>> copy sensor driver to /opt/lib/"
cp -f libsns_*.so /opt/lib/
if ls *.axmodel >/dev/null 2>&1; then
    echo ">>> copy ai-isp model to /opt/etc/models/aiisp/"
    mkdir -p /opt/etc/models/aiisp
    cp -f *.axmodel /opt/etc/models/aiisp/
fi
echo ">>> install complete"
```

After generating it, run `chmod +x install.sh`. **Usage**: copy the entire `out/<sensor>/` folder to any directory on the device, then `cd <sensor> && sh install.sh` for one-click deployment.

## Step 0: Interactive Input (at startup)

After the skill is triggered, **issue 5 groups of input requests to the user in turn, and only execute Steps 1-7 after all of them complete**.

### Input 0: Target platform (required)

`ax615` / `ax650` / `ax637`. Resolution order: the user's explicit answer > `FV_PLATFORM` > ask once
(do not infer from the board IP, do not default to AX650). Then load the profile:

```bash
python3 <flex_vision>/data/skills/platforms/resolve.py --platform <p> --export
cat <flex_vision>/data/skills/platforms/<p>/rules.md     # §4 Sensor
```

Record `<PLATFORM>` and use it for the sensor path layout, tuning/model suffix and INI convention in
Steps 1-5. `<PROJECT>` from Input 2 must belong to this platform.

### Input 1: Local platform root directory (required)

Prompt the user to enter the platform root directory `<platform_root>` (e.g. `<sdk_root>`). After receiving it:

1. Verify that `<platform_root>/msp/component/isp_proton/sensor/` exists;
2. If it does not exist, ask the user to confirm the actual path (do not guess), and continue only after obtaining a valid path;
3. From this determine `<msp_root> = <platform_root>/msp/`, `<flex_vision> = <msp_root>/sample/flex_vision/`.

### Input 2: Board build model (PROJECT, required)

Run `make plist` under the sensor directory to get the list of buildable boards:

```bash
cd <msp_root>/component/isp_proton/sensor && make plist
```

The output lists the SDK's build keys (AX650 example below); pick a key that belongs to `<PLATFORM>`:

```text
 -------project list------
  p=AX650_emmc
  p=AX650_nand
  p=AX650_nor
  p=AX650_slave
  p=AX650_master
  ...
```

Present all `p=<PROJECT>` options to the user and ask them to specify one (e.g. `AX650_emmc`); record it as `<PROJECT>` for use in the Step 1 build.

> **AX637:** `make plist` lists platform keys, but the build variable is **`PLAT=`**, not `p=`.
> Use the profile's `build.project_keys` (`data/skills/platforms/ax637/profile.json`, currently
> `ax637_demo_only_emmc`) or the `make plist` output.

### Input 3: Camera count (required)

Prompt the user to enter the camera count:

```text
Please select camera count: 1 / 2 / 3 / 4
```

Record it as `<cam_count>`. Steps 1-7 then run in single / dual / triple / quad camera mode:
- **Single camera (1)**: `sensor_num=1`, only generate the `[sensor0]` configuration.
- **Dual camera (2)**: `sensor_num=2`, generate `[sensor0]` `[sensor1]`, and make sure `nRxDev/nDevId/nPipeId/nDevNode` do not conflict.
- **Triple / quad camera**: `sensor_num=3/4`, generate the matching sections, likewise making sure hardware resources do not conflict.

### Input 4: Sensor model one by one (required, repeat `<cam_count>` times)

After receiving the camera count, **list all available sensor driver directories under `<msp_root>/component/isp_proton/sensor/`** as references for the user's selection:

```bash
ls -1d <msp_root>/component/isp_proton/sensor/*/
```

AX650 naming is `<vendor>_<model>`: `ov_os08a20`, `ov_os04a10`, `sony_imx678`, `smartsens_sc450ai`, `smartsens_sc850sl`, `gc_gc05a2`, etc. For AX615/AX637 use the `driver_layout` / `model_suffix` from the profile.

Then **prompt the user for each camera in order**:

```text
Please enter the sensor model for camera <N> (entering the model part is enough, e.g. os08a20, os04a10, imx678):
```

After collecting all sensor models, summarize and confirm:

```text
Confirmed configuration:
  - Platform directory: <platform_root>
  - Build model: <PROJECT>
  - Camera count: <cam_count>
  - Sensor 0: <sensor0_model>
  - Sensor 1: <sensor1_model> (if any)

Confirmed? Starting Steps 1-7...
```

> For single camera `<sensor>` = `<sensor0_model>`; dual camera `<sensor>` = `<sensor0_model>_<sensor1_model>`.

## Workflow

Execute 7 steps in order. Every step follows the principle of "missing resources do not block, mark status": if not found, skip, record, and continue.

### Step 1: Locate Sensor Driver and Build

1. Under `<msp_root>/component/isp_proton/sensor/`, use fuzzy matching to find the driver directory:
   ```bash
   find <msp_root>/component/isp_proton/sensor/ -maxdepth 1 -type d -iname "*<sensor>*"
   ```
   Directory naming is `<vendor>_<model>` on AX650/AX615, e.g. `os08a20` → `ov_os08a20`; `imx678` → `sony_imx678`. **AX637 uses `<model>` directly** (e.g. `imx273`). Record it as `<driver_dir>`.

2. **Enter the specific sensor driver directory to build**, instead of the top-level full build (to avoid unrelated sensor build errors blocking the current adaptation):
   ```bash
   cd <msp_root>/component/isp_proton/sensor/<driver_dir>
   make -f Makefile.dynamic p=<PROJECT> clean
   make -f Makefile.dynamic p=<PROJECT>
   ```
   - `make -f Makefile.dynamic` builds `libsns_<model>.so` into `<msp_root>/out/lib/`, copies `params_file/ax650/custom/*.bin` into `<msp_root>/out/etc/`, and `aiisp_model/{sdr,hdr}/*.axmodel` into `<msp_root>/out/etc/models/aiisp/`.
   - **AX637 / M57**: the SDK build entry is `build/scripts/config.mk`, so use `PLAT=` instead of `p=`:
     ```bash
     cd <msp_root>/component/isp_proton/sensor/<driver_dir>
     make -f Makefile.dynamic PLAT=ax637_demo_only_emmc clean
     make -f Makefile.dynamic PLAT=ax637_demo_only_emmc
     ```
     The output is `msp/out/lib/libsns_<model>.so`; `params_file/m57h/*.h` are compiled into the
     `.so`, so there is normally **no** `out/etc/*.bin`. Headers go to `msp/out/include`.
     To build one sensor through the top sensor Makefile: `cd <msp_root>/component/isp_proton/sensor && make PLAT=ax637_demo_only_emmc <driver_dir>`. 
   - **Dual camera different models**: enter the two driver directories one after the other, running `clean` + `make` in each.

3. After building, copy the artifacts to the artifact directory:
   ```bash
   cp <msp_root>/out/lib/libsns_<model>.so <skill_dir>/out/<sensor>/
   cp <msp_root>/out/etc/<model>_*_sdr*.bin <skill_dir>/out/<sensor>/
   cp <msp_root>/out/etc/<model>_*_hdr*.bin <skill_dir>/out/<sensor>/
   cp <msp_root>/out/etc/models/aiisp/<SENSOR>_*.axmodel <skill_dir>/out/<sensor>/
   ```
   - **AX637**: copy only `libsns_<model>.so`; there are no `.bin` artifacts. If the report needs
     the source settings, also copy `<driver_dir>/params_file/m57h/*.h` as references (not deployed).

4. **Driver not found**: do not build, skip, mark ❌ "Sensor driver not found, requires manual authoring by the user" in the report, and continue with later steps.

> **Must rebuild** — do not reuse an existing same-name `.so` under `out/` — existing files may be left over from historically adapting other sensor models.

### Step 2: Locate Tuning Bin (SDR/HDR x AI-ISP matrix)

> **AX637 / M57: skip this step — there is no tuning bin.** The register settings under
> `params_file/m57h/*.h` are compiled into `libsns_<model>.so`. Write
> `sdrSensorTuningBinName = null.bin` and `hdrSensorTuningBinName = null.bin` in the INI,
> keep `bAiIspEnable = 0`, and record "tuning bin: not applicable (settings compiled in)" in the report.

Search by priority:
1. `<msp_root>/out/etc/<model>*.bin` (already-built artifact)
2. `<driver_dir>/params_file/ax650/custom/<model>*.bin` (source default bin)

**AX650 bins are named `<model>_<sdr|hdr>_<pipeline>.bin`, and the pipeline token decides whether AI-ISP is used.** You must pick a bin for **each of the four combinations** and record the full matrix (it goes into the INI comments in Step 5):

| mode | `bAiIspEnable` | bin selection (priority order) | fallback |
|------|:---:|------|------|
| SDR | 0 | `<model>_sdr_10bit.bin`, `<model>_sdr_t2dnr.bin`, `<model>_sdr_t3dnr.bin` (traditional, no `ai*`) | `null.bin` (driver default params) |
| SDR | 1 | `<model>_sdr_ai3d_t2dnr.bin`, `<model>_sdr_ai2dnr.bin`, `<model>_sdr_ai3d-t2d_to_t3dnr_*.bin` | `null.bin` — but then AI-ISP stays OFF, mark ⚠️ |
| HDR 2x | 0 | `<model>_hdr_2x_t3dnr.bin` | `null.bin` (driver defaults), mark ⚠️ |
| HDR 2x | 1 | `<model>_hdr_2x_ainr.bin`, `<model>_hdr_2x_aice_to_ainr_*.bin` | `null.bin` — AI-ISP stays OFF, mark ⚠️ |

Rules:
- The bin **must match the sensor model, resolution, raw bit depth and SDR/HDR mode**; a mismatched bin still streams but produces wrong IQ or fails to load the AINR model.
- `null.bin` is a sentinel: `com_cfg_parse.c` skips path joining and existence checks, and `common_isp.c` skips `AX_ISP_LoadBinParams`, so the driver's `get_isp_default_params()` defaults are used.
- A bin that contains an AINR model path is useless unless the referenced `.axmodel` files exist under `/opt/etc/models/aiisp/` on the board (the bin stores absolute paths).
- Verifying AI-ISP really runs: on the board `/proc/ax_proc/vin/attr` → PIPE SCENE must show `AiWorkMode=SDR_NR|HDR_NR` and `LceMaskSource=AINR`; with AI-ISP off it shows `AiWorkMode=OFF` / `LceMaskSource=3DNR`.

Copy the whole candidate set to `<skill_dir>/out/<sensor>/` (the report lists which one is active).

### Step 3: Locate aiisp_model

> **AX637:** not every sensor ships an `aiisp_model/` directory (IMX273 currently has none).
> A missing directory is normal: force `bAiIspEnable = 0`, write `null.bin`, and record it as
> "AI-ISP not available on this sensor", not as a failure.

```bash
find <driver_dir>/aiisp_model/ -name "*.axmodel"
```
- **Copy all**: copy every `.axmodel` found to `<skill_dir>/out/<sensor>/`, without filtering.
- Not found → AI-ISP is unavailable for that sensor; force `bAiIspEnable = 0` in the INI and mark ⚠️ "aiisp_model not found, AI-ISP unavailable, contact the tuning team".

### Step 4: Parse Sensor Settings Enums and Determine settingIndex

Read the `typedef enum` in `<driver_dir>/<model>_settings.h` and do three things: ① extract the INI parameters of each enum item; ② list the settingIndex values for all 2-lane/4-lane × SDR/HDR combinations; ③ auto-match the settingIndex for the current target configuration.

**Core rule — `settingIndex = 0` means "driver auto-match"** (the driver picks by `nWidth/nHeight/eRawType/eSnsMode`), not enum index 0. `nSettingIndex > 0` overrides it. **Prefer an explicit index**; fill 0 only when no match can be found.

> **AX637 / M57:** the enum is named `<MODEL>_SETTING_SEL_E` (e.g. `IMX273_SETTING_SEL_E`) in
> `<driver_dir>/<model>_settings.h`. The enum value is the INI `sdrSettingIndex`. Example IMX273:
> index 3 = `e_IMX273_2lane_1440x1080_10bit_gray_60fps_lvds_8lane`, used by
> `data/ini/ax637/cfg_imx273_8lan_path.ini`. The `2lane` token is the sensor's internal LVDS naming;
> the `_8lane` suffix is the variant actually wired on the board. There is no HDR tier in the
> current IMX273 enum, so keep `eSnsMode=1` and `hdrSettingIndex=sdrSettingIndex`.

#### 4.1 Extract parameters from enums

Parse INI parameters from enum names: `<W>x<H>` → `nWidth/nHeight`, `<N>LANE` → `eLaneNum`, `<N>M_<rate>Mbps` → `eSnsClkRate/sdrDataRate/hdrDataRate`, `<N>bit` → `eRawType`, `RGGB/...` → `eBayerPattern`.

> **AX637 IMX273 naming trap:** the enum entries start with `2lane` even for the 8-lane variant
> (`e_IMX273_2lane_1440x1080_10bit_gray_60fps_lvds_8lane`). Trust the `_8lane` suffix and the
> board wiring; do not set `eLaneNum=2` from the leading token. Index 3 is the verified 8-lane
> 1440x1080@60 setting.

> **AX650 enum order is not sorted by mode.** Always read the enum body, never assume. Example (os08a20): index 0/1 are Linear 25/30fps, 2/3 are HDR 25/30fps, **4 is Linear 50fps** — so `hdrSettingIndex = 4` selects a linear register table and breaks HDR.

#### 4.2 List the lane × mode combination → settingIndex mapping

Iterate over each enum item, group by **lane count (2/4) × mode (SDR/HDR)**, and work out the settingIndex value list for each combination.

#### 4.3 Auto-match sdrSettingIndex / hdrSettingIndex

Based on `eLaneNum` (2 or 4) and `eSnsMode` (1=SDR, 2=HDR) in the INI:
- **Exact match to a single entry** → use that index;
- **Multiple matches** → prefer **30fps**; then match precisely by `nWidth/nHeight/sdrDataRate/hdrDataRate`;
- **No match** → fill `0` and mark ⚠️ "no matching settingIndex found, filled 0 to let the driver auto-match".

#### 4.4 Write the complete mapping in INI comments

When generating the INI, **the complete mapping table from 4.2 must be written in the comments after `sdrSettingIndex` and `hdrSettingIndex`**:

```ini
sdrSettingIndex = 1  ; SDR register group index. Parsed from _settings.h enum:
                     ;   2-lane SDR: idx=? (WxH 24M 1440Mbps 30fps)
                     ;   4-lane SDR: idx=1 (3840x2160 24M 1440Mbps 30fps)
                     ;   current eLaneNum=4 eSnsMode=1(SDR) -> idx=1
hdrSettingIndex = 3  ; HDR register group index. Parsed from _settings.h enum:
                     ;   2-lane HDR: idx=? (WxH 24M 1280Mbps 30fps)
                     ;   4-lane HDR: idx=3 (3840x2160 24M 1280Mbps 30fps)
                     ;   current eLaneNum=4 eSnsMode=2(HDR) -> idx=3
```

#### 4.5 Frame rate, settingIndex and sdrDataRate form one triple (60fps)

- `sync_fps` only expresses the requested frame rate; the **register set** is chosen by
  `sdrSettingIndex`, and the MIPI receive rate by `sdrDataRate`. All three must describe
  the same operating point.
- Read the matrix and the project's verified rates before writing the ini:

  ```bash
  python3 <skill_dir>/scripts/fps_matrix.py --driver <msp>/component/isp_proton/sensor/<vendor>_<model> --fps 60
  # without --fps it prints every entry; it also lists sdrDataRate values already
  # verified in <flex_vision>/data/ini for the same sensor
  ```

- OG02C10 measured on x.x.x.x (2026-11-22): **30fps = `sdrSettingIndex=6` /
  `sdrDataRate=1499`, 60fps = `sdrSettingIndex=10` / `sdrDataRate=799`**. Keeping the
  30fps rate with `sync_fps=60` looks like success (camera open, no error) but VIN
  produces only 0-1 frames.
- 60fps also needs the board's `libsns_<model>.so` to contain the 60fps tables. The
  stock image library may not (old build 4343984B); replace it with the locally built
  one and compare md5 with `msp/out/lib`.
- Record in `ai_adapt_<sensor>.md` "unconfirmed items": whether 60fps was verified, the
  index/rate pair used, and the board library build.

### Step 5: Generate INI Configuration Files

**Choose the template by platform:**

| Platform | Template | Structure |
|---|---|---|
| AX650 / AX615 | `<skill_dir>/input/cfg_template.ini` | `[path]` + `[sensor_top]` + `[sensorN]` + `[Encode]`/`[EncodeChnN]` |
| AX637 / M57 | `<skill_dir>/input/cfg_template.ax637.ini` | `[path]` + `[sensor_top]` + `[sensorN]` + `[pathN]` |

Based on the selected template, fill fields by **data source priority**:

| Priority | Source | Applicable fields |
|--------|------|---------|
| 1 | **5.1 default-value rules** | `eLaneNum` / `eSnsMode` / `bAiIspEnable` |
| 2 | driver `_settings.h` enum names | `nWidth/nHeight/eSnsClkRate/sdrDataRate/hdrDataRate` |
| 2 | Step 4 auto-match | `sdrSettingIndex/hdrSettingIndex` |
| 3 | Step 2 four-combination matrix | `sdrSensorTuningBinName/hdrSensorTuningBinName` |
| 4 | driver `<model>.h` | `nSensorObjName` (`gSns<model>Obj`) |
| 5 | driver Makefile `MOD_NAME` | `nSensorLibName` (`libsns_<model>.so`) |
| 6 | reference `*_entry_*.ini` under `<msp_root>/out/etc/` | `nDevNode/nRxDev/nDevId/nPipeId/nDataLaneMap/nClkLane/eInputMode` |
| 7 | template/default values | fallback, mark TODO |

> **AX637:** priority 3 (tuning bin) does not apply — set both bin names to `null.bin` and
> `bAiIspEnable=0`. Encode settings live in `[pathN]` (`codec/width/height/fps/vencChn/bitrate/gop/link`),
> not `[Encode]`; OSD is per path (`osd=0/1`).

#### 5.1 Default-value rules for key fields

> **AX637 / M57 (IMX273 reference, board-verified 2026-11-20):**
> `eLaneNum=8`, `eInputMode=1`, `ePhyMode=0`, `eMasterSlaveSel=1` (slave; XMASTER low, LPWM supplies
> XTRIG/XHS), `eRawType=10`, `nLineNum=8`, `nWidth/nHeight=1440x1080`, `sync_fps=60`,
> `sdrDataRate=600`, `nSnsClkRate=37125000`, `sdrSettingIndex=3`, `eSnsMode=1`,
> `bAiIspEnable=0`, `bLdcEnable=0`, both tuning bin names `null.bin`.
> `nDataLaneMap0..7` / `nClkLane0..1` must match the board schematic; use
> `data/ini/ax637/cfg_imx273_8lan_path.ini` as the reference.

**1. eLaneNum (MIPI lane count) — AX650 board dependent**

| camera count | eLaneNum | Hardware mapping |
|-----------|--------------|------|
| single | **4-lane** | RX0 / Dev0 / Pipe0 / MCLK0 |
| dual (AX650A_Demo, `ADP_RX_DPHY_2X4LANE`) | **4 + 4** | cam0 → RX0/Dev0/Pipe0/MCLK0, cam1 → RX4/Dev4/**Pipe2**/MCLK1 (SDK double-HDR online reference; HDR 2x requires dev4→pipe2) |
| triple / quad | 2-lane split, only for boards that physically split RX lanes | re-confirm `nDataLaneMap/nClkLane` against the board schematic |

> Unlike AX615, the AX650 demo board gives each camera a full 4-lane RX group; do not blindly downgrade dual cameras to 2-lane.

**2. eSnsMode (working mode)**

- **Default to SDR** (`eSnsMode = 1`).
- HDR (`eSnsMode = 2`, HDR 2x DOL) is enabled only when:
  - the driver `_settings.h` enums contain an HDR tier for the selected lane count;
  - the HDR tuning bin (AI-ISP or traditional) exists — not `null.bin`;
  - when AI-ISP is wanted, the HDR aiisp_model exists too.
- When unmet: keep `eSnsMode = 1`, `hdrSettingIndex = 0`, `hdrSensorTuningBinName = null.bin`, and note the reason in the report.
- HDR also requires `hdrDataRate` from the same enum tier (os08a20: SDR 1440 / HDR 2x 1440, matching the SDK reference `os08a20_hdr_online.ini`).

> **AX650 HDR runtime requirement**: HDR 2x runs **ONLINE + `AX_VIN_PIPE_NORMAL_MODE1` + `AX_VIN_FRAME_SOURCE_TYPE_DEV`**, exactly like SDR (SDK reference `os08a20_hdr_online.ini` uses `eDevMode=0`, `eWorkMode=1`). The hard constraint is the dev→pipe mapping: **dev4 must bind pipe2 for HDR 2x** (`os08a20_double_hdr_online_entry_AX650A_Demo.ini`); binding pipe1/pipe3 makes `AX_VIN_SetDevBindPipe` fail with `0x8011010a`. Pipe2 also works for SDR, so a single INI can serve both modes.

**3. bAiIspEnable (AI-ISP master switch)**

- `bAiIspEnable = 1` **only** when the selected bin is an AI-ISP bin **and** the referenced `.axmodel` files are on the board.
- Otherwise `bAiIspEnable = 0` (default). With `0` the INI is still valid with an AI bin, but AINR stays off and the AI model is never loaded.
- The four-combination matrix from Step 2 **must be written into the INI as comments**, so a user can switch by editing two fields:

```ini
;------------------------------------------------------------------------------
; Tuning bin selection -- <model> on AX650 (VIN tuning + AI-ISP model path)
;
; Only ONE bin is loaded at runtime, chosen by eSnsMode + bAiIspEnable:
;   eSnsMode = 1 (SDR linear) -> sdrSensorTuningBinName
;   eSnsMode = 2 (HDR 2x DOL) -> hdrSensorTuningBinName
;   bAiIspEnable = 0 -> traditional ISP/3DNR bin (no AINR)
;   bAiIspEnable = 1 -> AI-ISP bin (AINR, model path is stored inside the bin)
;
;   mode      AI-ISP  bin
;   --------  ------  ----------------------------------------------
;   SDR       off     <model>_sdr_10bit.bin / <model>_sdr_t3dnr.bin
;   SDR       on      <model>_sdr_ai3d_t2dnr.bin
;   HDR 2x    off     <model>_hdr_2x_t3dnr.bin
;   HDR 2x    on      <model>_hdr_2x_ainr.bin
;
; Rules:
;   - null.bin skips AX_ISP_LoadBinParams -> driver default params, AI-ISP off.
;   - AI-ISP needs the .axmodel under /opt/etc/models/aiisp/ (absolute path in bin).
;   - HDR 2x additionally requires hdrSettingIndex=<N> and hdrDataRate=<rate>.
;------------------------------------------------------------------------------
```

**4. nWidth / nHeight / eSnsClkRate**

1. Constrain by `eLaneNum`;
2. Constrain by `eSnsMode` (SDR unless HDR enabled per rule 2);
3. Pick the largest `nWidth × nHeight`;
4. Same resolution → prefer 30fps;
5. `eSnsClkRate` comes from the matched enum macro name (`24M` → 24000000).

**4. sdrDataRate / hdrDataRate (per-mode MIPI lane rate)**

- The INI carries **two keys**, placed directly under `hdrSettingIndex`:
  ```ini
  sdrDataRate = <sdr lane rate>   ; Mbps/lane, must match sdrSettingIndex
  hdrDataRate = <hdr lane rate>   ; Mbps/lane, must match hdrSettingIndex
  ```
- `nDataRate` (single key) is legacy: the parser still accepts it as the fallback when the per-mode keys are absent.
- The application picks the value from the current `eSnsMode` in `sdk_hal_sensor_cfg_to_ax_camera()`, and `sdk_hal_sensor_setattr()` re-syncs it on a runtime `switch_hdr`, so no manual update is needed after a mode switch.
- SDR and HDR may share the same value (os04a10: 400 / 400) or differ (imx678: 891 / 1440; sc450ai: 720 / 1120); always use the values from the enum tier that matches the selected settingIndex.

- Single camera: `sensor_num=1`, fill `[sensor0]`, delete `[sensor1]`.
- Dual camera: `sensor_num=2`, fill `[sensor0]` `[sensor1]`, make sure `nRxDev/nDevId/nPipeId/nDevNode` do not conflict (cam1 uses RX4/Dev4/Pipe2 on the AX650 demo board, which supports both SDR and HDR 2x).
- File naming: `cfg_<sensor>_single_<N>lan.ini` / `cfg_<sensor>_dual_<N>lan.ini`, output to `<skill_dir>/out/<sensor>/`.
- Keep the platform's INI encode convention from `platforms/<p>/profile.json` → `sensor.ini_encode_convention`:
  AX650 uses one shared `[Encode]` profile (`nEncoderType` / `enRcMode` / `u32Bitrate`); AX615 uses
  `[EncodeChn0..3]`; AX637 uses `[pathN]`. Do not mix conventions across platforms.
- `stream_out_mode` no longer lives in `[Encode]`: the grid selects its backend in `[multiGrideDisplay]` and the depth result in `[StereoDepth]` (0=RTSP, 1=UVC).
- Keep the section set and order of `cfg_og02c10_8cam_2lan.ini`: `[path]`, `[ppl_des]`, `[sensor_top]`, `[sensor0..N-1]`, `[multiGrideDisplay]`, `[IMU]`, `[Encode]`, `[StereoDepth]`.
- `[sensor_top]` must carry `sync_mode` / `sync_fps`; each `[sensorN]` must carry `enable` / `bLdcEnable` / `eRawType`; `[IMU]` must carry `mode`; `[multiGrideDisplay]` must carry `enable/stream_out_mode/nEncoderType/enRcMode/u32Bitrate/s32FixedQp`.

### Step 6: Check Code Adaptation Approach

```bash
grep -rn "<sensor_model>" <flex_vision>/src/
```
- **No match** → implicit adaptation (data-driven), no C code changes needed.
- **Match found** → explicit adaptation, modify the corresponding branch.
- Verify the defaults in `media_cfg_sensor_init()` against enum bit/Bayer (`eRawType` from ini, `ePixelFmt = AX_FORMAT_BAYER_RAW_10BPP` for RAW10, `eBayerPattern = AX_BP_RGGB`).
- Verify the new keys are actually parsed: `bAiIspEnable` in `com_cfg_parse.c`, and its propagation through `media_cfg.c` → `sdk_hal_sensor.c` (pipe attr) → `common_cam.c` (`bAiIspEnable`).

### Step 7: Output the AI Adaptation Result Report

Output `<skill_dir>/out/<sensor>/ai_adapt_<sensor>.md` following the template in references (generated file list, driver info, settingIndex configuration, four-combination tuning-bin matrix, data source, code adaptation check, unconfirmed items, usage).

## Common Notes for Generating INI

1. AX650A_Demo dual camera uses 4-lane + 4-lane (RX0 and RX4); single camera uses 4-lane.
2. `eSnsMode` defaults to SDR; HDR needs an HDR enum tier + HDR bin (+ aiisp_model when AI-ISP is wanted).
3. `bAiIspEnable` and the tuning bin must agree: AI bin ⇔ `1`, traditional/base/`null.bin` ⇔ `0`.
4. `nWidth/nHeight/eSnsClkRate/sdrDataRate/hdrDataRate` must come from the **same** enum tier as the matched settingIndex.
5. `nDevNode` (I2C node) and `nRxDev` (MIPI RX) must differ between cameras.
6. `nDataLaneMap[0..3] + nClkLane[0..1]` total 6 values must not be duplicated.
7. `nWidth/nHeight` must not be 0; `eLaneNum` can only be 2 or 4; `eSnsClkRate` must not be 0.
8. SDR/HDR bins must each match their mode; never leave HDR pointing at an SDR bin.
9. `[Encode]` is the AX650 shared encode profile (`nEncoderType`/`enRcMode`/`u32Bitrate`); stream backends are selected per output by `[multiGrideDisplay].stream_out_mode` and `[StereoDepth].stream_out_mode`.
10. Every generated INI keeps the same section set as `cfg_og02c10_8cam_2lan.ini`, including `[multiGrideDisplay]`, `[IMU]` (with `mode`) and `[StereoDepth]` (left disabled unless the board really has a stereo pair).

## Completion Criteria

- Under `<skill_dir>/out/<sensor>/`: `cfg_<sensor>_*.ini`, `libsns_<sensor>.so` (if any), the four-combination tuning bins (or null.bin), aiisp models (if any), `ai_adapt_<sensor>.md`, and an executable `install.sh`.
- The INI carries the four-combination tuning-bin matrix as comments and a consistent `bAiIspEnable`.
- The report honestly marks each file's ✅ / ⚠️ / ❌ status and all unconfirmed items.
- Summarize to the user: what was changed, what is missing, what the user needs to confirm.
