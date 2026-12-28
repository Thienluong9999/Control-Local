#include "common/config.hpp"
#include "common/win_utils.hpp"

#include <algorithm>
#include <cmath>

namespace cl {

namespace {

double round_half(double v) {
    return std::round(v * 2.0) * 0.5;
}

double round_100(double v) {
    return std::round(v / 100.0) * 100.0;
}

void clamp_rules_bounds(RulesConfig& rules) {
    rules.ai_emergency_ram_free_gb = std::clamp(rules.ai_emergency_ram_free_gb, 0.4, 2.0);
    rules.ai_emergency_ram_sustain_sec = std::clamp(rules.ai_emergency_ram_sustain_sec, 2, 30);
    rules.poll_interval_normal_ms = std::clamp(rules.poll_interval_normal_ms, 250, 10000);
    rules.poll_interval_shed_ms = std::clamp(rules.poll_interval_shed_ms, 1000, 30000);
    rules.self_shed_gpu_sustain_sec = std::clamp(rules.self_shed_gpu_sustain_sec, 1, 60);
    rules.self_shed_hysteresis_sec = std::clamp(rules.self_shed_hysteresis_sec, 3, 120);
    rules.thermal_sustain_sec = std::clamp(rules.thermal_sustain_sec, 2, 60);
    rules.proposal_timeout_sec = std::clamp(rules.proposal_timeout_sec, 10, 600);
}

} // namespace

bool SafetyAllowlist::is_service_allowed(std::string_view name) const {
    std::string target = win::to_lower_ascii(name);
    for (const auto& s : services) {
        if (win::to_lower_ascii(s) == target) return true;
    }
    return false;
}

RulesConfig calibrate_rules_for_hardware(const RulesConfig& base, double ram_total_gb, double vram_total_mb) {
    RulesConfig out = base;
    const double ram = (ram_total_gb > 1.0) ? ram_total_gb : 16.0;
    const double warn_max = std::max(4.5, ram - 2.0);
    out.ram_warn_gb = std::clamp(round_half(ram * 0.70), 4.0, warn_max);
    const double crit_min = out.ram_warn_gb + 1.0;
    const double crit_max = std::max(crit_min, ram - 0.5);
    out.ram_critical_gb = std::clamp(round_half(ram * 0.88), crit_min, crit_max);
    const double shed_cap = std::max(1.0, round_half((ram - out.ram_critical_gb) - 0.5));
    out.self_shed_ram_free_gb = std::min(std::clamp(round_half(ram * 0.08), 1.2, 2.5), shed_cap);
    out.wake_ai_min_ram_free_gb = std::clamp(round_half(ram * 0.22), 3.0, 8.0);
    out.wake_ai_min_vram_free_mb = (vram_total_mb > 500.0)
                                       ? std::clamp(round_100(vram_total_mb * 0.65), 1500.0, 4500.0)
                                       : 0.0;
    out.auto_calibrated = true;
    clamp_rules_bounds(out);
    return out;
}

RulesConfig load_rules_config(const std::filesystem::path& root) {
    RulesConfig cfg;
    auto local_path = root / "config" / "rules.local.json";
    auto base_path = root / "config" / "rules.json";
    std::error_code ec;
    auto path = (std::filesystem::is_regular_file(local_path, ec) && !ec) ? local_path : base_path;
    if (auto j = win::read_json_file(path)) {
        try {
            cfg = j->get<RulesConfig>();
        } catch (...) {}
    }
    clamp_rules_bounds(cfg);
    return cfg;
}

bool save_rules_config(const std::filesystem::path& root, const RulesConfig& rules) {
    RulesConfig out = rules;
    out.auto_calibrated = true;
    return win::write_json_file_atomic(root / "config" / "rules.local.json", nlohmann::json(out));
}

AiProfilesConfig load_ai_profiles_config(const std::filesystem::path& root) {
    AiProfilesConfig cfg;
    auto local_path = root / "config" / "ai_profiles.local.json";
    auto base_path = root / "config" / "ai_profiles.json";
    std::error_code ec;
    auto path = (std::filesystem::is_regular_file(local_path, ec) && !ec) ? local_path : base_path;
    if (auto j = win::read_json_file(path)) {
        try {
            cfg = j->get<AiProfilesConfig>();
        } catch (...) {}
    }
    return cfg;
}

bool save_ai_profiles_config(const std::filesystem::path& root, const AiProfilesConfig& cfg) {
    return win::write_json_file_atomic(root / "config" / "ai_profiles.local.json", nlohmann::json(cfg));
}

SafetyAllowlist load_safety_allowlist(const std::filesystem::path& root) {
    SafetyAllowlist al;
    if (auto j = win::read_json_file(root / "config" / "safety_allowlist.json")) {
        try {
            json_get_opt(*j, "services", al.services);
            json_get_opt(*j, "anti_cheat_exact", al.anti_cheat_exact);
            json_get_opt(*j, "anti_cheat_prefixes", al.anti_cheat_prefixes);
            json_get_opt(*j, "default_pause_candidates", al.default_pause_candidates);
        } catch (...) {}
    }
    return al;
}

std::vector<ActionSpec> load_action_specs(const std::filesystem::path& root) {
    std::vector<ActionSpec> out;
    if (auto j = win::read_json_file(root / "config" / "actions.json")) {
        try {
            if (auto it = j->find("actions"); it != j->end() && it->is_array()) {
                out = it->get<std::vector<ActionSpec>>();
            }
        } catch (...) {}
    }
    return out;
}

AppConfigBundle load_config_bundle(const std::filesystem::path& root) {
    AppConfigBundle b;
    b.root = root;
    b.rules = load_rules_config(root);
    b.actions = load_action_specs(root);
    b.allowlist = load_safety_allowlist(root);
    b.ai_profiles = load_ai_profiles_config(root);
    win::read_text_file(root / "config" / "ai_rules.md", b.ai_rules_md);
    win::read_text_file(root / "config" / "tool_grammar.gbnf", b.tool_grammar_gbnf);
    win::read_text_file(root / "config" / "storage_ai_rules.md", b.storage_ai_rules_md);
    win::read_text_file(root / "config" / "storage_grammar.gbnf", b.storage_grammar_gbnf);
    return b;
}

} // namespace cl
