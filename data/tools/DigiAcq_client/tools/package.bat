@echo off
REM ===========================================================================
REM Build the folder that gets handed to a customer.
REM
REM The result is fully self-contained: setup.bat installs whatever the target
REM machine is missing, the deployment notes explain how to use it, and no build
REM tools are required on the receiving side.
REM
REM Run from anywhere:  tools\package.bat
REM ===========================================================================
setlocal EnableDelayedExpansion

set "HERE=%~dp0"
set "ROOT=%HERE%.."
REM The package is written to the repository-root dist/ folder, where it has
REM always been handed out from.  Keeping it next to tools/ would create two
REM competing dist folders and it would be easy to ship the stale one.
set "OUT=%ROOT%\dist"
set "REL=%ROOT%\build\Release"

REM All build outputs live under build\Release in this layout (there is no cpp/
REM subdirectory any more - src/, tools/ and build/ sit at the root).
if not exist "%REL%\DigiAcqClient.exe" (
  echo ERROR: "%REL%\DigiAcqClient.exe" not found.
  echo        Build first:  cmake --build build --config Release
  exit /b 1
)
if not exist "%REL%\opencv_world4140.dll" (
  echo ERROR: OpenCV runtime DLL missing next to the executable.
  echo        It is copied there automatically by the CMake POST_BUILD step;
  echo        rebuild and try again.
  exit /b 1
)
if not exist "%REL%\opencv_videoio_ffmpeg4140_64.dll" (
  echo WARNING: opencv_videoio_ffmpeg4140_64.dll is missing.
  echo          The viewer still runs; video file playback will not.
)

if exist "%OUT%" rmdir /s /q "%OUT%"
mkdir "%OUT%"

echo Copying application and runtime libraries ...
copy /y "%REL%\DigiAcqClient.exe"                "%OUT%\" >nul || goto :fail
copy /y "%REL%\opencv_world4140.dll"             "%OUT%\" >nul || goto :fail
copy /y "%REL%\opencv_videoio_ffmpeg4140_64.dll" "%OUT%\" >nul 2>nul

REM Diagnostics. Small, and they turn most remote support into "run this and
REM send me the output".
if exist "%REL%\digi_selftest.exe" copy /y "%REL%\digi_selftest.exe" "%OUT%\" >nul
if exist "%REL%\digi_replay.exe"   copy /y "%REL%\digi_replay.exe"   "%OUT%\" >nul

REM Customer-facing documents and the installer itself.
REM
REM DEPLOY.md lives here in tools/ and is the single source of truth.  DEPLOY.txt
REM is rendered from it at packaging time because the operator opens these notes
REM in Notepad, where "#", "**" and ``` appear literally and the document looks
REM unfinished - which is exactly what happened on the customer machine.
if exist "%HERE%DEPLOY.md" (
  copy /y "%HERE%DEPLOY.md" "%OUT%\" >nul
  powershell -NoProfile -ExecutionPolicy Bypass -File "%HERE%md2txt.ps1" "%HERE%DEPLOY.md" "%OUT%\DEPLOY.txt"
  if not exist "%OUT%\DEPLOY.txt" echo   WARNING: DEPLOY.txt was not generated
)
if exist "%ROOT%\README.md" copy /y "%ROOT%\README.md" "%OUT%\" >nul
if exist "%HERE%setup.bat"  copy /y "%HERE%setup.bat"  "%OUT%\" >nul

REM The calibration file captures THIS board's accelerometer bias, so it is
REM machine specific. Ship it when present, and make sure the operator knows it
REM is optional when absent.
REM
REM It sits in the repository root, NOT one level above it.  The old
REM "%ROOT%\..\imu_calibration.json" path was unreachable, so this file was
REM silently skipped on every single packaging run.
if exist "%ROOT%\imu_calibration.json" (
  copy /y "%ROOT%\imu_calibration.json" "%OUT%\" >nul
  echo   included imu_calibration.json
) else (
  echo   no imu_calibration.json - viewer runs without bias compensation
)

echo.
echo Package ready: %OUT%
echo.
for %%F in ("%OUT%\*") do echo   %%~nxF  (%%~zF bytes)
echo.
echo Hand the whole 'dist' folder to the customer and tell them to run setup.bat.
echo setup.bat detects a missing VC++ runtime and installs it automatically -
echo that was the exact failure on the customer's machine.
exit /b 0

:fail
echo.
echo ERROR: copy failed. Close any program using these files and retry.
exit /b 1
