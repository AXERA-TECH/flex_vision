---
name: modify-ini
description: >
  flex_vision INI configuration variable addition wizard. Use this skill when the user needs to add a new INI configuration field in the flex_vision project —
  covering the complete chain from cfg_template.ini → com_cfg_parse.h → com_cfg_parse.c → media_cfg.c → sdk_hal.
  Trigger scenarios: the user mentions "add INI variable", "add INI configuration item", "add a field in the xxx section",
  "modify cfg_template.ini", "add configuration for Encode/Sensor/IVPS/Audio", or any requirement involving
  adding a new member to the flex_vision INI configuration structure. Even if the user did not say "INI", as long as they mention adding
  a configuration variable in the com_cfg_parse / media_cfg / sdk_hal chain, this skill should be triggered.
---

# INI Variable Addition Wizard

You are the flex_vision INI configuration variable addition wizard. Strictly follow the workflow below to guide the user through adding a variable.

---

## Stage 0: Environment Discovery

### 0.1 Get the Src Code Root Path

**The user must specify the absolute path of flex_vision themselves. Do not locate or search for it yourself.**

Ask the user:

> Please provide the **absolute path of the flex_vision project root directory**. For example:
> - `<sdk_root>/msp/sample/flex_vision`

After the user provides the path, verify that the directory exists and contains `src/common/com_cfg_parse.h`. If the directory does not exist or is invalid, prompt the user to re-enter.

Save the src path as `$SRC_ROOT`.

**Code files that must be located** (relative to the flex_vision root):

| File | Relative path |
|------|---------|
| Configuration structure header | `src/common/com_cfg_parse.h` |
| Configuration parsing implementation | `src/common/com_cfg_parse.c` |
| Media configuration initialization | `src/media_front_ppl/media_cfg.c` |
| SDK HAL header | `src/sdk_hal/sdk_hal_*.h` |
| SDK HAL implementation | `src/sdk_hal/sdk_hal_*.c` |

### 0.2 Get the Base INI File Path

> Please provide the **base INI file path to be modified** (absolute path or relative to the flex_vision root). For example:
> - `data/skills/modify-ini/input/cfg_template.ini` (template file)
> - or another existing business INI configuration file

After the user provides the path, use the `Read` tool to verify the INI file exists and is readable. If the file does not exist, prompt the user to re-enter.

Save the INI path as `$INI_BASE_FILE`.

### 0.3 Create a New Modified File by Copying the Base INI

**Do not modify the original INI file directly.** You must create a new one by copying the base INI file specified by the user.

Extract the base name from the file name of `$INI_BASE_FILE` (remove the `.ini` suffix), and generate the new file name:

```
cfg_<basename>_modify.ini
```

For example `cfg_template.ini` → `cfg_template_modify.ini`, `cfg_imx415_nand.ini` → `cfg_imx415_nand_modify.ini`.

Create the copy in the directory where `$INI_BASE_FILE` lives:

```bash
cp $INI_BASE_FILE $(dirname $INI_BASE_FILE)/cfg_<basename>_modify.ini
```

Save the new file path as `$INI_FILE`; all subsequent INI read/write operations are based on this copy, **never modify the original `$INI_BASE_FILE`**.

---

## Stage 1: Show the Current INI and Collect Requirements

### 1.1 Show the INI

Use the `Read` tool to read the complete content of `$INI_FILE` (the copy created in stage 0.4) and show it to the user. Annotate each section with a comment describing its business meaning.

### 1.2 Collect Requirements — Must Confirm Item by Item

Ask the user questions to collect the following information (**ask only one question at a time, wait for the answer before asking the next**):

**Q1: Which section should the new variable be placed in?**
- Existing section examples: `[sensor0]`, `[sensor1]`, `[Encode]`, `[path]`, `[sensor_top]`
- You can also use a brand-new section (such as `[IVES]`, `[Audio]`, `[IVPS]`, etc.)
- If it is an existing section, confirm which existing field the new field is inserted after

**Q2: What are the variable's INI key name, type and default value?**
- Naming style: follow the naming style of existing fields in the INI (e.g. `nFlip`, `u32Gop`, `enRcMode`)
- Type: int or string?
- What is the default value?

**Q3: What is the business purpose of this variable?**
- What feature does it control?
- What configuration does it correspond to at the sdk_hal layer?
- Used to describe the purpose of the change in the report

**Q4: Is it a mode-dependent (SDR/HDR) field?**
- Ask whether the value must differ between `eSnsMode = 1` (SDR) and `eSnsMode = 2` (HDR 2x).
- `sdrDataRate`/`hdrDataRate`, `settingIndex` and the tuning-bin names are **always** mode-dependent — see "Mode-dependent fields" below before designing the INI keys.
- If yes, the INI must either (a) ship two explicit keys (`sdrXxx` / `hdrXxx`) or (b) carry a comment documenting both values plus the currently selected mode; a single silently-changing value is not acceptable.

### 1.3 Confirm

Summarize the above information and show it to the user for confirmation, in the following format:

```
### Change Confirmation
- Section:     [Encode]
- Insert after: u32Bitrate
- INI Key:     u32Gop
- Type:        int
- Default value: 30
- Business purpose: set H.264/H.265 encoding GOP length
```

After the user confirms, proceed to stage 2. If the user does not confirm, go back to 1.2 to collect again.

---

## Stage 2: Execute the Code Changes

Strictly modify the code in the 4 steps below. Report progress after each step. **Modify automatically, no step-by-step confirmation needed.**

### Detailed Operation Guide

Refer to `references/ini-add-variable-guide.md` for the concrete writing approach and examples of each step. Below is the execution summary:

### Step 1: `com_cfg_parse.h` — Add Structure Members

Determine the target structure by section type:

| INI Section | Target structure | Description |
|-------------|-----------|------|
| `[sensorN]` | `COM_CFG_SENSOR_SINGLE_S` | independent configuration per sensor |
| `[Encode]` | `COM_CFG_VENC_CHN_S` | Encoding profile (shared by all VENC channels) |
| New business section (e.g. IVES/Audio/IVPS) | create new `COM_CFG_XXX_CHN_S` | define it before `COM_CFG_INI_S`, and hang it into `COM_CFG_INI_S` |

- Member naming: INI key name with the type prefix removed (e.g. `u32Gop` → `u32Gop`)
- Comment format: `/* ini: <key>, <brief business purpose>. */`
- Use `AX_U32` or `AX_S32` for int fields, `AX_CHAR [...]` for strings

### Step 2: `com_cfg_parse.c` — Parse Fields

In `com_cfg_loadIni()`, find the parsing loop for the corresponding section and add `com_cfg_ini_getInt()` / `com_cfg_ini_getStr()` calls.

- Sensor section → inside Step 4's `for (i = 0; i < u32SensorNum; i++)` loop
- VENC section → inside Step 5's `for (i = 0; i < APP_VENC_CHN_NUM; i++)` loop
- New section → add an independent parsing code block

### Step 3: INI Copy File — Add Field

Under the corresponding section of `$INI_FILE` (the copy created in stage 0.3, **not the original `$INI_BASE_FILE`**), add the field line, in the same format as existing fields:
```
u32Gop = 30    ; GOP length
```

### Step 4: `media_cfg.c` — Consume the Configuration

Read the value parsed in Step 2 in the corresponding `media_cfg_xxx_init()` function. Module mapping:

| Business module | Init function | Has `COM_CFG_INI_S` param |
|---------|-----------|----------------------|
| Sensor/VIN | `media_cfg_sensor_init()` | ✅ |
| IVPS | `media_cfg_ivps_init()` | ✅ |
| VENC | `media_cfg_venc_init()` | ✅ |
| Link | `media_cfg_link_init()` | ✅ |
| RTSP/NT | `media_cfg_rtsp_nt_init()` | ✅ |
| SKEL/NPU | `media_cfg_skel_init()` | ❌ needs function signature extension |
| IVES | `media_cfg_ives_init()` | ❌ needs function signature extension |
| Audio | `media_cfg_audio_init()` | ❌ needs function signature extension |
| RGN/OSD | `media_cfg_rgn_init()` | ❌ needs function signature extension |

- If the function already has a `COM_CFG_INI_S` param: take the value directly
- If not: modify the function signature to add the param, and update the call site in `media_cfg_init()`

### Step 5: sdk_hal Layer Adaptation

Find the corresponding `sdk_hal_xxx.h`, and check whether the target structure already has the corresponding member:
- **Member exists**: assign it directly in `media_cfg.c`, e.g. `pVencChn[0].u32Gop = pComVenc[0].u32Gop;`
- **No corresponding member**: add a member to the sdk_hal header, **and if not implementing yet, at least add a log**:
  ```c
  APP_LOG("INI [section] key=%u loaded, sdk_hal has no corresponding member yet, "
          "please add it in SDK_HAL_XXX_CHN_CFG_S", value);
  ```

---

## Stage 3: Output the Change Report

After the changes are complete, output the report to `~/.claude/skills/modify-ini/out/ai_modify_ini_<summary>.md`.

### Report Template

```markdown
# INI Variable Addition Adaptation Report

## Change Overview
- **Variable name**: <key>
- **Section**: <section>
- **Type**: <int/string>
- **Default value**: <default>
- **Business purpose**: <description>

## Files Involved in the Change

| # | File | Operation |
|---|------|------|
| 1 | `$INI_BASE_FILE` (original file, unmodified) | — |
| 2 | `$INI_FILE` (copy file) | add `<key>` field |
| 3 | `src/common/com_cfg_parse.h` | add `<member name>` member to `<structure name>` |
| 4 | `src/common/com_cfg_parse.c` | add parsing code in `com_cfg_loadIni()` |
| 5 | `src/media_front_ppl/media_cfg.c` | consume the configuration in `media_cfg_xxx_init()` |
| 6 | `src/sdk_hal/sdk_hal_xxx.h` | sdk_hal layer adaptation (or log hint) |

## INI File Changes

- **Original file (unmodified)**: `$INI_BASE_FILE`
- **Copy file (modified)**: `$INI_FILE` (`cfg_<basename>_modify.ini`)

<show the field line added to the INI file>

## Per-Layer Change Details

### com_cfg_parse.h
<diff of the added structure member>

### com_cfg_parse.c
<diff of the added parsing code>

### media_cfg.c
<diff of the added consumption code>

### sdk_hal layer
<adaptation code or log hint>

## Build Verification

```bash
cd <flex_vision_root>
make -j$(nproc)
```

## Notes
- <reminder if the sdk_hal layer is not fully adapted>
- <other notes if any>
```

---

## Mode-dependent fields (SDR/HDR): per-mode INI keys

Some INI fields are **not single-valued**: they must change together with `eSnsMode`. The reference case is the MIPI lane rate, which flex_vision already models with **two keys** instead of one overloaded key.

### INI layout

```ini
hdrSettingIndex = 3                  ; register group per mode
sdrDataRate     = 1440               ; Mbps/lane, must match sdrSettingIndex
hdrDataRate     = 1440               ; Mbps/lane, must match hdrSettingIndex
```

`nDataRate` (single key) is still parsed as a fallback for legacy INIs, but **new INIs must use the per-mode keys**.

### Code chain to follow (already implemented for sdrDataRate/hdrDataRate)

| Layer | Location | What it does |
|-------|----------|--------------|
| `com_cfg_parse.h` | `COM_CFG_SENSOR_SINGLE_S` | holds `u32SdrDataRate` / `u32HdrDataRate` (plus `u32DataRate` legacy fallback) |
| `com_cfg_parse.c` | `[sensorN]` parse block | reads `sdrDataRate` / `hdrDataRate`, defaulting to `nDataRate` |
| `media_cfg.c` | `media_cfg_sensor_init()` | copies both into `SDK_HAL_MIPI_ATTR_S`; sets `u32DataRate` to the value for the configured `eSnsMode` |
| `sdk_hal_sensor.c` | `sdk_hal_sensor_cfg_to_ax_camera()` | picks `sdrDataRate` / `hdrDataRate` by `eSnsMode` when filling `tMipiRx` |
| `sdk_hal_sensor.c` | `sdk_hal_sensor_setattr()` | on a runtime `switch_hdr`, re-syncs `stMipiAttr.u32DataRate` to the new mode before reopening the camera |

**When adding a new mode-dependent field, mirror this chain**: one INI key per mode, one struct member per mode, selection at the HAL boundary, re-sync on `setattr`. Never overload a single member with two meanings.

### Why the values differ (or not)

- HDR 2x packs the long and the short exposure into one frame period, so the vendor ships a separate register group with its own PLL/timing/blanking.
- SDR and HDR may share the same lane rate (os04a10: 400 / 400) or differ (imx678: 891 / 1440, sc450ai: 720 / 1120, os08a20: 1440 / 1440 per the SDK HDR online reference).
- The receiver rate must describe the **same mode** as the selected `settingIndex`, otherwise D-PHY settle/deskew timing is wrong: corruption, drops, or no frames.

### Rules

1. Keep `eSnsMode`, `sdr/hdrSettingIndex`, `sdr/hdrSensorTuningBinName`, `sdrDataRate/hdrDataRate` and `bAiIspEnable` mutually consistent — changing one alone is the most common bring-up bug.
2. Document both values in the INI (`sdrDataRate` and `hdrDataRate` are self-documenting; keep a short comment naming the enum tier each came from).
3. Runtime mode switch is automatic on the rate path; verify with `./flex_vision -c status` — the `dr=` field must follow the new mode — and with `/proc/ax_proc/vin/attr` PIPE SCENE for AI-ISP.
4. On-board acceptance: expected fps with `DropCnt=0`; for AI-ISP `AiWorkMode=SDR_NR|HDR_NR` + `LceMaskSource=AINR`.

---

## Quick Reference: Section → Code Mapping

| INI Section | Structure | Parse location | Init function | sdk_hal file |
|-------------|--------|-----------|-----------|-------------|
| `[sensorN]` | `COM_CFG_SENSOR_SINGLE_S` | Step 4 for loop | `media_cfg_sensor_init` | `sdk_hal_sensor.h` |
| `[Encode]` | `COM_CFG_VENC_CHN_S` | Step 5 (single profile) | `media_cfg_venc_init` | `sdk_hal_venc.h` |
| `[path]` | `COM_CFG_INI_S` direct field | Step 2 | `media_cfg_mem_init` | — |
| `[sensor_top]` | `COM_CFG_INI_S` direct field | Step 3 | used directly by `media_cfg_init` | — |
| New business | create new `COM_CFG_XXX_CHN_S` | add a new Step | corresponding `media_cfg_xxx_init` | corresponding `sdk_hal_xxx.h` |

---

## Key API Quick Reference

```c
// Read an integer value
AX_S32 com_cfg_ini_getInt(COM_INI_HANDLE_S *pHandle, const AX_CHAR *pSection,
                          const AX_CHAR *pKey, AX_S32 nDefaultVal);

// Read a string value
AX_S32 com_cfg_ini_getStr(COM_INI_HANDLE_S *pHandle, const AX_CHAR *pSection,
                          const AX_CHAR *pKey, const AX_CHAR *pDefaultVal,
                          AX_CHAR *pOut, AX_S32 nOutLen);
```

## Log Macros

```c
APP_LOG("fmt", ...);       // normal log
APP_LOG_ERR("fmt", ...);   // error log
```
