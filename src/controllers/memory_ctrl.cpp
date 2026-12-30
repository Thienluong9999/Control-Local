#include "controllers/controller_registry.hpp"
#include "common/config.hpp"
#include "common/win_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>
#include <mutex>
#include <sstream>
#include <string>

namespace cl {

namespace {

std::mutex g_prep_report_mtx;
std::deque<std::pair<std::string, nlohmann::json>> g_prep_reports;

void store_prep_report(const std::string& tag, nlohmann::json report) {
    if (tag.empty()) return;
    std::lock_guard<std::mutex> lk(g_prep_report_mtx);
    g_prep_reports.emplace_back(tag, std::move(report));
    while (g_prep_reports.size() > 16) {
        g_prep_reports.pop_front();
    }
}

void query_live_ram_gb(double& out_total_gb, double& out_free_gb) {
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
        out_total_gb = static_cast<double>(ms.ullTotalPhys) / kGiB;
        out_free_gb = static_cast<double>(ms.ullAvailPhys) / kGiB;
    }
}

double round_2(double v) {
    return std::round(v * 100.0) / 100.0;
}

bool trim_single_pid(uint32_t pid, double* out_freed_mb = nullptr) {
    // Only minimal user-mode rights (NO VM_READ/VM_WRITE/ALL_ACCESS)
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SET_QUOTA, FALSE, pid);
    if (!h) return false;
    PROCESS_MEMORY_COUNTERS before{}, after{};
    bool had_before = GetProcessMemoryInfo(h, &before, sizeof(before)) == TRUE;
    BOOL ok = EmptyWorkingSet(h);
    if (ok && had_before && out_freed_mb) {
        if (GetProcessMemoryInfo(h, &after, sizeof(after))) {
            if (before.WorkingSetSize > after.WorkingSetSize) {
                *out_freed_mb = static_cast<double>(before.WorkingSetSize - after.WorkingSetSize) / (1024.0 * 1024.0);
            }
        }
    }
    CloseHandle(h);
    return ok == TRUE;
}

bool trim_background_apps_impl(const ControllerContext* ctx,
                               double min_mb,
                               bool respect_user_pinned,
                               int& out_trimmed,
                               double& out_freed_mb) {
    out_trimmed = 0;
    out_freed_mb = 0.0;
    DWORD self_pid = GetCurrentProcessId();

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return false;
    }
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            uint32_t pid = pe.th32ProcessID;
            if (pid <= 4 || pid == self_pid) continue;
            std::string exe;
            win::query_process_image_path(pid, exe);
            if (is_local_ai_process(pid, exe)) continue;
            if (ctx && ctx->is_protected_process && ctx->is_protected_process(pid, exe, false)) continue;
            if (respect_user_pinned && ctx && ctx->is_user_pinned && !exe.empty() && ctx->is_user_pinned(exe)) continue;

            HANDLE hq = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (!hq) continue;
            PROCESS_MEMORY_COUNTERS pmc{};
            double ws_mb = 0.0;
            if (GetProcessMemoryInfo(hq, &pmc, sizeof(pmc))) {
                ws_mb = static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
            }
            CloseHandle(hq);
            if (ws_mb < min_mb) continue;

            double freed = 0.0;
            if (trim_single_pid(pid, &freed)) {
                ++out_trimmed;
                out_freed_mb += freed;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return true;
}

class MemoryController final : public IHwController {
public:
    explicit MemoryController(std::shared_ptr<ControllerContext> ctx) : ctx_(std::move(ctx)) {}

    std::string_view id() const override { return "memory"; }

    std::vector<ActionSpec> supported_actions() const override {
        return {
            {"memory", "trim_process", SafetyTier::Tier0Auto, "Trim working set of a non-protected process"},
            {"memory", "trim_background_apps", SafetyTier::Tier0Auto, "Trim working sets of eligible background processes"},
            {"memory", "prepare_for_ai", SafetyTier::Tier0Auto, "Adaptively prepare RAM headroom for a Local AI workload"},
            {"memory", "purge_standby", SafetyTier::Tier1AutoNotify, "Purge Windows standby list via ControlLocal.exe --elevated"},
        };
    }

    ActionResult execute(const ActionRequest& req) override {
        if (req.action == "trim_process") {
            uint32_t pid = json_param(req.params, "pid", 0u);
            if (pid == 0 && !req.target.empty()) {
                win::parse_strict_pid(req.target, pid);
            }
            if (pid == 0) return {false, false, "", "Invalid PID for trim_process", ""};
            std::string exe;
            win::query_process_image_path(pid, exe);
            if (ctx_ && ctx_->is_protected_process && ctx_->is_protected_process(pid, exe, false)) {
                return {false, false, "", "Blocked: protected/foreground/game/anti-cheat process", ""};
            }
            double freed = 0.0;
            bool ok = trim_single_pid(pid, &freed);
            std::ostringstream oss;
            oss.precision(1);
            oss << std::fixed << (ok ? ("Trimmed PID " + std::to_string(pid) + ", freed ~" + std::to_string(static_cast<int>(freed)) + " MB") : "Failed to trim PID " + std::to_string(pid));
            return {ok, false, "", oss.str(), ""};
        }

        if (req.action == "trim_background_apps") {
            double min_mb = json_param(req.params, "min_mb", ctx_ && ctx_->get_rules ? ctx_->get_rules().bg_trim_min_mb : 40.0);
            int trimmed = 0;
            double total_freed = 0.0;
            if (!trim_background_apps_impl(ctx_.get(), min_mb, req.origin != "user", trimmed, total_freed)) {
                return {false, false, "", "CreateToolhelp32Snapshot failed", ""};
            }
            return {true, false, "",
                    "Trimmed " + std::to_string(trimmed) + " background processes (~" +
                    std::to_string(static_cast<int>(total_freed)) + " MB freed)",
                    ""};
        }

        if (req.action == "prepare_for_ai") {
            const RulesConfig rules = (ctx_ && ctx_->get_rules) ? ctx_->get_rules() : RulesConfig{};
            const TelemetrySnapshot snap = (ctx_ && ctx_->get_telemetry) ? ctx_->get_telemetry() : TelemetrySnapshot{};
            const double min_mb = std::clamp(json_param(req.params, "min_mb", rules.bg_trim_min_mb), 10.0, 2048.0);
            const double required_ram_gb = std::max(0.0, json_param(req.params, "required_ram_gb", 0.0));
            const std::string model_path = json_param(req.params, "model_path", "");
            const bool allow_standby = json_param(req.params, "allow_purge_standby", true);
            const bool trim_pinned = json_param(req.params, "trim_pinned", false);
            const std::string report_tag = json_param(req.params, "_report_tag", "");

            double ram_total_gb = snap.ram_total_gb;
            double ram_free_before_gb = snap.ram_free_gb;
            query_live_ram_gb(ram_total_gb, ram_free_before_gb);
            const double vram_free_mb = snap.nvml_available ? snap.rtx_vram_free_mb : 0.0;
            const bool elevated_ok = (ctx_ && ctx_->is_elevated_installed) ? ctx_->is_elevated_installed() : false;
            const double model_file_gb = model_path.empty() ? 0.0 : estimate_gguf_total_gb(model_path);

            const AiPrepPlan plan = compute_ai_prep_plan(
                ram_total_gb,
                ram_free_before_gb,
                vram_free_mb,
                rules.wake_ai_min_ram_free_gb,
                required_ram_gb,
                model_file_gb,
                elevated_ok,
                allow_standby);

            std::string action_taken = "skip";
            int trimmed = 0;
            double freed_mb = 0.0;
            bool standby_purged = false;
            double ram_free_after_gb = ram_free_before_gb;

            if (plan.level >= 1) {
                if (!trim_background_apps_impl(ctx_.get(), min_mb, !trim_pinned, trimmed, freed_mb)) {
                    return {false, false, "", "AI prep failed: CreateToolhelp32Snapshot failed", ""};
                }
                action_taken = "trim";
                Sleep(50);
                double ignored_total = ram_total_gb;
                query_live_ram_gb(ignored_total, ram_free_after_gb);

                if (ram_free_after_gb < plan.target_free_gb && elevated_ok && allow_standby && ctx_ && ctx_->run_elevated) {
                    ActionResult pr = ctx_->run_elevated("purge-standby", nlohmann::json::object());
                    if (pr.ok) {
                        standby_purged = true;
                        action_taken = "deep";
                        query_live_ram_gb(ignored_total, ram_free_after_gb);
                    }
                }
            }

            char msg_buf[256]{};
            if (action_taken == "skip") {
                std::snprintf(msg_buf, sizeof(msg_buf),
                              "AI prep [skip]: RAM free %.2f GB >= target %.2f GB (%s)",
                              ram_free_before_gb, plan.target_free_gb, plan.source.c_str());
            } else {
                std::snprintf(msg_buf, sizeof(msg_buf),
                              "AI prep [%s]: RAM free %.2f -> %.2f GB (target %.2f GB, %d procs, ~%.0f MB%s)",
                              action_taken.c_str(), ram_free_before_gb, ram_free_after_gb,
                              plan.target_free_gb, trimmed, freed_mb,
                              standby_purged ? ", +standby" : "");
            }

            nlohmann::json report = {
                {"ok", true},
                {"action", action_taken},
                {"source", plan.source},
                {"target_free_gb", round_2(plan.target_free_gb)},
                {"estimated_model_ram_gb", round_2(plan.estimated_model_ram_gb)},
                {"model_file_gb", round_2(model_file_gb)},
                {"ram_total_gb", round_2(ram_total_gb)},
                {"ram_free_before_gb", round_2(ram_free_before_gb)},
                {"ram_free_after_gb", round_2(ram_free_after_gb)},
                {"trimmed_count", trimmed},
                {"freed_mb", std::round(freed_mb)},
                {"standby_purged", standby_purged},
                {"message", std::string(msg_buf)}
            };
            store_prep_report(report_tag, std::move(report));
            return {true, false, "", std::string(msg_buf), ""};
        }

        if (req.action == "purge_standby") {
            if (!ctx_ || !ctx_->run_elevated) {
                return {false, false, "", "Elevated helper runner not configured", ""};
            }
            return ctx_->run_elevated("purge-standby", nlohmann::json::object());
        }

        return {false, false, "", "Unknown memory action: " + req.action, ""};
    }

    ActionResult rollback(const std::string&) override {
        return {true, false, "", "Working set trim is automatically reclaimed on demand by Windows", ""};
    }

private:
    std::shared_ptr<ControllerContext> ctx_;
};

} // namespace

nlohmann::json take_ai_prep_report(const std::string& tag) {
    if (tag.empty()) return nlohmann::json::object();
    std::lock_guard<std::mutex> lk(g_prep_report_mtx);
    for (auto it = g_prep_reports.begin(); it != g_prep_reports.end(); ++it) {
        if (it->first == tag) {
            nlohmann::json out = std::move(it->second);
            g_prep_reports.erase(it);
            return out;
        }
    }
    return nlohmann::json::object();
}

std::unique_ptr<IHwController> make_memory_controller(std::shared_ptr<ControllerContext> ctx) {
    return std::make_unique<MemoryController>(std::move(ctx));
}

} // namespace cl
