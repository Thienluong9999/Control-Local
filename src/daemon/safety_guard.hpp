#pragma once

#include <deque>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "common/config.hpp"
#include "common/types.hpp"
#include "controllers/controller_registry.hpp"
#include "daemon/app_profiler.hpp"

namespace cl {

class SafetyGuard {
public:
    SafetyGuard(std::filesystem::path audit_path,
                SafetyAllowlist allowlist,
                std::vector<ActionSpec> action_specs,
                AppProfiler* profiler);

    void update_action_specs(std::vector<ActionSpec> specs);
    void update_allowlist(SafetyAllowlist allowlist);
    void update_timeout_sec(int timeout_sec);

    // Immutable checks
    static bool is_system_deny_listed(std::string_view exe_or_name);
    bool is_anti_cheat_listed(std::string_view exe_or_name) const;
    bool is_path_safe_to_delete(std::string_view raw_path, std::string& out_reason) const;
    bool is_protected_process(uint32_t pid,
                              const std::string& exe_path,
                              uint32_t fg_pid,
                              const std::string& fg_exe_path,
                              bool for_kill) const;

    // Tier lookup
    SafetyTier evaluate_tier(const ActionRequest& req, OperatingMode mode, uint32_t fg_pid, const std::string& fg_exe_path) const;

    // Full execution pipeline (evaluates safety, queues Tier-2 or executes via registry, logs audit)
    ActionResult submit(const ActionRequest& req,
                        const ControllerRegistry& registry,
                        OperatingMode mode,
                        uint32_t fg_pid,
                        const std::string& fg_exe_path);

    // Directly enqueue a Tier-2 proposal (e.g. from Spark-X 2.6 4B) with full SafetyGuard validation + dedup + expiry
    std::optional<PendingProposal> enqueue_proposal(const ActionRequest& req,
                                                    const std::string& reasoning_short,
                                                    const std::string& app_category,
                                                    double confidence,
                                                    OperatingMode mode = OperatingMode::Auto,
                                                    uint32_t fg_pid = 0,
                                                    const std::string& fg_exe_path = "");

    ActionResult approve_proposal(const std::string& proposal_id,
                                  const ControllerRegistry& registry,
                                  OperatingMode mode,
                                  uint32_t fg_pid,
                                  const std::string& fg_exe_path);
    bool reject_proposal(const std::string& proposal_id);
    size_t prune_expired_proposals();
    size_t prune_expired_proposals_at(int64_t now_ms);

    ActionResult rollback_action(const std::string& audit_id,
                                 const std::string& rollback_token,
                                 const ControllerRegistry& registry);

    std::vector<PendingProposal> list_pending() const;
    std::vector<AuditEntry> recent_audit(size_t max_count = 100) const;

private:
    void record_audit(const AuditEntry& entry);
    void load_recent_audit();

    std::filesystem::path audit_path_;
    AppProfiler* profiler_ = nullptr;
    mutable std::mutex audit_io_mtx_;
    mutable std::mutex mtx_;
    SafetyAllowlist allowlist_;
    std::vector<ActionSpec> specs_;
    int proposal_timeout_sec_ = 60;
    std::vector<PendingProposal> pending_;
    std::deque<AuditEntry> audit_recent_;
};

} // namespace cl
