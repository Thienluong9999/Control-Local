#pragma once

#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/types.hpp"

namespace cl {

class AppProfiler {
public:
    explicit AppProfiler(std::filesystem::path storage_path);

    bool load();
    bool save() const;

    // Update EMA metrics, fullscreen_seen, launch_count, typical_hours
    void observe_processes(const std::vector<ProcessInfo>& procs,
                           const TelemetrySnapshot& snap,
                           double elapsed_mins);

    std::optional<AppProfile> get(const std::string& exe_path) const;
    std::vector<AppProfile> list_all() const;

    bool is_user_pinned(const std::string& exe_path) const;
    std::string get_category(const std::string& exe_path) const;
    std::string get_bg_policy(const std::string& exe_path) const;

    // User pin/unpin (always allowed for user)
    AppProfile pin_app(const std::string& exe_path,
                       int pinned_gpu_pref,
                       const std::string& bg_policy,
                       const std::string& category);
    bool unpin_app(const std::string& exe_path);

    // Non-user updates are rejected if user_pinned == true
    bool set_category(const std::string& exe_path, const std::string& category, const std::string& origin, std::string& err);
    bool set_bg_policy(const std::string& exe_path, const std::string& bg_policy, const std::string& origin, std::string& err);

private:
    std::filesystem::path storage_path_;
    mutable std::mutex mtx_;
    // Keyed by canonical_path(exe_path)
    std::unordered_map<std::string, AppProfile> profiles_;
    std::unordered_map<std::string, bool> active_last_tick_;
};

} // namespace cl
