# DigiAcq Client

Windows viewer for the DigiAcq multi-camera acquisition board. It displays the
6-camera mosaic, the stereo depth map and the IMU attitude in a single window,
with optional sub-millisecond time alignment between all three streams.

---

## Table of contents

- [Quick start](#quick-start)
- [What you need](#what-you-need)
- [Installation](#installation)
- [First run](#first-run)
- [Command-line reference](#command-line-reference)
- [Reading the window](#reading-the-window)
- [Synchronised vs unsynchronised mode](#synchronised-vs-unsynchronised-mode)
- [IMU calibration](#imu-calibration)
- [Troubleshooting](#troubleshooting)
- [Uninstalling](#uninstalling)
- [For developers](#for-developers)

---

## Quick start

If you already have the release folder on your machine:

```powershell
# 1. Check your hardware is visible
.\DigiAcqClient.exe --list-devices
.\DigiAcqClient.exe --list-com-ports

# 2. Verify the program itself (no hardware needed)
.\digi_selftest.exe

# 3. Run it
.\DigiAcqClient.exe --sync pts --imu-port COM3
```

Replace `COM3` with the port printed by `--list-com-ports`.

If anything fails to start, run `setup.bat` first — see
[Installation](#installation).

---

## What you need

### Hardware

| Item | Detail |
|---|---|
| Acquisition board | DigiAcq board over a single USB connection |
| Depth stream | 640 × 384 @ 30 fps, RVLD-compressed |
| Colour stream | 2880 × 2160 @ 30 fps MJPEG (6-camera mosaic) |
| IMU | BMI088 or SCS3302 over USB CDC serial, 921600 baud |

The board enumerates as **two UVC cameras with the same name** plus one COM
port. That is expected: the two cameras are distinguished by resolution
(2880×2160 for colour, 640×384 for depth), not by name.

### Operating system

Windows 10 or Windows 11, **64-bit**.

No vendor drivers are required. The camera streams use the UVC driver that ships
with Windows, and the IMU uses the built-in USB CDC driver.

### Software

| Component | Needed for | Installed by |
|---|---|---|
| Visual C++ 2015–2022 Redistributable (x64) | Running the program | `setup.bat` |
| OpenCV runtime DLLs | Running the program | Included in the release folder |
| Python 3.8+ *(optional)* | IMU bias calibration only | Not required to view |

The viewer does **not** need Python, OpenCV SDK, CMake or Visual Studio.

---

## Installation

### Option A — one-click setup (recommended)

1. Copy the whole release folder to the target PC. Any location works; avoid
   paths with non-ASCII characters if you can.
2. Right-click **`setup.bat`** → **Run as administrator**.
3. Wait for the script to finish. It prints a summary and, on success, offers to
   launch the viewer.

The script is idempotent — running it twice is harmless. It performs these steps:

| Step | What it does | If it fails |
|---|---|---|
| 1 | Checks Windows version and CPU architecture | Stops with a clear message |
| 2 | Verifies the runtime DLLs sit next to the executable | Stops; the package is incomplete |
| 3 | Detects whether the VC++ runtime is already present | Continues, installs if missing |
| 4 | Downloads and installs `vc_redist.x64.exe` | Falls back to a manual download link |
| 5 | Runs `digi_selftest.exe` to prove the install works | Prints the failing checks |
| 6 | Enumerates cameras and COM ports | Warns only; hardware can be plugged in later |

No step requires you to make a decision. The only prompt is the final
"choose how to start" question, and pressing Enter accepts the default.

#### Running setup unattended

For a build server or a remote session, set `DIGI_NO_PAUSE=1` before invoking
the script. It then completes without prompting and prints device information
instead of launching the viewer:

```powershell
$env:DIGI_NO_PAUSE = "1"
cmd /c setup.bat
```

Without that variable the script assumes a human is present. That distinction
matters: if a caller with no console reaches the launch step, the viewer would
start and wait forever for a keypress that never arrives.

### Option B — manual setup

If you cannot run the script (no internet, locked-down machine):

1. Install the VC++ runtime:
   <https://aka.ms/vs/17/release/vc_redist.x64.exe>
2. Confirm these three files are in the same folder:
   - `DigiAcqClient.exe`
   - `opencv_world4140.dll`
   - `opencv_videoio_ffmpeg4140_64.dll`
3. Run `.\digi_selftest.exe` — every line should read `PASS`.

### Files in the release folder

| File | Required | Purpose |
|---|---|---|
| `DigiAcqClient.exe` | **yes** | The viewer |
| `opencv_world4140.dll` | **yes** | Image processing and display |
| `opencv_videoio_ffmpeg4140_64.dll` | **yes** | Video backend |
| `digi_selftest.exe` | no | Verifies the installation without hardware |
| `digi_replay.exe` | no | Replays recorded samples offline |
| `setup.bat` | no | One-click installer |
| `imu_calibration.json` | no | IMU bias values; the viewer runs without it |
| `README.md` | no | This file |

Total size is about 106 MB, almost entirely the two OpenCV libraries.

---

## First run

### Step 1 — find your devices

```powershell
.\DigiAcqClient.exe --list-devices
```

You should see two entries named `UVC Camera`, one offering `2880x2160 MJPG` and
one offering `640x384 YUY2`. If you also see `Integrated Camera` or similar,
that is your laptop's built-in webcam and it will be skipped automatically.

```powershell
.\DigiAcqClient.exe --list-com-ports
```

The IMU appears as `USB Serial Device` (on a Chinese-locale Windows the same entry
reads `USB 串行设备`). Note the COM number — it changes when you use a different USB
port.

### Step 2 — verify the installation

```powershell
.\digi_selftest.exe
```

This runs 120 checks against the decoding and pairing logic and needs no
hardware. The last line must be `ALL PASS`.

### Step 3 — start the viewer

Unsynchronised (lowest latency, each panel shows its own newest frame):

```powershell
.\DigiAcqClient.exe --imu-port COM3
```

Synchronised (all three panels show the same capture instant):

```powershell
.\DigiAcqClient.exe --sync pts --imu-port COM3
```

To view video only, omit `--imu-port`.

---

## Command-line reference

### Common options

| Option | Default | Description |
|---|---|---|
| `--imu-port COM<n>` | none | Serial port for the IMU. Without it, the IMU panel stays blank |
| `--sync pts` | off | Pair colour, depth and IMU by timestamp |
| `--no-color` | off | Do not open the mosaic |
| `--no-depth` | off | Do not open the depth stream |
| `--no-imu` | off | Do not open the IMU |
| `--color-count N` | 8 | Cameras in the mosaic: ≤4 → 2×2, ≤6 → 3×2, else 3×3 |
| `--display-scale F` | 1.0 | Window scale, e.g. `0.5` for a small window |
| `--max-frames N` | 0 | Exit after N frames and save `last_frame.png` |

### Device selection

| Option | Default | Description |
|---|---|---|
| `--color-index N` | 0 | Force the colour camera index |
| `--depth-index N` | 1 | Force the depth camera index |
| `--color-index-auto` / `--no-color-index-auto` | on | Detect the colour camera by resolution instead of index |
| `--depth-index-auto` / `--no-depth-index-auto` | on | Same for depth |
| `--color-device NAME` | `UVC Camera` | Friendly-name substring to match |
| `--color-width N`, `--color-height N` | 0 = native | Override the colour resolution |
| `--depth-width N`, `--depth-height N` | 640 × 384 | Override the depth resolution |
| `--backend msmf\|dshow\|any` | `msmf` | Capture backend |

Resolution detection is usually more reliable than an index, because an extra
webcam shifts every index by one.

### IMU options

| Option | Default | Description |
|---|---|---|
| `--imu-device bmi088\|scs3302` | `bmi088` | Sensor model |
| `--imu-bus i2c\|spi` | `i2c` | BMI088 bus; affects the raw timestamp unit |
| `--baud N` | 921600 | Serial baud rate |
| `--imu-ts-scale F` | auto | Microseconds per raw timestamp unit. Setting this disables auto-calibration |
| `--imu-ts-offset-us F` | 0 | Constant added to IMU timestamps |
| `--sample-hz F` | auto | Expected IMU rate, used to validate calibration |
| `--ahrs none\|mahony\|madgwick` | `mahony` | Attitude filter |
| `--imu-invert-axis none\|x\|y\|z` | none | Flip one gyro axis |
| `--imu-flip-axes x,y,z` | `y` | Mirror the attitude display (see note below) |
| `--calibration-file PATH` | `imu_calibration.json` | Accelerometer bias file |
| `--no-calibration` | off | Ignore the calibration file entirely |

> **About the `y` default for `--imu-flip-axes`.** The letter does **not** mean
> "the Y arrow is wrong". Internally the sensor frame is rotated so that the panel's
> Y axis points to world up, and that rotation changes **which panel angle each board
> axis drives**:
>
> | Rotation about | Shows up as | Sign |
> |---|---|---|
> | board X | panel `roll` | already correct |
> | board Y | panel `yaw` | reversed → corrected by `z` |
> | board Z | panel `pitch` | reversed → corrected by `y` |
>
> So `--imu-flip-axes y` fixes the **board-Z** rotation, and `--imu-flip-axes z`
> would fix the **board-Y** one. If a rotation looks backwards, work out which panel
> angle it lands on first — guessing from the axis name is how an `x` flip got added
> by mistake and broke a previously correct roll.
>
> The correction is applied to the quaternion, so the wireframe and the numeric
> `roll=` / `pitch=` / `yaw=` line always agree. The AHRS and the raw ACC/GYRO values
> are never touched. Pass `--imu-flip-axes none` to see the unmirrored output.

### Synchronisation options

| Option | Default | Description |
|---|---|---|
| `--sync pts` | off | Enable timestamp pairing |
| `--show-deltas` | off | Show the `imu-color` and `depth-color` gaps on the status bar. Independent of `--sync`. |
| `--depth-sync-threshold-us F` | 16666 | Maximum colour/depth gap accepted as a pair (half a frame) |
| `--depth-drop N` | 3 | Depth frames discarded at start-up to align the two clocks |
| `--match-max-us F` | 50000 | Maximum colour/IMU gap accepted as a match |
| `--imu-history-ms F` | 3000 | How much IMU history is kept for matching |

The two deltas appear in the status bar as `imu-color: +1234us` and
`depth-color: -1008us`. **`--show-deltas` is the only switch for them** - they are
never shown otherwise, including with `--sync pts`. What the number means does
depend on the mode:

- **`--show-deltas --sync pts`** they are true residuals: the IMU sample and the
  depth map were paired with the exact mosaic on screen, so a small number means
  the streams really are aligned.
- **`--show-deltas` alone** nothing is paired. The number is just the gap between
  the newest stamp of each source, so it includes the natural one-frame stagger
  between streams and will not sit near zero. Use it to spot a clock offset, a
  mis-wired source, or a stream that stopped advancing - not to validate
  sub-millisecond alignment.

### Diagnostics

These commands print information and exit; they never open a window.

| Option | Description |
|---|---|
| `--list-devices` | Every UVC device and all of its native formats |
| `--list-com-ports` | Every COM port with its description |
| `--probe` | Open the configured devices once and report what actually arrives |
| `--probe-samples N` | Samples to read in `--probe` (default 10) |
| `--imu-probe SEC` | Read the IMU for SEC seconds; report rate, CRC errors and raw samples |
| `--depth-probe SEC` | Watch the raw depth stream and report per-frame health, then a verdict |
| `--stream-probe SEC` | Watch colour, depth and IMU together; report each one's rate and worst gap |
| `--pts-probe SEC` | Print colour and depth timestamps side by side, no pairing |
| `--pts-probe-raw` | With `--pts-probe`: emit machine-readable records with sequence numbers |
| `--debug` | Print one timestamp line per rendered frame |
| `--keep-mosaic N` | Save the Nth colour frame at native resolution to `mosaic_native.jpg` |

### Keyboard

| Key | Action |
|---|---|
| `q` or `Esc` | Quit |
| `s` | Save the composed window as `teleop_YYYYMMDD_HHMMSS.png` |

---

## Reading the window

```
+--------------------------------------------------------------+-------------------+
|                                                              |                   |
|                  6-camera mosaic (2880x2160)                 |    IMU attitude   |
|                                                              |       (3D)        |
|  sync pts=62955810ms                                         |                   |
+--------------------------------------------------------------+-------------------+
|                                                              |    depth map      |
|                                                              |      (JET)        |
|                                                              | pts=62955811ms    |
+--------------------------------------------------------------+-------------------+
| COLOR OK 30.0fps  DEPTH OK 30.0fps  IMU OK 398.3fps  imu-color: +886us  depth-color: -1022us |
+----------------------------------------------------------------------------------------------+
```

### Status bar

| Field | Meaning |
|---|---|
| `COLOR` / `DEPTH` / `IMU` | State: `CONNECTING`, `OK`, `STALE`, `ERROR`, `DISABLED` |
| `30.0fps` | Smoothed frame rate over the last 0.25 s |
| `drop12%` | Percentage of frames missing from a 32-interval window |
| `imu-color` | Gap between the matched IMU sample and the sync anchor |
| `depth-color` | Gap between the depth map and the sync anchor |

### About the `-1022us` depth figure

This is a **constant, expected** value in synchronised mode, not an error.

The depth stream's timestamps trail the mosaic's by 2.97 frame periods. The
viewer discards the first three depth frames so the two sequences line up, and
what remains is the fractional part:

$$98985 - 3 \times 33333 = -1014\ \mu s$$

Because it is smaller than one frame, the pairing is frame-accurate. A value
near ±33333 µs would mean the pairing is off by a whole capture, which would be
a genuine fault.

### `WAITING` and `NO MATCH`

| Text | Meaning | Action |
|---|---|---|
| `imu-color: WAITING` | IMU still initialising (about 1 s) | None; it clears itself |
| `imu-color: NO MATCH` | Samples exist but none is close enough | Check the IMU connection and baud rate |

---

## Synchronised vs unsynchronised mode

| | Unsynchronised | `--sync pts` |
|---|---|---|
| Latency | Lowest | 2–3 frames (~100 ms) higher |
| Each panel | Shows its own newest frame | Shows the same capture instant |
| Colour ↔ depth on screen | Usually mismatched by ±1 frame | Always the same capture |
| Use for | Live viewing, aiming | Measurement, recording, validation |

Unsynchronised mode is not "wrong" — the panels simply advance independently, so
the depth map on screen often belongs to a slightly different capture than the
mosaic. Synchronised mode holds the mosaic back until its depth partner arrives,
which is where the extra latency comes from.

---

## IMU calibration

The accelerometer has a small constant bias that tilts the attitude by up to
about one degree. Calibration is optional: without it the viewer prints a warning
at start-up and runs anyway.

Most installations never need to calibrate — a ready-made
`imu_calibration.json` ships with the release folder. The steps below are only
for re-calibrating a different board.

Calibration uses **`imu_calibrate.py`**, a single self-contained script at the
repository root. It needs only `pyserial` (`python -m pip install pyserial`).

1. Lay the board flat and completely still.
2. Run:

```powershell
python imu_calibrate.py --port COM3 --seconds 20 --output imu_calibration.json
```

3. Place `imu_calibration.json` next to `DigiAcqClient.exe`.

Useful options:

| Option | Default | Meaning |
|---|---|---|
| `--port COM<n>` | — | Serial port (required); `--list-ports` shows what exists |
| `--seconds F` | 20 | How long to average while still |
| `--output PATH` | `imu_calibration.json` | Where to write the file |
| `--gravity-axis` | `+z` | Axis pointing at the sky while the board lies flat |
| `--imu-device` | `bmi088` | `bmi088` or `scs3302` |
| `--dry-run` | off | Measure and print, but write nothing |
| `--force` | off | Write the file even if the measurement looks bad |

The script rejects samples taken while the sensor moved, and refuses to write a
file when the measurement is not trustworthy (for example when |acc| is not close
to 1 g). Use `--dry-run` first if you want to inspect the numbers.

The viewer looks for the file first in the working directory, then next to the
executable. The exact command for your configuration is printed in the warning
when the file is missing, so you can copy it from there.

---

## Troubleshooting

### The window is black and the status bar says `no frames yet`

Another process is holding the camera. Close anything that might use it, then:

```powershell
Get-Process | Where-Object { $_.ProcessName -match 'python|DigiAcq' } | Stop-Process -Force
```

Laptop webcams, WeChat, Teams and browser tabs with camera access all count.

### `The code execution cannot proceed because VCRUNTIME140_1.dll was not found`

The VC++ runtime is missing. Run `setup.bat`, or install it manually:
<https://aka.ms/vs/17/release/vc_redist.x64.exe>

Make sure you take the **x64** package. Installing the x86 build does nothing.

### `0xc000007b`

Same cause as above: 32-bit runtime present, 64-bit missing.

### Nothing happens when I double-click the exe

Run it from a terminal so the error message stays visible:

```powershell
.\DigiAcqClient.exe --list-devices
```

### `colour: open failed` with a device list

The script prints every device it can see. Compare that list with the
`--color-width` / `--color-height` you are asking for. If the board is present
but at a different resolution, use `--no-color-index-auto --color-index N`.

### `IMU OFFLINE` / `NO MATCH`

1. Confirm the port number: `.\DigiAcqClient.exe --list-com-ports`
2. Confirm nothing else has the port open (a previous run, a serial terminal).
3. Check the calibration log line. If it prints a scale other than `1`, force it:

```powershell
.\DigiAcqClient.exe --sync pts --imu-port COM3 --imu-ts-scale 1
```

### `WARNING: no IMU calibration file`

This is not an error — the viewer runs without it, but the accelerometer bias is
uncompensated, so tilt can be off by about one degree. To create the file, keep
the IMU completely still and run the single-file calibration tool:

```powershell
python imu_calibrate.py --port COM36 --seconds 20 --output imu_calibration.json
```

Then place `imu_calibration.json` next to `DigiAcqClient.exe` (the viewer searches
the working directory first, then the executable's directory). See
[IMU calibration](#imu-calibration) for the full option list.

### `depth: STALE` and the picture stops updating

First find out whether the board is sending anything at all:

```powershell
.\DigiAcqClient.exe --depth-probe 10
```

This prints one line per depth frame — arrival interval, byte size, RVLD header,
decode result and depth range — and ends with a verdict in plain words. The five
possible outcomes are:

| Verdict | Meaning |
|---|---|
| `sent NOTHING` | The device opened but produced no frames. Check the board's depth pipeline |
| `no RVLD header` | Frames arrive but are not depth. The negotiated format is probably wrong |
| `TRUNCATED` | The header is fine but the tail is missing: a USB bandwidth problem |
| `DECODE FAILED` | The payload is complete but invalid: a board-side encoder problem |
| `HEALTHY` | The stream is fine, so the problem is elsewhere |

If the depth stream keeps dropping out **while colour keeps running**, the cause is
almost always the board's USB endpoint configuration, not this program. The two
streams need:

```
colour JPEG  389 KB × 30 fps = 11.7 MB/s
depth  YUY2  492 KB × 30 fps = 14.8 MB/s
                       total  = 26.4 MB/s
```

A USB 3.0 bulk endpoint can carry `1024 × (bMaxBurst + 1)` bytes every 125 µs, so
`bMaxBurst = 0` caps it at **8.2 MB/s** — less than the depth stream alone needs.
Raise it on the board:

```
echo 3 > /sys/kernel/config/usb_gadget/.../functions/uvc.../streaming/bulk/ep_name/bMaxBurst
```

`bMaxBurst = 3` gives 32.8 MB/s, leaving ~24% headroom. Verify with
`--stream-probe 60` before opening the viewer.

If it says `HEALTHY`, the stream is fine. Run the viewer with `--debug` and look at
the trailing fields:

```
debug sync six=... dep-six=+1012 cq=0 dq=1 cs=0 ds=1 st=OK/OK drop=0
```

| Field | Meaning |
|---|---|
| `cq` / `dq` | Colour / depth pairing queue length |
| `cs` / `ds` | Stored payload count. **A steadily growing value means a leak** |
| `st` | `colour state / depth state` |
| `drop` | Depth frames still to discard at start-up |

Reading it:

- `cs`/`ds` climbing without bound → the payload stores are not being freed
  (fixed in this build; if you see it, report it)
- `cq==0` or `dq==0` and staying there → that source really has no data
- `cq>0` and `dq>0` but no pairing for a long time → the two timestamps are out of
  step

When the stream does return after an interruption, the viewer discards the queued
frames, forgets the learned pairing offset and re-arms the start-up depth drop, so
pairing resumes within a fraction of a second. You will see this line on the
console:

```
sync: depth stream recovered - dropped the queued frames and re-arming the pairing state
```

If `depth-probe` reports a rate well below 30 fps, the cause is board throughput.
Look for this line in the board's log:

```
UVC depth timing: period=33333us avg_rvl=39804.9us avg_total=39996.1us est_rate=25.0fps
```

`avg_total` above `33333 us` means the depth encoder needs longer per frame than
the 30 fps period allows, so the stream can only run at ~25 fps and keeps
skipping. The viewer handles the gaps, but the underlying throughput has to be
fixed on the board (or the mosaic rate lowered to match).

### The whole picture freezes (colour, depth and IMU stop together)

First decide whether the board is still sending. Run:

```powershell
.\DigiAcqClient.exe --stream-probe 25 --imu-port COM36
```

It watches all three sources at once and prints one line per second:

| Verdict | Meaning |
|---|---|
| Both video streams stay up | The board and USB are fine — the viewer starved them |
| A stream produced nothing | That pipeline is broken on the board |
| A stream was reopened mid-run | The board stopped streaming or the USB link dropped |

If the probe is clean, the viewer now recovers by itself. It has a watchdog that
notices when a capture source goes silent (2 s with no error reported) and forces
the Media Foundation reader to be rebuilt — including abandoning a capture thread
that is wedged forever inside a blocking read. You will see these lines:

```
watchdog: depth silent for 2.0 s with no read error - forcing a reopen
depth: no frames and the read would not return - abandoning the wedged reader thread
```

The second line is the one that matters: the first only asks the driver to unblock,
and only when that fails is the thread replaced. In testing the depth stream
recovered after every outage, which is what the earlier build could not do.

### The status bar shows `dropNN%` even at 30 fps

That was a bug, fixed in this build. The drop percentage compared each interval
against the *median of the window*, so once long gaps were in the window they
raised the median, which raised the threshold, which kept the same gaps classified
as long — the figure could never return to zero. It now compares against the
nominal 30 fps period, so it clears as soon as the stream is steady again.

### The viewer stops after a few seconds and depth never recovers

This was a memory leak, fixed in this build. The colour and depth payload stores
were only trimmed when their pairing queue grew past eight entries, but the pairing
step drains that queue directly, so every frame that actually paired left its
payload behind — about 1.1 GB after 45 seconds. Once private memory reached the
gigabytes the USB driver could no longer allocate its buffers, frames stopped
arriving, and because nothing freed the memory it never recovered.

Diagnose it with `--debug`: a `cs`/`ds` value that climbs frame after frame is the
signature. In a healthy run those stay in the single digits. The same line also
carries the timing breakdown (`dt` whole round, `dec` decode, `draw` drawing,
`show` imshow+waitKey) and the depth intake counters (`din` seen, `hdr`/`ts`
rejected, `dok`/`dfail`/`droe` capture-level).

### The window is too large for the screen

```powershell
.\DigiAcqClient.exe --display-scale 0.5 --imu-port COM3
```

### Frame rate is lower than 30 fps

The mosaic is 2880 × 2160 MJPEG, which is heavy to decode. Close other
applications. If a `dropNN%` figure appears in the status bar, the input is
arriving faster than it can be rendered.

### Reporting a problem

Run this and attach the output:

```powershell
.\DigiAcqClient.exe --list-devices > report.txt
.\DigiAcqClient.exe --list-com-ports >> report.txt
.\digi_selftest.exe >> report.txt
.\DigiAcqClient.exe --sync pts --imu-port COM3 --debug --max-frames 100 >> report.txt
```

The `--debug` lines contain every timestamp the pairing logic used.

---

## Uninstalling

1. Delete the release folder.
2. If you want to remove the VC++ runtime as well, uninstall
   *Microsoft Visual C++ 2015-2022 Redistributable (x64)* from
   **Settings → Apps**.

Nothing is written to the registry, and no services are installed. The only
files the viewer creates are screenshots and `last_frame.png`, both in the
working directory.

---

## For developers

Everything above describes the **release folder**. Building from source is
different: you need CMake and the Visual Studio C++ toolset, plus the OpenCV
development package for the viewer.

```powershell
# From the repository root. Point OpenCV_DIR at the folder containing
# OpenCVConfig.cmake (usually <opencv>/build), not at <opencv> itself.
$cmake = 'C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'

& $cmake -S . -B build "-DOpenCV_DIR=D:/opencv/build"
& $cmake --build build --config Release
```

That produces `build/Release/DigiAcqClient.exe` with the OpenCV DLLs copied
beside it, plus `digi_selftest.exe` and `digi_replay.exe`.

No OpenCV at all? Run `build_core.bat` instead. It compiles the portable core
with `cl.exe` directly and gives you the self-test and the replay tool, which
cover every module whose correctness matters (parsing, AHRS, timestamp history,
pairing).

```powershell
cmd /c build_core.bat
```

Before shipping, run the tests:

```powershell
.\build\Release\digi_selftest.exe
```

It prints `PASS` or `FAIL` per check and exits non-zero on any failure. To build
the customer-facing folder, run `tools\package.bat`.

Full details - the module map, the timestamp analysis, the IMU display
conventions, the golden regression suite - live in
[`DEVELOPMENT.md`](DEVELOPMENT.md).
