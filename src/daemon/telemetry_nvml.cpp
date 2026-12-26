#include "daemon/telemetry_nvml.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <string>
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

template <typename Fn>
Fn load_sym(HMODULE mod, const char* name) {
    return reinterpret_cast<Fn>(GetProcAddress(mod, name));
}

void collect_procs(FnGetProcsV3 fn, nvmlDevice_t dev, std::unordered_map<uint32_t, double>& out) {
    if (!fn) return;
    unsigned int count = 0;
    fn(dev, &count, nullptr);
    if (count == 0) return;
    if (count > 256) count = 256;
    std::vector<NvmlProcessInfo_v2> buf(count);
    if (fn(dev, &count, buf.data()) == kNvmlSuccess) {
        for (unsigned int i = 0; i < count; ++i) {
            if (buf[i].usedGpuMemory == ~0ULL) continue;
            double mb = static_cast<double>(buf[i].usedGpuMemory) / (1024.0 * 1024.0);
            out[buf[i].pid] = std::max(out[buf[i].pid], mb);
        }
    }
}

} // namespace

NvmlTelemetry::NvmlTelemetry() = default;

NvmlTelemetry::~NvmlTelemetry() {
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

    collect_procs(g_nvml.get_gfx_procs, device_, out_pid_vram_mb);
    collect_procs(g_nvml.get_cmp_procs, device_, out_pid_vram_mb);
}

} // namespace cl
