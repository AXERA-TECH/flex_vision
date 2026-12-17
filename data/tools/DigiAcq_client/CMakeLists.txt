cmake_minimum_required(VERSION 3.20)
project(DigiAcqClient LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    # Dynamic CRT: the official OpenCV packages are built against /MD, and
    # linking them from an /MT executable crashes on cross-CRT heap frees.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
    add_compile_options(/W4 /permissive- /utf-8)
    # fopen/getenv/sscanf are fine here: the paths are internal, not user input,
    # and the MSVC "unsafe" variants would only add noise.
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
    add_compile_options(-Wall -Wextra)
endif()

# ---------------------------------------------------------------------------
# Portable core: no OpenCV, no Media Foundation, no serial.
#
# Everything that decides correctness lives here (AXTS/RVLD parsing, IMU
# packets, AHRS, PTS history, and the colour/depth pairing state machine), so
# it can be compiled and self-tested without any third-party dependency.
# ---------------------------------------------------------------------------
add_library(digi_core STATIC
    src/constants.cpp
    src/app_config.cpp
    src/jpeg_meta.cpp
    src/depth_carrier.cpp
    src/imu_packet.cpp
    src/ahrs.cpp
    src/imu_timestamp.cpp
    src/pts_history.cpp
    src/pts_pairing.cpp
    src/layout.cpp
    src/source_status.cpp
    # Platform layer.  These are Windows-only but stay in the core so the
    # viewer target has a single dependency and the self-test still links.
    src/mf_capture.cpp
    src/serial_port.cpp
    src/imu_source.cpp
    third_party/rvl_decoder.c
)
target_include_directories(digi_core PUBLIC src)

add_executable(digi_selftest tools/selftest.cpp)
target_link_libraries(digi_selftest PRIVATE digi_core)

# Offline replay: drives the real pairing path from recorded samples, so a
# hardware session becomes a repeatable check (guide §5.1).
add_executable(digi_replay tools/replay.cpp)
target_link_libraries(digi_replay PRIVATE digi_core)

if(WIN32)
    # setupapi: COM port enumeration (--list-com-ports)
    target_link_libraries(digi_core PUBLIC mfplat mfreadwrite mfuuid mf ole32 setupapi)
endif()

# ---------------------------------------------------------------------------
# The viewer itself.  Enabled only when OpenCV is available, because the UI
# layer (canvas, overlays, status bar, present) is intentionally built on the
# same OpenCV drawing calls the Python reference uses - that is what makes a
# byte-for-byte screenshot comparison possible.
# ---------------------------------------------------------------------------
option(DIGI_BUILD_VIEWER "Build the DigiAcqClient viewer (needs OpenCV)" ON)

if(DIGI_BUILD_VIEWER)
    find_package(OpenCV QUIET COMPONENTS core imgproc imgcodecs highgui)
    if(OpenCV_FOUND)
        message(STATUS "OpenCV found: ${OpenCV_VERSION} (${OpenCV_DIR})")

        add_executable(DigiAcqClient
            src/main.cpp
            src/jpeg_decode.cpp
            src/depth_vis.cpp
            src/canvas.cpp
            src/overlay.cpp
            src/status_bar.cpp
        )
        target_link_libraries(DigiAcqClient PRIVATE digi_core ${OpenCV_LIBS})

        if(WIN32)
            target_link_libraries(DigiAcqClient PRIVATE mfplat mfreadwrite mfuuid mf shlwapi user32 gdi32)

            # Copy the OpenCV runtime next to the executable.
            #
            # Without this the viewer dies on start-up with 0xC0000135
            # (STATUS_DLL_NOT_FOUND) unless the OpenCV bin directory happens to
            # be on PATH.  Shipping the DLLs beside the exe is also the
            # deployment shape the rewrite guide asks for (C2: exe + same-dir
            # DLLs, zero install, zero admin rights).
            #
            # The x64 subdirectory is vc16 or vc17 depending on the package, so
            # glob rather than assume; the "d"-suffixed debug binaries are
            # excluded unless this is a Debug build.
            file(GLOB _ocv_runtime_dlls
                "${OpenCV_DIR}/x64/*/bin/opencv_world*.dll"
                "${OpenCV_DIR}/x64/*/bin/opencv_videoio_ffmpeg*_64.dll")

            set(_ocv_dlls_to_copy "")
            foreach(_dll ${_ocv_runtime_dlls})
                get_filename_component(_name "${_dll}" NAME)
                if(CMAKE_BUILD_TYPE STREQUAL "Debug" OR NOT _name MATCHES "d\\.dll$")
                    list(APPEND _ocv_dlls_to_copy "${_dll}")
                endif()
            endforeach()

            if(_ocv_dlls_to_copy)
                message(STATUS "OpenCV runtime DLLs: ${_ocv_dlls_to_copy}")
                add_custom_command(TARGET DigiAcqClient POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                            ${_ocv_dlls_to_copy} "$<TARGET_FILE_DIR:DigiAcqClient>"
                    COMMENT "Copying OpenCV runtime DLLs next to DigiAcqClient.exe")
            else()
                message(WARNING
                    "OpenCV was found but its runtime DLLs were not found under\n"
                    "  ${OpenCV_DIR}/x64/*/bin\n"
                    "The viewer will fail to start with 0xC0000135 (DLL not found)\n"
                    "unless that directory is on PATH.")
            endif()
        endif()
    else()
        message(WARNING
            "OpenCV C++ development package not found - skipping the viewer.\n"
            "  Set OpenCV_DIR to the OpenCVConfig.cmake directory, e.g.\n"
            "    cmake -S . -B build -DOpenCV_DIR=D:/opencv/build")
    endif()
endif()
