#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "common/types.hpp"

namespace cl {

struct SafetyAllowlist {
    std::vector<std::string> services;
    std::vector<std::string> anti_cheat_exact;
    std::vector<std::string> anti_cheat_prefixes;
    std::vector<std::string> default_pause_candidates;

    bool is_service_allowed(std::string_view name) const;
};

struct AppConfigBundle {
    std::filesystem::path root;
    RulesConfig rules;
    std::vector<ActionSpec> actions;
    SafetyAllowlist allowlist;
    AiProfilesConfig ai_profiles;
    std::string ai_rules_md;
    std::string tool_grammar_gbnf;
    std::string storage_ai_rules_md;
    std::string storage_grammar_gbnf;
};

AppConfigBundle load_config_bundle(const std::filesystem::path& root);
RulesConfig calibrate_rules_for_hardware(const RulesConfig& base, double ram_total_gb, double vram_total_mb);
RulesConfig load_rules_config(const std::filesystem::path& root);
bool try_load_rules_config(const std::filesystem::path& root, RulesConfig& out_rules);
std::filesystem::path active_rules_config_path(const std::filesystem::path& root);
bool save_rules_config(const std::filesystem::path& root, const RulesConfig& rules);
AiProfilesConfig load_ai_profiles_config(const std::filesystem::path& root);
bool try_load_ai_profiles_config(const std::filesystem::path& root, AiProfilesConfig& out_cfg);
std::filesystem::path active_ai_profiles_config_path(const std::filesystem::path& root);
bool save_ai_profiles_config(const std::filesystem::path& root, const AiProfilesConfig& cfg);
double estimate_gguf_total_gb(std::string_view model_path);
SafetyAllowlist load_safety_allowlist(const std::filesystem::path& root);
std::vector<ActionSpec> load_action_specs(const std::filesystem::path& root);

} // namespace cl
