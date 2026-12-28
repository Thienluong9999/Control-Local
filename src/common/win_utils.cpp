#include "common/win_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <ctime>
#include <fstream>
#include <random>
#include <sstream>

namespace cl::win {

std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

std::string wide_to_utf8(std::wstring_view ws) {
    if (ws.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), out.data(), len, nullptr, nullptr);
    return out;
}

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

std::string canonical_path(std::string_view path) {
    std::string s(path);
    // Trim whitespace and surrounding quotes
    auto is_trim = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '"'; };
    while (!s.empty() && is_trim(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && is_trim(static_cast<unsigned char>(s.back()))) s.pop_back();
    std::replace(s.begin(), s.end(), '/', '\\');
    // Collapse duplicate backslashes except leading UNC "\\"
    std::string collapsed;
    collapsed.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i > 1 && !collapsed.empty() && collapsed.back() == '\\') {
            continue;
        }
        collapsed.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(s[i]))));
    }
    return collapsed;
}

std::string basename_lower(std::string_view path) {
    std::string canon = canonical_path(path);
    auto pos = canon.find_last_of('\\');
    return (pos == std::string::npos) ? canon : canon.substr(pos + 1);
}

int64_t now_epoch_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

int current_local_hour() {
    std::time_t t = std::time(nullptr);
    std::tm tm_buf{};
    localtime_s(&tm_buf, &t);
    return tm_buf.tm_hour;
}

std::string generate_id(std::string_view prefix) {
    static std::atomic<uint64_t> counter{1};
    thread_local std::mt19937_64 rng{std::random_device{}() ^ static_cast<uint64_t>(now_epoch_ms())};
    uint64_t r = rng();
    uint64_t c = counter.fetch_add(1, std::memory_order_relaxed);
    std::ostringstream oss;
    if (!prefix.empty()) oss << prefix << "_";
    oss << std::hex << (now_epoch_ms() & 0xFFFFFFFFFFFFULL) << "_" << c << "_" << (r & 0xFFFFULL);
    return oss.str();
}

std::filesystem::path self_exe_path() {
    wchar_t buf[MAX_PATH * 4]{};
    DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0) return std::filesystem::current_path();
    return std::filesystem::path(std::wstring(buf, n));
}

std::filesystem::path exe_dir() {
    return self_exe_path().parent_path();
}

std::filesystem::path project_root() {
    auto dir = exe_dir();
    std::filesystem::path cur = dir;
    for (int i = 0; i < 4; ++i) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(cur / "config" / "rules.json", ec) && !ec) {
            return cur;
        }
        if (!cur.has_parent_path() || cur.parent_path() == cur) break;
        cur = cur.parent_path();
    }
    return dir;
}

bool read_text_file(const std::filesystem::path& path, std::string& out) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) return false;
    std::ostringstream oss;
    oss << ifs.rdbuf();
    out = oss.str();
    return true;
}

bool write_text_file_atomic(const std::filesystem::path& path, std::string_view content) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    auto tmp = path;
    tmp += L".tmp";
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        ofs.flush();
        if (!ofs.good()) return false;
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

bool append_line_file(const std::filesystem::path& path, std::string_view line) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    std::ofstream ofs(path, std::ios::binary | std::ios::app);
    if (!ofs.is_open()) return false;
    ofs.write(line.data(), static_cast<std::streamsize>(line.size()));
    ofs.put('\n');
    ofs.flush();
    return ofs.good();
}

std::optional<nlohmann::json> read_json_file(const std::filesystem::path& path) {
    std::string text;
    if (!read_text_file(path, text)) return std::nullopt;
    try {
        return nlohmann::json::parse(text);
    } catch (...) {
        return std::nullopt;
    }
}

bool write_json_file_atomic(const std::filesystem::path& path, const nlohmann::json& j, int indent) {
    try {
        return write_text_file_atomic(path, j.dump(indent));
    } catch (...) {
        return false;
    }
}

bool is_running_as_admin() {
    BOOL is_admin = FALSE;
    PSID admin_group = nullptr;
    SID_IDENTIFIER_AUTHORITY nt_auth = SECURITY_NT_AUTHORITY;
    if (AllocateAndInitializeSid(&nt_auth, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
                                 0, 0, 0, 0, 0, 0, &admin_group)) {
        CheckTokenMembership(nullptr, admin_group, &is_admin);
        FreeSid(admin_group);
    }
    return is_admin == TRUE;
}

static bool run_schtasks_hidden(const std::wstring& args, DWORD timeout_ms = 5000) {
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

bool is_elevated_task_installed(const std::wstring& task_name) {
    if (task_name.empty()) return false;
    wchar_t win_dir[MAX_PATH]{};
    UINT n = GetWindowsDirectoryW(win_dir, static_cast<UINT>(std::size(win_dir)));
    std::wstring base = (n > 0 && n < std::size(win_dir)) ? std::wstring(win_dir, n) : std::wstring(L"C:\\Windows");
    std::wstring task_path = base + L"\\System32\\Tasks\\" + task_name;
    DWORD attrs = GetFileAttributesW(task_path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool trigger_elevated_task(const std::wstring& task_name) {
    return run_schtasks_hidden(L"/Run /TN \"" + task_name + L"\"", 5000);
}

static constexpr wchar_t kRunSubKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static constexpr wchar_t kStartupApprovedSubKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";

bool is_autostart_enabled(const std::wstring& name) {
    if (name.empty()) return false;
    HKEY hrun = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunSubKey, 0, KEY_READ, &hrun) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD data_len = 0;
    LONG st = RegQueryValueExW(hrun, name.c_str(), nullptr, &type, nullptr, &data_len);
    RegCloseKey(hrun);
    if (st != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || data_len <= sizeof(wchar_t)) {
        return false;
    }

    HKEY happ = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kStartupApprovedSubKey, 0, KEY_READ, &happ) == ERROR_SUCCESS) {
        BYTE buf[32]{};
        DWORD b_type = 0;
        DWORD b_len = sizeof(buf);
        LONG ast = RegQueryValueExW(happ, name.c_str(), nullptr, &b_type, buf, &b_len);
        RegCloseKey(happ);
        if (ast == ERROR_SUCCESS && b_type == REG_BINARY && b_len >= 1) {
            return (buf[0] & 0x01) == 0;
        }
    }
    return true;
}

bool set_autostart_enabled(bool enabled, const std::wstring& name) {
    if (name.empty()) return false;
    if (enabled) {
        HKEY hrun = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunSubKey, 0, nullptr, 0, KEY_WRITE, nullptr, &hrun, nullptr) != ERROR_SUCCESS) {
            return false;
        }
        std::wstring cmd = L"\"" + self_exe_path().wstring() + L"\" --daemon";
        DWORD bytes = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
        LONG rst = RegSetValueExW(hrun, name.c_str(), 0, REG_SZ,
                                  reinterpret_cast<const BYTE*>(cmd.c_str()), bytes);
        RegCloseKey(hrun);
        if (rst != ERROR_SUCCESS) return false;

        HKEY happ = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, kStartupApprovedSubKey, 0, nullptr, 0, KEY_WRITE, nullptr, &happ, nullptr) == ERROR_SUCCESS) {
            BYTE approved[12]{};
            approved[0] = 0x02;
            RegSetValueExW(happ, name.c_str(), 0, REG_BINARY, approved, static_cast<DWORD>(sizeof(approved)));
            RegCloseKey(happ);
        }
        return true;
    }

    bool ok = true;
    HKEY hrun = nullptr;
    LONG open_st = RegOpenKeyExW(HKEY_CURRENT_USER, kRunSubKey, 0, KEY_WRITE, &hrun);
    if (open_st == ERROR_SUCCESS) {
        LONG dst = RegDeleteValueW(hrun, name.c_str());
        RegCloseKey(hrun);
        if (dst != ERROR_SUCCESS && dst != ERROR_FILE_NOT_FOUND) ok = false;
    } else if (open_st != ERROR_FILE_NOT_FOUND) {
        ok = false;
    }

    HKEY happ = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kStartupApprovedSubKey, 0, KEY_WRITE, &happ) == ERROR_SUCCESS) {
        RegDeleteValueW(happ, name.c_str());
        RegCloseKey(happ);
    }
    return ok;
}

bool launch_self_elevated_arg(const std::wstring& args) {
    auto exe = self_exe_path();
    auto dir = exe.parent_path();
    HINSTANCE res = ShellExecuteW(nullptr, L"runas", exe.c_str(), args.c_str(), dir.c_str(), SW_HIDE);
    return reinterpret_cast<intptr_t>(res) > 32;
}

std::vector<uint32_t> find_pids_by_name(std::string_view exe_name_ci) {
    std::vector<uint32_t> pids;
    std::string target = to_lower_ascii(exe_name_ci);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return pids;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (to_lower_ascii(wide_to_utf8(pe.szExeFile)) == target) {
                pids.push_back(pe.th32ProcessID);
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pids;
}

bool query_process_image_path(uint32_t pid, std::string& out_path) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    wchar_t buf[MAX_PATH * 4]{};
    DWORD size = static_cast<DWORD>(std::size(buf));
    BOOL ok = QueryFullProcessImageNameW(h, 0, buf, &size);
    CloseHandle(h);
    if (!ok || size == 0) return false;
    out_path = wide_to_utf8(std::wstring_view(buf, size));
    return true;
}

bool query_process_creation_time(uint32_t pid, uint64_t& out_ct_100ns) {
    out_ct_100ns = 0;
    if (pid == 0) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    FILETIME ct{}, et{}, kt{}, ut{};
    BOOL ok = GetProcessTimes(h, &ct, &et, &kt, &ut);
    CloseHandle(h);
    if (!ok) return false;
    ULARGE_INTEGER u{};
    u.LowPart = ct.dwLowDateTime;
    u.HighPart = ct.dwHighDateTime;
    if (u.QuadPart == 0) return false;
    out_ct_100ns = u.QuadPart;
    return true;
}

bool is_same_process_instance(uint32_t pid, uint64_t expected_ct_100ns) {
    if (pid == 0 || expected_ct_100ns == 0) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (!h) return false;
    DWORD code = 0;
    FILETIME ct{}, et{}, kt{}, ut{};
    BOOL alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    BOOL times_ok = alive && GetProcessTimes(h, &ct, &et, &kt, &ut);
    CloseHandle(h);
    if (!times_ok) return false;
    ULARGE_INTEGER u{};
    u.LowPart = ct.dwLowDateTime;
    u.HighPart = ct.dwHighDateTime;
    return u.QuadPart == expected_ct_100ns;
}

bool parse_strict_pid(std::string_view s, uint32_t& out_pid) {
    out_pid = 0;
    if (s.empty()) return false;
    uint64_t val = 0;
    for (char ch : s) {
        if (ch < '0' || ch > '9') return false;
        val = val * 10 + static_cast<uint64_t>(ch - '0');
        if (val > 0xFFFFFFFFULL) return false;
    }
    if (val == 0) return false;
    out_pid = static_cast<uint32_t>(val);
    return true;
}

bool is_process_running(uint32_t pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (!h) return false;
    DWORD code = 0;
    BOOL ok = GetExitCodeProcess(h, &code);
    CloseHandle(h);
    return ok && code == STILL_ACTIVE;
}

bool terminate_process_fast(uint32_t pid, uint32_t exit_code) {
    HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
    if (!h) return false;
    BOOL ok = TerminateProcess(h, exit_code);
    CloseHandle(h);
    return ok == TRUE;
}

int kill_processes_by_name_fast(std::string_view exe_name_ci) {
    int killed = 0;
    for (uint32_t pid : find_pids_by_name(exe_name_ci)) {
        if (terminate_process_fast(pid, 1)) ++killed;
    }
    return killed;
}

std::string parse_exe_from_command(std::string_view cmd) {
    std::string s(cmd);
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
    if (s.empty()) return {};
    if (s.front() == '"') {
        auto end = s.find('"', 1);
        return end == std::string::npos ? s.substr(1) : s.substr(1, end - 1);
    }
    auto lower = to_lower_ascii(s);
    auto exe_pos = lower.find(".exe");
    if (exe_pos != std::string::npos) {
        return s.substr(0, exe_pos + 4);
    }
    auto sp = s.find(' ');
    return sp == std::string::npos ? s : s.substr(0, sp);
}

static constexpr wchar_t kGpuPrefsSubKey[] = L"Software\\Microsoft\\DirectX\\UserGpuPreferences";

static int parse_gpu_pref_string(const std::wstring& val) {
    auto pos = val.find(L"GpuPreference=");
    if (pos == std::wstring::npos) return 0;
    pos += 14;
    if (pos >= val.size()) return 0;
    if (val[pos] == L'2') return 2;
    if (val[pos] == L'1') return 1;
    return 0;
}

std::unordered_map<std::string, int> load_all_user_gpu_prefs() {
    std::unordered_map<std::string, int> prefs;
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kGpuPrefsSubKey, 0, KEY_READ, &hkey) != ERROR_SUCCESS) {
        return prefs;
    }
    DWORD idx = 0;
    wchar_t name_buf[2048]{};
    BYTE data_buf[2048]{};
    while (true) {
        DWORD name_len = static_cast<DWORD>(std::size(name_buf));
        DWORD data_len = sizeof(data_buf);
        DWORD type = 0;
        LONG st = RegEnumValueW(hkey, idx++, name_buf, &name_len, nullptr, &type, data_buf, &data_len);
        if (st != ERROR_SUCCESS) break;
        if (type == REG_SZ && data_len >= sizeof(wchar_t)) {
            std::string entry = wide_to_utf8(std::wstring_view(name_buf, name_len));
            std::wstring val(reinterpret_cast<const wchar_t*>(data_buf), data_len / sizeof(wchar_t));
            int pref = parse_gpu_pref_string(val);
            if (pref == 1 || pref == 2) {
                prefs[canonical_path(entry)] = pref;
            }
        }
    }
    RegCloseKey(hkey);
    return prefs;
}

int get_user_gpu_pref_raw(const std::string& exe_path, bool* exists) {
    if (exists) *exists = false;
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kGpuPrefsSubKey, 0, KEY_READ, &hkey) != ERROR_SUCCESS) {
        return 0;
    }
    std::string target_canon = canonical_path(exe_path);
    int result = 0;
    DWORD idx = 0;
    wchar_t name_buf[2048]{};
    BYTE data_buf[2048]{};
    while (true) {
        DWORD name_len = static_cast<DWORD>(std::size(name_buf));
        DWORD data_len = sizeof(data_buf);
        DWORD type = 0;
        LONG st = RegEnumValueW(hkey, idx++, name_buf, &name_len, nullptr, &type, data_buf, &data_len);
        if (st != ERROR_SUCCESS) break;
        if (type == REG_SZ) {
            std::string entry = wide_to_utf8(std::wstring_view(name_buf, name_len));
            if (canonical_path(entry) == target_canon) {
                std::wstring val(reinterpret_cast<const wchar_t*>(data_buf), data_len / sizeof(wchar_t));
                result = parse_gpu_pref_string(val);
                if (exists) *exists = true;
                break;
            }
        }
    }
    RegCloseKey(hkey);
    return result;
}

bool set_user_gpu_pref_raw(const std::string& exe_path, int gpu_pref) {
    HKEY hkey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kGpuPrefsSubKey, 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &hkey, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    // Remove any existing case-variant key first
    std::string target_canon = canonical_path(exe_path);
    std::vector<std::wstring> to_delete;
    DWORD idx = 0;
    wchar_t name_buf[2048]{};
    while (true) {
        DWORD name_len = static_cast<DWORD>(std::size(name_buf));
        LONG st = RegEnumValueW(hkey, idx++, name_buf, &name_len, nullptr, nullptr, nullptr, nullptr);
        if (st != ERROR_SUCCESS) break;
        std::string entry = wide_to_utf8(std::wstring_view(name_buf, name_len));
        if (canonical_path(entry) == target_canon) {
            to_delete.emplace_back(name_buf, name_len);
        }
    }
    for (const auto& k : to_delete) {
        RegDeleteValueW(hkey, k.c_str());
    }
    bool ok = true;
    if (gpu_pref == 1 || gpu_pref == 2) {
        std::wstring wname = utf8_to_wide(exe_path);
        std::wstring wval = (gpu_pref == 2) ? L"GpuPreference=2;" : L"GpuPreference=1;";
        DWORD bytes = static_cast<DWORD>((wval.size() + 1) * sizeof(wchar_t));
        ok = RegSetValueExW(hkey, wname.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(wval.c_str()), bytes) == ERROR_SUCCESS;
    }
    RegCloseKey(hkey);
    return ok;
}

} // namespace cl::win
