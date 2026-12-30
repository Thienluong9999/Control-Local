#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "common/config.hpp"
#include "common/types.hpp"

namespace cl {

// Shared callbacks injected into controllers to avoid circular header coupling
struct ControllerContext {
    std::filesystem::path root;
    SafetyAllowlist allowlist;

    // Returns true if canonical exe path is user_pinned
    std::function<bool(const std::string& exe_path)> is_user_pinned;
    // Returns true if exe or PID is protected (deny-list, anti-cheat, foreground, running game)
    std::function<bool(uint32_t pid, const std::string& exe_path, bool for_kill)> is_protected_process;
    // Get/Update bg_policy on profile (respecting user_pinned)
    std::function<std::string(const std::string& exe_path)> get_profile_bg_policy;
    std::function<bool(const std::string& exe_path, const std::string& bg_policy, const std::string& origin, std::string& err)> set_profile_bg_policy;
    // Enumerate candidates for pause_bg_group
    std::function<std::vector<ProcessInfo>()> list_processes;
    // Current telemetry snapshot (for thermal/AI checks)
    std::function<TelemetrySnapshot()> get_telemetry;
    // Current rules
    std::function<RulesConfig()> get_rules;
    // Current Local AI & Extensions config
    std::function<AiProfilesConfig()> get_ai_profiles;
    // Execute elevated command via Scheduled Task ControlLocalElevated
    std::function<ActionResult(const std::string& cmd, const nlohmann::json& extra)> run_elevated;
    // Returns true when ControlLocalElevated Scheduled Task is installed
    std::function<bool()> is_elevated_installed;
    // Run adaptive memory/prepare_for_ai before launching a managed GGUF model
    std::function<ActionResult(const nlohmann::json& params)> prepare_for_ai;
    // Validate a storage path against the immutable deletion deny-list
    std::function<bool(const std::string& raw_path, std::string& out_reason)> is_path_safe_to_delete;
    // Notify UI/daemon about thermal alert
    std::function<void(const std::string& msg)> notify_alert;
};

class IHwController {
public:
    virtual ~IHwController() = default;
    virtual std::string_view id() const = 0;
    virtual std::vector<ActionSpec> supported_actions() const = 0;
    virtual ActionResult execute(const ActionRequest& req) = 0;
    virtual ActionResult rollback(const std::string& rollback_token) = 0;
};

class ControllerRegistry {
public:
    void register_controller(std::unique_ptr<IHwController> ctrl) {
        if (!ctrl) return;
        std::string key(ctrl->id());
        controllers_[key] = std::move(ctrl);
    }

    IHwController* find(std::string_view id) const {
        auto it = controllers_.find(std::string(id));
        return it == controllers_.end() ? nullptr : it->second.get();
    }

    std::vector<ActionSpec> all_supported_actions() const {
        std::vector<ActionSpec> out;
        for (const auto& [k, c] : controllers_) {
            auto specs = c->supported_actions();
            out.insert(out.end(), specs.begin(), specs.end());
        }
        return out;
    }

    ActionResult dispatch(const ActionRequest& req) const {
        auto* c = find(req.controller);
        if (!c) {
            return {false, false, "", "Unknown controller: " + req.controller, ""};
        }
        return c->execute(req);
    }

    ActionResult rollback(std::string_view controller_id, const std::string& token) const {
        auto* c = find(controller_id);
        if (!c) {
            return {false, false, "", "Unknown controller for rollback: " + std::string(controller_id), ""};
        }
        return c->rollback(token);
    }

private:
    std::unordered_map<std::string, std::unique_ptr<IHwController>> controllers_;
};

// Factory functions for the 8 concrete controllers
std::unique_ptr<IHwController> make_gpu_routing_controller(std::shared_ptr<ControllerContext> ctx);
std::unique_ptr<IHwController> make_local_ai_controller(std::shared_ptr<ControllerContext> ctx);
std::unique_ptr<IHwController> make_memory_controller(std::shared_ptr<ControllerContext> ctx);
std::unique_ptr<IHwController> make_power_plan_controller(std::shared_ptr<ControllerContext> ctx);
std::unique_ptr<IHwController> make_service_controller(std::shared_ptr<ControllerContext> ctx);
std::unique_ptr<IHwController> make_background_apps_controller(std::shared_ptr<ControllerContext> ctx);
std::unique_ptr<IHwController> make_thermal_guard_controller(std::shared_ptr<ControllerContext> ctx);
std::unique_ptr<IHwController> make_storage_controller(std::shared_ptr<ControllerContext> ctx);

// Helper queries used by IPC query_extras
std::vector<GpuPrefEntry> list_gpu_preferences(const ControllerContext& ctx);
std::vector<StartupAppEntry> list_hkcu_startup_apps();
std::vector<ServiceStatus> query_allowlisted_services(const SafetyAllowlist& allowlist);
bool is_local_ai_process(uint32_t pid, std::string_view exe_or_name);
bool is_managed_ai_pid(uint32_t pid);
bool is_managed_ai_running(std::string* out_active_model = nullptr);
bool is_external_ai_running();
bool stop_managed_local_ai(std::string* out_summary = nullptr);
void register_internal_classifier_pid(uint32_t pid);
bool is_internal_classifier_pid(uint32_t pid);
void update_configured_ai_stop_names(const std::vector<std::string>& names);
bool is_local_ai_running(std::string* out_active_model = nullptr);
double get_local_ai_idle_mins();
nlohmann::json take_ai_prep_report(const std::string& tag);

} // namespace cl
