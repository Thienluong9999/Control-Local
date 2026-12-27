#include "controllers/controller_registry.hpp"
#include "common/win_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <sstream>
#include <string>

namespace cl {

namespace {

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

class MemoryController final : public IHwController {
public:
    explicit MemoryController(std::shared_ptr<ControllerContext> ctx) : ctx_(std::move(ctx)) {}

    std::string_view id() const override { return "memory"; }

    std::vector<ActionSpec> supported_actions() const override {
        return {
            {"memory", "trim_process", SafetyTier::Tier0Auto, "Trim working set of a non-protected process"},
            {"memory", "trim_background_apps", SafetyTier::Tier0Auto, "Trim working sets of eligible background processes"},
            {"memory", "purge_standby", SafetyTier::Tier1AutoNotify, "Purge Windows standby list via ControlLocal.exe --elevated"},
        };
    }

    ActionResult execute(const ActionRequest& req) override {
        if (req.action == "trim_process") {
            uint32_t pid = json_param(req.params, "pid", 0u);
            if (pid == 0 && !req.target.empty()) {
                try { pid = static_cast<uint32_t>(std::stoul(req.target)); } catch (...) {}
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
            DWORD self_pid = GetCurrentProcessId();

            HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
            if (snap == INVALID_HANDLE_VALUE) {
                return {false, false, "", "CreateToolhelp32Snapshot failed", ""};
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
                    if (ctx_ && ctx_->is_protected_process && ctx_->is_protected_process(pid, exe, false)) continue;
                    if (req.origin != "user" && ctx_ && ctx_->is_user_pinned && !exe.empty() && ctx_->is_user_pinned(exe)) continue;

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
                        ++trimmed;
                        total_freed += freed;
                    }
                } while (Process32NextW(snap, &pe));
            }
            CloseHandle(snap);

            return {true, false, "",
                    "Trimmed " + std::to_string(trimmed) + " background processes (~" +
                    std::to_string(static_cast<int>(total_freed)) + " MB freed)",
                    ""};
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

std::unique_ptr<IHwController> make_memory_controller(std::shared_ptr<ControllerContext> ctx) {
    return std::make_unique<MemoryController>(std::move(ctx));
}

} // namespace cl
