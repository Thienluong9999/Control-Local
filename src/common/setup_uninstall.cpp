#include "common/app_modes.hpp"
#include "common/win_utils.hpp"
#include "daemon/fps_etw.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <lm.h>
#include <sddl.h>
#include <shellapi.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

std::wstring xml_escape(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t c : s) {
        switch (c) {
            case L'&': out += L"&amp;"; break;
            case L'<': out += L"&lt;"; break;
            case L'>': out += L"&gt;"; break;
            case L'"': out += L"&quot;"; break;
            case L'\'': out += L"&apos;"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

std::wstring current_user_sid_string() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    DWORD len = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &len);
    if (len == 0) {
        CloseHandle(token);
        return {};
    }
    std::vector<BYTE> buf(len);
    std::wstring result;
    if (GetTokenInformation(token, TokenUser, buf.data(), len, &len)) {
        auto* tu = reinterpret_cast<TOKEN_USER*>(buf.data());
        LPWSTR sid_str = nullptr;
        if (ConvertSidToStringSidW(tu->User.Sid, &sid_str) && sid_str) {
            result = sid_str;
            LocalFree(sid_str);
        }
    }
    CloseHandle(token);
    return result;
}

std::wstring current_user_fallback() {
    wchar_t domain[256]{};
    wchar_t user[256]{};
    DWORD dlen = GetEnvironmentVariableW(L"USERDOMAIN", domain, static_cast<DWORD>(std::size(domain)));
    DWORD ulen = GetEnvironmentVariableW(L"USERNAME", user, static_cast<DWORD>(std::size(user)));
    if (dlen > 0 && ulen > 0) {
        return std::wstring(domain, dlen) + L"\\" + std::wstring(user, ulen);
    }
    if (ulen > 0) {
        return std::wstring(user, ulen);
    }
    return {};
}

bool run_schtasks_hidden_wait(const std::wstring& args, DWORD timeout_ms = 15000) {
    std::wstring cmd = L"schtasks.exe " + args;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return false;
    }
    DWORD wait = WaitForSingleObject(pi.hProcess, timeout_ms);
    DWORD exit_code = 1;
    if (wait == WAIT_OBJECT_0) {
        GetExitCodeProcess(pi.hProcess, &exit_code);
    } else {
        TerminateProcess(pi.hProcess, 1);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return exit_code == 0;
}

bool write_utf16le_file(const std::filesystem::path& path, const std::wstring& content) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;
    const unsigned char bom[2] = {0xFF, 0xFE};
    ofs.write(reinterpret_cast<const char*>(bom), 2);
    ofs.write(reinterpret_cast<const char*>(content.data()),
              static_cast<std::streamsize>(content.size() * sizeof(wchar_t)));
    ofs.flush();
    return ofs.good();
}

void close_running_instances() {
    DWORD self_pid = GetCurrentProcessId();
    auto post_close_if_other = [self_pid](HWND hwnd) {
        if (!hwnd) return;
        DWORD wpid = 0;
        GetWindowThreadProcessId(hwnd, &wpid);
        if (wpid != 0 && wpid != self_pid) {
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        }
    };
    post_close_if_other(FindWindowW(L"ControlLocalMainUiWnd", nullptr));
    // Message-only tray window uses HWND_MESSAGE parent so FindWindowW cannot find it
    post_close_if_other(FindWindowExW(HWND_MESSAGE, nullptr, L"ControlLocalTrayWnd", nullptr));

    std::string self_name = cl::win::basename_lower(cl::win::wide_to_utf8(cl::win::self_exe_path().wstring()));
    if (self_name.empty()) self_name = "controllocal.exe";

    for (int i = 0; i < 20; ++i) {
        bool any_other = false;
        for (uint32_t pid : cl::win::find_pids_by_name(self_name)) {
            if (pid != self_pid) {
                any_other = true;
                break;
            }
        }
        if (!any_other) return;
        Sleep(100);
    }

    for (uint32_t pid : cl::win::find_pids_by_name(self_name)) {
        if (pid != self_pid) {
            cl::win::terminate_process_fast(pid, 0);
        }
    }
}

void delete_elevated_task_if_present() {
    if (!cl::win::is_elevated_task_installed()) return;
    if (cl::win::is_running_as_admin()) {
        run_schtasks_hidden_wait(L"/Delete /TN \"ControlLocalElevated\" /F", 10000);
    } else {
        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.fMask = SEE_MASK_NOCLOSEPROCESS;
        sei.lpVerb = L"runas";
        sei.lpFile = L"schtasks.exe";
        sei.lpParameters = L"/Delete /TN \"ControlLocalElevated\" /F";
        sei.nShow = SW_HIDE;
        if (ShellExecuteExW(&sei) && sei.hProcess) {
            WaitForSingleObject(sei.hProcess, 15000);
            CloseHandle(sei.hProcess);
        }
    }
}

void add_current_user_to_perf_log_users() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return;
    DWORD len = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &len);
    if (len == 0) {
        CloseHandle(token);
        return;
    }
    std::vector<BYTE> user_buf(len);
    if (!GetTokenInformation(token, TokenUser, user_buf.data(), len, &len)) {
        CloseHandle(token);
        return;
    }
    CloseHandle(token);

    // Resolve Performance Log Users via well-known SID S-1-5-32-559 for localized Windows builds.
    PSID group_sid = nullptr;
    if (!ConvertStringSidToSidW(L"S-1-5-32-559", &group_sid) || !group_sid) return;

    wchar_t group_name[256]{};
    wchar_t domain_name[256]{};
    DWORD gn_len = static_cast<DWORD>(std::size(group_name));
    DWORD dn_len = static_cast<DWORD>(std::size(domain_name));
    SID_NAME_USE sid_use = SidTypeUnknown;
    BOOL resolved = LookupAccountSidW(nullptr, group_sid, group_name, &gn_len, domain_name, &dn_len, &sid_use);
    LocalFree(group_sid);
    if (!resolved || group_name[0] == L'\0') return;

    auto* tu = reinterpret_cast<TOKEN_USER*>(user_buf.data());
    LOCALGROUP_MEMBERS_INFO_0 member{};
    member.lgrmi0_sid = tu->User.Sid;
    NetLocalGroupAddMembers(nullptr, group_name, 0, reinterpret_cast<LPBYTE>(&member), 1);
}

void purge_local_data() {
    auto root = cl::win::project_root();
    std::error_code ec;
    std::filesystem::remove(root / "config" / "rules.local.json", ec);
    std::filesystem::remove(root / "config" / "ai_profiles.local.json", ec);
    std::filesystem::remove_all(root / "data", ec);
    std::filesystem::remove_all(root / "logs", ec);
}

} // namespace

int cl::run_install_task_main(HINSTANCE, HINSTANCE, PWSTR, int) {
    auto exe = win::self_exe_path();
    auto dir = exe.parent_path();
    std::wstring user_id = current_user_sid_string();
    if (user_id.empty()) user_id = current_user_fallback();
    if (user_id.empty()) return 1;

    std::wstring xml =
        L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
        L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n"
        L"  <Principals>\r\n"
        L"    <Principal id=\"Author\">\r\n"
        L"      <UserId>" + xml_escape(user_id) + L"</UserId>\r\n"
        L"      <LogonType>InteractiveToken</LogonType>\r\n"
        L"      <RunLevel>HighestAvailable</RunLevel>\r\n"
        L"    </Principal>\r\n"
        L"  </Principals>\r\n"
        L"  <Settings>\r\n"
        L"    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>\r\n"
        L"    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>\r\n"
        L"    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>\r\n"
        L"    <ExecutionTimeLimit>PT2M</ExecutionTimeLimit>\r\n"
        L"    <Enabled>true</Enabled>\r\n"
        L"  </Settings>\r\n"
        L"  <Actions Context=\"Author\">\r\n"
        L"    <Exec>\r\n"
        L"      <Command>" + xml_escape(exe.wstring()) + L"</Command>\r\n"
        L"      <Arguments>--elevated --from-task</Arguments>\r\n"
        L"      <WorkingDirectory>" + xml_escape(dir.wstring()) + L"</WorkingDirectory>\r\n"
        L"    </Exec>\r\n"
        L"  </Actions>\r\n"
        L"</Task>\r\n";

    std::error_code ec;
    auto tmp_dir = std::filesystem::temp_directory_path(ec);
    if (ec) return 1;
    auto xml_path = tmp_dir / (L"ControlLocalElevated_" + win::utf8_to_wide(win::generate_id("task")) + L".xml");
    if (!write_utf16le_file(xml_path, xml)) {
        return 1;
    }

    std::wstring args = L"/Create /TN \"ControlLocalElevated\" /XML \"" + xml_path.wstring() + L"\" /F";
    bool ok = run_schtasks_hidden_wait(args, 15000);
    DeleteFileW(xml_path.c_str());
    add_current_user_to_perf_log_users();
    return ok ? 0 : 1;
}

int cl::run_uninstall_main(HINSTANCE, HINSTANCE, PWSTR, int) {
    bool confirmed = false;
    bool purge_data = false;

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            std::string arg = win::to_lower_ascii(win::wide_to_utf8(argv[i]));
            if (arg == "--confirmed") confirmed = true;
            else if (arg == "--purge-data") purge_data = true;
        }
        LocalFree(argv);
    }

    if (!confirmed) {
        int ans = MessageBoxW(
            nullptr,
            L"Gỡ cài đặt Control Local khỏi Windows?\n\n"
            L"Thao tác này sẽ:\n"
            L"• Đóng tiến trình nền Control Local\n"
            L"• Tắt tự khởi động cùng Windows\n"
            L"• Xóa ưu tiên GPU đã đặt cho ControlLocal.exe\n"
            L"• Xóa tác vụ quyền Admin (nếu đã cài)",
            L"Control Local — Gỡ cài đặt",
            MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2);
        if (ans != IDYES) return 0;

        if (!purge_data) {
            int data_ans = MessageBoxW(
                nullptr,
                L"Bạn có muốn xóa luôn cấu hình cá nhân và nhật ký cục bộ?\n"
                L"(config/*.local.json, data/, logs/)",
                L"Control Local — Xóa dữ liệu cục bộ",
                MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2);
            if (data_ans == IDYES) {
                purge_data = true;
            }
        }
    }

    close_running_instances();
    cl::stop_fps_etw_session_if_running();
    win::set_autostart_enabled(false);

    auto self_exe = win::self_exe_path();
    win::set_user_gpu_pref_raw(win::wide_to_utf8(self_exe.wstring()), 0);
    auto legacy_ui = self_exe.parent_path() / "cl_ui.exe";
    win::set_user_gpu_pref_raw(win::wide_to_utf8(legacy_ui.wstring()), 0);

    delete_elevated_task_if_present();

    if (purge_data) {
        purge_local_data();
    }

    MessageBoxW(
        nullptr,
        L"Control Local đã được gỡ đăng ký hoàn toàn khỏi Windows.\n"
        L"Bạn có thể xóa thư mục chứa ứng dụng ngay bây giờ.",
        L"Control Local — Hoàn tất gỡ cài đặt",
        MB_OK | MB_ICONINFORMATION);
    return 0;
}
