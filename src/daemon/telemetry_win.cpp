#include "daemon/telemetry_win.hpp"
#include "common/win_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dxgi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <powrprof.h>
#include <psapi.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>

namespace cl {

namespace {

struct ProcessorPowerInfo {
    ULONG Number;
    ULONG MaxMhz;
    ULONG CurrentMhz;
    ULONG MhzLimit;
    ULONG MaxIdleState;
    ULONG CurrentIdleState;
};

uint64_t ft_to_u64(const FILETIME& ft) {
    ULARGE_INTEGER u{};
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return u.QuadPart;
}

bool is_eco_qos_enabled(HANDLE h) {
    PROCESS_POWER_THROTTLING_STATE st{};
    st.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    if (GetProcessInformation(h, ProcessPowerThrottling, &st, sizeof(st))) {
        return (st.StateMask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) != 0;
    }
    return false;
}

std::string query_active_plan_name() {
    GUID* guid = nullptr;
    if (PowerGetActiveScheme(nullptr, &guid) != ERROR_SUCCESS || !guid) return "unknown";
    std::string out = "custom";
    DWORD name_sz = 0;
    PowerReadFriendlyName(nullptr, guid, nullptr, nullptr, nullptr, &name_sz);
    if (name_sz > 0) {
        std::vector<UCHAR> buf(name_sz);
        if (PowerReadFriendlyName(nullptr, guid, nullptr, nullptr, buf.data(), &name_sz) == ERROR_SUCCESS) {
            std::wstring wname(reinterpret_cast<const wchar_t*>(buf.data()));
            std::string name = win::wide_to_utf8(wname);
            if (!name.empty()) out = name;
        }
    }
    LocalFree(guid);
    return out;
}

bool query_transparency_enabled() {
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0, KEY_READ, &hkey) != ERROR_SUCCESS) {
        return true;
    }
    DWORD val = 1, sz = sizeof(val), type = 0;
    LONG st = RegQueryValueExW(hkey, L"EnableTransparency", nullptr, &type, reinterpret_cast<BYTE*>(&val), &sz);
    RegCloseKey(hkey);
    return st == ERROR_SUCCESS ? (val != 0) : true;
}

std::string collapse_spaces_and_trim(std::string s) {
    std::string out;
    out.reserve(s.size());
    bool prev_space = true;
    for (unsigned char ch : s) {
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            if (!prev_space) {
                out.push_back(' ');
                prev_space = true;
            }
        } else {
            out.push_back(static_cast<char>(ch));
            prev_space = false;
        }
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

void query_cpu_registry_info(std::string& out_name, double& out_base_mhz) {
    out_name.clear();
    out_base_mhz = 0.0;
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                      0, KEY_READ, &hkey) != ERROR_SUCCESS) {
        return;
    }
    wchar_t name_buf[256]{};
    DWORD name_sz = sizeof(name_buf) - sizeof(wchar_t);
    DWORD type = 0;
    if (RegQueryValueExW(hkey, L"ProcessorNameString", nullptr, &type,
                         reinterpret_cast<BYTE*>(name_buf), &name_sz) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ)) {
        out_name = collapse_spaces_and_trim(win::wide_to_utf8(name_buf));
    }
    DWORD mhz = 0;
    DWORD mhz_sz = sizeof(mhz);
    type = 0;
    if (RegQueryValueExW(hkey, L"~MHz", nullptr, &type,
                         reinterpret_cast<BYTE*>(&mhz), &mhz_sz) == ERROR_SUCCESS &&
        type == REG_DWORD) {
        out_base_mhz = static_cast<double>(mhz);
    }
    RegCloseKey(hkey);
}

uint32_t query_physical_core_count() {
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
    if (len == 0) return 0;
    std::vector<uint8_t> buf(len);
    if (!GetLogicalProcessorInformationEx(
            RelationProcessorCore,
            reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data()),
            &len)) {
        return 0;
    }
    uint32_t cores = 0;
    DWORD offset = 0;
    while (offset < len) {
        auto* info = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data() + offset);
        if (info->Size == 0) break;
        if (info->Relationship == RelationProcessorCore) ++cores;
        offset += info->Size;
    }
    return cores;
}

bool is_pdh_status_valid(DWORD cstatus) {
    return cstatus == PDH_CSTATUS_VALID_DATA || cstatus == PDH_CSTATUS_NEW_DATA;
}

bool read_thermal_counter(void* counter_ptr, bool high_precision, double& out_temp_c) {
    if (!counter_ptr) return false;
    auto c = static_cast<PDH_HCOUNTER>(counter_ptr);
    DWORD buf_size = 0;
    DWORD item_count = 0;
    PDH_STATUS st = PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE, &buf_size, &item_count, nullptr);
    if (st != PDH_MORE_DATA || buf_size == 0) return false;

    std::vector<uint8_t> raw(buf_size);
    auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(raw.data());
    if (PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE, &buf_size, &item_count, items) != ERROR_SUCCESS) {
        return false;
    }

    bool found_pref = false;
    double best_pref = 0.0;
    bool found_any = false;
    double best_any = 0.0;

    for (DWORD i = 0; i < item_count; ++i) {
        if (!is_pdh_status_valid(items[i].FmtValue.CStatus)) continue;
        double raw_val = items[i].FmtValue.doubleValue;
        double temp_c = high_precision ? (raw_val / 10.0 - 273.15) : (raw_val - 273.15);
        if (temp_c < 15.0 || temp_c > 115.0) continue;

        if (!found_any || temp_c > best_any) {
            found_any = true;
            best_any = temp_c;
        }
        std::string name_low = items[i].szName ? win::to_lower_ascii(win::wide_to_utf8(items[i].szName)) : std::string();
        if (name_low.find("cpu") != std::string::npos ||
            name_low.find("pkg") != std::string::npos ||
            name_low.find("tz") != std::string::npos) {
            if (!found_pref || temp_c > best_pref) {
                found_pref = true;
                best_pref = temp_c;
            }
        }
    }

    if (found_pref) {
        out_temp_c = best_pref;
        return true;
    }
    if (found_any) {
        out_temp_c = best_any;
        return true;
    }
    return false;
}

std::vector<std::wstring> query_igpu_luid_tokens() {
    std::vector<std::wstring> tokens;
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) || !factory) {
        return tokens;
    }
    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) &&
            (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0 &&
            desc.VendorId != 0x10DE) {
            wchar_t buf[64]{};
            swprintf_s(buf, L"luid_0x%08lX_0x%08lX",
                       static_cast<unsigned long>(desc.AdapterLuid.HighPart),
                       static_cast<unsigned long>(desc.AdapterLuid.LowPart));
            tokens.emplace_back(win::utf8_to_wide(win::to_lower_ascii(win::wide_to_utf8(buf))));
        }
        adapter->Release();
    }
    factory->Release();
    return tokens;
}

} // namespace

WinTelemetry::WinTelemetry() {
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    num_logical_cpus_ = si.dwNumberOfProcessors > 0 ? si.dwNumberOfProcessors : 12;
    num_physical_cpus_ = query_physical_core_count();
    query_cpu_registry_info(cpu_name_, base_cpu_mhz_);
}

WinTelemetry::~WinTelemetry() {
    if (pdh_fast_query_) {
        PdhCloseQuery(static_cast<PDH_HQUERY>(pdh_fast_query_));
        pdh_fast_query_ = nullptr;
        pdh_cpu_perf_counter_ = nullptr;
        pdh_thermal_hp_counter_ = nullptr;
        pdh_thermal_counter_ = nullptr;
    }
    if (pdh_igpu_query_) {
        PdhCloseQuery(static_cast<PDH_HQUERY>(pdh_igpu_query_));
        pdh_igpu_query_ = nullptr;
        pdh_gpu_counter_ = nullptr;
    }
}

bool WinTelemetry::init() {
    PDH_HQUERY q = nullptr;
    if (PdhOpenQueryW(nullptr, 0, &q) == ERROR_SUCCESS && q) {
        PDH_HCOUNTER c_cpu_perf = nullptr;
        PDH_HCOUNTER c_therm_hp = nullptr;
        PDH_HCOUNTER c_therm = nullptr;
        bool any_added = false;

        if (PdhAddEnglishCounterW(q, L"\\Processor Information(_Total)\\% Processor Performance", 0, &c_cpu_perf) == ERROR_SUCCESS) {
            pdh_cpu_perf_counter_ = c_cpu_perf;
            any_added = true;
        }
        if (PdhAddEnglishCounterW(q, L"\\Thermal Zone Information(*)\\High Precision Temperature", 0, &c_therm_hp) == ERROR_SUCCESS) {
            pdh_thermal_hp_counter_ = c_therm_hp;
            any_added = true;
        }
        if (PdhAddEnglishCounterW(q, L"\\Thermal Zone Information(*)\\Temperature", 0, &c_therm) == ERROR_SUCCESS) {
            pdh_thermal_counter_ = c_therm;
            any_added = true;
        }

        if (any_added) {
            PdhCollectQueryData(q);
            pdh_fast_query_ = q;
        } else {
            PdhCloseQuery(q);
        }
    }
    return true;
}

void WinTelemetry::ensure_igpu_query_initialized() {
    if (pdh_igpu_init_attempted_) return;
    pdh_igpu_init_attempted_ = true;

    igpu_luid_tokens_ = query_igpu_luid_tokens();
    if (igpu_luid_tokens_.empty()) return;

    PDH_HQUERY q = nullptr;
    if (PdhOpenQueryW(nullptr, 0, &q) == ERROR_SUCCESS && q) {
        PDH_HCOUNTER c_gpu = nullptr;
        if (PdhAddEnglishCounterW(q, L"\\GPU Engine(*)\\Utilization Percentage", 0, &c_gpu) == ERROR_SUCCESS) {
            pdh_gpu_counter_ = c_gpu;
            PdhCollectQueryData(q);
            pdh_igpu_query_ = q;
        } else {
            PdhCloseQuery(q);
        }
    }
}

double WinTelemetry::sample_cpu_pct() {
    FILETIME idle{}, kernel{}, user{};
    if (!GetSystemTimes(&idle, &kernel, &user)) return 0.0;
    uint64_t i = ft_to_u64(idle);
    uint64_t k = ft_to_u64(kernel);
    uint64_t u = ft_to_u64(user);
    if (!has_prev_cpu_) {
        prev_idle_ = i;
        prev_kernel_ = k;
        prev_user_ = u;
        has_prev_cpu_ = true;
        return 0.0;
    }
    uint64_t di = i - prev_idle_;
    uint64_t dk = k - prev_kernel_;
    uint64_t du = u - prev_user_;
    prev_idle_ = i;
    prev_kernel_ = k;
    prev_user_ = u;
    uint64_t total = dk + du;
    if (total == 0) return 0.0;
    double busy = static_cast<double>(total > di ? (total - di) : 0);
    return std::clamp((busy / static_cast<double>(total)) * 100.0, 0.0, 100.0);
}

double WinTelemetry::sample_cpu_mhz(bool pdh_ok) {
    if (pdh_ok && pdh_cpu_perf_counter_ && base_cpu_mhz_ > 100.0) {
        auto c = static_cast<PDH_HCOUNTER>(pdh_cpu_perf_counter_);
        PDH_FMT_COUNTERVALUE val{};
        if (PdhGetFormattedCounterValue(c, PDH_FMT_DOUBLE, nullptr, &val) == ERROR_SUCCESS &&
            is_pdh_status_valid(val.CStatus) &&
            val.doubleValue > 1.0 && val.doubleValue < 1000.0) {
            return base_cpu_mhz_ * (val.doubleValue / 100.0);
        }
    }

    std::vector<ProcessorPowerInfo> infos(num_logical_cpus_);
    LONG st = CallNtPowerInformation(ProcessorInformation, nullptr, 0,
                                     infos.data(), static_cast<ULONG>(infos.size() * sizeof(ProcessorPowerInfo)));
    if (st != 0 || infos.empty()) return base_cpu_mhz_;
    double sum = 0.0;
    for (const auto& info : infos) sum += static_cast<double>(info.CurrentMhz);
    return sum / static_cast<double>(infos.size());
}

void WinTelemetry::sample_cpu_temp(TelemetrySnapshot& snap, bool pdh_ok) {
    snap.cpu_temp_available = false;
    snap.cpu_temp_c = 0.0;
    if (!pdh_ok) return;

    double best = 0.0;
    if (read_thermal_counter(pdh_thermal_hp_counter_, true, best) ||
        read_thermal_counter(pdh_thermal_counter_, false, best)) {
        snap.cpu_temp_available = true;
        snap.cpu_temp_c = best;
    }
}

double WinTelemetry::sample_igpu_pct(bool pdh_ok) {
    if (!pdh_ok || !pdh_gpu_counter_ || igpu_luid_tokens_.empty()) return 0.0;
    auto c = static_cast<PDH_HCOUNTER>(pdh_gpu_counter_);

    DWORD buf_size = 0;
    DWORD item_count = 0;
    PDH_STATUS st = PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE, &buf_size, &item_count, nullptr);
    if (st != PDH_MORE_DATA || buf_size == 0) return 0.0;

    std::vector<uint8_t> raw(buf_size);
    auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(raw.data());
    if (PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE, &buf_size, &item_count, items) != ERROR_SUCCESS) {
        return 0.0;
    }

    double sum_3d = 0.0;
    for (DWORD i = 0; i < item_count; ++i) {
        if (!is_pdh_status_valid(items[i].FmtValue.CStatus)) continue;
        std::wstring_view raw_name = items[i].szName ? items[i].szName : L"";
        if (raw_name.find(L"engtype_3D") == std::wstring_view::npos) continue;
        std::wstring name_low = win::utf8_to_wide(win::to_lower_ascii(win::wide_to_utf8(raw_name)));
        bool match_igpu = false;
        for (const auto& tok : igpu_luid_tokens_) {
            if (name_low.find(tok) != std::wstring::npos) {
                match_igpu = true;
                break;
            }
        }
        if (!match_igpu) continue;
        sum_3d += std::max(0.0, items[i].FmtValue.doubleValue);
    }
    return std::clamp(sum_3d, 0.0, 100.0);
}

void WinTelemetry::sample_memory(TelemetrySnapshot& snap, double ram_warn_gb) {
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        constexpr double kGb = 1024.0 * 1024.0 * 1024.0;
        snap.ram_total_gb = static_cast<double>(ms.ullTotalPhys) / kGb;
        snap.ram_free_gb = static_cast<double>(ms.ullAvailPhys) / kGb;
        snap.ram_used_gb = std::max(0.0, snap.ram_total_gb - snap.ram_free_gb);
        snap.ram_used_pct = snap.ram_total_gb > 0.0 ? (snap.ram_used_gb / snap.ram_total_gb) * 100.0 : 0.0;
        snap.ram_dual_channel_ok = snap.ram_used_gb < ram_warn_gb;
    }

    PERFORMANCE_INFORMATION pi{};
    pi.cb = sizeof(pi);
    if (GetPerformanceInfo(&pi, sizeof(pi))) {
        double page_gb = static_cast<double>(pi.PageSize) / (1024.0 * 1024.0 * 1024.0);
        snap.ram_commit_gb = static_cast<double>(pi.CommitTotal) * page_gb;
        snap.ram_cache_gb = static_cast<double>(pi.SystemCache) * page_gb;
    }

    int64_t now = snap.timestamp_ms;
    ram_history_.emplace_back(now, snap.ram_used_gb);
    while (ram_history_.size() > 1 && (now - ram_history_.front().first) > 35000) {
        ram_history_.pop_front();
    }
    if (!ram_history_.empty()) {
        snap.ram_delta_30s_gb = snap.ram_used_gb - ram_history_.front().second;
    }
}

void WinTelemetry::sample_foreground(TelemetrySnapshot& snap) {
    HWND fg = GetForegroundWindow();
    if (!fg) {
        snap.fg_pid = 0;
        snap.fg_name.clear();
        snap.fg_exe_path.clear();
        snap.is_fullscreen = false;
        snap.is_exclusive_fullscreen = false;
        return;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    snap.fg_pid = pid;
    std::string exe;
    if (pid > 0 && win::query_process_image_path(pid, exe)) {
        snap.fg_exe_path = exe;
        snap.fg_name = win::basename_lower(exe);
    }

    // Fullscreen detection without any hooks
    bool is_fs = false;
    bool is_excl = false;
    if (snap.fg_name != "explorer.exe" && snap.fg_name != "searchhost.exe" && !snap.fg_name.empty()) {
        RECT wr{};
        HMONITOR mon = MonitorFromWindow(fg, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetWindowRect(fg, &wr) && GetMonitorInfoW(mon, &mi)) {
            int tol = 2;
            bool covers = wr.left <= mi.rcMonitor.left + tol &&
                          wr.top <= mi.rcMonitor.top + tol &&
                          wr.right >= mi.rcMonitor.right - tol &&
                          wr.bottom >= mi.rcMonitor.bottom - tol;
            if (covers) {
                LONG_PTR style = GetWindowLongPtrW(fg, GWL_STYLE);
                bool borderless = (style & WS_CAPTION) == 0 && (style & WS_THICKFRAME) == 0;
                if (borderless) {
                    is_fs = true;
                }
            }
        }
    }

    QUERY_USER_NOTIFICATION_STATE qns{};
    if (SHQueryUserNotificationState(&qns) == S_OK && qns == QUNS_RUNNING_D3D_FULL_SCREEN) {
        is_fs = true;
        is_excl = true;
    }

    snap.is_fullscreen = is_fs;
    snap.is_exclusive_fullscreen = is_excl;
}

void WinTelemetry::sample_power_and_disks(TelemetrySnapshot& snap) {
    int64_t now = snap.timestamp_ms;
    if (last_slow_poll_ms_ == 0 || (now - last_slow_poll_ms_) >= 5000) {
        last_slow_poll_ms_ = now;
        SYSTEM_POWER_STATUS sps{};
        if (GetSystemPowerStatus(&sps)) {
            cached_has_battery_ = ((sps.BatteryFlag & 128) == 0) && (sps.BatteryLifePercent <= 100);
            if (!cached_has_battery_) {
                cached_on_battery_ = false;
                cached_battery_pct_ = 100;
            } else {
                cached_on_battery_ = (sps.ACLineStatus == 0);
                cached_battery_pct_ = static_cast<int>(sps.BatteryLifePercent);
            }
        }
        cached_disks_.clear();
        constexpr double kGb = 1024.0 * 1024.0 * 1024.0;
        wchar_t drives_buf[512]{};
        DWORD dlen = GetLogicalDriveStringsW(static_cast<DWORD>(std::size(drives_buf) - 1), drives_buf);
        for (const wchar_t* p = drives_buf; dlen > 0 && *p != L'\0' && cached_disks_.size() < 8; p += std::wcslen(p) + 1) {
            if (GetDriveTypeW(p) != DRIVE_FIXED) continue;
            ULARGE_INTEGER free_avail{}, total_bytes{}, total_free{};
            if (GetDiskFreeSpaceExW(p, &free_avail, &total_bytes, &total_free)) {
                DiskUsage du;
                std::string root_utf8 = win::wide_to_utf8(p);
                du.drive = (root_utf8.size() >= 2 && root_utf8[1] == ':') ? root_utf8.substr(0, 2) : root_utf8;
                du.free_gb = static_cast<double>(free_avail.QuadPart) / kGb;
                du.total_gb = static_cast<double>(total_bytes.QuadPart) / kGb;
                cached_disks_.push_back(std::move(du));
            }
        }
        cached_power_plan_ = query_active_plan_name();
        cached_transparency_ = query_transparency_enabled();
    }
    snap.has_battery = cached_has_battery_;
    snap.on_battery = cached_on_battery_;
    snap.battery_pct = cached_battery_pct_;
    snap.disks = cached_disks_;
    snap.active_power_plan = cached_power_plan_;
    snap.transparency_enabled = cached_transparency_;
}

void WinTelemetry::sample_os_settings(TelemetrySnapshot&) {}

void WinTelemetry::poll_system(TelemetrySnapshot& snap, double ram_warn_gb, bool include_igpu) {
    snap.timestamp_ms = win::now_epoch_ms();
    snap.cpu_name = cpu_name_;
    snap.cpu_physical_cores = num_physical_cpus_;
    snap.cpu_logical_cores = num_logical_cpus_;

    bool fast_ok = false;
    if (pdh_fast_query_) {
        fast_ok = (PdhCollectQueryData(static_cast<PDH_HQUERY>(pdh_fast_query_)) == ERROR_SUCCESS);
    }

    snap.cpu_pct = sample_cpu_pct();
    snap.cpu_mhz = sample_cpu_mhz(fast_ok);
    sample_cpu_temp(snap, fast_ok);

    if (include_igpu) {
        ensure_igpu_query_initialized();
        if (pdh_igpu_query_ && (last_igpu_poll_ms_ == 0 || (snap.timestamp_ms - last_igpu_poll_ms_) >= 2000)) {
            last_igpu_poll_ms_ = snap.timestamp_ms;
            if (PdhCollectQueryData(static_cast<PDH_HQUERY>(pdh_igpu_query_)) == ERROR_SUCCESS) {
                cached_igpu_util_pct_ = sample_igpu_pct(true);
            }
        }
        snap.igpu_util_pct = cached_igpu_util_pct_;
    } else {
        snap.igpu_util_pct = 0.0;
    }

    sample_memory(snap, ram_warn_gb);
    sample_foreground(snap);
    sample_power_and_disks(snap);
}

std::vector<ProcessInfo> WinTelemetry::poll_processes(const TelemetrySnapshot& snap,
                                                      const std::unordered_map<uint32_t, double>& pid_vram_mb,
                                                      size_t max_count) {
    std::vector<ProcessInfo> procs;
    HANDLE hsnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hsnap == INVALID_HANDLE_VALUE) return procs;

    int64_t now = win::now_epoch_ms();
    double dt_100ns = (prev_proc_poll_ms_ > 0)
                          ? static_cast<double>(std::max<int64_t>(200, now - prev_proc_poll_ms_)) * 10000.0 * num_logical_cpus_
                          : 0.0;
    std::unordered_map<uint32_t, uint64_t> cur_cpu;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(hsnap, &pe)) {
        do {
            uint32_t pid = pe.th32ProcessID;
            if (pid == 0) continue;
            ProcessInfo info;
            info.pid = pid;
            info.name = win::wide_to_utf8(pe.szExeFile);
            info.is_foreground = (pid == snap.fg_pid && pid != 0);

            HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (h) {
                wchar_t buf[MAX_PATH * 4]{};
                DWORD len = static_cast<DWORD>(std::size(buf));
                if (QueryFullProcessImageNameW(h, 0, buf, &len) && len > 0) {
                    info.exe_path = win::wide_to_utf8(std::wstring_view(buf, len));
                }
                PROCESS_MEMORY_COUNTERS_EX pmc{};
                pmc.cb = sizeof(pmc);
                if (GetProcessMemoryInfo(h, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
                    info.ram_mb = static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
                    info.private_mb = static_cast<double>(pmc.PrivateUsage) / (1024.0 * 1024.0);
                }
                FILETIME ct{}, et{}, kt{}, ut{};
                if (GetProcessTimes(h, &ct, &et, &kt, &ut)) {
                    uint64_t total_t = ft_to_u64(kt) + ft_to_u64(ut);
                    cur_cpu[pid] = total_t;
                    if (dt_100ns > 0.0) {
                        auto it = prev_proc_cpu_.find(pid);
                        if (it != prev_proc_cpu_.end() && total_t >= it->second) {
                            info.cpu_pct = std::clamp((static_cast<double>(total_t - it->second) / dt_100ns) * 100.0, 0.0, 100.0);
                        }
                    }
                }
                info.is_eco_qos = is_eco_qos_enabled(h);
                CloseHandle(h);
            }
            if (auto it = pid_vram_mb.find(pid); it != pid_vram_mb.end()) {
                info.vram_mb = it->second;
            }
            procs.push_back(std::move(info));
        } while (Process32NextW(hsnap, &pe));
    }
    CloseHandle(hsnap);

    prev_proc_cpu_ = std::move(cur_cpu);
    prev_proc_poll_ms_ = now;

    std::sort(procs.begin(), procs.end(), [](const ProcessInfo& a, const ProcessInfo& b) {
        if (std::abs(a.ram_mb - b.ram_mb) > 5.0) return a.ram_mb > b.ram_mb;
        return a.vram_mb > b.vram_mb;
    });
    if (procs.size() > max_count) {
        procs.resize(max_count);
    }
    return procs;
}

} // namespace cl
