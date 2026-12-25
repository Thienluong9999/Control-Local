#include "common/config.hpp"
#include "common/win_utils.hpp"

namespace cl {

bool SafetyAllowlist::is_service_allowed(std::string_view name) const {
    std::string target = win::to_lower_ascii(name);
    for (const auto& s : services) {
        if (win::to_lower_ascii(s) == target) return true;
    }
    return false;
}

RulesConfig load_rules_config(const std::filesystem::path& root) {
    RulesConfig cfg;
    if (auto j = win::read_json_file(root / "config" / "rules.json")) {
        try {
            cfg = j->get<RulesConfig>();
        } catch (...) {}
    }
    return cfg;
}

bool save_rules_config(const std::filesystem::path& root, const RulesConfig& rules) {
    return win::write_json_file_atomic(root / "config" / "rules.json", nlohmann::json(rules));
}

AiProfilesConfig load_ai_profiles_config(const std::filesystem::path& root) {
    AiProfilesConfig cfg;
    auto local_path = root / "config" / "ai_profiles.local.json";
    auto base_path = root / "config" / "ai_profiles.json";
    auto path = std::filesystem::exists(local_path) ? local_path : base_path;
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
