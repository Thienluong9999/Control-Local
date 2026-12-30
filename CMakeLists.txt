cmake_minimum_required(VERSION 3.24)
project(ControlLocal LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    add_compile_options(/utf-8 /W4 /EHsc /permissive-)
    add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()

set(COMMON_INCLUDE_DIRS
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
)

# Shared common library
add_library(cl_common STATIC
    src/common/win_utils.cpp
    src/common/config.cpp
    src/common/ipc.cpp
)
target_include_directories(cl_common PUBLIC ${COMMON_INCLUDE_DIRS})
target_link_libraries(cl_common PUBLIC advapi32 shell32 psapi)

# Core daemon library (shared between ControlLocal and unit tests)
add_library(cl_core STATIC
    src/controllers/gpu_routing_ctrl.cpp
    src/controllers/local_ai_ctrl.cpp
    src/controllers/memory_ctrl.cpp
    src/controllers/power_ctrl.cpp
    src/controllers/service_ctrl.cpp
    src/controllers/background_ctrl.cpp
    src/controllers/thermal_ctrl.cpp
    src/controllers/storage_ctrl.cpp
    src/daemon/telemetry_nvml.cpp
    src/daemon/telemetry_win.cpp
    src/daemon/app_profiler.cpp
    src/daemon/fps_metrics.cpp
    src/daemon/fps_etw.cpp
    src/daemon/tiny_ml.cpp
    src/daemon/safety_guard.cpp
    src/daemon/storage_scanner.cpp
    src/daemon/ai_bridge.cpp
)
target_include_directories(cl_core PUBLIC ${COMMON_INCLUDE_DIRS})
target_link_libraries(cl_core PUBLIC cl_common advapi32 bcrypt dxgi ole32 pdh powrprof psapi shell32 user32 winhttp)

# Unified multi-call single executable: ControlLocal.exe
#   ControlLocal.exe                 -> Background daemon (Tray + Mini Bar); opens UI if daemon already running
#   ControlLocal.exe --daemon        -> Background daemon only (used by HKCU\Run autostart)
#   ControlLocal.exe --ui [--tab=..] -> Full DX11 + Dear ImGui Dashboard on iGPU (exits completely on close)
#   ControlLocal.exe --elevated ...  -> Least-privilege Scheduled Task helper (runs 1 allowlisted command & exits)
file(GLOB UI_PANEL_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/panels/*.cpp")
file(GLOB UI_SETTINGS_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/settings/*.cpp")
add_executable(ControlLocal WIN32
    src/main_app.cpp
    src/common/cli_prep.cpp
    src/common/setup_uninstall.cpp
    src/daemon/tray_and_hud.cpp
    src/daemon/fps_overlay.cpp
    src/daemon/main_daemon.cpp
    src/elevated/main_elevated.cpp
    src/ui/main_ui.cpp
    ${UI_PANEL_SOURCES}
    ${UI_SETTINGS_SOURCES}
    third_party/imgui/imgui.cpp
    third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp
    third_party/imgui/imgui_widgets.cpp
    third_party/imgui/backends/imgui_impl_win32.cpp
    third_party/imgui/backends/imgui_impl_dx11.cpp
)
target_include_directories(ControlLocal PRIVATE
    ${COMMON_INCLUDE_DIRS}
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui/backends"
)
target_link_libraries(ControlLocal PRIVATE
    cl_core
    advapi32 bcrypt comdlg32 d3d11 d3dcompiler delayimp dwmapi dxgi gdi32 netapi32 psapi shell32 user32
)
if(MSVC)
    # Delay-load UI-only DLLs so daemon and elevated modes never load DX11/DWM/ComDlg into memory
    target_link_options(ControlLocal PRIVATE
        /DELAYLOAD:d3d11.dll
        /DELAYLOAD:d3dcompiler_47.dll
        /DELAYLOAD:dwmapi.dll
        /DELAYLOAD:comdlg32.dll
    )
endif()

# Unit tests & CTest
enable_testing()

foreach(test_name test_safety_guard test_tiny_ml test_app_profiler test_ipc_config test_storage_cleaner test_fps_metrics)
    add_executable(${test_name} "tests/${test_name}.cpp")
    target_include_directories(${test_name} PRIVATE ${COMMON_INCLUDE_DIRS})
    target_link_libraries(${test_name} PRIVATE cl_core)
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()

find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME test_train_script
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/train_gatekeeper.py" --cold-start
    )
else()
    add_test(NAME test_train_script
        COMMAND python "${CMAKE_CURRENT_SOURCE_DIR}/tools/train_gatekeeper.py" --cold-start
    )
endif()
