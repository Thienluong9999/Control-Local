#include "common/config.hpp"
#include "common/win_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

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

std::filesystem::path active_rules_config_path(const std::filesystem::path& root) {
    auto local_path = root / "config" / "rules.local.json";
    auto base_path = root / "config" / "rules.json";
    std::error_code ec;
    return (std::filesystem::is_regular_file(local_path, ec) && !ec) ? local_path : base_path;
}

bool try_load_rules_config(const std::filesystem::path& root, RulesConfig& out_rules) {
    auto path = active_rules_config_path(root);
    auto j = win::read_json_file(path);
    if (!j || !j->is_object()) return false;
    try {
        RulesConfig parsed = j->get<RulesConfig>();
        clamp_rules_bounds(parsed);
        out_rules = std::move(parsed);
        return true;
    } catch (...) {
        return false;
    }
}

RulesConfig load_rules_config(const std::filesystem::path& root) {
    RulesConfig cfg;
    try_load_rules_config(root, cfg);
    clamp_rules_bounds(cfg);
    return cfg;
}

bool save_rules_config(const std::filesystem::path& root, const RulesConfig& rules) {
    RulesConfig out = rules;
    out.auto_calibrated = true;
    return win::write_json_file_atomic(root / "config" / "rules.local.json", nlohmann::json(out));
}

std::filesystem::path active_ai_profiles_config_path(const std::filesystem::path& root) {
    auto local_path = root / "config" / "ai_profiles.local.json";
    auto base_path = root / "config" / "ai_profiles.json";
    std::error_code ec;
    return (std::filesystem::is_regular_file(local_path, ec) && !ec) ? local_path : base_path;
}

bool try_load_ai_profiles_config(const std::filesystem::path& root, AiProfilesConfig& out_cfg) {
    auto path = active_ai_profiles_config_path(root);
    auto j = win::read_json_file(path);
    if (!j || !j->is_object()) return false;
    try {
        out_cfg = j->get<AiProfilesConfig>();
        return true;
    } catch (...) {
        return false;
    }
}

AiProfilesConfig load_ai_profiles_config(const std::filesystem::path& root) {
    AiProfilesConfig cfg;
    try_load_ai_profiles_config(root, cfg);
    return cfg;
}

bool save_ai_profiles_config(const std::filesystem::path& root, const AiProfilesConfig& cfg) {
    return win::write_json_file_atomic(root / "config" / "ai_profiles.local.json", nlohmann::json(cfg));
}

double estimate_gguf_total_gb(std::string_view model_path) {
    const std::string trimmed = trim_ascii_ws(model_path);
    if (trimmed.empty()) return 0.0;
    std::filesystem::path p(win::utf8_to_wide(trimmed));
    auto regular_non_reparse_size = [](const std::filesystem::path& fp, uint64_t& out_bytes) -> bool {
        DWORD attrs = GetFileAttributesW(fp.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return false;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(fp, ec) || ec) return false;
        uint64_t sz = std::filesystem::file_size(fp, ec);
        if (ec) return false;
        out_bytes = sz;
        return true;
    };

    uint64_t single_bytes = 0;
    if (!regular_non_reparse_size(p, single_bytes)) return 0.0;

    // Detect split GGUF shards: <prefix>-NNNNN-of-MMMMM.gguf (case-insensitive)
    std::string fname = win::wide_to_utf8(p.filename().wstring());
    std::string low = win::to_lower_ascii(fname);
    constexpr size_t kShardSuffixLen = 20; // "-00001-of-00002.gguf"
    if (low.size() > kShardSuffixLen && low.ends_with(".gguf")) {
        const size_t base_pos = low.size() - kShardSuffixLen;
        auto is_5_digits = [&](size_t pos) {
            for (size_t i = 0; i < 5; ++i) {
                if (low[pos + i] < '0' || low[pos + i] > '9') return false;
            }
            return true;
        };
        if (low[base_pos] == '-' && is_5_digits(base_pos + 1) &&
            low.compare(base_pos + 6, 4, "-of-") == 0 && is_5_digits(base_pos + 10)) {
            int total = std::stoi(low.substr(base_pos + 10, 5));
            if (total >= 2 && total <= 64) {
                const std::string prefix = fname.substr(0, base_pos);
                const std::string ext_orig = fname.substr(fname.size() - 5);
                const auto parent = p.parent_path();
                uint64_t total_bytes = 0;
                int found_shards = 0;
                for (int idx = 1; idx <= total; ++idx) {
                    char shard_suf[32]{};
                    std::snprintf(shard_suf, sizeof(shard_suf), "-%05d-of-%05d", idx, total);
                    std::filesystem::path sp = parent / win::utf8_to_wide(prefix + shard_suf + ext_orig);
                    uint64_t sb = 0;
                    if (regular_non_reparse_size(sp, sb)) {
                        total_bytes += sb;
                        ++found_shards;
                    }
                }
                if (found_shards > 0 && total_bytes >= single_bytes) {
                    return static_cast<double>(total_bytes) / (1024.0 * 1024.0 * 1024.0);
                }
            }
        }
    }
    return static_cast<double>(single_bytes) / (1024.0 * 1024.0 * 1024.0);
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
