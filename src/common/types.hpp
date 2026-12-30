#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace cl {

enum class OperatingMode {
    Auto,
    Gaming,
    AiCoding,
    Eco,
    ManualPause
};

enum class MlClass : int {
    IdleNoop = 0,
    RuleAction = 1,
    WakeAiClassify = 2,
    SelfShed = 3
};

enum class AppCategory : int {
    Unknown = 0,
    Game = 1,
    CreativeGpu = 2,
    Ide = 3,
    Browser = 4,
    Media = 5,
    Background = 6
};

enum class BgPolicy {
    KeepAlive,
    EcoTrim,
    PauseOnHeavy
};

enum class SafetyTier : int {
    Tier0Auto = 0,
    Tier1AutoNotify = 1,
    Tier2RequireApproval = 2,
    Blocked = 3
};

inline std::string to_string(OperatingMode m) {
    switch (m) {
        case OperatingMode::Auto: return "auto";
        case OperatingMode::Gaming: return "gaming";
        case OperatingMode::AiCoding: return "ai_coding";
        case OperatingMode::Eco: return "eco";
        case OperatingMode::ManualPause: return "manual_pause";
    }
    return "auto";
}

inline const char* mode_display_name(OperatingMode m) {
    switch (m) {
        case OperatingMode::Auto: return "Auto";
        case OperatingMode::Gaming: return "Gaming";
        case OperatingMode::AiCoding: return "AI Work";
        case OperatingMode::Eco: return "Eco";
        case OperatingMode::ManualPause: return "Manual";
    }
    return "Auto";
}

inline OperatingMode operating_mode_from_string(std::string_view s) {
    if (s == "gaming") return OperatingMode::Gaming;
    if (s == "ai_coding") return OperatingMode::AiCoding;
    if (s == "eco") return OperatingMode::Eco;
    if (s == "manual_pause") return OperatingMode::ManualPause;
    return OperatingMode::Auto;
}

inline std::string to_string(MlClass c) {
    switch (c) {
        case MlClass::IdleNoop: return "IDLE_NOOP";
        case MlClass::RuleAction: return "RULE_ACTION";
        case MlClass::WakeAiClassify: return "WAKE_AI_CLASSIFY";
        case MlClass::SelfShed: return "SELF_SHED";
    }
    return "IDLE_NOOP";
}

inline MlClass ml_class_from_string(std::string_view s) {
    if (s == "RULE_ACTION") return MlClass::RuleAction;
    if (s == "WAKE_AI_CLASSIFY") return MlClass::WakeAiClassify;
    if (s == "SELF_SHED") return MlClass::SelfShed;
    return MlClass::IdleNoop;
}

inline std::string to_string(AppCategory c) {
    switch (c) {
        case AppCategory::Game: return "game";
        case AppCategory::CreativeGpu: return "creative_gpu";
        case AppCategory::Ide: return "coding";
        case AppCategory::Browser: return "browser";
        case AppCategory::Media: return "media";
        case AppCategory::Background: return "background";
        case AppCategory::Unknown: default: return "unknown";
    }
}

inline AppCategory app_category_from_string(std::string_view s) {
    if (s == "game") return AppCategory::Game;
    if (s == "creative_gpu") return AppCategory::CreativeGpu;
    if (s == "coding" || s == "ide") return AppCategory::Ide;
    if (s == "browser") return AppCategory::Browser;
    if (s == "media") return AppCategory::Media;
    if (s == "background") return AppCategory::Background;
    return AppCategory::Unknown;
}

// Feature #9 fg_app_class: unknown/background=0, game=1, creative_gpu=2, coding=3, browser=4, media=5
inline int fg_app_class_from_category(AppCategory c) {
    switch (c) {
        case AppCategory::Game: return 1;
        case AppCategory::CreativeGpu: return 2;
        case AppCategory::Ide: return 3;
        case AppCategory::Browser: return 4;
        case AppCategory::Media: return 5;
        case AppCategory::Unknown:
        case AppCategory::Background:
        default: return 0;
    }
}

inline int fg_app_class_from_string(std::string_view s) {
    return fg_app_class_from_category(app_category_from_string(s));
}

inline std::string to_string(BgPolicy p) {
    switch (p) {
        case BgPolicy::KeepAlive: return "keep_alive";
        case BgPolicy::EcoTrim: return "eco_trim";
        case BgPolicy::PauseOnHeavy: return "pause_on_heavy";
    }
    return "keep_alive";
}

inline BgPolicy bg_policy_from_string(std::string_view s) {
    if (s == "eco_trim") return BgPolicy::EcoTrim;
    if (s == "pause_on_heavy") return BgPolicy::PauseOnHeavy;
    return BgPolicy::KeepAlive;
}

inline void to_json(nlohmann::json& j, OperatingMode m) { j = to_string(m); }
inline void from_json(const nlohmann::json& j, OperatingMode& m) {
    m = j.is_string() ? operating_mode_from_string(j.get<std::string>()) : OperatingMode::Auto;
}

inline void to_json(nlohmann::json& j, MlClass c) { j = to_string(c); }
inline void from_json(const nlohmann::json& j, MlClass& c) {
    if (j.is_string()) c = ml_class_from_string(j.get<std::string>());
    else if (j.is_number_integer()) c = static_cast<MlClass>(j.get<int>());
    else c = MlClass::IdleNoop;
}

inline void to_json(nlohmann::json& j, AppCategory c) { j = to_string(c); }
inline void from_json(const nlohmann::json& j, AppCategory& c) {
    if (j.is_string()) c = app_category_from_string(j.get<std::string>());
    else if (j.is_number_integer()) c = static_cast<AppCategory>(j.get<int>());
    else c = AppCategory::Unknown;
}

inline void to_json(nlohmann::json& j, BgPolicy p) { j = to_string(p); }
inline void from_json(const nlohmann::json& j, BgPolicy& p) {
    p = j.is_string() ? bg_policy_from_string(j.get<std::string>()) : BgPolicy::KeepAlive;
}

inline void to_json(nlohmann::json& j, SafetyTier t) { j = static_cast<int>(t); }
inline void from_json(const nlohmann::json& j, SafetyTier& t) {
    t = j.is_number_integer() ? static_cast<SafetyTier>(j.get<int>()) : SafetyTier::Tier2RequireApproval;
}

struct DiskUsage {
    std::string drive;
    double free_gb = 0.0;
    double total_gb = 0.0;
};

struct ProcessInfo {
    uint32_t pid = 0;
    std::string name;
    std::string exe_path;
    double ram_mb = 0.0;
    double private_mb = 0.0;
    double vram_mb = 0.0;
    double cpu_pct = 0.0;
    bool is_foreground = false;
    bool is_system_protected = false;
    bool is_eco_qos = false;
    bool user_pinned = false;
    int gpu_pref = 0;
    std::string category = "unknown";
    std::string bg_policy = "keep_alive";
};

struct FpsTelemetry {
    bool active = false;
    bool etw_running = false;
    bool needs_etw_permission = false;
    bool game_detected = false;
    uint32_t target_pid = 0;
    std::string target_name;
    std::string api_tag;
    double fps = 0.0;
    double frametime_ms = 0.0;
    double raw_frametime_ms = 0.0;
    double avg_fps = 0.0;
    double low_1pct_fps = 0.0;
    double low_01pct_fps = 0.0;
    std::vector<float> graph_frametimes_ms;
    std::vector<float> graph_fps;
};

struct OsdMetricsConfig {
    bool show_fps = true;
    bool show_frametime = true;
    bool show_avg_fps = true;
    bool show_low_1pct = true;
    bool show_low_01pct = false;
    bool show_graph = true;
    bool show_api_and_app = true;
    bool show_gpu_util = false;
    bool show_gpu_temp = false;
    bool show_gpu_vram = false;
    bool show_gpu_power = false;
    bool show_gpu_clock = false;
    bool show_cpu_util = false;
    bool show_cpu_temp = false;
    bool show_cpu_clock = false;
    bool show_ram = false;
    bool show_battery = false;
    bool show_time = false;
    bool operator==(const OsdMetricsConfig&) const = default;
};

struct OsdConfig {
    bool enabled = true;
    bool auto_switch_on_game = true;
    bool hide_mini_bar_in_game = true;
    bool auto_reset_gaming_mode_on_exit = false;
    int exit_delay_sec = 3;                 // 1..8
    std::string layout = "card";            // "card" | "msi" | "strip" | "minimal"
    std::string corner = "top_left";        // "top_left" | "top_right" | "bottom_left" | "bottom_right" | "custom"
    int custom_x = -1;
    int custom_y = -1;
    int opacity_pct = 72;                   // 0..90
    bool show_border = true;
    int scale_pct = 100;                    // 85..140
    int refresh_hz = 4;                     // 2 | 4 | 8
    int graph_height_px = 34;               // 24 | 34 | 48
    std::string theme = "modern";           // "modern" | "msi_classic" | "neon" | "mono"
    std::string graph_mode = "frametime";   // "frametime" | "fps"
    OsdMetricsConfig metrics;
    bool operator==(const OsdConfig&) const = default;
};

struct TelemetrySnapshot {
    int64_t timestamp_ms = 0;
    std::string cpu_name;
    uint32_t cpu_physical_cores = 0;
    uint32_t cpu_logical_cores = 0;
    double cpu_pct = 0.0;
    double cpu_mhz = 0.0;
    double cpu_temp_c = 0.0;
    bool cpu_temp_available = false;
    double ram_used_gb = 0.0;
    double ram_total_gb = 16.0;
    double ram_free_gb = 0.0;
    double ram_used_pct = 0.0;
    double ram_commit_gb = 0.0;
    double ram_cache_gb = 0.0;
    double ram_delta_30s_gb = 0.0;
    bool ram_dual_channel_ok = true;
    double igpu_util_pct = 0.0;
    bool nvml_available = false;
    std::string gpu_name;
    double rtx_temp_c = 0.0;
    double rtx_gpu_util_pct = 0.0;
    double rtx_mem_util_pct = 0.0;
    double rtx_vram_used_mb = 0.0;
    double rtx_vram_total_mb = 0.0;
    double rtx_vram_free_mb = 0.0;
    double rtx_power_w = 0.0;
    uint32_t rtx_gpu_clock_mhz = 0;
    uint32_t rtx_mem_clock_mhz = 0;
    uint32_t rtx_pstate = 0;
    uint32_t fg_pid = 0;
    std::string fg_name;
    std::string fg_exe_path;
    int fg_app_class = 0;
    bool is_fullscreen = false;
    bool is_exclusive_fullscreen = false;
    bool has_battery = true;
    bool on_battery = false;
    int battery_pct = 100;
    std::vector<DiskUsage> disks;
    bool ai_running = false;
    bool ai_managed_running = false;
    bool ai_external_running = false;
    std::string ai_active_model;
    double ai_idle_mins = 0.0;
    double ai_vram_mb = 0.0;
    double non_ai_vram_mb = 0.0;
    bool non_ai_gpu_contending = false;
    int unknown_heavy_count = 0;
    double bg_heavy_ram_gb = 0.0;
    bool bg_group_paused = false;
    std::string active_power_plan;
    bool transparency_enabled = true;
    FpsTelemetry fps;
};

struct MlDecision {
    MlClass predicted_class = MlClass::IdleNoop;
    std::array<double, 4> probabilities{1.0, 0.0, 0.0, 0.0};
    double inference_ms = 0.0;
    size_t model_ram_bytes = 0;
    std::array<double, 16> features{};
    bool self_shed_active = false;
    int64_t self_shed_cooldown_sec = 0;
    bool spark_busy = false;
};

struct ActionSpec {
    std::string controller;
    std::string action;
    SafetyTier default_tier = SafetyTier::Tier2RequireApproval;
    std::string description;
};

struct ActionRequest {
    std::string controller;
    std::string action;
    std::string target;
    nlohmann::json params = nlohmann::json::object();
    std::string origin = "user";
    std::string reason;
};

struct ActionResult {
    bool ok = false;
    bool pending_approval = false;
    std::string proposal_id;
    std::string message;
    std::string rollback_token;
};

struct PendingProposal {
    std::string proposal_id;
    int64_t created_ms = 0;
    int64_t expires_ms = 0;
    std::string reasoning_short;
    std::string app_category = "unknown";
    double confidence = 0.0;
    ActionRequest request;
    int tier = static_cast<int>(SafetyTier::Tier2RequireApproval);
};

struct AuditEntry {
    std::string id;
    int64_t timestamp_ms = 0;
    std::string controller;
    std::string action;
    std::string target;
    std::string origin;
    std::string reason;
    int tier = 0;
    bool ok = false;
    bool rolled_back = false;
    std::string message;
    std::string rollback_token;
};

struct AppProfile {
    std::string exe_path;
    std::string category = "unknown";
    bool user_pinned = false;
    int pinned_gpu_pref = 0;
    std::string bg_policy = "keep_alive";
    double peak_ram_mb = 0.0;
    double avg_ram_mb = 0.0;
    double peak_vram_mb = 0.0;
    double avg_gpu_pct = 0.0;
    double avg_cpu_pct = 0.0;
    bool fullscreen_seen = false;
    uint32_t launch_count = 0;
    double total_active_mins = 0.0;
    std::vector<int> typical_hours;
    int64_t last_seen_ms = 0;
};

struct StartupAppEntry {
    std::string name;
    std::string command;
    std::string exe_path;
    bool enabled = true;
};

struct ServiceStatus {
    std::string name;
    std::string state;
    bool allowlisted = false;
};

struct GpuPrefEntry {
    std::string exe_path;
    int gpu_pref = 0;
    bool user_pinned = false;
};

struct RulesConfig {
    bool auto_calibrated = false;
    bool ram_is_flex_dual = false;
    double ram_dual_channel_limit_gb = 0.0;
    double ram_warn_gb = 15.5;
    double ram_critical_gb = 20.5;
    double self_shed_ram_free_gb = 2.5;
    double ai_emergency_ram_free_gb = 0.8;
    int ai_emergency_ram_sustain_sec = 5;
    double self_shed_gpu_util_pct = 85.0;
    int self_shed_gpu_sustain_sec = 5;
    int self_shed_hysteresis_sec = 15;
    double thermal_warn_c = 83.0;
    int thermal_sustain_sec = 10;
    bool thermal_auto_stop_ai = false;
    double ai_auto_idle_mins = 20.0;
    bool ai_stop_on_battery = true;
    bool ai_auto_prep_before_start = true;
    bool auto_trim_bg_on_ram_critical = true;
    double bg_trim_min_mb = 40.0;
    double wake_ai_min_ram_free_gb = 5.0;
    double wake_ai_min_vram_free_mb = 3100.0;
    int proposal_timeout_sec = 60;
    int poll_interval_normal_ms = 1000;
    int poll_interval_shed_ms = 5000;
    bool hud_auto_hide_fullscreen = true;
    bool onboarding_done = false;
    std::string hud_dock_edge = "top";
    int hud_pos_x = -1;
    int hud_pos_y = -1;
    OsdConfig osd;
};

struct MlStats {
    int model_version = 0;
    size_t num_trees = 0;
    size_t telemetry_rows = 0;
    size_t gold_label_rows = 0;
    double telemetry_file_mb = 0.0;
    bool retrain_in_progress = false;
    std::string last_retrain_status;
};

struct AiCompanionSpec {
    std::string name;
    std::string exe_path;   // Empty -> use llama_server_exe
    std::string model_path; // Optional; when set, prepends -m "<model_path>"
    std::string args;
    bool show_console = false;
};

struct AiProfileEntry {
    std::string id;
    std::string name;
    std::string kind = "gguf"; // "gguf" | "script"
    bool enabled = true;
    std::string model_path;    // Used when kind == "gguf"
    std::string script_path;   // Used when kind == "script" (.bat/.cmd/.ps1/.exe)
    std::string args;
    std::string working_dir;
    bool show_console = false;
    std::vector<std::string> stop_processes = {"llama-server.exe", "litellm.exe"};
    std::vector<std::string> cleanup_dirs;
    std::vector<AiCompanionSpec> companions;
};

struct AiClassifierConfig {
    bool enabled = false;
    std::string model_path;
    int port = 8089;
    std::string extra_args = "-ngl 99 -c 8192 -ctk q8_0 -ctv q8_0 -fa on --temp 0.1 -n 512";
    std::string recommendation_note =
        "Recommended: a compact 3B-8B tool-calling / JSON-instruction GGUF model rather than a pure coding model.";
};

struct AiProfilesConfig {
    std::string llama_server_exe;
    AiClassifierConfig classifier;
    std::vector<AiProfileEntry> profiles;
    std::vector<AiProfileEntry> extensions;
};

inline std::string trim_ascii_ws(std::string_view s) {
    auto is_ws = [](char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    size_t a = 0;
    while (a < s.size() && is_ws(s[a])) ++a;
    size_t b = s.size();
    while (b > a && is_ws(s[b - 1])) --b;
    return std::string(s.substr(a, b - a));
}

inline bool has_non_ws(std::string_view s) {
    for (char c : s) {
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') return true;
    }
    return false;
}

inline bool is_local_ai_configured(const AiProfilesConfig& cfg, const TelemetrySnapshot& snap) {
    return has_non_ws(cfg.llama_server_exe) ||
           has_non_ws(cfg.classifier.model_path) ||
           !cfg.profiles.empty() ||
           !cfg.extensions.empty() ||
           snap.ai_running;
}

inline bool is_ai_classifier_ready(const AiProfilesConfig& cfg) {
    return cfg.classifier.enabled &&
           has_non_ws(cfg.llama_server_exe) &&
           has_non_ws(cfg.classifier.model_path);
}

inline std::string flatten_args_whitespace(std::string_view args) {
    auto is_ws = [](char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    std::string out;
    out.reserve(args.size());
    bool pending_space = false;
    for (char c : args) {
        if (is_ws(c)) {
            if (!out.empty()) pending_space = true;
        } else {
            if (pending_space) {
                out.push_back(' ');
                pending_space = false;
            }
            out.push_back(c);
        }
    }
    return out;
}

inline int parse_port_from_args(std::string_view args) {
    auto is_ws = [](char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    auto parse_digits = [&](std::string_view s, size_t pos) -> int {
        while (pos < s.size() && is_ws(s[pos])) ++pos;
        char quote = '\0';
        if (pos < s.size() && (s[pos] == '"' || s[pos] == '\'')) {
            quote = s[pos++];
        }
        if (pos >= s.size() || s[pos] < '0' || s[pos] > '9') return 0;
        int val = 0;
        while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') {
            val = val * 10 + (s[pos] - '0');
            if (val > 65535) return 0;
            ++pos;
        }
        if (quote != '\0') {
            if (pos >= s.size() || s[pos] != quote) return 0;
            ++pos;
        }
        if (pos < s.size() && !is_ws(s[pos])) return 0;
        return (val >= 1 && val <= 65535) ? val : 0;
    };

    for (size_t i = 0; i < args.size();) {
        while (i < args.size() && is_ws(args[i])) ++i;
        if (i >= args.size()) break;
        const size_t start = i;
        while (i < args.size() && !is_ws(args[i])) ++i;
        std::string_view tok = args.substr(start, i - start);
        if (tok == "--port" || tok == "-p") {
            int p = parse_digits(args, i);
            if (p > 0) return p;
        } else if (tok.size() > 7 && tok.substr(0, 7) == "--port=") {
            int p = parse_digits(tok.substr(7), 0);
            if (p > 0) return p;
        }
    }
    return 0;
}

inline bool is_secondary_gguf_shard(std::string_view filename) {
    if (filename.size() < 20) return false;
    auto to_low = [](char c) -> char {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    };
    const size_t n = filename.size();
    const std::string_view ext = ".gguf";
    for (size_t i = 0; i < ext.size(); ++i) {
        if (to_low(filename[n - ext.size() + i]) != ext[i]) return false;
    }
    // Match trailing -NNNNN-of-MMMMM.gguf (case-insensitive)
    size_t pos = n - ext.size();
    int total = 0;
    int total_digits = 0;
    while (pos > 0 && filename[pos - 1] >= '0' && filename[pos - 1] <= '9') {
        --pos;
        ++total_digits;
    }
    if (total_digits != 5) return false;
    for (int i = 0; i < 5; ++i) total = total * 10 + (filename[pos + i] - '0');
    if (pos < 4 || filename[pos - 4] != '-' || to_low(filename[pos - 3]) != 'o' ||
        to_low(filename[pos - 2]) != 'f' || filename[pos - 1] != '-') {
        return false;
    }
    pos -= 4;
    int idx_digits = 0;
    while (pos > 0 && filename[pos - 1] >= '0' && filename[pos - 1] <= '9') {
        --pos;
        ++idx_digits;
    }
    if (idx_digits != 5 || pos == 0 || filename[pos - 1] != '-') return false;
    int idx = 0;
    for (int i = 0; i < 5; ++i) idx = idx * 10 + (filename[pos + i] - '0');
    return (total >= 2 && idx >= 2 && idx <= total);
}

struct AiPrepPlan {
    double target_free_gb = 0.0;
    double estimated_model_ram_gb = 0.0;
    double model_file_gb = 0.0;
    std::string source = "hardware_default"; // "explicit" | "gguf_size" | "hardware_default"
    int level = 0;                           // 0 = skip, 1 = trim, 2 = trim + purge_standby
};

inline AiPrepPlan compute_ai_prep_plan(double ram_total_gb,
                                       double ram_free_gb,
                                       double vram_free_mb,
                                       double wake_ai_min_ram_free_gb,
                                       double required_ram_gb,
                                       double model_file_gb,
                                       bool elevated_installed,
                                       bool allow_purge_standby) {
    AiPrepPlan plan;
    const double ram_total = (ram_total_gb > 2.0) ? ram_total_gb : 16.0;
    const double ram_free = (ram_free_gb > 0.0) ? ram_free_gb : 0.0;
    const double max_target = (ram_total * 0.80 > 2.0) ? (ram_total * 0.80) : 2.0;

    double need_gb = 0.0;
    if (required_ram_gb > 0.0) {
        plan.source = "explicit";
        plan.estimated_model_ram_gb = required_ram_gb;
        need_gb = required_ram_gb + 1.5;
    } else if (model_file_gb > 0.0) {
        plan.source = "gguf_size";
        plan.model_file_gb = model_file_gb;
        const double offload_gb = (vram_free_mb > 768.0) ? ((vram_free_mb - 512.0) / 1024.0) : 0.0;
        const double host_gb = (model_file_gb - offload_gb > 0.5) ? (model_file_gb - offload_gb) : 0.5;
        plan.estimated_model_ram_gb = host_gb * 1.15;
        need_gb = plan.estimated_model_ram_gb + 1.5;
    } else {
        plan.source = "hardware_default";
        const double pct_target = ram_total * 0.45;
        const double reserve_target = (ram_total - 6.0 > 3.0) ? (ram_total - 6.0) : 3.0;
        const double hw_target = (pct_target < reserve_target) ? pct_target : reserve_target;
        need_gb = (wake_ai_min_ram_free_gb > hw_target) ? wake_ai_min_ram_free_gb : hw_target;
        plan.estimated_model_ram_gb = (need_gb > 1.5) ? (need_gb - 1.5) : need_gb;
    }

    if (need_gb < 2.0) need_gb = 2.0;
    if (need_gb > max_target) need_gb = max_target;
    plan.target_free_gb = need_gb;

    if (ram_free >= plan.target_free_gb + 1.0) {
        plan.level = 0;
    } else if (ram_free < plan.target_free_gb && elevated_installed && allow_purge_standby) {
        plan.level = 2;
    } else {
        plan.level = 1;
    }
    return plan;
}

// JSON helpers that tolerate missing keys, null objects, and wrong types safely
template <typename T>
inline void json_get_opt(const nlohmann::json& j, const char* key, T& out) {
    if (!j.is_object()) return;
    auto it = j.find(key);
    if (it != j.end() && !it->is_null()) {
        try { it->get_to(out); } catch (...) {}
    }
}

template <typename T>
inline T json_param(const nlohmann::json& j, const char* key, const T& def) {
    if (!j.is_object()) return def;
    auto it = j.find(key);
    if (it == j.end() || it->is_null()) return def;
    try { return it->get<T>(); } catch (...) { return def; }
}

inline std::string json_param(const nlohmann::json& j, const char* key, const char* def) {
    return json_param<std::string>(j, key, def ? std::string(def) : std::string());
}

inline void to_json(nlohmann::json& j, const DiskUsage& d) {
    j = nlohmann::json{{"drive", d.drive}, {"free_gb", d.free_gb}, {"total_gb", d.total_gb}};
}
inline void from_json(const nlohmann::json& j, DiskUsage& d) {
    json_get_opt(j, "drive", d.drive);
    json_get_opt(j, "free_gb", d.free_gb);
    json_get_opt(j, "total_gb", d.total_gb);
}

inline void to_json(nlohmann::json& j, const ProcessInfo& p) {
    j = nlohmann::json{
        {"pid", p.pid},
        {"name", p.name},
        {"exe_path", p.exe_path},
        {"ram_mb", p.ram_mb},
        {"private_mb", p.private_mb},
        {"vram_mb", p.vram_mb},
        {"cpu_pct", p.cpu_pct},
        {"is_foreground", p.is_foreground},
        {"is_system_protected", p.is_system_protected},
        {"is_eco_qos", p.is_eco_qos},
        {"user_pinned", p.user_pinned},
        {"gpu_pref", p.gpu_pref},
        {"category", p.category},
        {"bg_policy", p.bg_policy}
    };
}
inline void from_json(const nlohmann::json& j, ProcessInfo& p) {
    json_get_opt(j, "pid", p.pid);
    json_get_opt(j, "name", p.name);
    json_get_opt(j, "exe_path", p.exe_path);
    json_get_opt(j, "ram_mb", p.ram_mb);
    json_get_opt(j, "private_mb", p.private_mb);
    json_get_opt(j, "vram_mb", p.vram_mb);
    json_get_opt(j, "cpu_pct", p.cpu_pct);
    json_get_opt(j, "is_foreground", p.is_foreground);
    json_get_opt(j, "is_system_protected", p.is_system_protected);
    json_get_opt(j, "is_eco_qos", p.is_eco_qos);
    json_get_opt(j, "user_pinned", p.user_pinned);
    json_get_opt(j, "gpu_pref", p.gpu_pref);
    json_get_opt(j, "category", p.category);
    json_get_opt(j, "bg_policy", p.bg_policy);
}

inline void to_json(nlohmann::json& j, const FpsTelemetry& f) {
    j = nlohmann::json{
        {"active", f.active},
        {"etw_running", f.etw_running},
        {"needs_etw_permission", f.needs_etw_permission},
        {"game_detected", f.game_detected},
        {"target_pid", f.target_pid},
        {"target_name", f.target_name},
        {"api_tag", f.api_tag},
        {"fps", f.fps},
        {"frametime_ms", f.frametime_ms},
        {"raw_frametime_ms", f.raw_frametime_ms},
        {"avg_fps", f.avg_fps},
        {"low_1pct_fps", f.low_1pct_fps},
        {"low_01pct_fps", f.low_01pct_fps},
        {"graph_frametimes_ms", f.graph_frametimes_ms},
        {"graph_fps", f.graph_fps}
    };
}
inline void from_json(const nlohmann::json& j, FpsTelemetry& f) {
    json_get_opt(j, "active", f.active);
    json_get_opt(j, "etw_running", f.etw_running);
    json_get_opt(j, "needs_etw_permission", f.needs_etw_permission);
    json_get_opt(j, "game_detected", f.game_detected);
    json_get_opt(j, "target_pid", f.target_pid);
    json_get_opt(j, "target_name", f.target_name);
    json_get_opt(j, "api_tag", f.api_tag);
    json_get_opt(j, "fps", f.fps);
    json_get_opt(j, "frametime_ms", f.frametime_ms);
    json_get_opt(j, "raw_frametime_ms", f.raw_frametime_ms);
    json_get_opt(j, "avg_fps", f.avg_fps);
    json_get_opt(j, "low_1pct_fps", f.low_1pct_fps);
    json_get_opt(j, "low_01pct_fps", f.low_01pct_fps);
    json_get_opt(j, "graph_frametimes_ms", f.graph_frametimes_ms);
    json_get_opt(j, "graph_fps", f.graph_fps);
}

inline void to_json(nlohmann::json& j, const OsdMetricsConfig& m) {
    j = nlohmann::json{
        {"show_fps", m.show_fps},
        {"show_frametime", m.show_frametime},
        {"show_avg_fps", m.show_avg_fps},
        {"show_low_1pct", m.show_low_1pct},
        {"show_low_01pct", m.show_low_01pct},
        {"show_graph", m.show_graph},
        {"show_api_and_app", m.show_api_and_app},
        {"show_gpu_util", m.show_gpu_util},
        {"show_gpu_temp", m.show_gpu_temp},
        {"show_gpu_vram", m.show_gpu_vram},
        {"show_gpu_power", m.show_gpu_power},
        {"show_gpu_clock", m.show_gpu_clock},
        {"show_cpu_util", m.show_cpu_util},
        {"show_cpu_temp", m.show_cpu_temp},
        {"show_cpu_clock", m.show_cpu_clock},
        {"show_ram", m.show_ram},
        {"show_battery", m.show_battery},
        {"show_time", m.show_time}
    };
}
inline void from_json(const nlohmann::json& j, OsdMetricsConfig& m) {
    json_get_opt(j, "show_fps", m.show_fps);
    json_get_opt(j, "show_frametime", m.show_frametime);
    json_get_opt(j, "show_avg_fps", m.show_avg_fps);
    json_get_opt(j, "show_low_1pct", m.show_low_1pct);
    json_get_opt(j, "show_low_01pct", m.show_low_01pct);
    json_get_opt(j, "show_graph", m.show_graph);
    json_get_opt(j, "show_api_and_app", m.show_api_and_app);
    json_get_opt(j, "show_gpu_util", m.show_gpu_util);
    json_get_opt(j, "show_gpu_temp", m.show_gpu_temp);
    json_get_opt(j, "show_gpu_vram", m.show_gpu_vram);
    json_get_opt(j, "show_gpu_power", m.show_gpu_power);
    json_get_opt(j, "show_gpu_clock", m.show_gpu_clock);
    // Preserve legacy combined toggle when neither split key is present.
    if (j.is_object() && !j.contains("show_gpu_power") && !j.contains("show_gpu_clock")) {
        bool legacy_power_clock = false;
        json_get_opt(j, "show_gpu_power_clock", legacy_power_clock);
        if (legacy_power_clock) {
            m.show_gpu_power = true;
            m.show_gpu_clock = true;
        }
    }
    json_get_opt(j, "show_cpu_util", m.show_cpu_util);
    json_get_opt(j, "show_cpu_temp", m.show_cpu_temp);
    json_get_opt(j, "show_cpu_clock", m.show_cpu_clock);
    json_get_opt(j, "show_ram", m.show_ram);
    json_get_opt(j, "show_battery", m.show_battery);
    json_get_opt(j, "show_time", m.show_time);
}

inline void to_json(nlohmann::json& j, const OsdConfig& o) {
    j = nlohmann::json{
        {"enabled", o.enabled},
        {"auto_switch_on_game", o.auto_switch_on_game},
        {"hide_mini_bar_in_game", o.hide_mini_bar_in_game},
        {"auto_reset_gaming_mode_on_exit", o.auto_reset_gaming_mode_on_exit},
        {"exit_delay_sec", o.exit_delay_sec},
        {"layout", o.layout},
        {"corner", o.corner},
        {"custom_x", o.custom_x},
        {"custom_y", o.custom_y},
        {"opacity_pct", o.opacity_pct},
        {"show_border", o.show_border},
        {"scale_pct", o.scale_pct},
        {"refresh_hz", o.refresh_hz},
        {"graph_height_px", o.graph_height_px},
        {"theme", o.theme},
        {"graph_mode", o.graph_mode},
        {"metrics", o.metrics}
    };
}
inline void from_json(const nlohmann::json& j, OsdConfig& o) {
    json_get_opt(j, "enabled", o.enabled);
    json_get_opt(j, "auto_switch_on_game", o.auto_switch_on_game);
    json_get_opt(j, "hide_mini_bar_in_game", o.hide_mini_bar_in_game);
    json_get_opt(j, "auto_reset_gaming_mode_on_exit", o.auto_reset_gaming_mode_on_exit);
    json_get_opt(j, "exit_delay_sec", o.exit_delay_sec);
    json_get_opt(j, "layout", o.layout);
    json_get_opt(j, "corner", o.corner);
    json_get_opt(j, "custom_x", o.custom_x);
    json_get_opt(j, "custom_y", o.custom_y);
    json_get_opt(j, "opacity_pct", o.opacity_pct);
    json_get_opt(j, "show_border", o.show_border);
    json_get_opt(j, "scale_pct", o.scale_pct);
    json_get_opt(j, "refresh_hz", o.refresh_hz);
    json_get_opt(j, "graph_height_px", o.graph_height_px);
    json_get_opt(j, "theme", o.theme);
    json_get_opt(j, "graph_mode", o.graph_mode);
    json_get_opt(j, "metrics", o.metrics);
}

inline void to_json(nlohmann::json& j, const TelemetrySnapshot& t) {
    j = nlohmann::json{
        {"timestamp_ms", t.timestamp_ms},
        {"cpu_name", t.cpu_name},
        {"cpu_physical_cores", t.cpu_physical_cores},
        {"cpu_logical_cores", t.cpu_logical_cores},
        {"cpu_pct", t.cpu_pct},
        {"cpu_mhz", t.cpu_mhz},
        {"cpu_temp_c", t.cpu_temp_c},
        {"cpu_temp_available", t.cpu_temp_available},
        {"ram_used_gb", t.ram_used_gb},
        {"ram_total_gb", t.ram_total_gb},
        {"ram_free_gb", t.ram_free_gb},
        {"ram_used_pct", t.ram_used_pct},
        {"ram_commit_gb", t.ram_commit_gb},
        {"ram_cache_gb", t.ram_cache_gb},
        {"ram_delta_30s_gb", t.ram_delta_30s_gb},
        {"ram_dual_channel_ok", t.ram_dual_channel_ok},
        {"igpu_util_pct", t.igpu_util_pct},
        {"nvml_available", t.nvml_available},
        {"gpu_name", t.gpu_name},
        {"rtx_temp_c", t.rtx_temp_c},
        {"rtx_gpu_util_pct", t.rtx_gpu_util_pct},
        {"rtx_mem_util_pct", t.rtx_mem_util_pct},
        {"rtx_vram_used_mb", t.rtx_vram_used_mb},
        {"rtx_vram_total_mb", t.rtx_vram_total_mb},
        {"rtx_vram_free_mb", t.rtx_vram_free_mb},
        {"rtx_power_w", t.rtx_power_w},
        {"rtx_gpu_clock_mhz", t.rtx_gpu_clock_mhz},
        {"rtx_mem_clock_mhz", t.rtx_mem_clock_mhz},
        {"rtx_pstate", t.rtx_pstate},
        {"fg_pid", t.fg_pid},
        {"fg_name", t.fg_name},
        {"fg_exe_path", t.fg_exe_path},
        {"fg_app_class", t.fg_app_class},
        {"is_fullscreen", t.is_fullscreen},
        {"is_exclusive_fullscreen", t.is_exclusive_fullscreen},
        {"has_battery", t.has_battery},
        {"on_battery", t.on_battery},
        {"battery_pct", t.battery_pct},
        {"disks", t.disks},
        {"ai_running", t.ai_running},
        {"ai_managed_running", t.ai_managed_running},
        {"ai_external_running", t.ai_external_running},
        {"ai_active_model", t.ai_active_model},
        {"ai_idle_mins", t.ai_idle_mins},
        {"ai_vram_mb", t.ai_vram_mb},
        {"non_ai_vram_mb", t.non_ai_vram_mb},
        {"non_ai_gpu_contending", t.non_ai_gpu_contending},
        {"unknown_heavy_count", t.unknown_heavy_count},
        {"bg_heavy_ram_gb", t.bg_heavy_ram_gb},
        {"bg_group_paused", t.bg_group_paused},
        {"active_power_plan", t.active_power_plan},
        {"transparency_enabled", t.transparency_enabled},
        {"fps", t.fps}
    };
}
inline void from_json(const nlohmann::json& j, TelemetrySnapshot& t) {
    json_get_opt(j, "timestamp_ms", t.timestamp_ms);
    json_get_opt(j, "cpu_name", t.cpu_name);
    json_get_opt(j, "cpu_physical_cores", t.cpu_physical_cores);
    json_get_opt(j, "cpu_logical_cores", t.cpu_logical_cores);
    json_get_opt(j, "cpu_pct", t.cpu_pct);
    json_get_opt(j, "cpu_mhz", t.cpu_mhz);
    json_get_opt(j, "cpu_temp_c", t.cpu_temp_c);
    json_get_opt(j, "cpu_temp_available", t.cpu_temp_available);
    json_get_opt(j, "ram_used_gb", t.ram_used_gb);
    json_get_opt(j, "ram_total_gb", t.ram_total_gb);
    json_get_opt(j, "ram_free_gb", t.ram_free_gb);
    json_get_opt(j, "ram_used_pct", t.ram_used_pct);
    json_get_opt(j, "ram_commit_gb", t.ram_commit_gb);
    json_get_opt(j, "ram_cache_gb", t.ram_cache_gb);
    json_get_opt(j, "ram_delta_30s_gb", t.ram_delta_30s_gb);
    json_get_opt(j, "ram_dual_channel_ok", t.ram_dual_channel_ok);
    json_get_opt(j, "igpu_util_pct", t.igpu_util_pct);
    json_get_opt(j, "nvml_available", t.nvml_available);
    json_get_opt(j, "gpu_name", t.gpu_name);
    json_get_opt(j, "rtx_temp_c", t.rtx_temp_c);
    json_get_opt(j, "rtx_gpu_util_pct", t.rtx_gpu_util_pct);
    json_get_opt(j, "rtx_mem_util_pct", t.rtx_mem_util_pct);
    json_get_opt(j, "rtx_vram_used_mb", t.rtx_vram_used_mb);
    json_get_opt(j, "rtx_vram_total_mb", t.rtx_vram_total_mb);
    json_get_opt(j, "rtx_vram_free_mb", t.rtx_vram_free_mb);
    json_get_opt(j, "rtx_power_w", t.rtx_power_w);
    json_get_opt(j, "rtx_gpu_clock_mhz", t.rtx_gpu_clock_mhz);
    json_get_opt(j, "rtx_mem_clock_mhz", t.rtx_mem_clock_mhz);
    json_get_opt(j, "rtx_pstate", t.rtx_pstate);
    json_get_opt(j, "fg_pid", t.fg_pid);
    json_get_opt(j, "fg_name", t.fg_name);
    json_get_opt(j, "fg_exe_path", t.fg_exe_path);
    json_get_opt(j, "fg_app_class", t.fg_app_class);
    json_get_opt(j, "is_fullscreen", t.is_fullscreen);
    json_get_opt(j, "is_exclusive_fullscreen", t.is_exclusive_fullscreen);
    json_get_opt(j, "has_battery", t.has_battery);
    json_get_opt(j, "on_battery", t.on_battery);
    json_get_opt(j, "battery_pct", t.battery_pct);
    json_get_opt(j, "disks", t.disks);
    json_get_opt(j, "ai_running", t.ai_running);
    json_get_opt(j, "ai_managed_running", t.ai_managed_running);
    json_get_opt(j, "ai_external_running", t.ai_external_running);
    json_get_opt(j, "ai_active_model", t.ai_active_model);
    json_get_opt(j, "ai_idle_mins", t.ai_idle_mins);
    json_get_opt(j, "ai_vram_mb", t.ai_vram_mb);
    json_get_opt(j, "non_ai_vram_mb", t.non_ai_vram_mb);
    json_get_opt(j, "non_ai_gpu_contending", t.non_ai_gpu_contending);
    json_get_opt(j, "unknown_heavy_count", t.unknown_heavy_count);
    json_get_opt(j, "bg_heavy_ram_gb", t.bg_heavy_ram_gb);
    json_get_opt(j, "bg_group_paused", t.bg_group_paused);
    json_get_opt(j, "active_power_plan", t.active_power_plan);
    json_get_opt(j, "transparency_enabled", t.transparency_enabled);
    json_get_opt(j, "fps", t.fps);
}

inline void to_json(nlohmann::json& j, const MlDecision& m) {
    j = nlohmann::json{
        {"predicted_class", m.predicted_class},
        {"probabilities", m.probabilities},
        {"inference_ms", m.inference_ms},
        {"model_ram_bytes", m.model_ram_bytes},
        {"features", m.features},
        {"self_shed_active", m.self_shed_active},
        {"self_shed_cooldown_sec", m.self_shed_cooldown_sec},
        {"spark_busy", m.spark_busy}
    };
}
inline void from_json(const nlohmann::json& j, MlDecision& m) {
    json_get_opt(j, "predicted_class", m.predicted_class);
    json_get_opt(j, "probabilities", m.probabilities);
    json_get_opt(j, "inference_ms", m.inference_ms);
    json_get_opt(j, "model_ram_bytes", m.model_ram_bytes);
    json_get_opt(j, "features", m.features);
    json_get_opt(j, "self_shed_active", m.self_shed_active);
    json_get_opt(j, "self_shed_cooldown_sec", m.self_shed_cooldown_sec);
    json_get_opt(j, "spark_busy", m.spark_busy);
}

inline void to_json(nlohmann::json& j, const ActionSpec& a) {
    j = nlohmann::json{
        {"controller", a.controller},
        {"action", a.action},
        {"default_tier", a.default_tier},
        {"description", a.description}
    };
}
inline void from_json(const nlohmann::json& j, ActionSpec& a) {
    json_get_opt(j, "controller", a.controller);
    json_get_opt(j, "action", a.action);
    json_get_opt(j, "default_tier", a.default_tier);
    json_get_opt(j, "description", a.description);
}

inline void to_json(nlohmann::json& j, const ActionRequest& r) {
    j = nlohmann::json{
        {"controller", r.controller},
        {"action", r.action},
        {"target", r.target},
        {"params", r.params.is_null() ? nlohmann::json::object() : r.params},
        {"origin", r.origin},
        {"reason", r.reason}
    };
}
inline void from_json(const nlohmann::json& j, ActionRequest& r) {
    json_get_opt(j, "controller", r.controller);
    json_get_opt(j, "action", r.action);
    json_get_opt(j, "target", r.target);
    if (auto it = j.find("params"); it != j.end() && !it->is_null()) r.params = *it;
    else r.params = nlohmann::json::object();
    json_get_opt(j, "origin", r.origin);
    json_get_opt(j, "reason", r.reason);
}

inline void to_json(nlohmann::json& j, const ActionResult& r) {
    j = nlohmann::json{
        {"ok", r.ok},
        {"pending_approval", r.pending_approval},
        {"proposal_id", r.proposal_id},
        {"message", r.message},
        {"rollback_token", r.rollback_token}
    };
}
inline void from_json(const nlohmann::json& j, ActionResult& r) {
    json_get_opt(j, "ok", r.ok);
    json_get_opt(j, "pending_approval", r.pending_approval);
    json_get_opt(j, "proposal_id", r.proposal_id);
    json_get_opt(j, "message", r.message);
    json_get_opt(j, "rollback_token", r.rollback_token);
}

inline void to_json(nlohmann::json& j, const PendingProposal& p) {
    j = nlohmann::json{
        {"proposal_id", p.proposal_id},
        {"created_ms", p.created_ms},
        {"expires_ms", p.expires_ms},
        {"reasoning_short", p.reasoning_short},
        {"app_category", p.app_category},
        {"confidence", p.confidence},
        {"request", p.request},
        {"tier", p.tier}
    };
}
inline void from_json(const nlohmann::json& j, PendingProposal& p) {
    json_get_opt(j, "proposal_id", p.proposal_id);
    json_get_opt(j, "created_ms", p.created_ms);
    json_get_opt(j, "expires_ms", p.expires_ms);
    json_get_opt(j, "reasoning_short", p.reasoning_short);
    json_get_opt(j, "app_category", p.app_category);
    json_get_opt(j, "confidence", p.confidence);
    json_get_opt(j, "request", p.request);
    json_get_opt(j, "tier", p.tier);
}

inline void to_json(nlohmann::json& j, const AuditEntry& a) {
    j = nlohmann::json{
        {"id", a.id},
        {"timestamp_ms", a.timestamp_ms},
        {"controller", a.controller},
        {"action", a.action},
        {"target", a.target},
        {"origin", a.origin},
        {"reason", a.reason},
        {"tier", a.tier},
        {"ok", a.ok},
        {"rolled_back", a.rolled_back},
        {"message", a.message},
        {"rollback_token", a.rollback_token}
    };
}
inline void from_json(const nlohmann::json& j, AuditEntry& a) {
    json_get_opt(j, "id", a.id);
    json_get_opt(j, "timestamp_ms", a.timestamp_ms);
    json_get_opt(j, "controller", a.controller);
    json_get_opt(j, "action", a.action);
    json_get_opt(j, "target", a.target);
    json_get_opt(j, "origin", a.origin);
    json_get_opt(j, "reason", a.reason);
    json_get_opt(j, "tier", a.tier);
    json_get_opt(j, "ok", a.ok);
    json_get_opt(j, "rolled_back", a.rolled_back);
    json_get_opt(j, "message", a.message);
    json_get_opt(j, "rollback_token", a.rollback_token);
}

inline void to_json(nlohmann::json& j, const AppProfile& p) {
    j = nlohmann::json{
        {"exe_path", p.exe_path},
        {"category", p.category},
        {"user_pinned", p.user_pinned},
        {"pinned_gpu_pref", p.pinned_gpu_pref},
        {"bg_policy", p.bg_policy},
        {"peak_ram_mb", p.peak_ram_mb},
        {"avg_ram_mb", p.avg_ram_mb},
        {"peak_vram_mb", p.peak_vram_mb},
        {"avg_gpu_pct", p.avg_gpu_pct},
        {"avg_cpu_pct", p.avg_cpu_pct},
        {"fullscreen_seen", p.fullscreen_seen},
        {"launch_count", p.launch_count},
        {"total_active_mins", p.total_active_mins},
        {"typical_hours", p.typical_hours},
        {"last_seen_ms", p.last_seen_ms}
    };
}
inline void from_json(const nlohmann::json& j, AppProfile& p) {
    json_get_opt(j, "exe_path", p.exe_path);
    json_get_opt(j, "category", p.category);
    json_get_opt(j, "user_pinned", p.user_pinned);
    json_get_opt(j, "pinned_gpu_pref", p.pinned_gpu_pref);
    json_get_opt(j, "bg_policy", p.bg_policy);
    json_get_opt(j, "peak_ram_mb", p.peak_ram_mb);
    json_get_opt(j, "avg_ram_mb", p.avg_ram_mb);
    json_get_opt(j, "peak_vram_mb", p.peak_vram_mb);
    json_get_opt(j, "avg_gpu_pct", p.avg_gpu_pct);
    json_get_opt(j, "avg_cpu_pct", p.avg_cpu_pct);
    json_get_opt(j, "fullscreen_seen", p.fullscreen_seen);
    json_get_opt(j, "launch_count", p.launch_count);
    json_get_opt(j, "total_active_mins", p.total_active_mins);
    json_get_opt(j, "typical_hours", p.typical_hours);
    json_get_opt(j, "last_seen_ms", p.last_seen_ms);
}

inline void to_json(nlohmann::json& j, const StartupAppEntry& s) {
    j = nlohmann::json{
        {"name", s.name},
        {"command", s.command},
        {"exe_path", s.exe_path},
        {"enabled", s.enabled}
    };
}
inline void from_json(const nlohmann::json& j, StartupAppEntry& s) {
    json_get_opt(j, "name", s.name);
    json_get_opt(j, "command", s.command);
    json_get_opt(j, "exe_path", s.exe_path);
    json_get_opt(j, "enabled", s.enabled);
}

inline void to_json(nlohmann::json& j, const ServiceStatus& s) {
    j = nlohmann::json{{"name", s.name}, {"state", s.state}, {"allowlisted", s.allowlisted}};
}
inline void from_json(const nlohmann::json& j, ServiceStatus& s) {
    json_get_opt(j, "name", s.name);
    json_get_opt(j, "state", s.state);
    json_get_opt(j, "allowlisted", s.allowlisted);
}

inline void to_json(nlohmann::json& j, const GpuPrefEntry& g) {
    j = nlohmann::json{
        {"exe_path", g.exe_path},
        {"gpu_pref", g.gpu_pref},
        {"user_pinned", g.user_pinned}
    };
}
inline void from_json(const nlohmann::json& j, GpuPrefEntry& g) {
    json_get_opt(j, "exe_path", g.exe_path);
    json_get_opt(j, "gpu_pref", g.gpu_pref);
    json_get_opt(j, "user_pinned", g.user_pinned);
}

inline void to_json(nlohmann::json& j, const RulesConfig& r) {
    j = nlohmann::json{
        {"auto_calibrated", r.auto_calibrated},
        {"ram_is_flex_dual", r.ram_is_flex_dual},
        {"ram_dual_channel_limit_gb", r.ram_dual_channel_limit_gb},
        {"ram_warn_gb", r.ram_warn_gb},
        {"ram_critical_gb", r.ram_critical_gb},
        {"self_shed_ram_free_gb", r.self_shed_ram_free_gb},
        {"ai_emergency_ram_free_gb", r.ai_emergency_ram_free_gb},
        {"ai_emergency_ram_sustain_sec", r.ai_emergency_ram_sustain_sec},
        {"self_shed_gpu_util_pct", r.self_shed_gpu_util_pct},
        {"self_shed_gpu_sustain_sec", r.self_shed_gpu_sustain_sec},
        {"self_shed_hysteresis_sec", r.self_shed_hysteresis_sec},
        {"thermal_warn_c", r.thermal_warn_c},
        {"thermal_sustain_sec", r.thermal_sustain_sec},
        {"thermal_auto_stop_ai", r.thermal_auto_stop_ai},
        {"ai_auto_idle_mins", r.ai_auto_idle_mins},
        {"ai_stop_on_battery", r.ai_stop_on_battery},
        {"ai_auto_prep_before_start", r.ai_auto_prep_before_start},
        {"auto_trim_bg_on_ram_critical", r.auto_trim_bg_on_ram_critical},
        {"bg_trim_min_mb", r.bg_trim_min_mb},
        {"wake_ai_min_ram_free_gb", r.wake_ai_min_ram_free_gb},
        {"wake_ai_min_vram_free_mb", r.wake_ai_min_vram_free_mb},
        {"proposal_timeout_sec", r.proposal_timeout_sec},
        {"poll_interval_normal_ms", r.poll_interval_normal_ms},
        {"poll_interval_shed_ms", r.poll_interval_shed_ms},
        {"hud_auto_hide_fullscreen", r.hud_auto_hide_fullscreen},
        {"onboarding_done", r.onboarding_done},
        {"hud_dock_edge", r.hud_dock_edge},
        {"hud_pos_x", r.hud_pos_x},
        {"hud_pos_y", r.hud_pos_y},
        {"osd", r.osd}
    };
}
inline void from_json(const nlohmann::json& j, RulesConfig& r) {
    json_get_opt(j, "auto_calibrated", r.auto_calibrated);
    json_get_opt(j, "ram_is_flex_dual", r.ram_is_flex_dual);
    json_get_opt(j, "ram_dual_channel_limit_gb", r.ram_dual_channel_limit_gb);
    json_get_opt(j, "ram_warn_gb", r.ram_warn_gb);
    json_get_opt(j, "ram_critical_gb", r.ram_critical_gb);
    json_get_opt(j, "self_shed_ram_free_gb", r.self_shed_ram_free_gb);
    json_get_opt(j, "ai_emergency_ram_free_gb", r.ai_emergency_ram_free_gb);
    json_get_opt(j, "ai_emergency_ram_sustain_sec", r.ai_emergency_ram_sustain_sec);
    json_get_opt(j, "self_shed_gpu_util_pct", r.self_shed_gpu_util_pct);
    json_get_opt(j, "self_shed_gpu_sustain_sec", r.self_shed_gpu_sustain_sec);
    json_get_opt(j, "self_shed_hysteresis_sec", r.self_shed_hysteresis_sec);
    json_get_opt(j, "thermal_warn_c", r.thermal_warn_c);
    json_get_opt(j, "thermal_sustain_sec", r.thermal_sustain_sec);
    json_get_opt(j, "thermal_auto_stop_ai", r.thermal_auto_stop_ai);
    json_get_opt(j, "ai_auto_idle_mins", r.ai_auto_idle_mins);
    json_get_opt(j, "ai_stop_on_battery", r.ai_stop_on_battery);
    json_get_opt(j, "ai_auto_prep_before_start", r.ai_auto_prep_before_start);
    json_get_opt(j, "auto_trim_bg_on_ram_critical", r.auto_trim_bg_on_ram_critical);
    json_get_opt(j, "bg_trim_min_mb", r.bg_trim_min_mb);
    json_get_opt(j, "wake_ai_min_ram_free_gb", r.wake_ai_min_ram_free_gb);
    json_get_opt(j, "wake_ai_min_vram_free_mb", r.wake_ai_min_vram_free_mb);
    json_get_opt(j, "proposal_timeout_sec", r.proposal_timeout_sec);
    json_get_opt(j, "poll_interval_normal_ms", r.poll_interval_normal_ms);
    json_get_opt(j, "poll_interval_shed_ms", r.poll_interval_shed_ms);
    json_get_opt(j, "hud_auto_hide_fullscreen", r.hud_auto_hide_fullscreen);
    json_get_opt(j, "onboarding_done", r.onboarding_done);
    json_get_opt(j, "hud_dock_edge", r.hud_dock_edge);
    json_get_opt(j, "hud_pos_x", r.hud_pos_x);
    json_get_opt(j, "hud_pos_y", r.hud_pos_y);
    json_get_opt(j, "osd", r.osd);
}

inline void to_json(nlohmann::json& j, const MlStats& s) {
    j = nlohmann::json{
        {"model_version", s.model_version},
        {"num_trees", s.num_trees},
        {"telemetry_rows", s.telemetry_rows},
        {"gold_label_rows", s.gold_label_rows},
        {"telemetry_file_mb", s.telemetry_file_mb},
        {"retrain_in_progress", s.retrain_in_progress},
        {"last_retrain_status", s.last_retrain_status}
    };
}
inline void from_json(const nlohmann::json& j, MlStats& s) {
    json_get_opt(j, "model_version", s.model_version);
    json_get_opt(j, "num_trees", s.num_trees);
    json_get_opt(j, "telemetry_rows", s.telemetry_rows);
    json_get_opt(j, "gold_label_rows", s.gold_label_rows);
    json_get_opt(j, "telemetry_file_mb", s.telemetry_file_mb);
    json_get_opt(j, "retrain_in_progress", s.retrain_in_progress);
    json_get_opt(j, "last_retrain_status", s.last_retrain_status);
}

inline void to_json(nlohmann::json& j, const AiCompanionSpec& c) {
    j = nlohmann::json{
        {"name", c.name},
        {"exe_path", c.exe_path},
        {"model_path", c.model_path},
        {"args", c.args},
        {"show_console", c.show_console}
    };
}
inline void from_json(const nlohmann::json& j, AiCompanionSpec& c) {
    json_get_opt(j, "name", c.name);
    json_get_opt(j, "exe_path", c.exe_path);
    json_get_opt(j, "model_path", c.model_path);
    json_get_opt(j, "args", c.args);
    json_get_opt(j, "show_console", c.show_console);
}

inline void to_json(nlohmann::json& j, const AiProfileEntry& p) {
    j = nlohmann::json{
        {"id", p.id},
        {"name", p.name},
        {"kind", p.kind},
        {"enabled", p.enabled},
        {"model_path", p.model_path},
        {"script_path", p.script_path},
        {"args", p.args},
        {"working_dir", p.working_dir},
        {"show_console", p.show_console},
        {"stop_processes", p.stop_processes},
        {"cleanup_dirs", p.cleanup_dirs},
        {"companions", p.companions}
    };
}
inline void from_json(const nlohmann::json& j, AiProfileEntry& p) {
    json_get_opt(j, "id", p.id);
    json_get_opt(j, "name", p.name);
    json_get_opt(j, "kind", p.kind);
    json_get_opt(j, "enabled", p.enabled);
    json_get_opt(j, "model_path", p.model_path);
    json_get_opt(j, "script_path", p.script_path);
    json_get_opt(j, "args", p.args);
    json_get_opt(j, "working_dir", p.working_dir);
    json_get_opt(j, "show_console", p.show_console);
    json_get_opt(j, "stop_processes", p.stop_processes);
    json_get_opt(j, "cleanup_dirs", p.cleanup_dirs);
    json_get_opt(j, "companions", p.companions);
}

inline void to_json(nlohmann::json& j, const AiClassifierConfig& c) {
    j = nlohmann::json{
        {"enabled", c.enabled},
        {"model_path", c.model_path},
        {"port", c.port},
        {"extra_args", c.extra_args},
        {"recommendation_note", c.recommendation_note}
    };
}
inline void from_json(const nlohmann::json& j, AiClassifierConfig& c) {
    json_get_opt(j, "enabled", c.enabled);
    json_get_opt(j, "model_path", c.model_path);
    json_get_opt(j, "port", c.port);
    json_get_opt(j, "extra_args", c.extra_args);
    json_get_opt(j, "recommendation_note", c.recommendation_note);
}

inline void to_json(nlohmann::json& j, const AiProfilesConfig& cfg) {
    j = nlohmann::json{
        {"llama_server_exe", cfg.llama_server_exe},
        {"classifier", cfg.classifier},
        {"profiles", cfg.profiles},
        {"extensions", cfg.extensions}
    };
}
inline void from_json(const nlohmann::json& j, AiProfilesConfig& cfg) {
    json_get_opt(j, "llama_server_exe", cfg.llama_server_exe);
    json_get_opt(j, "classifier", cfg.classifier);
    json_get_opt(j, "profiles", cfg.profiles);
    json_get_opt(j, "extensions", cfg.extensions);
}

// Storage Manager, Fast File Search & Duplicate Finder Types

struct StorageCandidate {
    std::string id;
    std::string path;
    std::string group_label;
    std::string category = "search_hit"; // temp_cache|dev_cache|large_file|old_download|duplicate|ambiguous|search_hit
    std::string risk = "review";         // safe|review|keep
    uint64_t size_bytes = 0;
    uint32_t file_count = 1;
    int age_days = 0;
    bool is_dir = false;
    std::string top_extensions;
    std::string ai_reason;
    double ai_confidence = 0.0;
};

struct DuplicateGroup {
    std::string sha256_short;
    uint64_t file_size_bytes = 0;
    std::vector<std::string> paths;
};

struct StorageScanRequest {
    std::string mode = "quick_junk"; // quick_junk|large_files|duplicates|custom_folder|admin_deep_scan
    std::string root_path;
    std::string drive;               // e.g. "C:" or "D:" for admin MFT/deep scan
    double min_size_mb = 200.0;
    double min_dup_mb = 5.0;
    int stale_days = 30;
};

struct StorageSearchRequest {
    std::string query;
    std::string root_path;
    bool use_admin_mft = false;
    std::string ext_filter;
    double min_size_mb = 0.0;
    int min_age_days = 0;
    int max_results = 200;
};

struct StorageScanStatus {
    bool running = false;
    bool cancelled = false;
    bool ai_busy = false;
    bool used_admin_mft = false;
    std::string mode;
    uint64_t files_scanned = 0;
    uint64_t dirs_scanned = 0;
    uint64_t total_reclaimable_bytes = 0;
    uint64_t elapsed_ms = 0;
    std::string status_message;
    std::vector<StorageCandidate> candidates;
    std::vector<DuplicateGroup> duplicates;
};

inline void to_json(nlohmann::json& j, const StorageCandidate& c) {
    j = nlohmann::json{
        {"id", c.id},
        {"path", c.path},
        {"group_label", c.group_label},
        {"category", c.category},
        {"risk", c.risk},
        {"size_bytes", c.size_bytes},
        {"file_count", c.file_count},
        {"age_days", c.age_days},
        {"is_dir", c.is_dir},
        {"top_extensions", c.top_extensions},
        {"ai_reason", c.ai_reason},
        {"ai_confidence", c.ai_confidence}
    };
}
inline void from_json(const nlohmann::json& j, StorageCandidate& c) {
    json_get_opt(j, "id", c.id);
    json_get_opt(j, "path", c.path);
    json_get_opt(j, "group_label", c.group_label);
    json_get_opt(j, "category", c.category);
    json_get_opt(j, "risk", c.risk);
    json_get_opt(j, "size_bytes", c.size_bytes);
    json_get_opt(j, "file_count", c.file_count);
    json_get_opt(j, "age_days", c.age_days);
    json_get_opt(j, "is_dir", c.is_dir);
    json_get_opt(j, "top_extensions", c.top_extensions);
    json_get_opt(j, "ai_reason", c.ai_reason);
    json_get_opt(j, "ai_confidence", c.ai_confidence);
}

inline void to_json(nlohmann::json& j, const DuplicateGroup& g) {
    j = nlohmann::json{
        {"sha256_short", g.sha256_short},
        {"file_size_bytes", g.file_size_bytes},
        {"paths", g.paths}
    };
}
inline void from_json(const nlohmann::json& j, DuplicateGroup& g) {
    json_get_opt(j, "sha256_short", g.sha256_short);
    json_get_opt(j, "file_size_bytes", g.file_size_bytes);
    json_get_opt(j, "paths", g.paths);
}

inline void to_json(nlohmann::json& j, const StorageScanRequest& r) {
    j = nlohmann::json{
        {"mode", r.mode},
        {"root_path", r.root_path},
        {"drive", r.drive},
        {"min_size_mb", r.min_size_mb},
        {"min_dup_mb", r.min_dup_mb},
        {"stale_days", r.stale_days}
    };
}
inline void from_json(const nlohmann::json& j, StorageScanRequest& r) {
    json_get_opt(j, "mode", r.mode);
    json_get_opt(j, "root_path", r.root_path);
    json_get_opt(j, "drive", r.drive);
    json_get_opt(j, "min_size_mb", r.min_size_mb);
    json_get_opt(j, "min_dup_mb", r.min_dup_mb);
    json_get_opt(j, "stale_days", r.stale_days);
}

inline void to_json(nlohmann::json& j, const StorageSearchRequest& r) {
    j = nlohmann::json{
        {"query", r.query},
        {"root_path", r.root_path},
        {"use_admin_mft", r.use_admin_mft},
        {"ext_filter", r.ext_filter},
        {"min_size_mb", r.min_size_mb},
        {"min_age_days", r.min_age_days},
        {"max_results", r.max_results}
    };
}
inline void from_json(const nlohmann::json& j, StorageSearchRequest& r) {
    json_get_opt(j, "query", r.query);
    json_get_opt(j, "root_path", r.root_path);
    json_get_opt(j, "use_admin_mft", r.use_admin_mft);
    json_get_opt(j, "ext_filter", r.ext_filter);
    json_get_opt(j, "min_size_mb", r.min_size_mb);
    json_get_opt(j, "min_age_days", r.min_age_days);
    json_get_opt(j, "max_results", r.max_results);
}

inline void to_json(nlohmann::json& j, const StorageScanStatus& s) {
    j = nlohmann::json{
        {"running", s.running},
        {"cancelled", s.cancelled},
        {"ai_busy", s.ai_busy},
        {"used_admin_mft", s.used_admin_mft},
        {"mode", s.mode},
        {"files_scanned", s.files_scanned},
        {"dirs_scanned", s.dirs_scanned},
        {"total_reclaimable_bytes", s.total_reclaimable_bytes},
        {"elapsed_ms", s.elapsed_ms},
        {"status_message", s.status_message},
        {"candidates", s.candidates},
        {"duplicates", s.duplicates}
    };
}
inline void from_json(const nlohmann::json& j, StorageScanStatus& s) {
    json_get_opt(j, "running", s.running);
    json_get_opt(j, "cancelled", s.cancelled);
    json_get_opt(j, "ai_busy", s.ai_busy);
    json_get_opt(j, "used_admin_mft", s.used_admin_mft);
    json_get_opt(j, "mode", s.mode);
    json_get_opt(j, "files_scanned", s.files_scanned);
    json_get_opt(j, "dirs_scanned", s.dirs_scanned);
    json_get_opt(j, "total_reclaimable_bytes", s.total_reclaimable_bytes);
    json_get_opt(j, "elapsed_ms", s.elapsed_ms);
    json_get_opt(j, "status_message", s.status_message);
    json_get_opt(j, "candidates", s.candidates);
    json_get_opt(j, "duplicates", s.duplicates);
}

} // namespace cl
