#include "daemon/telemetry_nvml.hpp"
#include "common/win_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dxgi.h>
#include <pdh.h>
#include <pdhmsg.h>

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace cl {

namespace {

using nvmlReturn_t = int;
using nvmlDevice_t = void*;

constexpr nvmlReturn_t kNvmlSuccess = 0;
constexpr int kNvmlTempGpu = 0;
constexpr int kNvmlClockGraphics = 0;
constexpr int kNvmlClockMem = 2;

struct NvmlUtilization {
    unsigned int gpu;
    unsigned int memory;
};

struct NvmlMemory {
    unsigned long long total;
    unsigned long long free;
    unsigned long long used;
};

struct NvmlProcessInfo_v2 {
    unsigned int pid;
    unsigned long long usedGpuMemory;
    unsigned int gpuInstanceId;
    unsigned int computeInstanceId;
};

using FnInitV2 = nvmlReturn_t(*)();
using FnShutdown = nvmlReturn_t(*)();
using FnGetHandle = nvmlReturn_t(*)(unsigned int, nvmlDevice_t*);
using FnGetName = nvmlReturn_t(*)(nvmlDevice_t, char*, unsigned int);
using FnGetTemp = nvmlReturn_t(*)(nvmlDevice_t, int, unsigned int*);
using FnGetUtil = nvmlReturn_t(*)(nvmlDevice_t, NvmlUtilization*);
using FnGetMem = nvmlReturn_t(*)(nvmlDevice_t, NvmlMemory*);
using FnGetPower = nvmlReturn_t(*)(nvmlDevice_t, unsigned int*);
using FnGetClock = nvmlReturn_t(*)(nvmlDevice_t, int, unsigned int*);
using FnGetPState = nvmlReturn_t(*)(nvmlDevice_t, int*);
using FnGetProcsV3 = nvmlReturn_t(*)(nvmlDevice_t, unsigned int*, NvmlProcessInfo_v2*);

struct NvmlFns {
    FnInitV2 init_v2 = nullptr;
    FnShutdown shutdown = nullptr;
    FnGetHandle get_handle = nullptr;
    FnGetName get_name = nullptr;
    FnGetTemp get_temp = nullptr;
    FnGetUtil get_util = nullptr;
    FnGetMem get_mem = nullptr;
    FnGetPower get_power = nullptr;
    FnGetClock get_clock = nullptr;
    FnGetPState get_pstate = nullptr;
    FnGetProcsV3 get_gfx_procs = nullptr;
    FnGetProcsV3 get_cmp_procs = nullptr;
} g_nvml;

// Persistent per-instance WDDM PDH fallback state (kept here so telemetry_nvml.hpp stays unchanged).
struct WddmVramPdhState {
    PDH_HQUERY query = nullptr;
    PDH_HCOUNTER counter = nullptr;
    std::vector<std::wstring> nvidia_luids;
    std::vector<uint8_t> buf;
    bool initialized = false;
    bool ready = false;

    ~WddmVramPdhState() {
        if (query) {
            PdhCloseQuery(query);
            query = nullptr;
            counter = nullptr;
        }
    }
};

std::mutex g_pdh_mtx;
std::unordered_map<const NvmlTelemetry*, WddmVramPdhState> g_pdh_states;

std::vector<std::wstring> query_nvidia_luid_tokens() {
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
            desc.VendorId == 0x10DE) {
            wchar_t buf[64]{};
            swprintf_s(buf, L"luid_0x%08lx_0x%08lx",
                       static_cast<unsigned long>(desc.AdapterLuid.HighPart),
                       static_cast<unsigned long>(desc.AdapterLuid.LowPart));
            tokens.emplace_back(buf);
        }
        adapter->Release();
    }
    factory->Release();
    return tokens;
}

bool ensure_wddm_pdh_ready(WddmVramPdhState& st) {
    if (st.initialized) return st.ready;
    st.initialized = true;
    st.nvidia_luids = query_nvidia_luid_tokens();

    PDH_HQUERY q = nullptr;
    if (PdhOpenQueryW(nullptr, 0, &q) != ERROR_SUCCESS || !q) {
        return false;
    }
    PDH_HCOUNTER c = nullptr;
    if (PdhAddEnglishCounterW(q, L"\\GPU Process Memory(*)\\Dedicated Usage", 0, &c) != ERROR_SUCCESS || !c) {
        PdhCloseQuery(q);
        return false;
    }
    st.query = q;
    st.counter = c;
    st.ready = true;
    return true;
}

bool parse_pdh_gpu_pid(std::wstring_view name_low, uint32_t& out_pid) {
    if (name_low.size() < 6 || name_low.compare(0, 4, L"pid_") != 0) return false;
    size_t pos = 4;
    uint64_t pid = 0;
    bool has_digit = false;
    while (pos < name_low.size() && name_low[pos] >= L'0' && name_low[pos] <= L'9') {
        has_digit = true;
        pid = pid * 10 + static_cast<uint64_t>(name_low[pos] - L'0');
        if (pid > 0xFFFFFFFFULL) return false;
        ++pos;
    }
    if (!has_digit || pid <= 4 || pos >= name_low.size() || name_low[pos] != L'_') return false;
    out_pid = static_cast<uint32_t>(pid);
    return true;
}

void poll_wddm_pid_vram(const NvmlTelemetry* owner,
                        const std::unordered_set<uint32_t>& unavailable_pids,
                        std::unordered_map<uint32_t, double>& out_pid_vram_mb) {
    std::lock_guard<std::mutex> lk(g_pdh_mtx);
    auto& st = g_pdh_states[owner];
    if (!ensure_wddm_pdh_ready(st)) return;
    if (PdhCollectQueryData(st.query) != ERROR_SUCCESS) return;

    DWORD buf_size = 0;
    DWORD item_count = 0;
    PDH_STATUS status = PdhGetFormattedCounterArrayW(st.counter, PDH_FMT_LARGE, &buf_size, &item_count, nullptr);
    if (status != PDH_MORE_DATA || buf_size == 0) return;

    if (st.buf.size() < buf_size) st.buf.resize(buf_size);
    auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(st.buf.data());
    if (PdhGetFormattedCounterArrayW(st.counter, PDH_FMT_LARGE, &buf_size, &item_count, items) != ERROR_SUCCESS) {
        return;
    }

    std::unordered_map<uint32_t, double> pdh_totals_mb;
    const bool filter_luid = !st.nvidia_luids.empty();
    for (DWORD i = 0; i < item_count; ++i) {
        const DWORD cstat = items[i].FmtValue.CStatus;
        if (cstat != PDH_CSTATUS_VALID_DATA && cstat != PDH_CSTATUS_NEW_DATA) continue;
        const LONGLONG bytes = items[i].FmtValue.largeValue;
        if (bytes <= 0 || !items[i].szName) continue;

        std::wstring name_low = items[i].szName;
        std::transform(name_low.begin(), name_low.end(), name_low.begin(), [](wchar_t ch) {
            return (ch >= L'A' && ch <= L'Z') ? static_cast<wchar_t>(ch + 32) : ch;
        });

        uint32_t pid = 0;
        if (!parse_pdh_gpu_pid(name_low, pid)) continue;

        if (filter_luid) {
            bool luid_match = false;
            for (const auto& tok : st.nvidia_luids) {
                if (name_low.find(tok) != std::wstring::npos) {
                    luid_match = true;
                    break;
                }
            }
            if (!luid_match) continue;
        } else if (!unavailable_pids.empty() && unavailable_pids.find(pid) == unavailable_pids.end()) {
            continue;
        }

        double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
        pdh_totals_mb[pid] += mb;
    }

    for (const auto& [pid, mb] : pdh_totals_mb) {
        if (mb > 0.0) {
            out_pid_vram_mb[pid] = std::max(out_pid_vram_mb[pid], mb);
        }
    }
}

template <typename Fn>
Fn load_sym(HMODULE mod, const char* name) {
    return reinterpret_cast<Fn>(GetProcAddress(mod, name));
}

bool collect_procs(FnGetProcsV3 fn,
                   nvmlDevice_t dev,
                   std::unordered_map<uint32_t, double>& out,
                   std::unordered_set<uint32_t>& out_unavailable_pids) {
    if (!fn) return false;
    bool saw_unavailable = false;
    unsigned int count = 0;
    fn(dev, &count, nullptr);
    if (count == 0) return false;
    if (count > 256) count = 256;
    std::vector<NvmlProcessInfo_v2> buf(count);
    if (fn(dev, &count, buf.data()) == kNvmlSuccess) {
        for (unsigned int i = 0; i < count; ++i) {
            if (buf[i].usedGpuMemory == ~0ULL) {
                out_unavailable_pids.insert(buf[i].pid);
                saw_unavailable = true;
                continue;
            }
            double mb = static_cast<double>(buf[i].usedGpuMemory) / (1024.0 * 1024.0);
            out[buf[i].pid] = std::max(out[buf[i].pid], mb);
        }
    }
    return saw_unavailable;
}

} // namespace

NvmlTelemetry::NvmlTelemetry() = default;

NvmlTelemetry::~NvmlTelemetry() {
    {
        std::lock_guard<std::mutex> lk(g_pdh_mtx);
        g_pdh_states.erase(this);
    }
    if (initialized_ && g_nvml.shutdown) {
        g_nvml.shutdown();
    }
    if (dll_) {
        FreeLibrary(static_cast<HMODULE>(dll_));
        dll_ = nullptr;
    }
}

bool NvmlTelemetry::init() {
    if (initialized_) return true;
    HMODULE mod = LoadLibraryW(L"C:\\Windows\\System32\\nvml.dll");
    if (!mod) mod = LoadLibraryW(L"nvml.dll");
    if (!mod) return false;
    dll_ = mod;

    g_nvml.init_v2 = load_sym<FnInitV2>(mod, "nvmlInit_v2");
    g_nvml.shutdown = load_sym<FnShutdown>(mod, "nvmlShutdown");
    g_nvml.get_handle = load_sym<FnGetHandle>(mod, "nvmlDeviceGetHandleByIndex_v2");
    g_nvml.get_name = load_sym<FnGetName>(mod, "nvmlDeviceGetName");
    g_nvml.get_temp = load_sym<FnGetTemp>(mod, "nvmlDeviceGetTemperature");
    g_nvml.get_util = load_sym<FnGetUtil>(mod, "nvmlDeviceGetUtilizationRates");
    g_nvml.get_mem = load_sym<FnGetMem>(mod, "nvmlDeviceGetMemoryInfo");
    g_nvml.get_power = load_sym<FnGetPower>(mod, "nvmlDeviceGetPowerUsage");
    g_nvml.get_clock = load_sym<FnGetClock>(mod, "nvmlDeviceGetClockInfo");
    g_nvml.get_pstate = load_sym<FnGetPState>(mod, "nvmlDeviceGetPerformanceState");
    g_nvml.get_gfx_procs = load_sym<FnGetProcsV3>(mod, "nvmlDeviceGetGraphicsRunningProcesses_v3");
    g_nvml.get_cmp_procs = load_sym<FnGetProcsV3>(mod, "nvmlDeviceGetComputeRunningProcesses_v3");

    if (!g_nvml.init_v2 || !g_nvml.get_handle) {
        return false;
    }
    if (g_nvml.init_v2() != kNvmlSuccess) {
        return false;
    }
    if (g_nvml.get_handle(0, &device_) != kNvmlSuccess || !device_) {
        return false;
    }
    if (g_nvml.get_name) {
        char name_buf[128]{};
        if (g_nvml.get_name(device_, name_buf, static_cast<unsigned int>(sizeof(name_buf))) == kNvmlSuccess) {
            gpu_name_ = name_buf;
            while (!gpu_name_.empty() && (gpu_name_.back() == ' ' || gpu_name_.back() == '\t' ||
                                          gpu_name_.back() == '\r' || gpu_name_.back() == '\n')) {
                gpu_name_.pop_back();
            }
        }
    }
    initialized_ = true;
    return true;
}

void NvmlTelemetry::poll(TelemetrySnapshot& snap, std::unordered_map<uint32_t, double>& out_pid_vram_mb) {
    out_pid_vram_mb.clear();
    if (!initialized_ || !device_) {
        snap.nvml_available = false;
        snap.gpu_name.clear();
        return;
    }
    snap.nvml_available = true;
    snap.gpu_name = gpu_name_;

    unsigned int temp = 0;
    if (g_nvml.get_temp && g_nvml.get_temp(device_, kNvmlTempGpu, &temp) == kNvmlSuccess) {
        snap.rtx_temp_c = static_cast<double>(temp);
    }

    NvmlUtilization util{};
    if (g_nvml.get_util && g_nvml.get_util(device_, &util) == kNvmlSuccess) {
        snap.rtx_gpu_util_pct = static_cast<double>(util.gpu);
        snap.rtx_mem_util_pct = static_cast<double>(util.memory);
    }

    NvmlMemory mem{};
    if (g_nvml.get_mem && g_nvml.get_mem(device_, &mem) == kNvmlSuccess) {
        snap.rtx_vram_total_mb = static_cast<double>(mem.total) / (1024.0 * 1024.0);
        snap.rtx_vram_used_mb = static_cast<double>(mem.used) / (1024.0 * 1024.0);
        snap.rtx_vram_free_mb = static_cast<double>(mem.free) / (1024.0 * 1024.0);
    }

    unsigned int mw = 0;
    if (g_nvml.get_power && g_nvml.get_power(device_, &mw) == kNvmlSuccess) {
        snap.rtx_power_w = static_cast<double>(mw) / 1000.0;
    }

    unsigned int clk = 0;
    if (g_nvml.get_clock && g_nvml.get_clock(device_, kNvmlClockGraphics, &clk) == kNvmlSuccess) {
        snap.rtx_gpu_clock_mhz = clk;
    }
    if (g_nvml.get_clock && g_nvml.get_clock(device_, kNvmlClockMem, &clk) == kNvmlSuccess) {
        snap.rtx_mem_clock_mhz = clk;
    }

    int pstate = 0;
    if (g_nvml.get_pstate && g_nvml.get_pstate(device_, &pstate) == kNvmlSuccess) {
        snap.rtx_pstate = static_cast<uint32_t>(pstate >= 0 ? pstate : 0);
    }

    std::unordered_set<uint32_t> unavailable_pids;
    bool saw_unavailable = collect_procs(g_nvml.get_gfx_procs, device_, out_pid_vram_mb, unavailable_pids);
    saw_unavailable = collect_procs(g_nvml.get_cmp_procs, device_, out_pid_vram_mb, unavailable_pids) || saw_unavailable;

    // On Windows WDDM, NVML often returns ~0ULL (NVML_VALUE_NOT_AVAILABLE) for per-PID VRAM.
    if (saw_unavailable || (snap.rtx_vram_used_mb >= 200.0 && out_pid_vram_mb.empty())) {
        poll_wddm_pid_vram(this, unavailable_pids, out_pid_vram_mb);
    }
}

} // namespace cl
