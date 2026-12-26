#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>

namespace cl {

class FpsMetricsEngine;

inline constexpr wchar_t kFpsEtwSessionName[] = L"ControlLocalFpsEtw";
inline constexpr GUID kFpsEtwSessionGuid = {
    0x7c4a8f10, 0x3e5b, 0x4b21, {0x9a, 0x0c, 0x43, 0x54, 0x52, 0x4c, 0x46, 0x50}
};

bool start_fps_etw_session_kernel(bool grant_user_realtime_acl, unsigned long* out_err = nullptr);
bool stop_fps_etw_session_if_running();

class FpsEtwMonitor {
public:
    using ElevatedStartFn = std::function<bool()>;
    using ElevatedStopFn = std::function<void()>;

    explicit FpsEtwMonitor(FpsMetricsEngine* engine);
    ~FpsEtwMonitor();

    FpsEtwMonitor(const FpsEtwMonitor&) = delete;
    FpsEtwMonitor& operator=(const FpsEtwMonitor&) = delete;

    bool start(ElevatedStartFn elev_start = nullptr, ElevatedStopFn elev_stop = nullptr);
    void stop();
    bool is_running() const;
    bool needs_permission() const;

private:
    static void WINAPI event_record_callback(PEVENT_RECORD record);
    void handle_record(PEVENT_RECORD record);

    FpsMetricsEngine* engine_ = nullptr;
    int64_t qpc_freq_ = 0;

    std::mutex lifecycle_mtx_;
    std::thread worker_;
    TRACEHANDLE trace_handle_ = INVALID_PROCESSTRACE_HANDLE;
    ElevatedStopFn elev_stop_;
    bool used_elevated_ = false;
    std::atomic<bool> running_{false};
    std::atomic<bool> needs_permission_{false};
};

} // namespace cl
