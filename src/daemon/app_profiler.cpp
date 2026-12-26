#include "daemon/app_profiler.hpp"
#include "common/win_utils.hpp"

#include <algorithm>
#include <cmath>

namespace cl {

namespace {

constexpr double kEmaAlpha = 0.15;

std::string heuristic_category(const std::string& exe_path) {
    std::string base = win::basename_lower(exe_path);
    std::string canon = win::canonical_path(exe_path);
    if (base == "code.exe" || base == "devenv.exe" || base == "clion64.exe" ||
        base == "pycharm64.exe" || base == "cursor.exe" || base == "idea64.exe" ||
        base == "llama-server.exe" || base == "litellm.exe") {
        return "coding";
    }
    if (base == "msedge.exe" || base == "chrome.exe" || base == "firefox.exe" ||
        base == "brave.exe" || base == "opera.exe") {
        return "browser";
    }
    if (base == "vlc.exe" || base == "spotify.exe" || base == "mpv.exe") {
        return "media";
    }
    if (base == "lively.exe" || base == "msedgewebview2.exe" || base == "onedrive.exe" ||
        base == "desktopeditors.exe" || base == "controllocal.exe" || base == "cl_ui.exe") {
        return "background";
    }
    if (base == "blender.exe" || base == "obs64.exe" || base == "premiere.exe" ||
        base == "photoshop.exe" || base == "davinci resolve.exe") {
        return "creative_gpu";
    }
    if (base.find("-win64-shipping.exe") != std::string::npos || base == "hd-player.exe" ||
        base == "unrealeditor.exe" ||
        canon.find("\\steamapps\\common\\") != std::string::npos ||
        canon.find("\\epic games\\") != std::string::npos ||
        canon.find("\\riot games\\") != std::string::npos ||
        canon.find("\\ubisoft\\") != std::string::npos ||
        canon.find("\\ea games\\") != std::string::npos ||
        canon.find("\\xboxgames\\") != std::string::npos ||
        canon.find("\\gog games\\") != std::string::npos) {
        return "game";
    }
    return "unknown";
}

double ema(double prev, double sample, bool first) {
    return first ? sample : (prev * (1.0 - kEmaAlpha) + sample * kEmaAlpha);
}

} // namespace

AppProfiler::AppProfiler(std::filesystem::path storage_path)
    : storage_path_(std::move(storage_path)) {}

bool AppProfiler::load() {
    auto j_opt = win::read_json_file(storage_path_);
    if (!j_opt || !j_opt->is_object()) return false;
    std::lock_guard<std::mutex> lk(mtx_);
    profiles_.clear();
    for (auto it = j_opt->begin(); it != j_opt->end(); ++it) {
        try {
            AppProfile p = it.value().get<AppProfile>();
            if (p.exe_path.empty()) p.exe_path = it.key();
            std::string key = win::canonical_path(p.exe_path);
            if (!key.empty()) {
                profiles_[key] = std::move(p);
            }
        } catch (...) {}
    }
    return true;
}

bool AppProfiler::save() const {
    nlohmann::json out = nlohmann::json::object();
    {
        std::lock_guard<std::mutex> lk(mtx_);
        for (const auto& [canon, p] : profiles_) {
            out[p.exe_path.empty() ? canon : p.exe_path] = p;
        }
    }
    return win::write_json_file_atomic(storage_path_, out);
}

void AppProfiler::observe_processes(const std::vector<ProcessInfo>& procs,
                                    const TelemetrySnapshot& snap,
                                    double elapsed_mins) {
    std::lock_guard<std::mutex> lk(mtx_);
    std::unordered_map<std::string, bool> active_now;
    int hour = win::current_local_hour();
    int64_t now_ms = snap.timestamp_ms > 0 ? snap.timestamp_ms : win::now_epoch_ms();

    for (const auto& p : procs) {
        if (p.exe_path.empty()) continue;
        std::string key = win::canonical_path(p.exe_path);
        if (key.empty()) continue;
        active_now[key] = true;

        auto& prof = profiles_[key];
        bool is_new = (prof.exe_path.empty());
        if (is_new) {
            prof.exe_path = p.exe_path;
            prof.category = heuristic_category(p.exe_path);
            prof.bg_policy = (prof.category == "background") ? "eco_trim" : "keep_alive";
        }
        bool first_sample = (prof.last_seen_ms == 0);
        prof.avg_ram_mb = ema(prof.avg_ram_mb, p.ram_mb, first_sample);
        prof.avg_cpu_pct = ema(prof.avg_cpu_pct, p.cpu_pct, first_sample);
        prof.peak_ram_mb = std::max(prof.peak_ram_mb, p.ram_mb);
        prof.peak_vram_mb = std::max(prof.peak_vram_mb, p.vram_mb);
        if (p.is_foreground && snap.nvml_available) {
            prof.avg_gpu_pct = ema(prof.avg_gpu_pct, snap.rtx_gpu_util_pct, first_sample);
        }
        if (p.is_foreground && snap.is_fullscreen) {
            prof.fullscreen_seen = true;
        }
        if (!active_last_tick_.count(key)) {
            prof.launch_count += 1;
        }
        if (p.is_foreground) {
            prof.total_active_mins += std::max(0.0, elapsed_mins);
            if (std::find(prof.typical_hours.begin(), prof.typical_hours.end(), hour) == prof.typical_hours.end()) {
                prof.typical_hours.push_back(hour);
                std::sort(prof.typical_hours.begin(), prof.typical_hours.end());
            }
        }
        prof.last_seen_ms = now_ms;
    }

    active_last_tick_ = std::move(active_now);
}

std::optional<AppProfile> AppProfiler::get(const std::string& exe_path) const {
    std::string key = win::canonical_path(exe_path);
    std::lock_guard<std::mutex> lk(mtx_);
    auto it = profiles_.find(key);
    if (it == profiles_.end()) return std::nullopt;
    return it->second;
}

std::vector<AppProfile> AppProfiler::list_all() const {
    std::vector<AppProfile> out;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        out.reserve(profiles_.size());
        for (const auto& [k, p] : profiles_) out.push_back(p);
    }
    std::sort(out.begin(), out.end(), [](const AppProfile& a, const AppProfile& b) {
        if (a.user_pinned != b.user_pinned) return a.user_pinned > b.user_pinned;
        return a.peak_ram_mb > b.peak_ram_mb;
    });
    return out;
}

bool AppProfiler::is_user_pinned(const std::string& exe_path) const {
    std::string key = win::canonical_path(exe_path);
    std::lock_guard<std::mutex> lk(mtx_);
    auto it = profiles_.find(key);
    return it != profiles_.end() && it->second.user_pinned;
}

std::string AppProfiler::get_category(const std::string& exe_path) const {
    std::string key = win::canonical_path(exe_path);
    {
        std::lock_guard<std::mutex> lk(mtx_);
        auto it = profiles_.find(key);
        if (it != profiles_.end()) return it->second.category;
    }
    return heuristic_category(exe_path);
}

std::string AppProfiler::get_bg_policy(const std::string& exe_path) const {
    std::string key = win::canonical_path(exe_path);
    std::lock_guard<std::mutex> lk(mtx_);
    auto it = profiles_.find(key);
    if (it != profiles_.end()) return it->second.bg_policy;
    return "keep_alive";
}

AppProfile AppProfiler::pin_app(const std::string& exe_path,
                                int pinned_gpu_pref,
                                const std::string& bg_policy,
                                const std::string& category) {
    std::string key = win::canonical_path(exe_path);
    AppProfile result;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        auto& prof = profiles_[key];
        if (prof.exe_path.empty()) prof.exe_path = exe_path;
        prof.user_pinned = true;
        if (pinned_gpu_pref >= 0 && pinned_gpu_pref <= 2) {
            prof.pinned_gpu_pref = pinned_gpu_pref;
        }
        if (bg_policy == "keep_alive" || bg_policy == "eco_trim" || bg_policy == "pause_on_heavy") {
            prof.bg_policy = bg_policy;
        }
        if (!category.empty()) {
            prof.category = category;
        } else if (prof.category == "unknown") {
            prof.category = heuristic_category(exe_path);
        }
        prof.last_seen_ms = win::now_epoch_ms();
        result = prof;
    }
    save();
    return result;
}

bool AppProfiler::unpin_app(const std::string& exe_path) {
    std::string key = win::canonical_path(exe_path);
    bool found = false;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        auto it = profiles_.find(key);
        if (it != profiles_.end()) {
            it->second.user_pinned = false;
            found = true;
        }
    }
    if (found) save();
    return found;
}

bool AppProfiler::set_category(const std::string& exe_path,
                               const std::string& category,
                               const std::string& origin,
                               std::string& err) {
    std::string key = win::canonical_path(exe_path);
    {
        std::lock_guard<std::mutex> lk(mtx_);
        auto& prof = profiles_[key];
        if (prof.user_pinned && origin != "user") {
            err = "Blocked: app is user_pinned";
            return false;
        }
        if (prof.exe_path.empty()) prof.exe_path = exe_path;
        prof.category = category;
    }
    save();
    return true;
}

bool AppProfiler::set_bg_policy(const std::string& exe_path,
                                const std::string& bg_policy,
                                const std::string& origin,
                                std::string& err) {
    std::string key = win::canonical_path(exe_path);
    {
        std::lock_guard<std::mutex> lk(mtx_);
        auto& prof = profiles_[key];
        if (prof.user_pinned && origin != "user") {
            err = "Blocked: app is user_pinned";
            return false;
        }
        if (prof.exe_path.empty()) prof.exe_path = exe_path;
        prof.bg_policy = bg_policy;
    }
    save();
    return true;
}

} // namespace cl
