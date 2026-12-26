#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/types.hpp"

namespace cl {

class WinTelemetry {
public:
    WinTelemetry();
    ~WinTelemetry();

    WinTelemetry(const WinTelemetry&) = delete;
    WinTelemetry& operator=(const WinTelemetry&) = delete;

    bool init();
    void poll_system(TelemetrySnapshot& snap, double ram_warn_gb);
    std::vector<ProcessInfo> poll_processes(const TelemetrySnapshot& snap,
                                            const std::unordered_map<uint32_t, double>& pid_vram_mb,
                                            size_t max_count = 64);

private:
    double sample_cpu_pct();
    double sample_cpu_mhz(bool pdh_ok);
    void sample_cpu_temp(TelemetrySnapshot& snap, bool pdh_ok);
    double sample_igpu_pct(bool pdh_ok);
    void sample_memory(TelemetrySnapshot& snap, double ram_warn_gb);
    void sample_foreground(TelemetrySnapshot& snap);
    void sample_power_and_disks(TelemetrySnapshot& snap);
    void sample_os_settings(TelemetrySnapshot& snap);

    uint64_t prev_idle_ = 0;
    uint64_t prev_kernel_ = 0;
    uint64_t prev_user_ = 0;
    bool has_prev_cpu_ = false;

    void* pdh_query_ = nullptr;
    void* pdh_gpu_counter_ = nullptr;
    void* pdh_cpu_perf_counter_ = nullptr;
    void* pdh_thermal_hp_counter_ = nullptr;
    void* pdh_thermal_counter_ = nullptr;
    std::vector<std::wstring> igpu_luid_tokens_;

    std::string cpu_name_;
    double base_cpu_mhz_ = 0.0;
    uint32_t num_physical_cpus_ = 0;
    uint32_t num_logical_cpus_ = 12;

    std::deque<std::pair<int64_t, double>> ram_history_;
    int64_t last_slow_poll_ms_ = 0;
    std::vector<DiskUsage> cached_disks_;
    bool cached_has_battery_ = true;
    bool cached_on_battery_ = false;
    int cached_battery_pct_ = 100;
    std::string cached_power_plan_;
    bool cached_transparency_ = true;

    std::unordered_map<uint32_t, uint64_t> prev_proc_cpu_;
    int64_t prev_proc_poll_ms_ = 0;
};

} // namespace cl
