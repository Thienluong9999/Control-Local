#include "controllers/controller_registry.hpp"
#include "common/win_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <string>
#include <vector>

namespace cl {

namespace {

constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kStartupApprovedKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";

bool set_eco_qos_impl(uint32_t pid, bool enable) {
    HANDLE h = OpenProcess(PROCESS_SET_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    state.StateMask = enable ? PROCESS_POWER_THROTTLING_EXECUTION_SPEED : 0;
    BOOL ok1 = SetProcessInformation(h, ProcessPowerThrottling, &state, sizeof(state));
    BOOL ok2 = SetPriorityClass(h, enable ? BELOW_NORMAL_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS);
    CloseHandle(h);
    return ok1 == TRUE || ok2 == TRUE;
}

struct EnumCloseData {
    uint32_t target_pid = 0;
    bool sent = false;
};

BOOL CALLBACK post_close_enum(HWND hwnd, LPARAM lparam) {
    auto* data = reinterpret_cast<EnumCloseData*>(lparam);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == data->target_pid) {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
        data->sent = true;
    }
    return TRUE;
}

bool set_startup_approved(const std::string& name, bool enable) {
    HKEY hkey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kStartupApprovedKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hkey, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    std::array<BYTE, 12> bytes{};
    // Windows StartupApproved convention: 0x02 = enabled, 0x03 = disabled
    bytes[0] = enable ? 0x02 : 0x03;
    LONG st = RegSetValueExW(hkey, win::utf8_to_wide(name).c_str(), 0, REG_BINARY, bytes.data(), static_cast<DWORD>(bytes.size()));
    RegCloseKey(hkey);
    return st == ERROR_SUCCESS;
}

bool get_startup_approved(const std::string& name, bool default_enabled = true) {
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kStartupApprovedKey, 0, KEY_READ, &hkey) != ERROR_SUCCESS) {
        return default_enabled;
    }
    BYTE buf[64]{};
    DWORD sz = sizeof(buf);
    DWORD type = 0;
    LONG st = RegQueryValueExW(hkey, win::utf8_to_wide(name).c_str(), nullptr, &type, buf, &sz);
    RegCloseKey(hkey);
    if (st != ERROR_SUCCESS || type != REG_BINARY || sz < 1) return default_enabled;
    return (buf[0] & 0x01) == 0;
}

class BackgroundAppsController final : public IHwController {
public:
    explicit BackgroundAppsController(std::shared_ptr<ControllerContext> ctx) : ctx_(std::move(ctx)) {}

    std::string_view id() const override { return "bg_apps"; }

    std::vector<ActionSpec> supported_actions() const override {
        return {
            {"bg_apps", "set_eco_qos", SafetyTier::Tier0Auto, "Enable/disable Efficiency Mode (EcoQoS) for a background PID"},
            {"bg_apps", "pause_bg_group", SafetyTier::Tier1AutoNotify, "Gracefully close pause_on_heavy background apps and persist list"},
            {"bg_apps", "restore_bg_group", SafetyTier::Tier1AutoNotify, "Relaunch paused background apps from data/paused_apps.json"},
            {"bg_apps", "set_bg_policy", SafetyTier::Tier2RequireApproval, "Set bg_policy (keep_alive|eco_trim|pause_on_heavy) for an app"},
            {"bg_apps", "list_startup_apps", SafetyTier::Tier0Auto, "List HKCU startup apps"},
            {"bg_apps", "toggle_startup_app", SafetyTier::Tier2RequireApproval, "Enable/disable HKCU startup app"},
            {"bg_apps", "kill_process", SafetyTier::Tier2RequireApproval, "Gracefully close (then terminate) a non-protected user process"},
        };
    }

    ActionResult execute(const ActionRequest& req) override {
        if (req.action == "set_eco_qos") {
            uint32_t pid = json_param(req.params, "pid", 0u);
            if (pid == 0 && !req.target.empty()) {
                win::parse_strict_pid(req.target, pid);
            }
            bool enabled = json_param(req.params, "enabled", true);
            if (pid == 0) return {false, false, "", "Invalid PID for set_eco_qos", ""};
            if (is_internal_classifier_pid(pid)) {
                return {false, false, "", "Blocked: internal classifier process", ""};
            }
            std::string exe;
            win::query_process_image_path(pid, exe);
            if (is_local_ai_process(pid, exe)) {
                return {false, false, "", "Blocked: Local AI process", ""};
            }
            if (req.origin != "user" && ctx_ && ctx_->is_user_pinned && !exe.empty() && ctx_->is_user_pinned(exe)) {
                return {false, false, "", "Blocked: user-pinned application", ""};
            }
            if (ctx_ && ctx_->is_protected_process && ctx_->is_protected_process(pid, exe, false)) {
                return {false, false, "", "Blocked: protected/foreground/game/anti-cheat process", ""};
            }
            bool ok = set_eco_qos_impl(pid, enabled);
            nlohmann::json rb = {{"controller", "bg_apps"}, {"action", "set_eco_qos"}, {"pid", pid}, {"prev_enabled", !enabled}};
            return {ok, false, "",
                    ok ? ((enabled ? "Enabled" : "Disabled") + std::string(" EcoQoS for PID ") + std::to_string(pid))
                       : ("Failed to set EcoQoS for PID " + std::to_string(pid)),
                    ok ? rb.dump() : ""};
        }

        if (req.action == "pause_bg_group") {
            if (!ctx_ || !ctx_->list_processes) {
                return {false, false, "", "Process list callback unavailable", ""};
            }
            auto procs = ctx_->list_processes();
            auto paused_path = ctx_->root / "data" / "paused_apps.json";
            nlohmann::json saved = nlohmann::json::array();
            if (auto existing = win::read_json_file(paused_path); existing && existing->is_array()) {
                saved = *existing;
            }
            int closed_count = 0;
            for (const auto& p : procs) {
                if (p.bg_policy != "pause_on_heavy") continue;
                if (p.exe_path.empty() || p.user_pinned) continue;
                if (is_internal_classifier_pid(p.pid)) continue;
                if (is_local_ai_process(p.pid, p.exe_path)) continue;
                if (ctx_->is_protected_process && ctx_->is_protected_process(p.pid, p.exe_path, true)) continue;

                uint64_t expected_ct = 0;
                if (!win::query_process_creation_time(p.pid, expected_ct)) continue;
                std::string live_exe;
                if (!win::query_process_image_path(p.pid, live_exe) ||
                    win::canonical_path(live_exe) != win::canonical_path(p.exe_path)) {
                    continue;
                }
                if (!win::is_same_process_instance(p.pid, expected_ct)) continue;

                EnumCloseData data{p.pid, false};
                EnumWindows(post_close_enum, reinterpret_cast<LPARAM>(&data));
                if (data.sent) {
                    std::string canon = win::canonical_path(p.exe_path);
                    bool dup = false;
                    for (const auto& s : saved) {
                        if (win::canonical_path(json_param(s, "exe_path", "")) == canon) { dup = true; break; }
                    }
                    if (!dup) {
                        saved.push_back({{"exe_path", p.exe_path}, {"name", p.name}, {"paused_ms", win::now_epoch_ms()}});
                    }
                    ++closed_count;
                }
            }
            win::write_json_file_atomic(paused_path, saved);
            return {true, false, "", "Sent graceful close to " + std::to_string(closed_count) + " background app(s)",
                    nlohmann::json{{"controller", "bg_apps"}, {"action", "restore_bg_group"}}.dump()};
        }

        if (req.action == "restore_bg_group") {
            if (!ctx_) return {false, false, "", "Missing context", ""};
            auto paused_path = ctx_->root / "data" / "paused_apps.json";
            auto saved_opt = win::read_json_file(paused_path);
            if (!saved_opt || !saved_opt->is_array() || saved_opt->empty()) {
                return {true, false, "", "No paused background apps to restore", ""};
            }
            int launched = 0;
            for (const auto& item : *saved_opt) {
                std::string exe = json_param(item, "exe_path", "");
                if (exe.empty()) continue;
                std::string bname = win::basename_lower(exe);
                if (!win::find_pids_by_name(bname).empty()) continue;
                std::wstring wexe = win::utf8_to_wide(exe);
                std::wstring cmd = L"\"" + wexe + L"\"";
                STARTUPINFOW si{};
                si.cb = sizeof(si);
                PROCESS_INFORMATION pi{};
                if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
                    CloseHandle(pi.hThread);
                    CloseHandle(pi.hProcess);
                    ++launched;
                }
            }
            win::write_json_file_atomic(paused_path, nlohmann::json::array());
            return {true, false, "", "Restored " + std::to_string(launched) + " background app(s)", ""};
        }

        if (req.action == "set_bg_policy") {
            std::string exe = req.target;
            std::string policy = json_param(req.params, "bg_policy", "keep_alive");
            if (exe.empty()) return {false, false, "", "Missing exe_path", ""};
            if (policy != "keep_alive" && policy != "eco_trim" && policy != "pause_on_heavy") {
                return {false, false, "", "Invalid bg_policy: " + policy, ""};
            }
            if (!ctx_ || !ctx_->set_profile_bg_policy) {
                return {false, false, "", "Profile policy callback unavailable", ""};
            }
            std::string prev_policy = ctx_->get_profile_bg_policy ? ctx_->get_profile_bg_policy(exe) : "keep_alive";
            std::string err;
            if (!ctx_->set_profile_bg_policy(exe, policy, req.origin, err)) {
                return {false, false, "", err.empty() ? "Blocked: cannot update bg_policy" : err, ""};
            }
            nlohmann::json rb = {
                {"controller", "bg_apps"},
                {"action", "set_bg_policy"},
                {"exe_path", exe},
                {"prev_policy", prev_policy}
            };
            return {true, false, "", "Updated bg_policy for " + win::basename_lower(exe) + " -> " + policy, rb.dump()};
        }

        if (req.action == "kill_process") {
            uint32_t pid = json_param(req.params, "pid", 0u);
            if (pid == 0 && !req.target.empty()) {
                win::parse_strict_pid(req.target, pid);
            }
            if (pid <= 4 || pid == GetCurrentProcessId()) {
                return {false, false, "", "Blocked: invalid or self PID", ""};
            }
            if (is_internal_classifier_pid(pid)) {
                return {false, false, "", "Blocked: internal classifier process", ""};
            }
            std::string exe;
            win::query_process_image_path(pid, exe);
            std::string check_name = !exe.empty() ? exe : req.target;
            if (!check_name.empty()) {
                std::string b = win::basename_lower(check_name);
                if (b == "system" || b == "idle" || b == "registry" || b == "smss.exe" || b == "csrss.exe" ||
                    b == "wininit.exe" || b == "services.exe" || b == "lsass.exe" || b == "svchost.exe" ||
                    b == "dwm.exe" || b == "explorer.exe" || b == "audiodg.exe" || b == "controllocal.exe" ||
                    b == "cl_daemon.exe" || b == "cl_elevated.exe" || b == "vgc.exe" || b == "vgtray.exe" || b == "easyanticheat.exe" ||
                    b == "easyanticheat_eos.exe" || b == "beservice.exe" || b == "sguard64.exe" ||
                    b == "sguardsvc64.exe" || b.rfind("ace-guard", 0) == 0) {
                    return {false, false, "", "Blocked: system or anti-cheat protected process", ""};
                }
            }
            if (req.origin != "user") {
                if (is_local_ai_process(pid, check_name)) {
                    return {false, false, "", "Blocked: Local AI process", ""};
                }
                if (ctx_ && ctx_->is_user_pinned && !exe.empty() && ctx_->is_user_pinned(exe)) {
                    return {false, false, "", "Blocked: user-pinned application", ""};
                }
            }
            if (ctx_ && ctx_->is_protected_process && ctx_->is_protected_process(pid, exe, true)) {
                return {false, false, "", "Blocked: protected/foreground/game/anti-cheat process", ""};
            }
            uint64_t expected_ct = 0;
            if (!win::query_process_creation_time(pid, expected_ct) || !win::is_same_process_instance(pid, expected_ct)) {
                return {false, false, "", "Process not running: PID " + std::to_string(pid), ""};
            }
            // Graceful WM_CLOSE first, wait up to 1s, then PROCESS_TERMINATE fallback
            EnumCloseData data{pid, false};
            EnumWindows(post_close_enum, reinterpret_cast<LPARAM>(&data));
            if (data.sent) {
                for (int i = 0; i < 10 && win::is_same_process_instance(pid, expected_ct); ++i) Sleep(100);
            }
            if (!win::is_same_process_instance(pid, expected_ct)) {
                return {true, false, "", "Gracefully closed PID " + std::to_string(pid), ""};
            }
            bool ok = win::terminate_process_fast(pid, 1);
            return {ok, false, "",
                    ok ? ("Terminated PID " + std::to_string(pid) + " after graceful close timeout")
                       : ("Failed to terminate PID " + std::to_string(pid)),
                    ""};
        }

        if (req.action == "list_startup_apps") {
            auto list = list_hkcu_startup_apps();
            return {true, false, "", nlohmann::json(list).dump(), ""};
        }

        if (req.action == "toggle_startup_app") {
            std::string name = req.target.empty() ? json_param(req.params, "name", "") : req.target;
            bool enabled = json_param(req.params, "enabled", true);
            if (name.empty()) return {false, false, "", "Missing startup app name", ""};
            bool prev = get_startup_approved(name, true);
            if (!set_startup_approved(name, enabled)) {
                return {false, false, "", "Failed to update StartupApproved for " + name, ""};
            }
            nlohmann::json rb = {{"controller", "bg_apps"}, {"action", "toggle_startup_app"}, {"name", name}, {"prev_enabled", prev}};
            return {true, false, "", (enabled ? "Enabled" : "Disabled") + std::string(" startup app: ") + name, rb.dump()};
        }

        return {false, false, "", "Unknown bg_apps action: " + req.action, ""};
    }

    ActionResult rollback(const std::string& rollback_token) override {
        try {
            auto j = nlohmann::json::parse(rollback_token);
            std::string act = json_param(j, "action", "");
            if (act == "set_eco_qos") {
                uint32_t pid = json_param(j, "pid", 0u);
                bool prev = json_param(j, "prev_enabled", false);
                bool ok = pid != 0 && set_eco_qos_impl(pid, prev);
                return {ok, false, "", ok ? "Restored EcoQoS state" : "Failed to restore EcoQoS state", ""};
            }
            if (act == "restore_bg_group") {
                ActionRequest r;
                r.controller = "bg_apps";
                r.action = "restore_bg_group";
                r.origin = "user";
                return execute(r);
            }
            if (act == "set_bg_policy") {
                std::string exe = json_param(j, "exe_path", "");
                std::string prev = json_param(j, "prev_policy", "keep_alive");
                std::string err;
                bool ok = !exe.empty() && ctx_ && ctx_->set_profile_bg_policy &&
                          ctx_->set_profile_bg_policy(exe, prev, "user", err);
                return {ok, false, "", ok ? ("Restored bg_policy for " + win::basename_lower(exe) + " -> " + prev) : (err.empty() ? "Failed to restore bg_policy" : err), ""};
            }
            if (act == "toggle_startup_app") {
                std::string name = json_param(j, "name", "");
                bool prev = json_param(j, "prev_enabled", true);
                bool ok = !name.empty() && set_startup_approved(name, prev);
                return {ok, false, "", ok ? ("Restored startup state for " + name) : "Failed to restore startup state", ""};
            }
        } catch (...) {}
        return {false, false, "", "Malformed bg_apps rollback token", ""};
    }

private:
    std::shared_ptr<ControllerContext> ctx_;
};

} // namespace

std::vector<StartupAppEntry> list_hkcu_startup_apps() {
    std::vector<StartupAppEntry> out;
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_READ, &hkey) != ERROR_SUCCESS) {
        return out;
    }
    DWORD idx = 0;
    wchar_t name_buf[512]{};
    BYTE data_buf[2048]{};
    while (true) {
        DWORD name_len = static_cast<DWORD>(std::size(name_buf));
        DWORD data_len = sizeof(data_buf);
        DWORD type = 0;
        if (RegEnumValueW(hkey, idx++, name_buf, &name_len, nullptr, &type, data_buf, &data_len) != ERROR_SUCCESS) {
            break;
        }
        if (type != REG_SZ && type != REG_EXPAND_SZ) continue;
        std::string name = win::wide_to_utf8(std::wstring_view(name_buf, name_len));
        std::wstring cmd_w(reinterpret_cast<const wchar_t*>(data_buf), data_len / sizeof(wchar_t));
        while (!cmd_w.empty() && cmd_w.back() == L'\0') cmd_w.pop_back();
        std::string cmd = win::wide_to_utf8(cmd_w);
        StartupAppEntry entry;
        entry.name = name;
        entry.command = cmd;
        entry.exe_path = win::parse_exe_from_command(cmd);
        entry.enabled = get_startup_approved(name, true);
        out.push_back(std::move(entry));
    }
    RegCloseKey(hkey);
    std::sort(out.begin(), out.end(), [](const StartupAppEntry& a, const StartupAppEntry& b) {
        return win::to_lower_ascii(a.name) < win::to_lower_ascii(b.name);
    });
    return out;
}

std::unique_ptr<IHwController> make_background_apps_controller(std::shared_ptr<ControllerContext> ctx) {
    return std::make_unique<BackgroundAppsController>(std::move(ctx));
}

} // namespace cl
