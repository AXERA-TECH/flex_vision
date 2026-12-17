# Sensor Adaptation Quick Reference (AX650 / flex_vision)

> **Platform scope:** this table is AX650-specific. For AX615/AX637 use
> `data/skills/platforms/<platform>/rules.md` §4 and `profile.json` → `sensor`
> (driver root, tuning root, model suffix, INI convention); do not reuse the AX650 paths there.
> Data source: the AX650 tree itself — `msp/component/isp_proton/sensor/<vendor>_<model>/` (driver + `params_file/ax650/custom/*.bin` + `aiisp_model/`) and `msp/out/etc/` (built artifacts). Verify values at runtime; this table may lag behind the tree.

## AX637 / M57 quick facts

- Driver: `msp/component/isp_proton/sensor/<model>/` (flat, no `driver/` level).
- Settings: `params_file/m57h/*.h`, compiled into `libsns_<model>.so`; **no tuning bin**.
  Use `sdrSensorTuningBinName = null.bin`, `hdrSensorTuningBinName = null.bin`, `bAiIspEnable = 0`.
- `settingIndex`: value of the `<MODEL>_SETTING_SEL_E` enum in `<model>_settings.h` (0 = driver auto-match).
- IMX273 reference (verified 2026-11-20): index 3, 8-lane sub-LVDS, 1440x1080@60,
  `sdrDataRate=600`, `eSnsClkRate=37125000`, `eRawType=10`, `eMasterSlaveSel=1`.
- INI: `[path]` + `[sensor_top]` + `[sensor0]` + `[pathN]`; codec `h264` or `jpeg` only (no H.265).
- Verified reference: `data/ini/ax637/cfg_imx273_8lan_path.ini`.

## Table of Contents
- [1. Driver Directory Name Mapping](#1-driver-directory-name-mapping)
- [2. Known Sensor Reference Data](#2-known-sensor-reference-data)
- [3. settingIndex Quick Reference](#3-settingindex-quick-reference)
- [4. Tuning Bin Selection (SDR/HDR × AI-ISP)](#4-tuning-bin-selection-sdrhdr--ai-isp)
- [5. INI Field Source Table](#5-ini-field-source-table)
- [6. ai_adapt Report Template](#6-ai_adapt-report-template)

---

## 1. Driver Directory Name Mapping

AX650 stores drivers directly under `msp/component/isp_proton/sensor/<vendor>_<model>/` (no `driver/` level).

| Sensor Model | Driver Directory | Vendor |
|------------|------------|--------|
| os08a20 | `ov_os08a20` | Omnivision |
| os04a10 | `ov_os04a10` | Omnivision |
| os08b10 | `ov_os08b10` | Omnivision |
| og02c10 | `ov_og02c10` | Omnivision |
| og09a10 | `ov_og09a10` | Omnivision |
| ov48c | `ov_ov48c` | Omnivision |
| ov48c40 | `ov_ov48c40` | Omnivision |
| ov50a40 | `ov_ov50a40` | Omnivision |
| imx678 | `sony_imx678` | Sony |
| imx485 / imx586 / imx664 / imx708 | `sony_imx485` … | Sony |
| sc450ai | `smartsens_sc450ai` | Smartsens |
| sc500ai | `smartsens_sc500ai` | Smartsens |
| sc532hai | `smartsens_sc532hai` | Smartsens |
| sc850sl | `smartsens_sc850sl` | Smartsens |
| sc910gs / sc410gs / sc132gs / sc233hgs | `smartsens_sc*` | Smartsens |
| gc05a2 | `gc_gc05a2` | GalaxyCore |

> Always prefer `find ... -iname "*<sensor>*"` at runtime; the tree is more complete than this table.

---

## 2. Known Sensor Reference Data

Tuning bins available under `msp/out/etc/` (built from `params_file/ax650/custom/`). "AI" means the bin drives AINR and requires matching `.axmodel` files.

| Sensor | Resolution | SDR non-AI | SDR AI | HDR 2x non-AI | HDR 2x AI |
|--------|-----------|-----------|--------|---------------|-----------|
| os08a20 | 3840x2160 RAW10 | `os08a20_sdr_10bit.bin`, `os08a20_sdr_t3dnr.bin` | `os08a20_sdr_ai3d_t2dnr.bin`, `os08a20_sdr_ai2dnr.bin` | `os08a20_hdr_2x_t3dnr.bin` | `os08a20_hdr_2x_ainr.bin`, `os08a20_hdr_2x_aice_to_ainr_30fps.bin` |
| os04a10 | 2688x1520 RAW10 | — (use `null.bin`) | `os04a10_sdr_ai3d_t2dnr.bin` | `os04a10_hdr_2x_t3dnr.bin` | `os04a10_hdr_2x_ainr_30fps_isp2.bin` |
| imx678 | 3840x2160 RAW10/12 | — (use `null.bin`) | `imx678_sdr_ai3d-t2d_to_t3dnr_30fps.bin` | `imx678_hdr_2x_t3dnr.bin` | `imx678_hdr_2x_ainr.bin`, `imx678_hdr_2x_aice_to_ainr.bin` |
| sc450ai | 2688x1520 RAW10 | — (no sc450ai bin on AX650, use `null.bin`) | — | — | — |

> Missing non-AI SDR bin is not an error: `null.bin` makes the driver use `get_isp_default_params()`. Missing AI bin means AI-ISP cannot be enabled for that mode.

---

## 3. settingIndex Quick Reference

**Core rule**: `settingIndex = 0` = driver auto-match by `nWidth/nHeight/eRawType/eSnsMode`; it does **not** select enum index 0. Prefer an explicit index; fill 0 only when no match exists.

**AX650 enum bodies are not grouped by mode — always read `_settings.h`.**

| Sensor | Lane | SDR idx | HDR 2x idx | Enum notes |
|--------|------|:---:|:---:|------|
| os08a20 | 4 | 1 (Linear 10bit 30fps 1440Mbps) | **3** (HDR 10bit 30fps) | idx 0 = Linear 25fps, **4 = Linear 50fps**, 5 = 60fps; data rate 1440 for both modes (SDK HDR online reference) |
| os04a10 | 4 | 1 (Linear 10bit 30fps) | 3 (2Stagger HDR 30fps) | idx 2 = 12bit linear; 2-lane block starts at 32 (33 = 2lane linear 25fps) |
| imx678 | 4 | 1 (891Mbps 10bit linear 30fps) | 4 (1440Mbps 10bit HDR2DOL 30fps) | idx 2 = 60fps, 3 = 12bit linear |
| sc450ai | 2 | 34 (2lane linear 30fps) | 35 (2lane HDR 25fps) | idx 33 = 2lane linear 25fps; 0/1 = 4lane linear 25/30fps |

---

## 4. Tuning Bin Selection (SDR/HDR × AI-ISP)

Four combinations must be resolved, and the resulting matrix written into the INI comments:

| mode | `bAiIspEnable` | Selection rule |
|------|:---:|------|
| SDR | 0 | Any `<model>_sdr_*` bin **without** `ai` token (`_10bit`, `_t2dnr`, `_t3dnr`); else `null.bin` |
| SDR | 1 | `<model>_sdr_ai3d_t2dnr.bin` → `_sdr_ai2dnr.bin` → `_sdr_ai3d-t2d_to_t3dnr_*.bin`; none → `null.bin` + ⚠️ AI-ISP unavailable |
| HDR 2x | 0 | `<model>_hdr_2x_t3dnr.bin`; none → `null.bin` + ⚠️ |
| HDR 2x | 1 | `<model>_hdr_2x_ainr.bin` → `_hdr_2x_aice_to_ainr_*.bin`; none → `null.bin` + ⚠️ |

Lookup priority: `<msp_root>/out/etc/<model>*.bin` → `<driver_dir>/params_file/ax650/custom/<model>*.bin`.

Hard constraints:
- The bin must match sensor model + resolution + raw bit depth + SDR/HDR mode.
- AI-ISP bins embed absolute `.axmodel` paths (`/opt/etc/models/aiisp/...`); the model files must exist on the board, otherwise AINR cannot start.
- Verify on board via `/proc/ax_proc/vin/attr` → PIPE SCENE: AI on = `AiWorkMode=SDR_NR|HDR_NR` + `LceMaskSource=AINR`; AI off = `AiWorkMode=OFF` + `LceMaskSource=3DNR`.

---

## 5. INI Field Source Table

### From Driver Source

| INI field | Driver source | Extraction method |
|----------|------------|---------|
| `nSensorLibName` | `Makefile.dynamic` → `MOD_NAME` | `lib$(MOD_NAME).so`, e.g. `libsns_os08a20.so` |
| `nSensorObjName` | `<model>.c` → `AX_SENSOR_REGISTER_FUNC_T` symbol | `gSns<model>Obj` |
| `nSensorLibName` lookup dir | board | `/opt/lib` (`[path] sns_drv_path`) |
| `sdrSettingIndex` / `hdrSettingIndex` | `<model>_settings.h` enums | see §3; 0 only when no match |
| `nWidth` / `nHeight` | enum name `<W>x<H>` | `3840x2160` → 3840 / 2160 |
| `eLaneNum` | enum name `<N>lane` | `4lane` → 4 |
| `sdrDataRate` / `hdrDataRate` | enum name `<rate>Mbps` per mode | `1440Mbps` → 1440; `nDataRate` is only the legacy fallback |
| `eSnsClkRate` | enum name `<N>M` | `24M` → 24000000 |
| `sdrSensorTuningBinName` | §4 matrix | SDR bin (or `null.bin`) |
| `hdrSensorTuningBinName` | §4 matrix | HDR bin (or `null.bin`) |
| `bAiIspEnable` | §4 matrix | 1 only with an AI bin + installed models |

### From AX650 Reference INI (Fallback)

Reference files: `<msp_root>/out/etc/<model>_*_entry_*.ini`.

| INI field | Reference section/key |
|----------|-------------------|
| `nDevNode` / `nBusType` | `[sensor]` / `[isp*]` |
| `nRxDev` / `nDevId` / `nPipeId` | `[isp*]` |
| `nSnsClkIdx` / `eSnsClkRate` | `[sensor]` |
| `eInputMode` / `ePhyMode` / `nDataLaneMap0~3` / `nClkLane0~1` | `[mipi]` |

### AX650 fixed hardware mapping (AX650A_Demo, `ADP_RX_DPHY_2X4LANE`)

| Camera | RX | Dev | Pipe | MCLK |
|--------|----|-----|------|------|
| cam0 | 0 | 0 | 0 | 0 |
| cam1 (SDR) | 4 | 4 | 1 or 2 | 1 |
| cam1 (HDR 2x) | 4 | 4 | **2** | 1 |

---

## 6. ai_adapt Report Template

```markdown
# AI Adaptation Result: <sensor_model>

**Adaptation date**: YYYY-MM-DD
**Board model**: <PROJECT>
**Sensor model**: <sensor_model>
**Selected mode**: SDR|HDR 2x, <N>-lane, <W>x<H>, AI-ISP on/off

---

## 1. Generated File List

| File | Path | Status |
|------|------|------|
| INI configuration | out/<sensor>/cfg_<sensor>_xxx.ini | ✅ / ⚠️ |
| Sensor driver .so | out/<sensor>/libsns_<sensor>.so | ✅ / ❌ |
| Tuning bins (4 combinations) | out/<sensor>/*.bin | ✅ / ⚠️ / ❌ |
| ai-isp models | out/<sensor>/*_AX650.axmodel | ✅ / ⚠️ / ❌ |
| adaptation report | out/<sensor>/ai_adapt_<sensor>.md | ✅ |
| install script | out/<sensor>/install.sh | ✅ |

## 2. Sensor Driver Info

- Driver directory: <driver_dir>
- Build: `make -f Makefile.dynamic p=<PROJECT>` (in the driver dir)
- Artifacts: `msp/out/lib/libsns_<sensor>.so`, `msp/out/etc/<sensor>_*.bin`, `msp/out/etc/models/aiisp/*.axmodel`
- Build status: ✅ / ❌

## 3. settingIndex

- Source: `<driver_dir>/<sensor>_settings.h`
- sdrSettingIndex = <n> (<enum name>)
- hdrSettingIndex = <n> (<enum name>, or 0 if HDR disabled)

| Index | Enum name | Resolution | Lane | FPS | Mode |
|-------|-----------|-----------|------|-----|------|
| ... | ... | ... | ... | ... | ... |

## 4. Four-combination Tuning Bin Matrix

| mode | bAiIspEnable | bin | present |
|------|:---:|------|:---:|
| SDR | 0 | <bin or null.bin> | ✅/⚠️ |
| SDR | 1 | <bin or null.bin> | ✅/⚠️ |
| HDR 2x | 0 | <bin or null.bin> | ✅/⚠️ |
| HDR 2x | 1 | <bin or null.bin> | ✅/⚠️ |

## 5. Configuration data source

| INI field | Value | Source |
|----------|----|------|
| nSensorLibName | ... | Makefile.dynamic MOD_NAME |
| nSensorObjName | ... | driver .c symbol |
| nWidth / nHeight / eLaneNum / sdrDataRate / hdrDataRate / eSnsClkRate | ... | _settings.h enum name |
| sdr/hdrSensorTuningBinName | ... | §4 matrix |
| bAiIspEnable | ... | §4 matrix |
| nDevNode / nRxDev / nDevId / nPipeId | ... | AX650 reference entry ini |

## 6. Code Adaptation Check

- Checked: `src/common/com_cfg_parse.c` (bAiIspEnable parsing), `src/media_front_ppl/media_cfg.c`,
  `src/sdk_hal/sdk_hal_sensor.c`
- Result: implicit (data-driven) / explicit (code changes required)
- Hardcoded defaults: eRawType ✅/⚠️, ePixelFmt ✅/⚠️, eBayerPattern ✅/⚠️
- HDR note: eSnsMode=2 runs ONLINE + PIPE MODE1 + DEV, same as SDR; cam1 dev4 must bind pipe2

## 7. Not Found / To-Confirm Items

| Item | Status | Description |
|------|--------|------|
| ... | ❌ / ⚠️ | ... |

## 8. Usage

```bash
cd <sensor> && sh install.sh          # ini+bin → /opt/etc, so → /opt/lib, model → /opt/etc/models/aiisp
./flex_vision -p /opt/etc/cfg_<sensor>_xxx.ini
```
```
