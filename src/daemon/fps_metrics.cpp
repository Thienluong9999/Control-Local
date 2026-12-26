#include "daemon/fps_metrics.hpp"
#include "common/win_utils.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <vector>

namespace cl {

namespace {

std::string normalize_exe_stem(std::string_view raw) {
    size_t slash = raw.find_last_of("\\/");
    if (slash != std::string_view::npos) raw.remove_prefix(slash + 1);
    while (!raw.empty() && (raw.front() == ' ' || raw.front() == '"')) raw.remove_prefix(1);
    while (!raw.empty() && (raw.back() == ' ' || raw.back() == '"')) raw.remove_suffix(1);

    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c + ('a' - 'A')));
        else out.push_back(c);
    }
    if (out.size() > 4 && out.compare(out.size() - 4, 4, ".exe") == 0) {
        out.resize(out.size() - 4);
    }
    return out;
}

constexpr std::array<std::string_view, 17> kShellStems = {
    "dwm",
    "explorer",
    "searchhost",
    "shellexperiencehost",
    "startmenuexperiencehost",
    "textinputhost",
    "lockapp",
    "sihost",
    "csrss",
    "controllocal",
    "taskmgr",
    "applicationframehost",
    "shellhost",
    "lively",
    "wallpaper32",
    "wallpaper64",
    "msedgewebview2"
};

constexpr auto kExcludedNonGameStems = std::to_array<std::string_view>({
    "chrome",
    "msedge",
    "firefox",
    "brave",
    "opera",
    "vivaldi",
    "code",
    "devenv",
    "cursor",
    "clion64",
    "pycharm64",
    "idea64",
    "vlc",
    "mpv",
    "spotify",
    "explorer",
    "dwm",
    "searchhost",
    "shellexperiencehost",
    "startmenuexperiencehost",
    "textinputhost",
    "discord",
    "controllocal",
    "msedgewebview2",
    "taskmgr",
    "windowsterminal",
    "winword",
    "excel",
    "powerpnt",
    "steam",
    "steamwebhelper",
    "epicgameslauncher",
    "riotclientux",
    "riotclientservices",
    "battle.net",
    "ubisoftconnect",
    "eadesktop",
    "goggalaxy",
    "antigravity",
    "notepad",
    "calc",
    "mspaint",
    "snippingtool",
    "obs64",
    "zalo",
    "telegram",
    "slack",
    "teams",
    "ms-teams",
    "notion",
    "obsidian",
    "postman"
});

} // namespace

FpsMetricsEngine::FpsMetricsEngine(uint32_t self_pid) : self_pid_(self_pid) {}

bool FpsMetricsEngine::is_system_shell_process(std::string_view exe_name_lower) {
    if (exe_name_lower.empty()) return false;
    std::string stem = normalize_exe_stem(exe_name_lower);
    return std::find(kShellStems.begin(), kShellStems.end(), stem) != kShellStems.end();
}

const char* FpsMetricsEngine::source_api_tag(FpsSourceKind source) {
    switch (source) {
        case FpsSourceKind::Dxgi: return "DXGI";
        case FpsSourceKind::D3D9: return "D3D9";
        case FpsSourceKind::DxgKrnl:
        default: return "OGL/VK";
    }
}

void FpsMetricsEngine::set_foreground_hint(uint32_t fg_pid, const std::string& fg_name) {
    std::lock_guard<std::mutex> lk(mtx_);
    fg_pid_ = fg_pid;
    fg_name_ = fg_name;
    fg_name_lower_.clear();
    fg_name_lower_.reserve(fg_name.size());
    for (char c : fg_name) {
        if (c >= 'A' && c <= 'Z') fg_name_lower_.push_back(static_cast<char>(c + ('a' - 'A')));
        else fg_name_lower_.push_back(c);
    }
}

void FpsMetricsEngine::reset_session() {
    std::lock_guard<std::mutex> lk(mtx_);
    reset_session_locked();
}

void FpsMetricsEngine::reset_session_locked() {
    raw_frametime_ms_ = 0.0;
    smoothed_frametime_ms_ = 0.0;
    total_frames_ = 0;
    total_active_ms_ = 0.0;
    sample_head_ = 0;
    sample_count_ = 0;
    bucket_head_ = 0;
    bucket_count_ = 0;
    last_target_qpc_ms_ = 0.0;
}

void FpsMetricsEngine::prune_stale_pids_locked(int64_t now_ms) {
    if (now_ms - last_prune_ms_ < 5000) return;
    last_prune_ms_ = now_ms;
    for (auto it = pid_states_.begin(); it != pid_states_.end();) {
        if (now_ms - it->second.last_present_ms > kPidPruneTimeoutMs) {
            it = pid_states_.erase(it);
        } else {
            ++it;
        }
    }
}

bool FpsMetricsEngine::should_switch_target_locked(uint32_t pid, int64_t now_ms) const {
    if (target_pid_ == 0 || target_pid_ == pid) return target_pid_ != pid;
    if (now_ms - last_target_present_ms_ > kActiveTimeoutMs) return true;
    // Prefer the hinted foreground process once it starts presenting frames.
    if (fg_pid_ != 0 && pid == fg_pid_ && !is_system_shell_process(fg_name_lower_)) {
        return true;
    }
    return false;
}

void FpsMetricsEngine::push_bucket_locked(int64_t bucket_id, double dt_ms) {
    double fps = 1000.0 / dt_ms;
    if (bucket_count_ > 0) {
        size_t newest_idx = (bucket_head_ + bucket_count_ - 1) % kMaxGraphBuckets;
        GraphBucket& newest = buckets_[newest_idx];
        if (bucket_id == newest.bucket_id) {
            newest.max_frametime_ms = std::max(newest.max_frametime_ms, dt_ms);
            newest.min_fps = std::min(newest.min_fps, fps);
            return;
        }
        if (bucket_id < newest.bucket_id) {
            return;
        }
    }

    GraphBucket next{bucket_id, dt_ms, fps};
    if (bucket_count_ < kMaxGraphBuckets) {
        size_t idx = (bucket_head_ + bucket_count_) % kMaxGraphBuckets;
        buckets_[idx] = next;
        ++bucket_count_;
    } else {
        buckets_[bucket_head_] = next;
        bucket_head_ = (bucket_head_ + 1) % kMaxGraphBuckets;
    }
}

void FpsMetricsEngine::record_frame_locked(uint32_t pid, FpsSourceKind source, double qpc_ms, double dt_ms, int64_t now_ms) {
    if (should_switch_target_locked(pid, now_ms)) {
        target_pid_ = pid;
        target_name_.clear();
        reset_session_locked();
    } else if (target_pid_ != pid) {
        return;
    }
    if (auto it = pid_states_.find(pid); it != pid_states_.end() && !it->second.exe_name.empty()) {
        target_name_ = it->second.exe_name;
    } else if (pid == fg_pid_ && !fg_name_.empty()) {
        target_name_ = fg_name_;
    }

    target_source_ = source;
    last_target_present_ms_ = now_ms;
    last_target_qpc_ms_ = qpc_ms;
    raw_frametime_ms_ = dt_ms;

    if (total_frames_ == 0) {
        smoothed_frametime_ms_ = dt_ms;
    } else {
        double alpha = 1.0 - std::exp(-dt_ms / kSmoothTauMs);
        smoothed_frametime_ms_ += alpha * (dt_ms - smoothed_frametime_ms_);
    }

    total_frames_ += 1;
    total_active_ms_ += dt_ms;

    FrameSample s{qpc_ms, dt_ms};
    if (sample_count_ < kMaxFrameSamples) {
        size_t idx = (sample_head_ + sample_count_) % kMaxFrameSamples;
        samples_[idx] = s;
        ++sample_count_;
    } else {
        samples_[sample_head_] = s;
        sample_head_ = (sample_head_ + 1) % kMaxFrameSamples;
    }

    int64_t bucket_id = static_cast<int64_t>(qpc_ms / kBucketWidthMs);
    push_bucket_locked(bucket_id, dt_ms);
}

void FpsMetricsEngine::on_present(uint32_t pid, FpsSourceKind source, int64_t qpc_ticks, int64_t qpc_freq, int64_t now_ms) {
    if (pid == 0 || pid == self_pid_ || qpc_ticks <= 0 || qpc_freq <= 0) return;

    std::lock_guard<std::mutex> lk(mtx_);
    prune_stale_pids_locked(now_ms);

    double qpc_ms = (static_cast<double>(qpc_ticks) * 1000.0) / static_cast<double>(qpc_freq);
    auto& st = pid_states_[pid];
    st.last_present_ms = now_ms;

    // Resolve and cache process name once per PID so background shell/DWM/UI processes
    // can never hijack target_pid_ even when they are not the foreground window.
    if (!st.name_resolved) {
        st.name_resolved = true;
        if (pid == fg_pid_ && !fg_name_.empty()) {
            st.exe_name = fg_name_;
        } else {
            std::string full_path;
            if (win::query_process_image_path(pid, full_path) && !full_path.empty()) {
                size_t slash = full_path.find_last_of("\\/");
                st.exe_name = (slash == std::string::npos) ? full_path : full_path.substr(slash + 1);
            }
        }
        st.ignored = is_system_shell_process(st.exe_name);
    } else if (st.exe_name.empty() && pid == fg_pid_ && !fg_name_.empty()) {
        st.exe_name = fg_name_;
        st.ignored = is_system_shell_process(st.exe_name);
    }
    if (st.ignored || (pid == fg_pid_ && is_system_shell_process(fg_name_lower_))) return;

    if (!st.has_source) {
        st.has_source = true;
        st.active_source = source;
        st.source_last_ms = now_ms;
        st.last_qpc_ticks = qpc_ticks;
        st.last_qpc_ms = qpc_ms;
        return;
    }

    // Deduplicate multi-provider ETW events (DXGI > D3D9 > DxgKrnl).
    // Reseeding last_qpc on source switch prevents cross-provider delta spikes.
    if (static_cast<uint8_t>(source) > static_cast<uint8_t>(st.active_source)) {
        st.active_source = source;
        st.source_last_ms = now_ms;
        st.last_qpc_ticks = qpc_ticks;
        st.last_qpc_ms = qpc_ms;
        return;
    }

    if (static_cast<uint8_t>(source) < static_cast<uint8_t>(st.active_source)) {
        if (now_ms - st.source_last_ms <= kSourceDedupWindowMs) return;
        st.active_source = source;
        st.source_last_ms = now_ms;
        st.last_qpc_ticks = qpc_ticks;
        st.last_qpc_ms = qpc_ms;
        return;
    }

    st.source_last_ms = now_ms;
    int64_t dq = qpc_ticks - st.last_qpc_ticks;
    st.last_qpc_ticks = qpc_ticks;
    st.last_qpc_ms = qpc_ms;
    if (dq <= 0) return;

    double dt_ms = (static_cast<double>(dq) * 1000.0) / static_cast<double>(qpc_freq);
    if (dt_ms < kMinDeltaMs || dt_ms > kMaxDeltaMs) return;

    record_frame_locked(pid, source, qpc_ms, dt_ms, now_ms);
}

double FpsMetricsEngine::compute_instant_fps_locked() const {
    if (sample_count_ == 0) return 0.0;
    double cutoff_ms = last_target_qpc_ms_ - kInstantWindowMs;
    double sum_dt_ms = 0.0;
    size_t count = 0;

    for (size_t i = sample_count_; i > 0; --i) {
        size_t idx = (sample_head_ + i - 1) % kMaxFrameSamples;
        const FrameSample& s = samples_[idx];
        if (count > 0 && s.qpc_ms < cutoff_ms) break;
        sum_dt_ms += s.dt_ms;
        ++count;
    }

    if (count == 0 || sum_dt_ms <= 0.0) return 0.0;
    return (static_cast<double>(count) * 1000.0) / sum_dt_ms;
}

double FpsMetricsEngine::compute_low_pct_fps_locked(size_t min_frames, size_t divisor) const {
    if (sample_count_ < min_frames || divisor == 0) return 0.0;

    std::vector<double> scratch;
    scratch.reserve(sample_count_);
    for (size_t i = 0; i < sample_count_; ++i) {
        size_t idx = (sample_head_ + i) % kMaxFrameSamples;
        scratch.push_back(samples_[idx].dt_ms);
    }

    size_t k = std::max<size_t>(1, scratch.size() / divisor);
    std::nth_element(scratch.begin(), scratch.begin() + static_cast<std::ptrdiff_t>(k),
                     scratch.end(), std::greater<double>{});

    double sum_slow = 0.0;
    for (size_t i = 0; i < k; ++i) sum_slow += scratch[i];
    double mean_slow_ms = sum_slow / static_cast<double>(k);
    return mean_slow_ms > 0.0 ? (1000.0 / mean_slow_ms) : 0.0;
}

FpsTelemetry FpsMetricsEngine::snapshot(int64_t now_ms) const {
    std::lock_guard<std::mutex> lk(mtx_);
    FpsTelemetry out;
    if (target_pid_ == 0 || total_frames_ == 0) return out;
    if (now_ms - last_target_present_ms_ > kActiveTimeoutMs) return out;

    out.active = true;
    out.target_pid = target_pid_;
    if (!target_name_.empty()) out.target_name = target_name_;
    else if (target_pid_ == fg_pid_) out.target_name = fg_name_;
    out.api_tag = source_api_tag(target_source_);
    out.fps = compute_instant_fps_locked();
    out.frametime_ms = smoothed_frametime_ms_;
    out.raw_frametime_ms = raw_frametime_ms_;
    out.avg_fps = total_active_ms_ > 0.0
        ? (static_cast<double>(total_frames_) * 1000.0) / total_active_ms_
        : 0.0;
    out.low_1pct_fps = compute_low_pct_fps_locked(kMinFramesForLow1Pct, 100);
    out.low_01pct_fps = compute_low_pct_fps_locked(kMinFramesForLow01Pct, 1000);

    out.graph_frametimes_ms.reserve(bucket_count_);
    out.graph_fps.reserve(bucket_count_);
    for (size_t i = 0; i < bucket_count_; ++i) {
        size_t idx = (bucket_head_ + i) % kMaxGraphBuckets;
        out.graph_frametimes_ms.push_back(static_cast<float>(buckets_[idx].max_frametime_ms));
        out.graph_fps.push_back(static_cast<float>(buckets_[idx].min_fps));
    }
    return out;
}

bool GameActivityDetector::is_excluded_non_game(std::string_view exe_name_lower) {
    if (exe_name_lower.empty()) return false;
    std::string stem = normalize_exe_stem(exe_name_lower);
    return std::find(kExcludedNonGameStems.begin(), kExcludedNonGameStems.end(), stem) != kExcludedNonGameStems.end();
}

bool GameActivityDetector::update(const GameDetectInput& in) {
    exited_process_ = false;
    bool excluded = is_excluded_non_game(in.fg_name);
    bool profile_game = (in.fg_category == "game" || in.fg_category == "creative_gpu");
    bool nvml_3d = in.nvml_available && in.fg_vram_mb >= 120.0 &&
                   (in.is_fullscreen || in.rtx_gpu_util_pct >= 20.0);
    bool high_perf_fs = (in.fg_gpu_pref == 2 && in.is_fullscreen);
    bool igpu_fs = (!in.nvml_available && (in.is_fullscreen || in.is_exclusive_fullscreen));
    bool real_3d_signal = profile_game || nvml_3d || high_perf_fs || igpu_fs || in.etw_fg_active;
    // Empty foreground (desktop/taskbar) and non-3D launchers never count as an active game,
    // even when OperatingMode::Gaming is forced.
    bool raw_match = !in.fg_name.empty() && !excluded && real_3d_signal;

    if (raw_match) {
        has_false_since_ = false;
        if (!in_game_) {
            if (in.mode == OperatingMode::Gaming) {
                in_game_ = true;
                has_true_since_ = false;
            } else if (!has_true_since_) {
                has_true_since_ = true;
                true_since_ms_ = in.now_ms;
            } else if (in.now_ms - true_since_ms_ >= kEnterSustainMs) {
                in_game_ = true;
                has_true_since_ = false;
            }
        }
        if (in_game_ && in.fg_pid != 0) {
            tracked_game_pid_ = in.fg_pid;
        }
    } else {
        has_true_since_ = false;
        if (in_game_) {
            // Exit immediately when the tracked game process itself has terminated.
            if (tracked_game_pid_ != 0 && !in.tracked_game_alive) {
                in_game_ = false;
                tracked_game_pid_ = 0;
                has_false_since_ = false;
                exited_process_ = true;
            } else {
                int64_t sustain_ms = std::clamp(in.exit_sustain_ms, kMinExitSustainMs, kMaxExitSustainMs);
                if (!has_false_since_) {
                    has_false_since_ = true;
                    false_since_ms_ = in.now_ms;
                } else if (in.now_ms - false_since_ms_ >= sustain_ms) {
                    in_game_ = false;
                    tracked_game_pid_ = 0;
                    has_false_since_ = false;
                }
            }
        }
    }
    return in_game_;
}

bool GameActivityDetector::in_game() const {
    return in_game_;
}

uint32_t GameActivityDetector::tracked_game_pid() const {
    return tracked_game_pid_;
}

bool GameActivityDetector::last_update_exited_process() const {
    return exited_process_;
}

void GameActivityDetector::reset() {
    in_game_ = false;
    exited_process_ = false;
    tracked_game_pid_ = 0;
    has_true_since_ = false;
    has_false_since_ = false;
    true_since_ms_ = 0;
    false_since_ms_ = 0;
}

} // namespace cl
