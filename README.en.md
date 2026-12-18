<p align="center"><a href="README.md">简体中文</a> | <strong>English</strong></p>

<p align="center">
  <a href="https://www.axera-tech.com"><img src="docs/assets/axera-logo.svg" width="230" alt="AXERA" /></a>
</p>

<h1 align="center">flex_vision</h1>

<p align="center"><strong>AXERA · Unified Media Service Reference</strong></p>

<p align="center">A unified media service reference project providing a complete pipeline from sensor input and image processing to encoding, AI analysis and RTSP/UVC output.</p>

<p align="center"><strong>Supported platforms:</strong> AX650 / AX615 / AX637 · <strong>Baseline PPL:</strong> <code>src/media_front_ppl</code> (<code>PPL_SCENARIO</code> defaults to <code>front_ppl</code>)</p>

---

## 1. Background

`flex_vision` is a unified media service reference project for AX650 / AX615 / AX637. It covers all three SoCs with **one set of L1/L2/L4 code**, keeping platform differences inside the L3 HAL and `platform_caps`, and provides a complete pipeline from sensor input and image processing to encoding, AI analysis and RTSP/UVC output.

Pipelines fall into two categories:

- **Main video pipeline**: `Sensor / VIN -> IVPS (crop / scale / multi-tap)`, with IVPS outputs:
  - `VENC / JPEG -> RTSP / UVC`
  - `SKEL / IVES analysis`
  - `grid stitch canvas -> VENC -> RTSP`
- **Independent pipelines**:
  - Stereo Depth: GDC + NPU depth computation in a dedicated thread
  - IMU: kernel driver directly connected to the sensor + sampling thread, bypassing IVPS
  - Audio: AI / AENC / ADEC / AO auxiliary audio paths

### PPL Pipeline Topology (AX650 / AX615 / AX637)

![flex_vision three-platform PPL pipeline topology](docs/ppl_topology_3platform.en.svg)

> The diagram shows the common `Sensor → VIN/ISP → IVPS → VENC / analysis / stitch → RTSP/UVC` pipeline across the three platforms, plus platform differences in camera limits, IVPS/VENC limits, AI analysis, Stereo, synchronization and source compression policies.

### Use Cases

| Use case | Description |
|---|---|
| Customer prototype reference | Bring up N sensors, encoding, RTSP preview, OSD, AI analysis or stitching with one reference ini as a starting point for customer products |
| Benchmark comparison | Run the same scenario and configuration on platform demo boards as a reference benchmark |
| Platform evaluation | Add key metric evaluations (memory, bandwidth, performance) on top of the benchmark scenario and quickly produce test reports |
| Generate custom PPL | Quickly build a data-driven `[pathN]` topology with the desktop ini tool, or create a new standalone business scenario `src/media_<scene>/` with the `ppl-create` skill |

## 2. Features of the Baseline PPL

### 2.1 Feature List

- **Multi-camera video input**: 1 to N sensors (up to 8 cameras on AX650, up to 4 on AX615/AX637), with MIPI PHY configuration, SDR/HDR and resolution configuration; AX650 additionally supports SerDes, and AX637 supports sub-LVDS (e.g. IMX273 8-lane).
- **Multi-camera sync**: AX650 supports PWM / GPIO / TCM hardware sync; AX615 runs free ( `sync_mode=0` ); AX637 supports **AX TSF wireless sync** ( `[wireless_sync] enable=1`, `ax_frame_pulse.ko` loaded automatically), local `LPWM0_08` trigger or sensor Master free-run.
- **IVPS processing**: one IVPS group per sensor (AX650 8 groups × 5 chn, AX615 3 groups × 5 chn, AX637 4 groups × 6 chn); main stream, grid tap, SKEL/IVES tap and user taps can be configured independently for resolution and frame rate; AX615 additionally supports SCL type / cascade and low-memory link (128-line ring); AX637 supports VPP upscaling and VIN rotation (`switch_rot`).
- **Encoding**: AX650 / AX615 support H.264 / H.265 / JPEG / MJPEG; AX637 supports H.264 / JPEG / MJPEG (**no H.265**); supports CBR / VBR / AVBR / CVBR / FIXQP, GOP and bitrate; whether MJPEG accepts FBC input depends on the platform (supported on AX615/AX637, rejected on AX650 — JPEG paths require `fbc=0`).
- **Output**: RTSP (port 8554, `axstream<VENC chn>`); UVC is provided by `com_uvc` and used according to the board USB gadget configuration.
- **Grid stitching**: multiple tiles are composed into a canvas and sent to an independent VENC channel; on AX615 grid OSD is unavailable when grid is enabled (`AX_IVPS_DrawOsd` returns `0x800d010a`), other platforms support OSD/RGN according to configuration.
- **AI analysis**: SKEL (object detection) and IVES (motion detection); supported on AX650 / AX615, unavailable on AX637 (compiled as empty implementation).
- **Stereo Depth**: AX650 supports the stereo depth inference pipeline (VIN capture → GDC Work → NPU); not supported on AX615 / AX637.
- **IMU**: AX650 supports BMI088 / ICM45686 and others; AX615 supports it (configured via board drivers); AX637 `[IMU]` is disabled by default and is not a general capability.
- **Audio**: all three platforms provide AI/AENC and ADEC/AO auxiliary paths (best effort; failures do not block the main video pipeline).
- **Data-driven topology**: one `[pathN]` entry = one IVPS output channel, `func=venc/skel/ives/user/stitch_src`; encoders, IVPS channels and public VB pools are allocated automatically; on AX637, VPP upscaled outputs larger than the sensor geometry need a dedicated uncompressed VB pool.
- **Runtime CMD**: `flex_vision -c status`, `-c help`, and scenario commands `switch_res` / `switch_hdr` / `switch_rot` / `capjpeg` / `dumpjpeg` / `quit` (some commands are platform-gated).

#### Platform Capability Overview

| Capability | AX650 | AX615 | AX637 |
|---|---|---|---|
| Cameras / VIN channels | 8 / 16 | 4 / 16 | 4 / 6 |
| IVPS groups / channels per group | 8 × 5 | 3 × 5 | 4 × 6 |
| VENC limit | 64 | 16 | 8 |
| Codecs | H.264 / H.265 / JPEG / MJPEG | H.264 / H.265 / JPEG / MJPEG | H.264 / JPEG / MJPEG (no H.265) |
| SKEL / IVES | Supported | Supported | Not supported |
| Stereo / GDC Work | Supported | Not supported | Not supported |
| SerDes | Supported | Not supported | Not supported |
| Synchronization | PWM / GPIO / TCM | Free-run | TSF wireless sync / local LPWM0_08 / sensor Master free-run |
| IMU | Supported (BMI088 / ICM45686) | Supported (board driver dependent) | `[IMU]` disabled by default; not a general capability |
| Link / memory notes | Source compression NONE, full-frame Link mode | Source FBC LOSSY L4, low-memory link (128-line ring) | Source compression NONE, full-frame Link mode; VIN rotation and VPP upscaling supported |

## 3. Build and Run

### 3.1 Build

- All three platforms share the same `flex_vision` source tree, built inside each SDK at `msp/sample/flex_vision`.
- The build entry points are `Makefile` + `Makefile.dynamic`, selecting sources, include paths and link libraries from `src/sdk_hal/platform/<chip>/platform.mk`; the default `SDK_ROOT` is three levels above the project (the SDK root), and out-of-tree builds must pass `SDK_ROOT=<sdk_root>` explicitly.
- Reference ini files for each platform (`data/ini/ax615` / `data/ini/ax650` / `data/ini/ax637`) and the offline ini generator are included in the project.

```bash
cd <sdk_root>/msp/sample/flex_vision

# Check which build projects the current SDK supports, then pick one matching the target device
make plist

# AX650 (example: p=AX650_emmc; use the model printed by make plist)
make p=AX650_emmc PPL_SCENARIO=front_ppl clean all -j$(nproc)
make p=AX650_emmc install

# AX615 (example: p=AX615_nand; use the model printed by make plist)
make p=AX615_nand clean all -j$(nproc)
make p=AX615_nand install

# AX637 (example: PLAT=ax637_demo_only_emmc; use the model printed by make plist)
make PLAT=ax637_demo_only_emmc clean all -j$(nproc)
make PLAT=ax637_demo_only_emmc install
```

- The build project (`p=` / `PLAT=`) is not fixed and varies with the SDK and device; always confirm with `make plist` and match the target device.
- `PPL_SCENARIO` defaults to `front_ppl`; switching scenarios requires `make clean` (object files are flattened with `notdir`, so same-named targets overwrite each other).
- `install` installs the executable, reference ini files, `data/res` resources and platform-specific KO files (e.g. `ax_frame_pulse.ko` on AX637) into the rootfs target path.
- Runtime query: `/opt/bin/flex_vision -c status`.
- RTSP URL: `rtsp://<board_ip>:8554/axstream<VENC chn>`.

## 4. PPL Generation

There are two ways to generate a PPL: the **desktop ini tool** (quickly build/modify a topology and produce a runnable ini) and the **ppl-create skill** (create a new standalone business scenario). Both follow the conventions that existing `data/ini` and build files are read-only and `[pathN]` is data-driven.

### I. Desktop Custom INI Generator

Tool: `data/tools/ini_gen/data_driven_config_generator.html`

- Single-file, offline and self-contained; open directly in Chrome / Edge — no server or network required.
- Supports capability validation for AX650 / AX615 / AX637, importing existing ini files, creating from scratch, `[pathN]` topology editing, three-platform comparison and export.

Initial screen: step 0 selects AX650 / AX615 / AX637 and lets you import an existing ini or create a blank configuration.

#### Steps

- **1. Select the target platform**: in step 0 choose AX650 / AX615 / AX637; the platform determines `platform` and `[platform] PLAT_FORM` in the generated ini (runtime validates platform match via `[platform] PLAT_FORM`), plus channel/resolution limits used for validation.
- **2. Import an existing ini**: click `Choose File` and select `data/ini/<platform>/cfg_*.ini`, or paste the content into the text area below; click "Validate ini" to see errors/warnings/hints, then "Import to form".
- **3. Create from scratch**: click "New blank configuration" and add outputs one by one in step 3 with "+ Add path".
- **4. Global parameters (step 1)**: `tuning_bin_path`, `sns_drv_path`, `ppl_type`, `sync_mode`, `sync_fps`; usually leave defaults.
- **5. Sensor (step 2)**: set `sensor_num` and fill in each sensor's fields; use "Copy sensor0 to remaining" and then adjust hardware wiring (`nDevNode / nResetGpio / nRxDev / nDevId / nPipeId`, etc.).
- **6. Output channels (step 3)**: with "+ Add path" select a type:
  - Main stream (H.264/H.265 video)
  - Sub stream (smaller resolution video)
  - MJPEG snapshot (JPEG encoding)
  - Skeleton/vehicle detection (SKEL)
  - Motion detection (IVES)
  - User custom algorithm
  - Stitch canvas source (STITCH_SRC)

  "Duplicate last path" and "Random generate" are supported; the path table below shows sensor/grp/chn, resolution, func, codec, link/FBC/OSD, RTSP channel and renders the PPL topology diagram.

After importing an ini, the tool shows validation results and the path table, and draws the `Sensor -> IVPS -> VENC/SKEL/IVES -> RTSP` PPL topology.

The path table shows sensor/grp/chn, resolution and frame rate, func, codec, link/FBC/OSD, RTSP channel, plus auto-allocation results such as IVPS engine/filter, VENC group and memory estimate.

- **7. Validate (step 4)**: check errors/warnings; expand "Three-platform compatibility comparison" to validate the same topology against AX615/AX650/AX637 and catch capability overflows early.
- **8. Generate (step 5)**: click "Generate ini", edit the filename, then "Download .ini" or "Copy".
- **9. Deploy and run**: put the ini in `/opt/etc/` on the board and start `flex_vision -p /opt/etc/<cfg>.ini` as described in chapter 3.

### II. Using the ppl-create Skill

Location in the project: `data/skills/ppl-create/`. It lets an Agent create a standalone PPL scenario under `src/media_<scene>/` from natural-language requirements, including configuration generation, build checks and optional on-board verification; **it never modifies the baseline `media_front_ppl`**.

#### 1. Get the Skill (Choose One)

**Option A: point the Agent at the skill path (no installation)**

Open Claude Code in the flex_vision project root and tell the Agent:

```text
Please read and strictly follow data/skills/ppl-create/SKILL.md,
and create a new PPL scenario for me.
```

You can also provide the absolute path of the skill directory. If on-board verification is needed, also provide `data/skills/board_ai_test/`.

**Option B: install into the global Claude Code skills directory (recommended for long-term use)**

```bash
cd <sdk_root>/msp/sample/flex_vision

# Install ppl-create (installed as ppl-create per SKILL.md name)
# Also install board_ai_test for on-board verification
bash data/skills/install.sh board_ai_test ppl-create
```

The script installs symlinks into `~/.claude/skills/` by default; use copy mode if needed:

```bash
bash data/skills/install.sh --copy board_ai_test ppl-create
# Overwrite an existing installation (the old one is backed up as .bak.<time>)
bash data/skills/install.sh --force board_ai_test ppl-create
```

Verify after installation:

```bash
ls ~/.claude/skills/
# Should contain ppl-create and the directory corresponding to board_ai_test
```

After installation, open Claude Code in the flex_vision project root and type `/ppl-create`, or say "use the ppl-create skill to create a PPL scenario". If the client does not load the skill automatically, you can still say "read `data/skills/ppl-create/SKILL.md` and follow it strictly".

#### 2. Preparation

- Start in the flex_vision project root (the directory containing `src/media_front_ppl/` and `Makefile.dynamic`).
- The platform (AX615 / AX650 / AX637) and project root are resolved automatically by the Agent, which also runs fact generation and build-state detection automatically — **you do not need to run `factgen.sh` / `resolve.py` manually**.
- If the platform or project root cannot be determined, the Agent asks only once.
- Temporary files for the skill go under `data/skills/tmp/ppl-create/<scene>/` (override with the `PPL_TMP_ROOT` environment variable).

#### 3. Describe Requirements in Natural Language

No YAML needed up front. Describe the business intent directly; suggested details:

- **Target platform**: AX615 / AX650 / AX637 (or a build key such as `AX650_emmc`)
- **Scenario purpose**: single-camera IPC, multi-camera sync, dual-camera PiP, e-zoom, stitching, snapshot, etc.
- **Sensor**: model, count, wiring (if known)
- **Output paths**: count and specs of main stream / sub stream / JPEG / SKEL / IVES / user custom tap
- **Resolution, frame rate, codec, bitrate**, and connection mode (`link=1` or `link=0`)
- **Output method**: RTSP / UVC, port, channel number
- **Constraints and acceptance**: latency, memory, OSD/RGN, sync mode, whether to verify on board
- Items you are unsure about can be omitted; the Agent will ask follow-up questions.

Examples:

```text
Create an AX650 scenario with ppl-create:
2x IMX678, 4K30 H.265 main stream + 1x SKEL 1280x720@15, output RTSP.
```

```text
Create an AX615 scenario with ppl-create:
1x SC438HAI, 2688x1520@30 H.265 main stream + 720x576@30 H.264 sub stream + JPEG snapshot,
output RTSP.
```

```text
Create an AX637 scenario with ppl-create:
1x OG05B10, 2592x1944@30 H.264 main stream, output RTSP.
```

> Note platform differences: AX637 does not support SKEL / IVES / H.265 / Stereo / SerDes and has a VENC limit of 8; AX615 does not support Stereo / SerDes / TCM / PWM; AX650 has the full feature set. The Agent validates against `platform_caps` and reports any overflow.

#### 4. Agent Parses and Generates the Requirement Card

1. The Agent checks whether requirements are complete (source → processing → output, platform capabilities, resources, connection mode) and asks about anything missing.
2. Once complete, it generates a requirement card YAML (`input/<scene>.yaml`) containing:
   - Platform / board, project root, build state
   - Sensor count, model, wiring (dev / pipe / RX / I2C / lane / master-slave)
   - Processing topology and per-path output specs
   - Output method and acceptance criteria

The requirement card is the **single confirmation baseline** for generation and acceptance.

#### 5. Confirm the Requirement Card

Review and confirm the requirement card (or reply with fields to change). Key points:

| Item | What the user confirms |
|---|---|
| Sensor | Count, model, wiring (dev/pipe/RX/I2C/lane), master/slave |
| Topology | Processing per sensor, number of outputs, link/frame mode |
| Output | RTSP/UVC, codec, resolution, frame rate, bitrate |
| Constraints | Platform/board, latency, memory, sync, OSD/algorithm switches |
| Acceptance | Expected logs, /proc counters, RTSP pullable, frame rate/drops |

After confirmation, the Agent strictly follows the requirement card; for later adjustments, update the card first and regenerate.

#### 6. Generate the PPL Automatically After Confirmation

The Agent performs these steps automatically:

1. Generate a deterministic plan (`data/skills/tmp/ppl-create/<scene>/plan.md`, etc.)
2. Generate scenario code: `src/media_<scene>/` (6 fixed files + optional `sdk_hal_add_*.c/h` + scenario docs)
3. Generate the scenario ini into the temporary directory (`data/skills/tmp/ppl-create/<scene>/`)
4. Run static checks, platform capability validation and consistency gates
5. Build: reuse the detected build project; if user selection or skipping the build is needed, it will be stated explicitly
6. If a board IP is provided and acceptance items are confirmed, call `board_ai_test` to run `flex_vision` on the board, collect logs / `/proc` and report results
7. On failure, iterate against the requirement card and logs until passing or a clear blocker is identified

#### 7. Final PPL Layout and Build

```text
src/media_<scene>/
├── media_cfg.c/h
├── media_flow.c/h
├── media_thread_base.c/h
├── media_imu.c/h          # minimal stub when unused
├── media_cmd.c/h
├── media_stereo.c/h       # minimal stub when unused
├── sdk_hal_add_*.c/h      # optional, scenario-local L3 additions
├── ppl_design.md
└── ppl_agent_adapt.md
```

```bash
# Default front-end scenario
make p=AX650_emmc clean all -j$(nproc)

# New scenario (adjust the platform build key; AX637 uses make PLAT=ax637_demo_only_emmc ...)
make p=AX650_emmc PPL_SCENARIO=<scene> clean all -j$(nproc)
```

- `PPL_SCENARIO` is the only scenario selector, defaulting to `front_ppl`; switching scenarios requires `clean`.
- The scenario ini is a runtime artifact; copy it to `/opt/etc/` on the board and load it with `flex_vision -p /opt/etc/<ini>`.
- The 6 fixed filenames must not be changed; extra sources are limited to `sdk_hal_add_*.c`.
- Do not modify `src/media_front_ppl/`, `src/sdk_hal/`, `src/common/` or existing `data/ini/` directly; create a new standalone scenario through the skill.

## 5. Architecture and Compatibility Design

### 5.1 Layered Architecture

The project has four layers: L1 process entry, L2 scenario layer, L3 SDK adaptation layer and L4 common layer. L1/L2/L4 code is identical across all three platforms; L3 headers are identical while implementations differ by platform macros.

![flex_vision four-layer architecture and code organization](docs/architecture_4layer.en.svg)

### 5.2 Layer Responsibilities

| Layer | Directory | Responsibilities | Cross-platform consistency | SDK/AX coupling |
|---|---|---|---|---|
| L1 | `src/main.c` | Process entry, `-p/-c/-h` arguments, signals and lifecycle | Identical across platforms | Fully decoupled |
| L2 | `src/media_<scene>/` | Scenario configuration, flow orchestration, threads, CMD, IMU / Stereo / TSF sync (currently `media_front_ppl`) | Identical across platforms | Only includes L3 public headers |
| L3 | `src/sdk_hal/` | AX SDK module wrappers (base / sensor / ivps / venc / skel / ives / rgn / audio / stereo / multigridedisp / serdes / tsync), unified error codes | `.h` identical across platforms; `.c` differs by platform macros | **The only layer directly depending on AX SDK** |
| L4 | `src/common/` | Common capabilities: INI, CMD, RTSP, UVC, NT, IMU, bitmap, RVL, hardware adaptation (`com_hw_adapt`), etc. | Identical across platforms | Fully decoupled (pure C/POSIX) |

### 5.3 Compatibility Design Constraints

- **1. Code consistency**: L1, L2 and L4 code is identical across all platforms; L3 `.h` files are identical; platform differences exist only in L3 `.c`, `platform_caps.h` and `platform.mk`.
- **2. Header direction**: only L1/L2/L3 → L4 downward inclusion is allowed; L4 → L3/L2/L1 reverse inclusion is forbidden.
- **3. SDK/AX decoupling**: L1/L2/L4 do not include AX SDK headers, do not use `AX_*` types and do not call the SDK directly; L3 public headers only expose `APP_*` / `SDK_HAL_*` types and opaque handles.
- **4. Platform difference management**:
  - `src/sdk_hal/platform/<chip>/platform_caps.h`: `PLAT_HAS_*` (SKEL/IVES/SerDes/TCM/VSYNC/Stereo/TSF/GDC Work), `PLAT_MAX_*` (cameras/VIN/IVPS/VENC etc.; the platform VENC ceiling is also injected by `APP_MAX_VENC_CHN_NUM` in `platform.mk`), `PLAT_RGN_*`, `PLAT_VIN_ROTATION`, codec/FBC/link-memory capabilities;
  - `platform.mk`: platform sources, include paths and link libraries;
  - L3 `.c` selects implementations via `PLATFORM_AX615 / AX650 / AX637` compile macros; the HAL boundary translates `AX_ERR_*` into `APP_ERR_*`.
- **5. Scenario boundary**: new business logic creates only `src/media_<scene>/`; do not modify `media_front_ppl`, `src/sdk_hal/`, `src/common/`, existing `data/ini/` or `Makefile*`.
- **6. Build selection**: `Makefile.dynamic` selects SDK build layout, sources, includes and link libraries per platform; `PPL_SCENARIO` selects the L2 scenario (default `front_ppl`); switching scenarios requires `make clean`.
- **7. Data-driven first**: new scenarios prefer `[pathN]`; legacy ini files remain compatible. Platform capabilities are checked through `PLAT_*` macros, not `#ifdef` on platform in L2.

### 5.4 How to Read and Modify the Code

Suggested reading order following the call direction:

```text
src/main.c (L1)
  -> media_flow_setup() (L2)
     -> media_tsync_prepare() (L2, optional: AX637 TSF wireless sync)
     -> media_cfg_init() / media_cfg_* (L2 resource planning)
     -> sdk_hal_*_setup() (L3)
        -> common_sdk_hal / AX SDK (inside L3)
  -> media_thread_base / media_imu / media_stereo / media_tsync / media_cmd (L2 threads and commands)
  -> sdk_hal_*_teardown() / media_flow_teardown()
```

Modification boundaries:

- **Add business features**: modify only the 6 fixed files in `src/media_<scene>/`; compose them with existing `sdk_hal_*` APIs.
- **Add low-level capabilities**: prefer adding opaque handle + `setup/run/release/teardown` wrappers in L3; keep public headers SDK-neutral; update platform caps and `platform.mk`. L3/L4 are read-only layers and require controlled backport review.
- **Configuration only**: prefer changing existing keys in ini (resolution, frame rate, bitrate, switches); do not add keys unknown to the parser; parameters not expressible in ini should be written as `media_cfg.h` constants and documented.
- **Add a new scenario**: use `ppl-create`; do not modify `media_front_ppl` directly.
