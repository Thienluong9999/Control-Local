#include "common/app_modes.hpp"
#include "common/win_utils.hpp"

#include <shellapi.h>

#include <string>

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, PWSTR lpCmdLine, int nCmdShow) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    bool mode_elevated = false;
    bool mode_ui = false;
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            std::string arg = cl::win::to_lower_ascii(cl::win::wide_to_utf8(argv[i]));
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

    if (mode_elevated) {
        return cl::run_elevated_main(hInstance, hPrevInstance, lpCmdLine, nCmdShow);
    }
    if (mode_ui) {
        return cl::run_ui_main(hInstance, hPrevInstance, lpCmdLine, nCmdShow);
    }
    return cl::run_daemon_main(hInstance, hPrevInstance, lpCmdLine, nCmdShow);
}
