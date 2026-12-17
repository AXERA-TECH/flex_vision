# flex_vision Code Architecture and PPL Scenario Development Guide

`flex_vision` is the reference media business project for the AX615 platform. It demonstrates the complete media pipeline from **Sensor/VIN input → IVPS processing → VENC/JPEG encoding → RTSP/NT/CMD output and debugging**. This document is for **developers and AI Coding Agents adding PPL scenario code**.

---

## Table of Contents

1. [Architecture Overview](#1-Architecture Overview)
2. [File Organization](#2-file-organization)
3. [L1 main application layer](#3-l1-main application layer)
4. [L2 media control layer](#4-l2-media control layer)
5. [L3 SDK HAL adaptation layer](#5-l3-sdk-hal-adaptation layer)
6. [L4 common support layer](#6-l4-common support layer)
7. [Typical N8 Scenario Deep Dive](#7-typical-n8-scenario-deep-dive)
8. [New PPL Scenario Development Guide](#8-new-ppl-scenario-development-guide)
9. [TCP CMD runtime control](#9-tcp-cmd-runtime control)
10. [Build and Deployment](#10-Build and Deployment)
11. [Code Conventions](#11-Code Conventions)
12. [Quick Locator Table](#12-Quick Locator Table)

---

## 1. Architecture Overview

### 1.1 Four-layer Architecture

```
+------------------------------------------------------------------------------+
| L1 main application layer                                                    |
| src/main.c                                                                   |
| argument parsing / signal handling / INI → COM_CFG_INI_S / lifecycle control |
+------------------------------------------------------------------------------+
                                       |
                                       v
+------------------------------------------------------------------------------+
| L2 media control layer                                                       |
| src/media_ctrl/                                                              |
| media_cfg(configuration) / media_flow(orchestration)                         |
| media_cmd(control) / media_thread(threads)                                   |
+------------------------------------------------------------------------------+
                                       |
                                       v
+------------------------------------------------------------------------------+
| L3 SDK HAL adaptation layer                                                  |
| src/sdk_hal/ + src/sdk_hal/common_sdk_hal/                                   |
| base / sensor / ivps / venc / ives / skel / audio / rgn                      |
+------------------------------------------------------------------------------+
                                       |
                                       v
+------------------------------------------------------------------------------+
| L4 common support layer                                                      |
| src/common/                                                                  |
| cfg_parse / cmd / file_opt / rtsp / nt / bitmap / area                       |
+------------------------------------------------------------------------------+
```

### 1.2 Calling Principles

| Layer | Responsibilities | Can call |
|------|------|--------|
| L1 | lifecycle control, does not directly call AX SDK | L2, L4 |
| L2 | business orchestration and configuration generation | L3, L4 |
| L3 | encapsulates AX SDK module interfaces (opaque handle) | L4, AX SDK |
| L4 | common basic capabilities (INI parsing, protocol, OSD bitmap) | none |

### 1.3 Core Startup Chain

```text
main()
 ├─ com_cfg_loadIni()       → INI → COM_CFG_INI_S
 ├─ media_cfg_init()        → hardcoded table + INI → MEDIA_CFG_S (containing all submodule Setup parameters)
 └─ media_flow_setup()      → calls the SDK HAL module by module to start the media pipeline
      ├─ sdk_hal_base_init            (SYS)
      ├─ sdk_hal_base_create_comvb    (VB Pool)
      ├─ sdk_hal_base_linkInit         (Link)
      ├─ sdk_hal_venc/skel/ives/audio_setup  (downstream module)
      ├─ com_rtsp_init                (RTSP)
      ├─ media_*_getStreamStart       (stream retrieval threads)
      ├─ sdk_hal_ivps_setup           (IVPS)
      └─ sdk_hal_sensor_init          (Sensor/VIN)
```

---

## 2. File Organization

```text
flex_vision/
├── Makefile                    # main build entry
├── Makefile.dynamic            # dynamic target build rules (source file list + library dependencies)
├── data/
│   ├── ini/                    # INI configuration templates (single flat format, one per sensor)
│   ├── sensor/<sensor>/        # Sensor adaptation artifacts (INI + .so + bin + adaptation report)
│   ├── res/                    # Logo, welcome audio and WAV test tone
│   ├── test/                   # automated test scripts
├── doc/
│   ├── 1.ai_coding/            # AI Coding auxiliary documents
│   │   ├── AGENTS_SAMPLE.md    # Sensor adaptation operation guide
│   │   └── cfg_template.ini    # INI template
│   ├── 2.turning_ini/          # historical sensor old-format INI reference data
│   └── 3.ppl_guild/            # PPL scenario development guide (this document)
├── inc/
│   └── app_define.h            # global error codes, common macros, logging and SAMPLE_CHECK
└── src/
    ├── main.c                  # L1 main application entry
    ├── media_ctrl/             # L2 media control layer
    │   ├── media_cfg.c/h       # ★ business configuration table (hardcoded IVPS/VENC/SKEL/IVES channel table)
    │   ├── media_flow.c/h      # ★ media start/stop flow orchestration + Mermaid flowchart
    │   ├── media_cmd.c/h       # TCP CMD service and runtime resolution/HDR/rotation switching
    │   └── media_thread.c/h    # ★ VENC/JPEG/IVES/SKEL/Audio/RGN/OSD threads
    ├── sdk_hal/                # L3 SDK HAL adaptation layer
    │   ├── sdk_hal_base.c/h    # SYS/VB Pool/Link management
    │   ├── sdk_hal_sensor.c/h  # Sensor/VIN lifecycle
    │   ├── sdk_hal_ivps.c/h    # IVPS Group/Channel management
    │   ├── sdk_hal_venc.c/h    # VENC encoding channels
    │   ├── sdk_hal_ives.c/h    # IVES MD motion detection
    │   ├── sdk_hal_skel.c/h    # SKEL/NPU inference
    │   ├── sdk_hal_audio.c/h   # Audio AI/AO
    │   ├── sdk_hal_rgn.c/h     # RGN OSD
    │   └── common_sdk_hal/     # SDK HAL common modules
    │       ├── common_sys.c/h      # SYS module initialization
    │       ├── common_cam.c/h      # Camera/NPU initialization
    │       ├── common_isp.c/h      # ISP registration/3A
    │       ├── common_vin.c/h      # VIN/MIPI encapsulation
    │       ├── common_hw.c/h       # hardware configuration
    │       ├── common_nt.c/h       # NT debug service
    │       ├── common_venc.c/h     # VENC common configuration
    │       ├── common_arg_parse.c/h # command-line argument parsing
    │       ├── common_config.h     # common macros/constants
    │       └── common_type.h       # common types
    └── common/                 # L4 common support layer
        ├── com_cfg_parse.c/h   # ★ INI parsing → COM_CFG_INI_S
        ├── com_cmd.c/h         # CMD text protocol utilities
        ├── com_file_opt.c/h    # file operation encapsulation
        ├── com_nt.c/h          # NT debug service encapsulation
        ├── com_rtsp.c/h        # RTSP streaming encapsulation
        ├── com_bitmap_gen.c/h  # OSD character bitmap generation
        └── com_areasize_cal.c/h # OSD coordinate/size calculation
```

> Files marked with ★ are the **files that should be modified first when adding a new PPL scenario**.

---

## 3. L1 main application layer

**File**: `src/main.c`

| Function | Role |
|------|------|
| `main()` | Entry: banner → argument parsing → signal registration → load INI → `media_cfg_init()` → `media_flow_setup()` → main loop → `media_flow_teardown()` → `media_cfg_deinit()` |
| `main_parse_args()` | Parses `-p` (INI path, required), `-r` (LoadRaw mode), `-h` (help) |
| `main_register_signal()` | Registers `SIGINT/SIGTERM/SIGQUIT`, ignores `SIGPIPE` |

L1 does not directly combine SDK business; it only performs lifecycle control.

---

## 4. L2 media control layer

### 4.1 Core data structure relationships

```
COM_CFG_INI_S (INI parsing result)
    │
    ├── stCamera[]     ← [sensorN] section
    ├── stVencChn[]    ← [EncodeChnN] section
    └── u8CamCnt
         │
         ▼ media_cfg_init()
MEDIA_CFG_S (configuration table, hardcoded + INI driven)
    │
    ├── pstSensorArgs      → SDK_HAL_SENSOR_INIT_ARGS_S  (Sensor parameters)
    ├── pstVencArgs         → SDK_HAL_VENC_SETUP_ARGS_S   (VENC parameters)
    ├── pIvpsChnCfg         → MEIDA_CFG_IVPS_CHN_CFG_S[]  (★ IVPS Pipeline orchestration)
    ├── pstSkelArgs         → SDK_HAL_SKEL_SETUP_ARGS_S
    ├── pstIvesMdArgs       → SDK_HAL_IVES_MD_SETUP_ARGS_S
    ├── pstAudioAiArgs      → SDK_HAL_AUDIO_AI_SETUP_ARGS_S
    ├── pstAudioAoArgs      → SDK_HAL_AUDIO_AO_SETUP_ARGS_S
    ├── pstRgnArgs          → SDK_HAL_RGN_SETUP_ARGS_S
    ├── pLinkTable          → SDK_HAL_LINK_TABLE_S       (inter-module Link)
    ├── pstPublicPoolArgs   → SDK_HAL_VB_POOL_ARGS_S     (public VB Pool)
    ├── pstPrivatePoolArgs  → SDK_HAL_VB_POOL_ARGS_S     (private VB Pool)
    ├── pRtspChnCfg         → COM_RTSP_CHN_CFG_S
    ├── pstNtCfg            → COM_NT_CFG_S
    └── stOutput            → MEDIA_CFG_OUTPUT_S         (channel count summary)
         │
         ▼ media_flow_setup()
MEDIA_CONTEXT_S (runtime global handle)
    ├── module handles (hBase/hSensor/hIvps/hVenc/hSkel/hIves/hAudioAi/hAudioAo/hRgn/hRtsp/hNt)
    ├── thread contexts (VENC/JPEG/IVES/SKEL/Audio/RGN independent per channel)
    └── bPublicPoolInited
```

### 4.2 `media_cfg.c/h` — configuration table generation ★

`media_cfg_init()` builds each module configuration according to the **hardcoded N8 scenario default table**; key subfunctions:

| Subfunction | Input | Output | New PPL needs change |
|--------|------|------|:---:|
| `media_cfg_mem_init()` | INI camCnt + resolution | VB Pool configuration (single-camera 5 / multi-camera 7 public Pools) | possible |
| `media_cfg_sensor_init()` | INI stCamera[] | `SDK_HAL_SENSOR_INIT_ARGS_S` | no |
| `media_cfg_ivps_init()` | INI resolution | **IVPS Pipeline channel table** | **★ yes** |
| `media_cfg_venc_init()` | INI stVencChn[] | `SDK_HAL_VENC_SETUP_ARGS_S` | possible |
| `media_cfg_skel_init()` | resolution | `SDK_HAL_SKEL_SETUP_ARGS_S` | possible |
| `media_cfg_ives_init()` | — | `SDK_HAL_IVES_MD_SETUP_ARGS_S` | possible |
| `media_cfg_audio_init()` | — | Audio AI/AO parameters | possible |
| `media_cfg_rgn_init()` | resolution | `SDK_HAL_RGN_SETUP_ARGS_S` | possible |
| `media_cfg_link_init()` | IVPS channel table | `SDK_HAL_LINK_TABLE_S` | **★ yes** |
| `media_cfg_rtsp_nt_init()` | VENC channel count | RTSP/NT configuration | possible |
| `media_cfg_parse()` | whole table | validity check + stOutput summary | no |

### 4.3 `media_flow.c/h` — flow orchestration ★

`media_flow_setup()` starts each module in the order of **Step 1~12**, with strict ordering dependencies between the 12 steps.

`MEDIA_FLOW_S` is the L1↔L2 interface:

```c
typedef struct {
    COM_CFG_INI_S   *pstComCfgIni;  // input: INI configuration
    MEDIA_CFG_S     *pstMediaCfg;   // input: media configuration table
    MEDIA_CONTEXT_S *pstMediaCtx;   // output: runtime context
} MEDIA_FLOW_S;
```

### 4.4 `media_thread.c/h` — thread management

Each business thread is designed to be **independent per channel**, supporting single-channel switching at runtime:

| Thread type | Start/stop interface |
|---------|---------|
| VENC H26x stream retrieval | `media_venc_getStreamStart/Stop()` + `media_venc_chn_*` |
| JPEG stream retrieval | `media_jpeg_getStreamStart/Stop()` |
| IVES MD frame retrieval | `media_ives_ivps_getFrameStart/Stop()` + `media_ives_ivps_chn_*` |
| SKEL inference | `media_skel_ivps_getFrameStart/Stop()` + `media_skel_ivps_chn_*` |
| Audio AI stream retrieval | `media_audio_getStreamStart/Stop()` |
| Audio AO playback | `media_audio_pushStreamStart/Stop()` |
| RGN time refresh | `media_rgn_timeUpdateStart/Stop()` |

### 4.5 `media_cmd.c/h` — TCP CMD control

The CMD service listens on port `APP_CMD_PORT = 9090`. It supports the `status/help/quit/switch_res/switch_hdr/switch_rot` commands.

---

## 5. L3 SDK HAL adaptation layer

All modules use the **opaque handle** mode: `*_setup(args) → handle`, `*_teardown(handle)`.

| Module | File | Core interfaces |
|------|------|---------|
| SYS/VB/Link | `sdk_hal_base.c/h` | `init()` / `deinit()` / `create_comvb()` / `linkInit()` |
| Sensor/VIN | `sdk_hal_sensor.c/h` | `init()` / `deinit()` / `setattr()` / `get_camera_cfg()` |
| IVPS | `sdk_hal_ivps.c/h` | `setup()` / `teardown()` / `setchnparams()` / `getFrame()` |
| VENC | `sdk_hal_venc.c/h` | `setup()` / `teardown()` / `getStream()` / channel start/stop |
| IVES MD | `sdk_hal_ives.c/h` | `setup()` / `teardown()` / `process()` |
| SKEL/NPU | `sdk_hal_skel.c/h` | `setup()` / `teardown()` / `sendFrame()` |
| Audio | `sdk_hal_audio.c/h` | AI capture and encoding / AO decode and playback |
| RGN/OSD | `sdk_hal_rgn.c/h` | `setup()` / `teardown()` / `update()` |

---

## 6. L4 common support layer

### 6.1 `com_cfg_parse.c/h` — INI parsing ★

Core data structures (one-to-one correspondence with the INI file):

```c
// Sensor configuration (corresponds to INI [sensorN])
typedef struct {
    AX_CHAR strTuningBin[APP_PATH_LEN];  // sensorTuningBinName
    AX_CHAR strSensorObj[APP_NAME_LEN];  // nSensorObjName
    AX_CHAR strSensorLib[APP_NAME_LEN];  // nSensorLibName
    AX_U32  u32SettingIndex;            // nSettingIndex
    AX_S32  eMasterSlaveSel;            // 0=master, 1=slave
    AX_U32  u32BusType;                 // 0=I2C, 1=SPI
    AX_U32  u32DevNode;                 // I2C device node number
    AX_U32  u32SnsClkIdx;              // MCLK clock source
    AX_U32  u32SnsClkRate;             // MCLK frequency (Hz)
    AX_U32  u32RxDev;                  // MIPI RX device number
    AX_U32  u32DevId;                  // VIN Dev
    AX_U32  u32PipeId;                 // VIN Pipe
    AX_S32  eInputMode;                // MIPI/SUBLVDS/LVDS/HISPI/SLVS
    AX_S32  ePhyMode;                  // DPHY/CPHY
    AX_S32  eLaneNum;                  // 2 or 4
    AX_U32  u32DataRate;               // Mbps
    AX_U32  nDataLaneMap[4];           // data lane physical mapping
    AX_U32  nClkLane[2];               // clock lane physical mapping
    AX_U32  u32Width;                  // image width
    AX_U32  u32Height;                 // image height
    AX_S32  eSnsOutputMode;            // 0=Normal(SDR), 1=Dol(HDR)
} COM_CFG_SENSOR_SINGLE_S;

// VENC channel configuration (corresponds to INI [EncodeChnN])
typedef struct {
    AX_S32 nEncoderType;  // 0=H264, 1=H265, 2=JPEG
    AX_S32 enRcMode;      // 1=CBR, 2=VBR, 3=AVBR, 5=CVBR, 6=FIXQP
    AX_U32 u32Bitrate;    // Kbps
} COM_CFG_VENC_CHN_S;

// Complete INI configuration context
typedef struct {
    COM_CFG_SENSOR_SINGLE_S stCamera[APP_MAX_CAMERA_NUM];  // up to 4 cameras
    COM_CFG_VENC_CHN_S      stVencChn[APP_VENC_CHN_NUM];   // up to 4 channels
    AX_U8                   u8CamCnt;
} COM_CFG_INI_S;
```

### 6.2 Other common modules

| Module | Role |
|------|------|
| `com_cmd.c/h` | TCP text protocol: `rtrim()`, `send_text()`, `send_format()`, `appendf()` |
| `com_rtsp.c/h` | RTSP initialization/streaming: `init()` / `deInit()` / `SendVideo()` / `SendAudio()` |
| `com_nt.c/h` | NT Stream/Ctrl debug service |
| `com_file_opt.c/h` | file open/close/write |
| `com_bitmap_gen.c/h` | OSD character bitmap generation (time, string) |
| `com_areasize_cal.c/h` | coordinate/size scaling, align calculation |

---

## 7. Typical N8 Scenario Deep Dive

### 7.1 Business Topology (Mermaid)

```mermaid
flowchart LR
    classDef sensor fill:#f9f,stroke:#333,stroke-width:2px
    classDef isp    fill:#bbf,stroke:#333,stroke-width:2px
    classDef vpp    fill:#bfb,stroke:#333,stroke-width:2px
    classDef scl    fill:#ffcccc,stroke:#333,stroke-width:1px
    classDef vgp    fill:#ccffcc,stroke:#333,stroke-width:1px
    classDef chn    fill:#fff,stroke:#333,stroke-width:2px
    classDef venc   fill:#fcf,stroke:#333,stroke-width:2px
    classDef jenc   fill:#ffc,stroke:#333,stroke-width:2px
    classDef npu    fill:#cfc,stroke:#333,stroke-width:2px
    classDef ives   fill:#cff,stroke:#333,stroke-width:2px

    s["sensor 5M@30fps"]:::sensor
    ai["ai-isp rotation/MirrorFlip EIS/LDC"]:::isp
    vpp0["grp0(filter1) gdc online vpp"]:::vpp
    s --> ai --> vpp0

    vpp0 --> c0_s1
    subgraph C0[Ch0 · main stream]
        direction LR
        c0_s1["SCL grp0chn0 sharpen/rect"]:::scl
        c0_s2["SCL grp0chn3 bilinear"]:::scl
        c0_ch["chn0 5M@30fps FBC"]:::chn
        c0_ve["VENC0 H265"]:::venc
        c0_s1 --> c0_s2 --> c0_ch --> c0_ve
    end

    c0_ch -.->|cascade| c1_s1
    subgraph C1[Ch1 · snapshot]
        direction LR
        c1_s1["SCL grp0chn1 rect"]:::scl
        c1_vg["VGP grp0chn1 osd"]:::vgp
        c1_ch["chn1 5M@1fps FBC"]:::chn
        c1_je["JENC (VENC1) snapshot"]:::jenc
        c1_s1 --> c1_vg --> c1_ch --> c1_je
    end

    vpp0 --> c2_s1
    subgraph C2[Ch2 · sub stream]
        direction LR
        c2_s1["SCL grp0chn2 rect"]:::scl
        c2_s2["SCL grp0chn4 bilinear"]:::scl
        c2_ch["chn2 720x576@30fps FBC"]:::chn
        c2_ve["VENC2 H264"]:::venc
        c2_s1 --> c2_s2 --> c2_ch --> c2_ve
    end

    vpp0 --> c3_s1
    subgraph C3[Ch3 · NPU]
        direction LR
        c3_s1["SCL grp0chn3 bilinear"]:::scl
        c3_ch["chn3 1280x720@10fps FBC"]:::chn
        c3_np["NPU algorithm detection"]:::npu
        c3_s1 --> c3_ch --> c3_np
    end

    c3_ch -.->|cascade| c4_s1
    subgraph C4[Ch4 · IVES]
        direction LR
        c4_s1["SCL grp0chn4 bilinear"]:::scl
        c4_ch["chn4 256x128@5fps non-FBC"]:::chn
        c4_iv["IVES MD/OD"]:::ives
        c4_s1 --> c4_ch --> c4_iv
    end
```

### 7.2 IVPS Pipeline hardcoded configuration table (N8 scenario)

> This table is hardcoded in `media_cfg_ivps_init()` and is the core modification point for adding a new PPL scenario.

| Chn | Filter0 Purpose | Group/Chn | Resolution | FPS | Link | Cascade | VGP |
|-----|-------------|-----------|--------|-----|------|------|-----|
| 0 | VENC_MAIN (sharpen/rect) | grp0/chn0 | main camera resolution | 30 | ✅ | — | — |
| 1 | JPEG | grp0/chn1 | main camera resolution | 1 | ✅ | ✅ (←chn0) | Filter0 is SCL, Filter1 is VGP (inplace) |
| 2 | VENC_SUB | grp0/chn2 | 720×576 | 30 | ✅ | — | Filter1 is VGP (inplace) |
| 3 | NPU (SKEL) | grp0/chn3 | 1280×720 | 10 | — | — | — |
| 4 | IVES_MD | grp0/chn4 | 256×128 | 5 | — | ✅ (←chn3) | — |
| 5 | multi-camera extension VENC3 | — | — | — | ✅(multi-camera) | — | — |

### 7.3 Public VB Pool configuration table

> Hardcoded in `media_cfg_mem_init()`. Single-camera uses Pool[0-4] (5 pools), multi-camera additionally uses Pool[5-6] (7 pools in total).
> In multi-camera mode, the ISP→IVPS input of cam0 and cam1 uses independent Pools (Pool[0] and Pool[5]), each deciding its own resolution with no coupling.

| Pool | Purpose | Resolution | Format | Block count | FBC compression | Condition |
|------|------|--------|------|---------|:---:|:---:|
| 0 | cam0 ISP→IVPS input | cam0 main camera resolution | YUV420SP | 2 | ✅ LOSSY | always |
| 1 | Main stream (IVPS→VENC HSK) | cam0W × 128 | YUV420SP | 4 | ✅ LOSSY | always |
| 2 | Sub stream (IVPS→VENC HSK) | 720 × 576 | YUV420SP | 2 | ✅ LOSSY | always |
| 3 | SKEL (IVPS→NPU) | 1280 × 720 | YUV420SP | 2 | — | always |
| 4 | IVES (IVPS→MD) | 256 × 128 | YUV420SP | 2 | — | always |
| 5 | cam1 ISP→IVPS input | cam1 main camera resolution | YUV420SP | 2 | ✅ LOSSY | multi-camera |
| 6 | cam1 VENC HSK | cam1W × 128 | YUV420SP | 2 | ✅ LOSSY | multi-camera |

> **Design points**: Pool[0] serves only cam0 and is no longer allocated by merging `camCnt × 2`. In multi-camera scenarios, the ISP→IVPS path of cam1 independently uses Pool[5], avoiding the size mismatch caused by sharing a Pool when the two cameras have different resolutions.

### 7.4 Link binding table

> Automatically generated in `media_cfg_link_init()` based on the IVPS channel configuration.

```
[ISP out]   → [IVPS grp0 chn0]
[IVPS chn0] → [VENC chn0]  (main stream H265)
[IVPS chn1] → [VENC chn1]  (JPEG)
[IVPS chn2] → [VENC chn2]  (sub stream H264)
[IVPS chn3] → SKEL          (NPU inference)
[IVPS chn4] → IVES_MD       (motion detection)
```

---

## 8. New PPL Scenario Development Guide ★

### 8.1 Development workflow overview

```
Requirements analysis → Determine IVPS Pipeline → Modify media_cfg.c hardcoded table → Verify
                │
                ├── Confirm channel count, resolution, frame rate, Link method
                ├── Confirm whether to add VB Pools
                ├── Confirm whether to add VENC/SKEL/IVES channels
                └── Confirm whether RGN OSD needs adjustment
```

### 8.2 Files to modify (by priority)

| Priority | File | Modification content |
|:---:|------|---------|
| ★1 | `src/media_ctrl/media_cfg.c` | `media_cfg_ivps_init()` — modify the IVPS Pipeline hardcoded channel table |
| ★2 | `src/media_ctrl/media_cfg.c` | `media_cfg_mem_init()` — if VB Pools need to be added/adjusted |
| ★3 | `src/media_ctrl/media_cfg.c` | `media_cfg_venc_init()` — if VENC channel configuration needs adjustment |
| ★4 | `src/media_ctrl/media_cfg.c` | `media_cfg_rgn_init()` — if OSD region configuration needs adjustment |
| ★5 | `src/media_ctrl/media_cfg.c` | `media_cfg_link_init()` — the Link table adjusts automatically with the IVPS channels, usually no manual change needed |
| 6 | `src/media_ctrl/media_cfg.c` | corresponding `media_cfg_skel/ives/audio_init()` — if the corresponding module is involved |
| 7 | `data/ini/<platform>/cfg_<sensor>_xxx.ini` | Sensor INI configuration files |
| 8 | `src/media_ctrl/media_thread.c` | if a new stream retrieval / frame retrieval thread type is needed |
| 9 | `src/media_ctrl/media_cmd.c` | if a new CMD command is needed |
| 10 | `src/sdk_hal/sdk_hal_<module>.c` | if new SDK HAL encapsulation capabilities are needed |

### 8.3 Core modification point: IVPS channel configuration table

Location: `media_cfg.c` → `media_cfg_ivps_init()` function (around the L445-L600 region).

Each channel configures one `MEIDA_CFG_IVPS_FILTER_CFG_S`; key fields:

```c
typedef struct {
    AX_S32              s32IvpsGrp;       // IVPS Group ID (currently fixed grp0)
    AX_S32              s32IvpsChn;       // IVPS Channel ID (0-5)
    AX_S32              s32FilterId;      // Filter ID (0 or 1)
    AX_BOOL             bChnEnable;       // whether to enable
    APP_IVPS_CHN_FUNC_E eFunc;            // channel purpose: VENC_MAIN/JPEG/VENC_SUB/SKEL/IVES
    AX_U32              u32Width;         // output width
    AX_U32              u32Height;        // output height
    AX_U32              u32DstFps;        // target frame rate
    AX_BOOL             bLinked;          // whether to establish SDK Link
    AX_BOOL             bCascadePrevChn;  // whether to cascade the previous channel (previous channel output as current channel input)
    AX_BOOL             bVgpEngine;       // whether to use the VGP engine (for OSD overlay)
    AX_BOOL             bInplace;         // VGP in-place processing mode
    AX_BOOL             bFbcCompress;     // whether to enable FBC frame compression
} MEIDA_CFG_IVPS_FILTER_CFG_S;
```

**Configuration rules**:

| Scenario | `bLinked` | `bCascadePrevChn` | Description |
|------|:---:|:---:|------|
| encoding channel (to VENC) | ✅ 1 | — | needs Link to VENC to retrieve the stream |
| OSD overlay (JPEG snapshot image) | ✅ 1 | ✅ 1 (←chnN) | draw OSD on the main stream channel → cascade to JPEG snapshot |
| NPU/SKEL inference | ❌ 0 | — | Frame mode, `GetFrame` from the thread |
| IVES MD | ❌ 0 | ✅ 1 (←chnN) | Frame mode, `GetFrame` from the thread; in N8 chn4 cascades from chn3 (`media_cfg.c:572`) |

### 8.4 Hands-on example of adding a new PPL scenario

#### Scenario: add a "PIP multi-camera picture-in-picture" PPL

Requirements description:

- Dual Sensor input (sensor0 main camera + sensor1 secondary camera)
- sensor0 outputs 3 streams: main stream VENC0 + snapshot JENC + sub stream VENC2
- sensor1 outputs 1 stream: main stream VENC3 (picture-in-picture overlaid on the sensor0 frame)
- Attachment: RTSP + NT debugging

Core differences from single-camera N8:

| Difference | N8 (single-camera) | PIP (dual-camera) |
|--------|-----------|------------|
| Sensor count | 1 | 2 |
| IVPS Group | grp0 only | grp0 + grp1 |
| Chn5 (grp1/chn0) | disabled | enabled, sensor1 main stream → VENC3 |
| VB Pool[5] | — | cam1 ISP→IVPS input (cam1 resolution) |
| VB Pool[6] | — | cam1 VENC HSK (cam1W × 128) |
| Private Pool | 1 (sensor0 RAW) | 2 (sensor0 + sensor1 RAW) |

Modification steps:

**Step 1**: modify `media_cfg_ivps_init()` — enable Chn5

```c
// Chn0-4 remain unchanged (5 channels of sensor0)

// ★ Chn5: sensor1 main stream → VENC3 (multi-camera enable)
if (u8CamCnt > 1) {
    pIvpsChn[5].stIvpsFilter[0].s32IvpsGrp       = 1;       // grp1
    pIvpsChn[5].stIvpsFilter[0].s32IvpsChn       = 0;
    pIvpsChn[5].stIvpsFilter[0].s32FilterId      = 0;
    pIvpsChn[5].stIvpsFilter[0].bChnEnable       = AX_TRUE;
    pIvpsChn[5].stIvpsFilter[0].eFunc            = MEIDA_IVPS_CHN_FUNC_VENC_MAIN;
    pIvpsChn[5].stIvpsFilter[0].u32Width         = u32ExtW;  // cam1 resolution
    pIvpsChn[5].stIvpsFilter[0].u32Height        = u32ExtH;
    pIvpsChn[5].stIvpsFilter[0].u32DstFps        = MEDIA_FPS_MULTI_CAM;
    pIvpsChn[5].stIvpsFilter[0].bLinked          = AX_TRUE;
    pIvpsChn[5].stIvpsFilter[0].bFbcCompress     = AX_TRUE;
}
```

**Step 2**: modify `media_cfg_mem_init()` — add cam1 independent Pool

In multi-camera mode, the ISP→IVPS input of cam1 needs an independent VB Pool (Pool[5]) and cannot share Pool[0] with cam0:

```c
if (bMulti) {
    const AX_U32 u32ExtW = pstComCfgIni->stCamera[1].u32Width;
    const AX_U32 u32ExtH = pstComCfgIni->stCamera[1].u32Height;

    /* Pool[5]: cam1 ISP->IVPS input (cam1 resolution) */
    pPublicPool[5].u32Width       = u32ExtW;
    pPublicPool[5].u32Height      = u32ExtH;
    pPublicPool[5].u32WidthStride = u32ExtW;
    pPublicPool[5].nFmt           = AX_FORMAT_YUV420_SEMIPLANAR;
    pPublicPool[5].u32BlkCnt      = MEDIA_PUBLIC_POOL5_BLK_CAM1;
    pPublicPool[5].enCompressMode = AX_COMPRESS_MODE_LOSSY;
    pPublicPool[5].u32CompressLevel = 10;
    u32PoolCnt++;

    /* Pool[6]: cam1 VENC HSK */
    pPublicPool[6].u32Width       = u32ExtW;
    pPublicPool[6].u32Height      = 128;
    pPublicPool[6].u32WidthStride = u32ExtW;
    pPublicPool[6].nFmt           = AX_FORMAT_YUV420_SEMIPLANAR;
    pPublicPool[6].u32BlkCnt      = MEDIA_PUBLIC_POOL6_BLK_CNT;
    pPublicPool[6].enCompressMode = AX_COMPRESS_MODE_LOSSY;
    pPublicPool[6].u32CompressLevel = 10;
    u32PoolCnt++;
}
```

**Step 3**: modify `media_cfg_venc_init()` — enable VENC3

```c
// enable VENC chn3 for sensor1 main stream in multi-camera mode
if (u8CamCnt > 1) {
    pVencChn[3].bEnable = AX_TRUE;
}
```

**Step 4**: modify `media_cfg_link_init()` — add sensor1 Link

```c
// sensor1 (grp1) → VENC chn3
if (u8CamCnt > 1) {
    pLinkTable[linkCnt].hSrc  = hIvpsGrp1;     // grp1
    pLinkTable[linkCnt].hDst  = hVenc[3];
    linkCnt++;
}
```

**Step 5**: modify `media_cfg_sensor_init()` — sensor1 private Pool

Each of the two sensors has its own RAW Bayer private Pool (already looped over `u8CamCnt` in `media_cfg_sensor_init`, usually no extra modification needed).

**Step 6**: modify `media_flow_setup()` — sensor1 + grp1 initialization

```c
// sensor0 initialization
sdk_hal_sensor_init(0, ...);

// sensor1 initialization (multi-camera)
if (u8CamCnt > 1) {
    sdk_hal_sensor_init(1, ...);
    sdk_hal_ivps_setup(grp1, ...);   // grp1 IVPS setup
}
```

**Step 7**: verify — build and run

```bash
cd <msp_root>/sample/flex_vision
make p=AX615_nand clean; make p=AX615_nand
# run with a dual-camera INI configuration
./flex_vision -p /opt/etc/cfg_<sensor0>_<sensor1>_xxx.ini
```

### 8.5 Key constraints and checklist

- [ ] `nDevNode` must not conflict in dual-camera mode (sensor0 and sensor1 use different I2C nodes)
- [ ] `nRxDev` must not conflict in dual-camera mode (use different MIPI RX device numbers)
- [ ] `nDataLaneMap[0..3] + nClkLane[0..1]` total 6 values must not be duplicated
- [ ] `nSettingIndex` is either **0** — the sentinel that makes the driver auto-select a setting by W/H/RawType/SnsMode, since it only honours the value when `> 0` (e.g. `sc438hai.c:326-328`, same in sc835hai/sc235hai) — or a valid index into the sensor lib register group definition. **0 is legal**; do not reject it
- [ ] `nWidth/nHeight` must not be 0
- [ ] `eLaneNum` can only be 2 or 4
- [ ] `eSnsClkRate` must not be 0
- [ ] IVPS Channel numbers (s32IvpsChn) must not be duplicated (within the same Group)
- [ ] In Link mode the corresponding VENC/SKEL/IVES channel numbers must match
- [ ] VB Pool resolution must be ≥ the resolution actually used by downstream modules

---

## 9. TCP CMD runtime control

The CMD service listens on port `APP_CMD_PORT = 9090`; use `flex_vision -c status` to send a single command.

| Command | Description |
|------|------|
| `status` | print runtime status of Stream Channels, threads, VIN, VB Pool, Sensor, OSD, etc. |
| `help` | print CMD help information |
| `quit` | trigger graceful process exit |
| `switch_res <stream_chn> <width> <height>` | switch the resolution of a specified Stream Channel at runtime |
| `switch_hdr <sensor_id> <mode>` | switch SDR/HDR mode |
| `switch_rot <0\|90\|180\|270>` | switch VIN rotation angle |

### `switch_res` internal flow

1. validate parameters → query the Stream Channel mapping table
2. stop the corresponding stream retrieval / frame retrieval thread
3. stop the IVPS channel
4. destroy the downstream module channels (VENC/SKEL/IVES)
5. modify the IVPS pipeline filter resolution
6. refresh RGN/OSD position and size
7. rebuild downstream channels with the new resolution
8. restore the stream retrieval / frame retrieval thread → start the IVPS channel

---

## 10. Build and Deployment

### 10.1 Build

```bash
cd msp/sample/flex_vision
make p=AX615_nand clean; make p=AX615_nand
```

- Main entry: `Makefile` (calls `Makefile.dynamic`)
- Artifact: `flex_vision` (executable program)
- See `SRCS` in `Makefile.dynamic` for the source file list

### 10.2 Run

```bash
# Sensor mode
./flex_vision -p /opt/etc/cfg_sc850sl_single_4lan.ini

# Raw mode
./flex_vision -p /opt/etc/cfg_xxx.ini -r 1
```

| Parameter | Required | Description |
|------|:---:|------|
| `-p <path>` | ✅ | INI configuration file path |
| `-r <mode>` | — | LoadRaw mode: 0=Sensor (default), 1=Raw |
| `-h` | — | print help information |

### 10.3 Device Deployment

```text
/opt/bin/flex_vision             # executable program
/opt/etc/cfg_<sensor>_xxx.ini   # INI configuration files
/opt/etc/<tuning_bin>           # tuning bin
/opt/lib/libsns_<sensor>.so     # Sensor driver libraries
/opt/etc/skelModels             # SKEL model directory
```

---

## 11. Code Conventions

| Rule | Example |
|------|------|
| Structure types end with `_S` | `MEDIA_CFG_S` |
| Enumeration types end with `_E` | `APP_IVPS_CHN_FUNC_E` |
| Handle types are `*_HANDLE` | `SENSOR_HANDLE` |
| `AX_U32` uses the `u32` prefix | `u32Width` |
| `AX_S32` uses the `s32` prefix | `s32Ret` |
| `AX_BOOL` uses the `b` prefix | `bChnEnable` |
| Pointers use the `p` prefix | `pstMediaCfg` |
| Handles use the `h` prefix | `hSensor` |
| Error paths use `SAMPLE_CHECK()` or `SAMPLE_CHECK_GOTO()` |
| Logging uses `APP_LOG()` / `APP_LOG_ERR()` / `APP_LOG_WAR()` |
| Resource release follows "teardown in reverse order of setup" |
| L3 modules use the opaque handle mode |

---

## 12. Quick Locator Table

| Requirement | File to check first |
|------|--------------|
| Program startup arguments, exit process | `src/main.c` |
| INI configuration format and parsing | `src/common/com_cfg_parse.c/h` |
| **★ Add/modify IVPS Pipeline** | `src/media_ctrl/media_cfg.c` → `media_cfg_ivps_init()` |
| **★ Add/modify VB Pool** | `src/media_ctrl/media_cfg.c` → `media_cfg_mem_init()` |
| **★ Add/modify VENC/SKEL/IVES channels** | `src/media_ctrl/media_cfg.c` → corresponding `_init()` |
| **★ N8 business flowchart** | Mermaid comment at the top of `src/media_ctrl/media_flow.c` |
| Media pipeline start/stop order | `src/media_ctrl/media_flow.c` |
| TCP CMD extension | `src/media_ctrl/media_cmd.c/h` |
| Stream retrieval thread management | `src/media_ctrl/media_thread.c/h` |
| Sensor/VIN debugging | `src/sdk_hal/sdk_hal_sensor.c/h` |
| IVPS resolution and pipeline | `src/sdk_hal/sdk_hal_ivps.c/h` |
| RTSP streaming | `src/common/com_rtsp.c/h` |
| NT debug service | `src/common/com_nt.c/h` |
| OSD bitmap and size | `src/common/com_bitmap_gen.c/h`, `com_areasize_cal.c/h` |
| Sensor adaptation workflow | `doc/1.ai_coding/AGENTS_SAMPLE.md` |
| INI template | `doc/1.ai_coding/cfg_template.ini` |
| Historical sensor reference configuration | `doc/2.turning_ini/` |
| Sensor adaptation artifacts | `data/sensor/<sensor>/` |
