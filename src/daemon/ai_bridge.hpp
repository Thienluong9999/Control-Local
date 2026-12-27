#pragma once

#include <atomic>
#include <filesystem>
#include <string>

#include "common/types.hpp"
#include "daemon/app_profiler.hpp"
#include "daemon/safety_guard.hpp"
#include "daemon/storage_scanner.hpp"

namespace cl {

class AiBridge {
public:
    AiBridge(std::filesystem::path root, SafetyGuard* safety, AppProfiler* profiler);

    bool is_busy() const { return busy_.load(); }

    // Launches the configured compact tool-calling GGUF classifier inside a Kill-On-Close
    // Job Object, sends snapshot + ai_rules.md + tool_grammar.gbnf via WinHTTP,
    // queues validated Tier-2 proposal(s), and ALWAYS stops the server to free 100% VRAM.
    bool classify_unknown_app(const TelemetrySnapshot& snap,
                              const std::string& target_exe_path,
                              const AiProfilesConfig& ai_cfg,
                              const std::string& ai_rules_md,
                              const std::string& tool_grammar_gbnf,
                              std::string& out_message);

    // Manual on-demand storage advisor: evaluates at most 20 ambiguous/review candidates
    // (~1-2 KB JSON) with storage_grammar.gbnf inside Kill-On-Close Job Object -> 0 MiB VRAM.
    bool analyze_storage_candidates(const std::vector<StorageCandidate>& candidates,
                                    const AiProfilesConfig& ai_cfg,
                                    const std::string& storage_ai_rules_md,
                                    const std::string& storage_grammar_gbnf,
                                    std::vector<StorageAiAdvice>& out_advice,
                                    std::string& out_message,
                                    const TelemetrySnapshot* snap = nullptr);

private:
    std::filesystem::path root_;
    SafetyGuard* safety_ = nullptr;
    AppProfiler* profiler_ = nullptr;
    std::atomic<bool> busy_{false};
};

} // namespace cl
