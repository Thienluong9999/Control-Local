#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>

#include "common/types.hpp"

namespace cl {

class NvmlTelemetry {
public:
    NvmlTelemetry();
    ~NvmlTelemetry();

    NvmlTelemetry(const NvmlTelemetry&) = delete;
    NvmlTelemetry& operator=(const NvmlTelemetry&) = delete;

    bool init();
    bool available() const { return initialized_; }
    void poll(TelemetrySnapshot& snap, std::unordered_map<uint32_t, double>& out_pid_vram_mb);

private:
    void* dll_ = nullptr;
    void* device_ = nullptr;
    std::string gpu_name_;
    bool initialized_ = false;
};

} // namespace cl
