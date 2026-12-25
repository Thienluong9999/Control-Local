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

# Elevated least-privilege helper (WIN32 subsystem, zero console flash)
add_executable(cl_elevated WIN32
    src/elevated/main_elevated.cpp
)
target_include_directories(cl_elevated PRIVATE ${COMMON_INCLUDE_DIRS})
target_link_libraries(cl_elevated PRIVATE cl_common advapi32 bcrypt shell32)

# Core daemon library (shared between cl_daemon and unit tests)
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
    src/daemon/tiny_ml.cpp
    src/daemon/safety_guard.cpp
    src/daemon/storage_scanner.cpp
    src/daemon/ai_bridge.cpp
)
target_include_directories(cl_core PUBLIC ${COMMON_INCLUDE_DIRS})
target_link_libraries(cl_core PUBLIC cl_common advapi32 bcrypt dxgi ole32 pdh powrprof psapi shell32 user32 winhttp)

# Background tray + Mini Hardware Bar daemon (WIN32 subsystem, zero console flash)
add_executable(cl_daemon WIN32
    src/daemon/tray_and_hud.cpp
    src/daemon/main_daemon.cpp
)
target_include_directories(cl_daemon PRIVATE ${COMMON_INCLUDE_DIRS})
target_link_libraries(cl_daemon PRIVATE cl_core gdi32 user32 shell32 psapi)

# Pre-wired Full Dashboard UI target (built in Phase 4 when src/ui/main_ui.cpp exists)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/main_ui.cpp")
    file(GLOB UI_PANEL_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/panels/*.cpp")
    add_executable(cl_ui WIN32
        src/ui/main_ui.cpp
        ${UI_PANEL_SOURCES}
        third_party/imgui/imgui.cpp
        third_party/imgui/imgui_draw.cpp
        third_party/imgui/imgui_tables.cpp
        third_party/imgui/imgui_widgets.cpp
        third_party/imgui/backends/imgui_impl_win32.cpp
        third_party/imgui/backends/imgui_impl_dx11.cpp
    )
    target_include_directories(cl_ui PRIVATE
        ${COMMON_INCLUDE_DIRS}
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui/backends"
    )
    target_link_libraries(cl_ui PRIVATE cl_common d3d11 dxgi d3dcompiler dwmapi gdi32 user32 shell32 comdlg32)
endif()

# Unit tests & CTest
enable_testing()

foreach(test_name test_safety_guard test_tiny_ml test_app_profiler test_ipc_config test_storage_cleaner)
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
