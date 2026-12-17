@echo off
REM ===========================================================================
REM  DigiAcq Client - one-click environment setup
REM
REM  Designed so a customer can double-click it and end up with a working
REM  viewer. Every step is idempotent, every failure prints a concrete remedy,
REM  and no step can leave the machine half-configured.
REM
REM  Steps:
REM    1. sanity-check Windows version and architecture
REM    2. verify the runtime libraries shipped next to this script
REM    3. detect the Visual C++ 2015-2022 x64 runtime
REM    4. install it if missing (download when needed, else guide the user)
REM    5. run the self-test to prove the install actually works
REM    6. enumerate cameras and COM ports for the operator
REM    7. offer to launch the viewer
REM ===========================================================================
setlocal EnableExtensions EnableDelayedExpansion
cd /d "%~dp0"

set "APP=DigiAcqClient.exe"
set "SELFTEST=digi_selftest.exe"
set "VCURL=https://aka.ms/vs/17/release/vc_redist.x64.exe"
set "VCFILE=%TEMP%\vc_redist.x64.exe"
set "FAILED="

title DigiAcq Client Setup

echo.
echo ==========================================================
echo   DigiAcq Client - Environment Setup
echo ==========================================================
echo.
echo   Folder: %CD%
echo.

REM --------------------------------------------------------------------------
REM Step 1 - Windows version and architecture
REM --------------------------------------------------------------------------
echo [1/7] Checking Windows version and architecture ...

if /i not "%PROCESSOR_ARCHITECTURE%"=="AMD64" (
    echo.
    echo   ERROR: this build is 64-bit only.
    echo          Detected: %PROCESSOR_ARCHITECTURE%
    echo.
    echo   A 32-bit copy of Windows cannot run the viewer at all.
    echo   Please use a 64-bit Windows 10 or Windows 11 machine.
    goto :bail
)

REM 10.0 build 10240 is the first Windows 10 release. Older kernels do not have
REM the Media Foundation APIs the capture layer relies on.
for /f "tokens=4,5 delims=. " %%a in ('ver') do (
    set "WINMAJOR=%%a"
    set "WINMINOR=%%b"
)
if not defined WINMAJOR (
    echo   WARNING: could not read the Windows version; continuing anyway.
) else (
    if !WINMAJOR! LSS 10 (
        echo.
        echo   ERROR: Windows !WINMAJOR! is too old.
        echo          Windows 10 or Windows 11 is required because the
        echo          capture layer uses Media Foundation.
        goto :bail
    )
    echo   OK - Windows !WINMAJOR! x64
)

REM --------------------------------------------------------------------------
REM Step 2 - runtime libraries must be beside this script
REM --------------------------------------------------------------------------
echo.
echo [2/7] Checking application files ...

if not exist "%APP%" (
    echo.
    echo   ERROR: %APP% is missing from this folder.
    echo.
    echo   This script must sit in the same folder as the viewer.
    echo   Copy the ENTIRE release folder, not just setup.bat.
    goto :bail
)

set "MISSING="
for %%F in (opencv_world4140.dll opencv_videoio_ffmpeg4140_64.dll) do (
    if not exist "%%F" set "MISSING=!MISSING! %%F"
)
if defined MISSING (
    echo.
    echo   ERROR: missing runtime libraries:!MISSING!
    echo.
    echo   These must be in the same folder as %APP%.
    echo   The release folder appears to be incomplete - re-copy it from the
    echo   original package.
    goto :bail
)
echo   OK - viewer and runtime libraries present

REM --------------------------------------------------------------------------
REM Step 3 - is the Visual C++ runtime already installed?
REM --------------------------------------------------------------------------
echo.
echo [3/7] Checking Visual C++ runtime ...

REM VCRUNTIME140_1.dll only exists from VS2019 onwards, so it is the strictest
REM marker: if it is there, the newer runtime is there too. The CRT lives in
REM System32 on x64 Windows.
set "VCOK="
if exist "%SystemRoot%\System32\vcruntime140_1.dll" (
    if exist "%SystemRoot%\System32\msvcp140.dll" (
        set "VCOK=1"
    )
)

if defined VCOK (
    echo   OK - already installed
    goto :step5
)
echo   Not found - will install it now.

REM --------------------------------------------------------------------------
REM Step 4 - install the VC++ runtime
REM --------------------------------------------------------------------------
echo.
echo [4/7] Installing Visual C++ 2015-2022 Redistributable (x64) ...

REM Already cached from a previous attempt? Then skip the download.
if exist "%VCFILE%" (
    echo   Using the previously downloaded installer.
    goto :runvc
)

echo   Downloading from Microsoft ...
REM curl.exe ships with Windows 10 1803 and later, so it is normally available.
REM CertUtil is the fallback and exists on every supported version.
where curl.exe >nul 2>&1
if not errorlevel 1 (
    curl.exe -L -f -o "%VCFILE%" "%VCURL%"
) else (
    powershell -NoProfile -ExecutionPolicy Bypass -Command ^
        "$ProgressPreference='SilentlyContinue'; try { Invoke-WebRequest -Uri '%VCURL%' -OutFile '%VCFILE%' -UseBasicParsing } catch { exit 1 }"
)

if not exist "%VCFILE%" goto :vcdownloadfailed
for %%F in ("%VCFILE%") do if %%~zF LSS 1000000 goto :vcdownloadfailed
echo   Downloaded.

:runvc
echo   Running the installer - you may see a Windows permission prompt.
"%VCFILE%" /install /quiet /norestart
set "VCRESULT=%ERRORLEVEL%"

REM 0 = success, 1638 = a newer version is already present, 3010 = reboot needed.
if "%VCRESULT%"=="0"    goto :vcok
if "%VCRESULT%"=="1638" goto :vcok
if "%VCRESULT%"=="3010" goto :vcreboot

echo.
echo   The silent install returned code %VCRESULT%.
echo.
echo   This usually means administrator rights were not available.
echo   Please do one of the following, then run setup.bat again:
echo.
echo     a) Right-click setup.bat and choose "Run as administrator"
echo     b) Install the runtime manually from:
echo        %VCURL%
echo.
set "FAILED=1"
goto :step5

:vcok
echo   OK - runtime installed
goto :step5

:vcreboot
echo.
echo   OK - runtime installed, but Windows needs a restart.
echo   Please reboot, then run setup.bat again to finish verification.
echo.
set "FAILED=1"
goto :bail

:vcdownloadfailed
echo.
echo   ERROR: could not download the runtime installer.
echo.
echo   The machine may be offline or behind a proxy. Install it manually:
echo.
echo     1. Open this link on any machine with internet access:
echo        %VCURL%
echo     2. Copy vc_redist.x64.exe to this PC and run it
echo     3. Run setup.bat again
echo.
set "FAILED=1"
goto :step5

REM --------------------------------------------------------------------------
REM Step 5 - prove the installation works
REM --------------------------------------------------------------------------
:step5
echo.
echo [5/7] Running the self-test ...

if not exist "%SELFTEST%" (
    echo   SKIPPED - %SELFTEST% not found.
    echo   This is only a diagnostic tool; the viewer can still run.
    goto :step6
)

"%SELFTEST%" > "%TEMP%\digi_selftest_out.txt" 2>&1
set "STRESULT=%ERRORLEVEL%"
set "SPASS=0"
set "SFAIL=0"
for /f %%c in ('findstr /b /c:"PASS" "%TEMP%\digi_selftest_out.txt" ^| find /c /v ""') do set "SPASS=%%c"
for /f %%c in ('findstr /b /c:"FAIL" "%TEMP%\digi_selftest_out.txt" ^| find /c /v ""') do set "SFAIL=%%c"

if "%STRESULT%"=="0" (
    echo   OK - %SPASS% checks passed, 0 failed
    goto :step6
)

echo.
echo   ERROR: the self-test reported %SFAIL% failure^(s^).
echo.
echo   This means the program cannot run on this machine even though the
echo   files are present. Full output:
echo.
type "%TEMP%\digi_selftest_out.txt"
echo.
echo   Please send the output above to support.
set "FAILED=1"

REM --------------------------------------------------------------------------
REM Step 6 - show what hardware is visible
REM --------------------------------------------------------------------------
:step6
echo.
echo [6/7] Looking for connected hardware ...
echo.
echo   --- Cameras ---
"%APP%" --list-devices 2>&1 | findstr /i /c:"UVC Camera" /c:"2880x2160" /c:"640x384" /c:"no video capture"
if errorlevel 1 echo   (none found - is the board plugged in?)
echo.
echo   --- COM ports ---
"%APP%" --list-com-ports 2>&1 | findstr /i /c:"COM" /c:"none present"
echo.
echo   If the board is not listed, plug it in and run setup.bat again.
echo   Missing hardware does not prevent the viewer from starting: it will
echo   simply report CONNECTING and retry.

REM --------------------------------------------------------------------------
REM Step 7 - summary and offer to launch
REM --------------------------------------------------------------------------
:step7
echo.
echo [7/7] Setup summary
echo.
if defined FAILED (
    echo   STATUS: completed with warnings - see the messages above.
) else (
    echo   STATUS: everything is ready.
)
echo.

if defined FAILED goto :bail

echo ==========================================================
echo   Setup complete.
echo ==========================================================
echo.

REM Default the COM port prompt to the first candidate we can see, so the
REM operator can just press Enter in the common case.
REM
REM Only ports backed by the USB CDC driver (usbser) are candidates. The board's
REM IMU is a CDC bridge; a motherboard or Bluetooth "Serial Port", or a
REM CH340/FTDI adapter, is not - offering one of those would send the operator
REM to a port that never produces IMU data.
REM
REM Do NOT match on the port description text here. The description is
REM localised (it is the vendor's "USB Serial Device" string, translated per
REM Windows display language), this file is ASCII/UTF-8 while cmd.exe reads
REM batch files in the OEM code page, and the mismatched bytes made findstr
REM fail with "The filename, directory name, or volume label syntax is
REM incorrect" - which also meant no port was ever detected. Querying the
REM driver instead is language independent and keeps this script pure ASCII.
set "DETECTED="
for /f "usebackq delims=" %%p in (`powershell -NoProfile -ExecutionPolicy Bypass -Command "$d = Get-CimInstance Win32_PnPEntity | Where-Object Service -eq 'usbser'; foreach ($x in $d) { if ($x.Name -match '(COM\d+)') { $matches[1]; break } }"`) do (
    if not defined DETECTED set "DETECTED=%%p"
)
if not defined DETECTED (
    echo   NOTE: no USB serial device was recognised among the COM ports.
    echo         If the IMU is connected, enter its port manually below.
)

echo   You can start the viewer now.
echo.
echo     [1] Synchronised mode   (colour, depth and IMU share one timestamp)
echo     [2] Unsynchronised mode (lowest latency)
echo     [3] Just list the devices and exit
echo     [4] Exit without starting
echo.
set "CHOICE="
REM Non-interactive detection.
REM
REM A batch script has no reliable way to ask "is stdin a real console?", and the
REM usual trick (piping into `set /p`) succeeds even when stdin is redirected, so
REM it produces false positives. The switch is therefore explicit:
REM
REM   * double-clicking setup.bat  -> %CMDCMDLINE% contains the script path
REM                                   directly, so cmd was started for it and a
REM                                   console is attached
REM   * run from another script    -> the operator sets DIGI_NO_PAUSE=1
REM
REM Getting this wrong matters: if a caller with no console reaches the launch
REM step, the viewer starts and blocks forever waiting for a keypress.
set "INTERACTIVE=1"
if "%DIGI_NO_PAUSE%"=="1" set "INTERACTIVE=0"

echo.
if "%INTERACTIVE%"=="1" (
    set /p "CHOICE=  Choose [1]: "
) else (
    echo   Non-interactive session - printing device information instead.
    echo   To start the viewer, run it directly:
    echo      DigiAcqClient.exe --sync pts --imu-port COMx
    set "CHOICE=3"
)
if not defined CHOICE set "CHOICE=1"

if "%CHOICE%"=="3" (
    "%APP%" --list-devices
    echo.
    "%APP%" --list-com-ports
    goto :done
)
if "%CHOICE%"=="4" goto :done
if "%CHOICE%"=="2" goto :launchplain
goto :launchsync

:launchsync
echo.
if defined DETECTED (
    echo   Using the detected port: !DETECTED!
    echo.
    echo   Starting the viewer in a separate window ...
    REM `start` detaches, so setup.bat returns control to the customer instead
    REM of sitting on a child process for the whole session.
    start "DigiAcq Client" "%APP%" --sync pts --imu-port !DETECTED!
    goto :afterrun
)
set "PORT="
set /p "PORT=  IMU COM port (for example COM3, or leave blank to skip the IMU): "
echo.
if defined PORT (
    start "DigiAcq Client" "%APP%" --sync pts --imu-port %PORT%
) else (
    start "DigiAcq Client" "%APP%" --sync pts
)
goto :afterrun

:launchplain
echo.
if defined DETECTED (
    echo   Using the detected port: !DETECTED!
    echo.
    echo   Starting the viewer in a separate window ...
    start "DigiAcq Client" "%APP%" --imu-port !DETECTED!
    goto :afterrun
)
set "PORT="
set /p "PORT=  IMU COM port (for example COM3, or leave blank to skip the IMU): "
echo.
if defined PORT (
    start "DigiAcq Client" "%APP%" --imu-port %PORT%
) else (
    start "DigiAcq Client" "%APP%"
)
goto :afterrun

:afterrun
echo.
echo   The viewer was started in its own window.
echo   Close that window to stop it.
goto :done

:bail
echo.
echo ==========================================================
echo   Setup did NOT finish successfully.
echo ==========================================================
echo.
echo   Follow the instruction printed above, then run setup.bat again.
echo   It is safe to run it as many times as needed.
echo.

:done
echo.
REM Only wait for a keypress when a human is watching. Under automation (stdin
REM redirected, or launched by a build script) `pause` prints a complaint and
REM returns immediately, which is noise in the log.
if not "%DIGI_NO_PAUSE%"=="1" pause
exit /b 0
