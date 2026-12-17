# Viewer Deployment Notes (test machine)

This folder is **self-contained**: copy the whole thing anywhere on the target PC
and run it. No Visual Studio, CMake, OpenCV or Python installation is required.

> **Do this first: double-click `setup.bat`.**
> It checks for and installs the missing VC++ runtime, runs the self-test, lists
> the cameras and serial ports, then offers to launch the viewer. This resolves
> the vast majority of machine problems.

---

## 1. Files that must be copied

| File | Size | Purpose |
|---|---|---|
| `DigiAcqClient.exe` | 0.26 MB | Main program |
| `opencv_world4140.dll` | 76 MB | OpenCV runtime |
| `opencv_videoio_ffmpeg4140_64.dll` | 29 MB | OpenCV video backend |
| `setup.bat` | — | One-click environment check / installer |
| `DEPLOY.txt` | — | This document (plain-text version, readable in Notepad) |

**Total size roughly 106 MB.** The files with DLLs must all sit in the **same
directory**; missing any one of them prevents startup.

Optional (recommended, so remote support has the tools it needs):

| File | Purpose |
|---|---|
| `digi_selftest.exe` | Self-test tool - verifies the program itself without hardware |
| `digi_replay.exe` | Offline replay tool |
| `imu_calibration.json` | IMU accelerometer bias calibration. **Optional**; without it the viewer still runs but warns at startup |
| `DEPLOY.md` / `README.md` | Markdown source documents, nicer to read in a Markdown editor |

---

## 2. Prerequisites on the target machine

### 2.1 Operating system

Windows 10 or Windows 11 (64-bit).

Video capture uses Media Foundation to read UVC cameras; those DLLs ship with
Windows, so nothing needs installing.

### 2.2 Visual C++ runtime (the most common cause of failure)

The program requires `MSVCP140.dll`, `VCRUNTIME140.dll` and
`VCRUNTIME140_1.dll`.

**Most development machines already have them; a clean test or customer machine
often does not.** A missing runtime fails in a very misleading way - the console
first prints two lines:

```
layout: grid 1920x1080 color, fill cell at (1280,720) 640x360
keys: q / Esc quit, s save the canvas as PNG
```

and then **returns to the prompt immediately, with no error message at all**. It
looks like the program failed to start but refuses to say why. If you see this,
the runtime is almost certainly the cause.

**Option A: run `setup.bat`** (recommended)

Double-click `setup.bat`. Step 3 checks the runtime and silently downloads and
installs it when missing (it needs administrator rights and will tell you if a
reboot is required).

**Option B: install the runtime manually**

Download and install Microsoft's **Visual C++ Redistributable for Visual Studio
2015-2022 (x64)**:

```
https://aka.ms/vs/17/release/vc_redist.x64.exe
```

About 25 MB, requires administrator rights, may need a reboot.

> Make sure you pick the **x64** build. The x86 build does not help.

After installing, run `digi_selftest.exe` again - all `PASS` means the
environment is fine.

### 2.3 USB devices

The board exposes three functions over USB. Once plugged in you should see:

| Device | Purpose | Name in Device Manager |
|---|---|---|
| Camera #1 | 6-camera colour mosaic (2880x2160 MJPG) | "Cameras" -> `UVC Camera` |
| Camera #2 | Depth (640x384 YUY2) | "Cameras" -> `UVC Camera` (same name; tell them apart by resolution) |
| Serial port | IMU (921600 bps) | "Ports" -> `USB Serial Device (COMx)` |

The built-in UVC and CDC drivers are sufficient. **No vendor driver is needed.**

---

## 3. First run

### 3.1 Confirm the device indices

```powershell
.\DigiAcqClient.exe --list-devices
```

Lists every camera with its native formats. Confirm you can see `UVC Camera` at
2880x2160 and at 640x384.

```powershell
.\DigiAcqClient.exe --list-com-ports
```

Confirm the IMU port is present (usually described as `USB Serial Device`).

### 3.2 Self-test (no hardware needed)

```powershell
.\digi_selftest.exe
```

Every line must read `PASS` before the program itself can be trusted. A failure
here points at the environment, not the hardware.

### 3.3 Start the viewer

**Unsynchronised mode** (lowest latency, everyday viewing):

```powershell
.\DigiAcqClient.exe --imu-port COM36
```

**Synchronised mode** (all three streams aligned, for verification):

```powershell
.\DigiAcqClient.exe --sync pts --imu-port COM36 --show-deltas
```

Replace `COM36` with the real port number. If the IMU is not connected, drop
`--imu-port` and only the video is shown.

### 3.4 Reading the numbers on screen

Status bar:

```
COLOR OK 30.0fps    DEPTH OK 30.0fps    IMU OK 398.3fps    imu-color: +886us    depth-color: -1015us    q/ESC  s save
```

| Field | Meaning |
|---|---|
| `imu-color` | Residual between the matched IMU sample and the sync anchor; a few milliseconds is normal |
| `depth-color` | Residual between the depth map and the sync anchor; about -1015 us is normal (a constant phase, not drift) |
| `WAITING` | The IMU is still initialising (about 1 second); recovers on its own |
| `NO MATCH` | A genuine mismatch - check the IMU connection |

The `depth-color` figure of about -1015 us is **normal, not a fault**. The board
stamps the depth and mosaic streams on one time base; what remains is the
sub-frame phase between the two capture paths and it does not accumulate.

> Both residuals are only displayed when `--show-deltas` is passed. That flag is
> the single switch for them and is independent of `--sync`.

---

## 4. Troubleshooting

### Two startup lines print, then nothing happens and the prompt returns (confirmed in the field)

The console shows:

```
layout: grid 1920x1080 color, fill cell at (1280,720) 640x360
keys: q / Esc quit, s save the canvas as PNG
PS D:\Document\Tools\dist>
```

No window, no error. **This is the classic missing-VC++-runtime symptom** - see
section 2.2.

How to tell: those two lines prove the exe, the OpenCV DLLs and the C runtime all
loaded successfully. The failure is therefore in the C++ runtime (`MSVCP140.dll`
and friends) being absent or the wrong version, which breaks later
initialisation. Installing `vc_redist.x64.exe` fixes it.

### Double-click does nothing / the window flashes and disappears

Run it from a console so the error is visible:

```powershell
.\DigiAcqClient.exe --list-devices
```

This returns before any window is created, which separates "device layer
problem" from "window layer problem".

### `opencv_world4140.dll` not found

The DLL is in a different directory. Check that `opencv_world4140.dll` sits next
to `DigiAcqClient.exe`.

### `The application was unable to start correctly (0xc000007b)`

Missing VC++ runtime - see section 2.2.

### The window is black and the status bar says `NO FRAMES`

Another program has claimed the cameras. Close anything that might use a camera
(WeChat, DingTalk, the Camera app, a forgotten `Python.exe`), then:

```powershell
Get-Process | Where-Object { $_.ProcessName -match 'python|DigiAcq' } | Stop-Process -Force
```

### `imu-color` stays at `NO MATCH`

1. Confirm the port number: `.\DigiAcqClient.exe --list-com-ports`
2. Confirm no other program holds the serial port
3. If the startup log shows
   `imu: scale from 3 windows, raw estimates ... -> <a value other than 1>`,
   the scale calibration went wrong. Force it: add `--imu-ts-scale 1`

### The port number changed

A different USB socket gives a different COM number. Re-check with
`--list-com-ports`.

---

## 5. Command-line options (common ones)

| Option | Purpose |
|---|---|
| `--imu-port COM36` | IMU serial port |
| `--sync pts` | Enable timestamp synchronisation |
| `--show-deltas` | Show the `imu-color` / `depth-color` residuals in the status bar |
| `--no-depth` | Do not open the depth stream |
| `--no-imu` | Do not open the IMU |
| `--color-count 6` | Cameras in the mosaic (6 = 3x2 layout, 8 = 3x3) |
| `--list-devices` | List every camera |
| `--list-com-ports` | List every serial port |
| `--debug` | Print a timestamp line per rendered frame, for troubleshooting |
| `--max-frames N` | Run N frames, then exit and save `last_frame.png` |

Keys: `q` or `Esc` quits, `s` saves the current canvas as a PNG.

---

## 6. Rebuilding from source (development machines only)

A test machine **does not** need this section. It applies only when the code
changes:

1. Visual Studio 2022+ (with the "Desktop development with C++" workload)
2. OpenCV 4.x (unpacked, no build required)
3. CMake 3.20+

```powershell
cmake -S . -B build -A x64 -DOpenCV_DIR="D:/path/to/opencv/build"
cmake --build build --config Release

tools\package.bat      # produces the dist\ delivery folder
```

The build copies the OpenCV DLLs next to the executable automatically;
`tools\package.bat` then packs the program, the runtime DLLs, the diagnostic tools
and the documents into `dist\`.
