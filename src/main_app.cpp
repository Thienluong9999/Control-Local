#include "common/app_modes.hpp"
#include "common/win_utils.hpp"

#include <shellapi.h>

#include <cstdint>
#include <string>

namespace {

void enable_per_monitor_dpi_v2() {
    using FnSetProcessDpiAwarenessContext = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    if (HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
        auto fn = reinterpret_cast<FnSetProcessDpiAwarenessContext>(
            GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
        if (fn) {
            fn(reinterpret_cast<DPI_AWARENESS_CONTEXT>(static_cast<intptr_t>(-4)));
        }
    }
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, PWSTR lpCmdLine, int nCmdShow) {
    enable_per_monitor_dpi_v2();

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    bool mode_install_task = false;
    bool mode_uninstall = false;
    bool mode_elevated = false;
    bool mode_prep_ai = false;
    bool mode_ui = false;
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            std::string arg = cl::win::to_lower_ascii(cl::win::wide_to_utf8(argv[i]));
            if (arg == "--install-task") {
                mode_install_task = true;
                break;
            }
            if (arg == "--uninstall") {
                mode_uninstall = true;
                break;
            }
            if (arg == "--prep-ai") {
                mode_prep_ai = true;
                break;
            }
            if (arg == "--elevated" || arg == "--from-task" || arg == "--purge-standby" ||
                arg == "--service-control" || arg == "--storage-deep-scan") {
                mode_elevated = true;
                break;
            }
            if (arg == "--ui" || arg.rfind("--tab=", 0) == 0) {
                mode_ui = true;
            }
        }
        LocalFree(argv);
    }

    if (mode_install_task) {
        return cl::run_install_task_main(hInstance, hPrevInstance, lpCmdLine, nCmdShow);
    }
    if (mode_uninstall) {
        return cl::run_uninstall_main(hInstance, hPrevInstance, lpCmdLine, nCmdShow);
    }
    if (mode_prep_ai) {
        return cl::run_prep_ai_main(hInstance, hPrevInstance, lpCmdLine, nCmdShow);
    }
    if (mode_elevated) {
        return cl::run_elevated_main(hInstance, hPrevInstance, lpCmdLine, nCmdShow);
    }
    if (mode_ui) {
        return cl::run_ui_main(hInstance, hPrevInstance, lpCmdLine, nCmdShow);
    }
    return cl::run_daemon_main(hInstance, hPrevInstance, lpCmdLine, nCmdShow);
}
