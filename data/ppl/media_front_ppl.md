# media_front_ppl -- AX650 typical front-end ppl (unified multi-camera implementation)

> Corresponds to design spec "AX650 Typical Sample Design Solution-0-1" section 3.2.1, typical front-end ppl.
> Merged from the original three implementation directories (single channel / front-end IPC / multi-grid); after the merge `src/` keeps
> **only `media_front_ppl`** (the old directories moved to `backup/removed_ppl_20261014/`).
> The current version targets **N cameras (N = ini `sensor_num`, 1 ~ 8)**; the same code covers
> single / dual / 4 / 5 / 6 / 7 / 8 cameras, and the whole channel table is derived from `sensor_num`.

- Build: `cd msp/sample/flex_vision && make p=AX650_emmc clean all install -j128`
  (`PPL_SCENARIO` defaults to `front_ppl`, so it need not be specified; **clean is mandatory when switching scenarios**,
  because the Makefile uses `notdir` to generate object names, so `media_cfg.c` from different scenarios compiles to the same-named `.o` and overwrites each other)
- One-step build + deploy: `./make.sh`
- Output: `msp/out/bin/flex_vision`
- Board/scenario: `AX650_emmc`; see `data/ini/` for reference ini files
  (8 cameras `cfg_og02c10_8cam_2lan.ini`, 6 cameras `cfg_og02c10_6cam_2lan.ini`,
  5 cameras `cfg_og02c10_5cam_2lan.ini`, single camera `cfg_og02c10_single_2lan.ini`)

---

## 1. Directory and layers

```
src/
├── main.c                     entry (parse ini, initialize, start media_flow)
├── common/                   L4 common support layer
│   ├── com_cfg_parse          ini parsing (sensor / Encode / StereoDepth / IMU)
│   ├── com_imu                IMU abstraction (SCS3302 / ICM42607 / ICM42652 / BMI088)
│   ├── com_stereo_tool      stereo tool (U16 depth map -> TURBO false-color BGR888)
│   ├── com_rtsp               pure C RTSP streaming wrapper (smolrtsp + RTSP session wrapper, see com_rtsp_lib)
│   ├── com_rtsp_lib/          RTSP library sources (smolrtsp stack + rtsp session/stream-send wrapper)
│   ├── com_uvc                stream output backend (USB gadget)
│   ├── com_cmd                local debug service (port 9090 command channel)
│   └── com_bitmap_gen etc.    OSD bitmap, region computation, file utilities
├── media_front_ppl/          ← L2 media control layer (the only ppl implementation)
│   ├── media_cfg.{c,h}         configuration build: VB pool / sensor / IVPS / Stereo / grid / VENC / UVC / link / RGN / SKEL / IVES
│   ├── media_flow.{c,h}        flow orchestration: setup/teardown, chaining the SDK HALs
│   ├── media_thread_base.{c,h} service threads: bitstream fetch, frame fetch to SKEL/IVES, grid composer, audio, RGN time refresh
│   ├── media_imu.{c,h}         IMU acquisition thread (split out of media_thread)
│   ├── media_stereo.{c,h}      stereo depth worker/output threads
│   └── media_cmd.{c,h}         local command service (9090)
└── sdk_hal/                  ← L3 SDK adaptation layer
    ├── sdk_hal_{base,sensor,ivps,multigridedisp,venc,skel,ives,audio,rgn,stereo}.c
    │   (multi-camera PWM sync API sdk_hal_sensor_sync_* shares the sensor file)
    └── common_sdk_hal/         AX650 sample common layer (common_cam/vin/isp/sys...)
```

The call direction is strictly one-way: `main.c → media_front_ppl → sdk_hal → common_sdk_hal / AX SDK`;
L2 does not call the AX SDK directly, and L1 does not call any interface below L3.

## 2. Link topology (N cameras)

```
sensor0..sensor(N-1)  ──MIPI RX──>  VIN dev / pipe / chn0 (source resolution NV12)
                                        │
                                        ▼
                                  IVPS grpN
                                   ├ chn0 main stream (source res) ──link──> VENC[N] ──> RTSP/UVC
                                   ├ chn1 grid tap (960x720) ──no link──   ┐
                                   ├ RGN  timestamp OSD (per main stream)  │
                                   ├ SKEL analytics tap (no link)          │
                                   └ IVES motion detection tap (no link)   │
                                                                          ▼
                                                    composer (TDP) stitches the canvas
                                                                          │
                                                       VENC[N] (UNLINK + SendFrame)
                                                                          │
                                                                     RTSP axstreamN
```

- **One IVPS group per sensor**, `sensor c → grp c`; no longer 3~4 groups split by cam.
- Main stream `chn0` uses **link** (fully hardware-direct VIN→IVPS→VENC); grid tap / SKEL / IVES /
  manual snapshot are all **non-link** channels, driven by user-space threads via `GetFrame/ReleaseFrame`.
- The grid canvas is a separate encode channel: the `N` main streams are numbered `0..N-1` and the grid is fixed at `N`.
- RTSP channel count = `N + 1` (`axstream0..axstreamN`); with `stream_out_mode = 1` it switches to UVC.
  With `[multiGrideDisplay] enable = 0` no grid is created and the RTSP channel count becomes `N` (`axstream0..N-1`).
- RTSP is provided by a **pure C library** (smolrtsp + rtsp session wrapper, `src/common/com_rtsp_lib`), port **8554**,
  session channel number = VENC channel number; live555/C++ is no longer required.

### 2.1 Position of stereo depth

The two sensors selected by `[StereoDepth] stereo_left / stereo_right` **do not enter the multimedia pipeline**
(no IVPS / VENC / SKEL / IVES); they only do VIN capture:

```
Left eye VIN chn0 ──┐
                    ├─> timestamp check (skew warns only) ─> sdk_hal_stereo_run
Right eye VIN chn0 ─┘        (CropResizeTdp / GDC mesh + NPU axstereo_pro.axmodel)
                              │ float disparity
                              ▼
                        U16 (U12.4) → 2-slot ring queue → output thread (statistics / first-frame dump)
                              └─ display=1: left-eye thumbnail + depth false color filled into the grid
```

- The depth thread **does not block** the video pipeline: inference and output are two threads; when the queue is full the oldest frame is overwritten and counted.
- With `display=1` the grid still keeps **N tiles**: the left-eye position shows the left thumbnail, the right-eye position shows the depth false-color image,
  and the remaining tiles are the video cameras.
- `nPtsTolMs` skew only warns (multi-camera sync is optional for now), and depth output continues.

### 2.2 IMU / audio

- IMU: `media_imu_getFrameStart()` starts before the video threads, enqueues each frame and prints statistics;
  with `[IMU] enable=0` it returns immediately and creates no thread. With `ppl_type=5` it enters IMU-only mode
  and never touches VIN/IVPS/VENC.
- Audio: AI→AENC→RTSP and ADEC→AO prompt tone are **auxiliary paths**; a setup failure only leaves a null handle
  and does not affect video streaming.

## 3. Resource numbering and derivation rules

| Resource | Rule | Description |
|---|---|---|
| VIN dev / pipe | ini `nDevId` / `nPipeId` | the multi-camera adapter's dev→RX is not an identity mapping, so numbers must match the actual wiring |
| VIN chn | one `chn0` per pipe (source resolution) | `u32PipeNum = 1`, `au32ChnNum[0] = 1` |
| IVPS grp | `cam index` (stereo cameras skipped) | each group has 2 outputs: `chn0` main stream + `chn1` grid tap |
| IVPS chn config count | 2 per video camera | one for the main stream + one for the grid tap |
| VENC | `0..N-1` main stream per camera; `N` grid | 6 cameras = 7 channels, 8 cameras = 9 channels |
| Grid columns | `N<=2 → N`, `N<=4 → 2`, `N<=6 → 3`, otherwise `4` | rows = `ceil(N / columns)` |
| tile size | `960 x round(960 * H / W)` | height is derived from the **actual capture aspect ratio**; 1600x1200 → 960x720 |
| canvas | `tileW * cols` x `tileH * rows` | allocated by the actual tile count only; every pixel is covered (no green border) |
| RGN | one timestamp OSD per main stream | handles must be contiguous `0..N-1` |
| Private RAW pool | 8 blocks per sensor | the OFFLINE + USER path needs enough blocks to support concurrent copy |
| Public VB pool | pooled by **distinct geometry** | 4K/source resolution, SKEL 2880x1620, SUB 1920x1080, IVES 640x360; block count multiplied by `N` |

> Public pools must be split by size: the AX650 allocator serves a request from the "smallest pool that fits",
> so declaring only a 4K pool makes 640x360 taps consume a 4K block and exhaust DDR with 8 cameras.

## 4. Key configuration items (ini)

| Section | Key keys | Purpose |
|---|---|---|
| `[path]` | `tuning_bin_path`, `sns_drv_path` | tuning bin and sensor driver library directory |
| `[ppl_des]` | `ppl_type` | 0=video pipeline, 1=back-end (reserved), 5=IMU only |
| `[sensor_top]` | `sensor_num`, `slave_sync`, `slave_sync_fps` | camera count, multi-camera sync topology and trigger frame rate |
| `[sensorN]` | `eDevMode` / `ePipeWorkMode` / `eFrameSrcType` | VIN working path: OG02C10 multi-camera = OFFLINE + MODE0 + USER |
| `[sensorN]` | `bSkipDevBindMipi` | multi-camera adapter skips `AX_VIN_SetDevBindMipi` |
| `[sensorN]` | `sdr/hdrDataRate`, `sdr/hdrSettingIndex` | MIPI rate and register set per SDR/HDR |
| `[Encode]` | `nEncoderType`, `enRcMode`, `u32Bitrate`, `stream_out_mode` | encoding and output backend (RTSP/UVC) |
| `[multiGrideDisplay]` | `enable` | **multi-grid canvas switch**: 1=create tile taps + composer + grid encode channel; 0=create no part of the grid chain (default=1) |
| `[StereoDepth]` | `enable`, `stereo_left/right`, `model_path`, `out_width/height`, `display` | stereo depth |
| `[IMU]` | `enable`, `chip_type`, `acc_odr/gyr_odr`, `ts_tick_hz` | IMU acquisition |

`data/ini/ax650/cfg_og02c10_{5,6}cam_2lan.ini` is the **unified template**: the four field classes (sensor / VENC /
StereoDepth / IMU) live in one file; adding or removing cameras only changes `sensor_num` and the `[sensorN]` sections.

## 5. Function organization

`media_cfg.c` (in call order):

| Order | Function | Responsibility |
|---|---|---|
| 1 | `media_cfg_mem_init` | public VB pool (split by distinct geometry, block count multiplied by sensor count) |
| 2 | `media_cfg_sensor_init` | private RAW pool + `SDK_HAL_SENSOR_CFG_S` (sensor/MIPI/Dev/Pipe/Chn) |
| 3 | `media_cfg_ivps_init` | one IVPS group per video camera: main stream chn0 + grid tap chn1 |
| 4 | `media_cfg_stereo_init` | parse left/right eye, model/mesh paths, output size and display switch |
| 5 | `media_cfg_griddisp_init` | grid canvas: column count adapts to tile count, height derived from the capture aspect ratio |
| 6 | `media_cfg_venc_init` | `N` main streams + 1 grid (UNLINK) encode channel |
| 7 | `media_cfg_uvc_init` | UVC per-channel configuration table (used when `stream_out_mode=1`) |
| 8 | `media_cfg_skel_init` / `media_cfg_ives_init` / `media_cfg_audio_init` | analytics / motion detection / audio |
| 9 | `media_cfg_rgn_init` | one timestamp OSD per main stream |
| 10 | `media_cfg_link_init` | link table for VIN→IVPS→VENC |
| 11 | `media_cfg_jpeg_manual_init` | manual snapshot tap parsing |
| 12 | `media_cfg_rtsp_nt_init` / `media_cfg_parse` | RTSP/NT and normalized output |

`media_thread_base.c`: `media_venc_chn_getStreamThread` (H26x→RTSP/UVC),
`media_jpeg_getStreamThread` (JPEG→file), `media_skel_ivps_chn_getFrameThread`,
`media_ives_ivps_chn_getFrameThread`, `media_griddisp_thread` (fetch N taps +
depth visualization frames → `sdk_hal_multigridedisp_compose` → `sdk_hal_venc_sendFrame`),
`media_jpeg_manual_thread` (on-demand single-frame snapshot), `media_rgn_timeUpdateThread` (OSD timestamp),
`media_audio_*Thread` (audio send/receive).

`media_imu.c`: `media_imu_getFrameThread` (IMU acquisition + sample rate statistics),
`media_imu_getFrameStart/Stop` (create/destroy the instance per [IMU] enable).

`media_stereo.c`: `media_stereo_worker_thread` (fetch left/right frames → inference → enqueue),
`media_stereo_output_thread` (statistics/first-frame dump), `media_stereo_viz_lock/unlock`
(mutual exclusion on the visualization frame with the grid compose thread).

`media_cmd.c` (port 9090, also `./flex_vision -c "<cmd>"`):

| Command | Description |
|---|---|
| `status` | prints each link bridge (`cam-dev-pipe-chn-ivpsgrp-ivpschn-downstream`) and thread statistics |
| `capjpeg [<sensor_id>]` | trigger one manual snapshot (`AX_VENC_JpegEncodeOneFrame`, no encode channel required) |
| `dumpjpeg` | print JPEG thread status |
| `switch_rot <0\|90\|180\|270>` | switch VIN chn0 rotation at runtime |
| `switch_res <ivps_chn> <w> <h>` | change IVPS channel resolution at runtime |
| `switch_hdr <SensorID> <Mode>` | SDR(1)/HDR2X(2) switch (camera off/on) |
| `help` / `quit` | help / quit |

## 6. Board validation

### 6.1 Dual-camera os08a20 baseline (2026-10-15, x.x.x.x)

| Item | Result |
|---|---|
| VENC0/1/2/3/4 | 132883 / 133106 / 133287 / 133569 / 53916 frames, `FrmEnc` keeps increasing, `DropCnt=0` |
| VENC4 (multi-grid) | 1920x540 @10.58fps, no green screen |
| VIN | dev0 / dev4 `OutFrmDrop=0`, about 30.03fps each |
| RTSP | `rtsp://<ip>:8554/axstream0..4`, logs show ERROR 0 |

### 6.2 Multi-camera OG02C10 (measured 2026-10-28, x.x.x.x)

Board: AX650A_Demo + ADP_RX_DPHY_8X2LANE (8-camera adapter), OG02C10 1600x1200 RAW10 2-lane SDR,
`slave_sync = 2` (PWM35, `ax_vsync_ctrl.ko` loaded).

**Hardware conclusion (from probing each camera one by one)**: dev→RX is an **identity mapping** (devN → RXN),
**the dev3 / dev4 positions produce no frames** (`InFrmCnt` stays 0 in `/proc/ax_proc/vin/statistics`),
the other dev0/1/2/5/6/7 run at a normal 30fps. The earlier "4↔5 swapped" statement does not hold on this board.

| Case (ini) | Result |
|---|---|
| 6-camera `cfg_og02c10_6cam_2lan.ini` | 6 main streams VENC0..5 all at 29.8~30.8fps, 1600x1200 H265, about 3.8~4.2Mbps, `DropCnt=0`; grid VENC6 29.8fps, 2880x1440; RTSP `axstream0..6`; only 1 ERROR in the log (missing AO prompt tone file path, unrelated to video) |
| 5-camera stereo `cfg_og02c10_5cam_2lan.ini` | sensor0/1 as left/right eyes: depth `9.1fps`, `processed=500 dropped=0 timeout=0 fail=0 pts_warn=0`, first frame dumped to `/tmp/stereo_depth_640x384_u16.bin` (491520B); 3 main streams + grid (2880x1440, `/tmp/ivps_canvas_first.nv12` 6220800B) all normal |
| single camera os08a20 `cfg_os08a20_single_4lan.ini` | x.x.x.x: VENC0 3840x2160 30.77fps, about 8.3Mbps; grid VENC1 960x540 30.77fps; missing audio codec degrades automatically without affecting streaming |
| 4-camera imx678 `cfg_imx678_quad_4lan.ini` | x.x.x.x: dev0/2/4/6 four VIN channels at 30fps each; VENC0..3 4K H265 about 20fps, 6.1~6.4Mbps; grid VENC4 1920x1080 about 20fps; 5 RTSP streams can be pulled |

**Stereo PTS skew**: after enabling PWM sync `pts_warn=0` (a single occasional hit is normal jitter); the left/right eye timestamps
always stay within `pts_tol_ms`, showing the 1-PWM → N-slave sync chain is effective for depth.

**RTSP (after the 2026-10-28 migration to the C library)**: all three boards were measured with `ffprobe/ffmpeg` and could pull streams
(`rtsp://<ip>:8554/axstreamK`, H265 + first-channel PCM A-law audio track); the grid stream decodes with `ffmpeg -f null`.

**Multi-camera must use** **OFFLINE dev + MODE0 pipe + USER frame copy**, and skip `AX_VIN_SetDevBindMipi`;
this is the official path of the SDK 8-camera sample. When `/dev/ax_vsync_ctrl` is missing it falls back to free-run automatically.

> Note: x.x.x.x became unreachable after `reboot` (ping/telnet/ssh all failed) and could not take part in this re-test;
> it needs a manual power cycle on site. After testing, the processes on the test boards exited gracefully and SDK resources were released normally.

## 7. Known limitations / follow-up

1. Multi-camera sync currently depends on an external PWM35 and kernel modules; per-sensor phase calibration is not done;
   stereo in free-run has a fixed phase offset, and `pts_tol_ms` skew only warns.
2. Manual snapshot works in full-frame mode; the ROI fields (`bCropEnable` / `s16CropX/Y` / `u16CropW/H`)
   are reserved, and after NPU integration the encode can be cropped to the target box.
3. UVC output is produced by the in-process gadget builder (`src/common/com_uvcg.c`), so no board-side
   gadget script is needed; some Type-C ports
   enumerate abnormally (see memory/debug records) and it is not the default output.
4. The audio path code is ready, but long-run board stability still needs re-testing.

See the debug records: `doc/front_ppl_debug_record.md`, `doc/8cam_og02c10_bringup_record.md`.
