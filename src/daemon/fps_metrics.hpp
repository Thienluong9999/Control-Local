#pragma once

#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

#include "common/types.hpp"

namespace cl {

enum class FpsSourceKind : uint8_t { DxgKrnl = 1, D3D9 = 2, Dxgi = 3 };

class FpsMetricsEngine {
public:
    explicit FpsMetricsEngine(uint32_t self_pid = 0);

    void set_foreground_hint(uint32_t fg_pid, const std::string& fg_name);
    void on_present(uint32_t pid, FpsSourceKind source, int64_t qpc_ticks, int64_t qpc_freq, int64_t now_ms);
    void reset_session();
    FpsTelemetry snapshot(int64_t now_ms) const;

private:
    static constexpr size_t kMaxFrameSamples = 2000;
    static constexpr size_t kMaxGraphBuckets = 96;
    static constexpr double kBucketWidthMs = 50.0;
    static constexpr double kInstantWindowMs = 500.0;
    static constexpr double kSmoothTauMs = 150.0;
    static constexpr int64_t kSourceDedupWindowMs = 2000;
    static constexpr int64_t kActiveTimeoutMs = 3000;
    static constexpr int64_t kPidPruneTimeoutMs = 10000;
    static constexpr double kMinDeltaMs = 0.1;
    static constexpr double kMaxDeltaMs = 2000.0;
    static constexpr size_t kMinFramesForLow1Pct = 20;
    static constexpr size_t kMinFramesForLow01Pct = 50;

    struct PidSourceState {
        FpsSourceKind active_source = FpsSourceKind::DxgKrnl;
        bool has_source = false;
        bool name_resolved = false;
        bool ignored = false;
        std::string exe_name;
        int64_t source_last_ms = 0;
        int64_t last_qpc_ticks = 0;
        int64_t last_present_ms = 0;
        double last_qpc_ms = 0.0;
    };

    struct FrameSample {
        double qpc_ms = 0.0;
        double dt_ms = 0.0;
    };

    struct GraphBucket {
        int64_t bucket_id = 0;
        double max_frametime_ms = 0.0;
        double min_fps = 0.0;
    };

    void reset_session_locked();
    void record_frame_locked(uint32_t pid, FpsSourceKind source, double qpc_ms, double dt_ms, int64_t now_ms);
    void push_bucket_locked(int64_t bucket_id, double dt_ms);
    void prune_stale_pids_locked(int64_t now_ms);
    bool should_switch_target_locked(uint32_t pid, int64_t now_ms) const;
    double compute_instant_fps_locked() const;
    double compute_low_pct_fps_locked(size_t min_frames, size_t divisor) const;
    static bool is_system_shell_process(std::string_view exe_name_lower);
    static const char* source_api_tag(FpsSourceKind source);

    uint32_t self_pid_ = 0;
    mutable std::mutex mtx_;

    uint32_t fg_pid_ = 0;
    std::string fg_name_;
    std::string fg_name_lower_;

    std::unordered_map<uint32_t, PidSourceState> pid_states_;
    int64_t last_prune_ms_ = 0;

    uint32_t target_pid_ = 0;
    std::string target_name_;
    FpsSourceKind target_source_ = FpsSourceKind::DxgKrnl;
    int64_t last_target_present_ms_ = 0;
    double last_target_qpc_ms_ = 0.0;
    double raw_frametime_ms_ = 0.0;
    double smoothed_frametime_ms_ = 0.0;
    uint64_t total_frames_ = 0;
    double total_active_ms_ = 0.0;

    std::array<FrameSample, kMaxFrameSamples> samples_{};
    size_t sample_head_ = 0;
    size_t sample_count_ = 0;

    std::array<GraphBucket, kMaxGraphBuckets> buckets_{};
    size_t bucket_head_ = 0;
    size_t bucket_count_ = 0;
};

struct GameDetectInput {
    int64_t now_ms = 0;
    OperatingMode mode = OperatingMode::Auto;
    uint32_t fg_pid = 0;
    std::string fg_name;
    std::string fg_category;
    bool is_fullscreen = false;
    bool is_exclusive_fullscreen = false;
    bool nvml_available = false;
    double rtx_gpu_util_pct = 0.0;
    double fg_vram_mb = 0.0;
    int fg_gpu_pref = 0;
    bool etw_fg_active = false;
    bool tracked_game_alive = true;
    int64_t exit_sustain_ms = 3000;
};

class GameActivityDetector {
public:
    static bool is_excluded_non_game(std::string_view exe_name_lower);
    bool update(const GameDetectInput& in);
    bool in_game() const;
    uint32_t tracked_game_pid() const;
    bool last_update_exited_process() const;
    void reset();

private:
    static constexpr int64_t kEnterSustainMs = 1500;
    static constexpr int64_t kMinExitSustainMs = 1000;
    static constexpr int64_t kMaxExitSustainMs = 8000;

    bool in_game_ = false;
    bool exited_process_ = false;
    uint32_t tracked_game_pid_ = 0;
    bool has_true_since_ = false;
    bool has_false_since_ = false;
    int64_t true_since_ms_ = 0;
    int64_t false_since_ms_ = 0;
};

} // namespace cl
