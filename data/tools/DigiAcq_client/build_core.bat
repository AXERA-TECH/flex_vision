@echo off
rem Build the portable core + self-test with MSVC (auto-detected via vswhere).
rem
rem The viewer target needs the OpenCV C++ development package; when it is not
rem installed this script still builds digi_selftest, which covers every module
rem whose correctness matters (parsing, AHRS, PTS history, pairing).
setlocal EnableExtensions

set "ROOT=%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" set "VSWHERE=%ProgramFiles%\Microsoft Visual Studio\Installer\vswhere.exe"

set "VSDIR="
if exist "%VSWHERE%" (
    for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2^>nul`) do set "VSDIR=%%i"
)

if not defined VSDIR (
    echo [build] Visual Studio with the C++ toolset was not found.
    echo [build] Install "Desktop development with C++" or run this from a
    echo [build] "Developer Command Prompt for VS".
    exit /b 1
)

if not exist "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" (
    echo [build] vcvars64.bat not found under %VSDIR%
    exit /b 1
)

echo [build] Visual Studio: %VSDIR%
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
    echo [build] vcvars64.bat failed
    exit /b 1
)

set "BUILD=%ROOT%build"
if not exist "%BUILD%" mkdir "%BUILD%"

rem Compile the portable core directly with cl.exe: no CMake required, so the
rem logic can be validated on a machine without OpenCV.
setlocal EnableDelayedExpansion
pushd "%BUILD%" >nul
cl /nologo /std:c++17 /EHsc /W4 /permissive- /utf-8 /MD /O2 /D_CRT_SECURE_NO_WARNINGS /I"%ROOT%src" ^
   "%ROOT%src\constants.cpp" "%ROOT%src\app_config.cpp" "%ROOT%src\jpeg_meta.cpp" ^
   "%ROOT%src\depth_carrier.cpp" "%ROOT%src\imu_packet.cpp" "%ROOT%src\ahrs.cpp" ^
   "%ROOT%src\imu_timestamp.cpp" "%ROOT%src\pts_history.cpp" "%ROOT%src\pts_pairing.cpp" ^
   "%ROOT%src\layout.cpp" "%ROOT%src\source_status.cpp" "%ROOT%src\mf_capture.cpp" ^
   "%ROOT%src\serial_port.cpp" "%ROOT%src\imu_source.cpp" ^
   "%ROOT%third_party\rvl_decoder.c" ^
   "%ROOT%tools\selftest.cpp" /Fe:digi_selftest.exe ^
   /link mfplat.lib mfreadwrite.lib mfuuid.lib mf.lib ole32.lib setupapi.lib advapi32.lib
set "RC=%ERRORLEVEL%"
if "%RC%"=="0" (
    cl /nologo /std:c++17 /EHsc /W4 /permissive- /utf-8 /MD /O2 /D_CRT_SECURE_NO_WARNINGS /I"%ROOT%src" ^
       "%ROOT%src\constants.cpp" "%ROOT%src\app_config.cpp" "%ROOT%src\jpeg_meta.cpp" ^
       "%ROOT%src\depth_carrier.cpp" "%ROOT%src\imu_packet.cpp" "%ROOT%src\ahrs.cpp" ^
       "%ROOT%src\imu_timestamp.cpp" "%ROOT%src\pts_history.cpp" "%ROOT%src\pts_pairing.cpp" ^
       "%ROOT%src\layout.cpp" "%ROOT%src\source_status.cpp" ^
       "%ROOT%third_party\rvl_decoder.c" "%ROOT%tools\replay.cpp" /Fe:digi_replay.exe ^
       /link mfplat.lib mfreadwrite.lib mfuuid.lib mf.lib ole32.lib setupapi.lib advapi32.lib
    set "RC=!ERRORLEVEL!"
)
popd >nul

if not "%RC%"=="0" (
    echo [build] compilation failed
    exit /b %RC%
)

echo [build] running self-test
"%BUILD%\digi_selftest.exe"
exit /b %ERRORLEVEL%
