#include "daemon/safety_guard.hpp"
#include "controllers/controller_registry.hpp"
#include "common/win_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <unordered_set>

namespace cl {

namespace {

// Hard-coded immutable deny-list (cannot be overridden by config or AI)
constexpr const char* kSystemDenyList[] = {
    "system", "idle", "registry",
    "smss.exe", "csrss.exe", "wininit.exe", "services.exe",
    "lsass.exe", "svchost.exe", "dwm.exe", "explorer.exe",
    "audiodg.exe", "controllocal.exe", "cl_daemon.exe", "cl_elevated.exe"
};

constexpr const char* kHardAntiCheatExact[] = {
    "vgc.exe", "vgtray.exe", "easyanticheat.exe", "easyanticheat_eos.exe",
    "beservice.exe", "sguard64.exe", "sguardsvc64.exe"
};

constexpr const char* kHardAntiCheatPrefixes[] = {
    "ace-guard"
};

std::string trim_trailing_slash(std::string s) {
    while (s.size() > 3 && s.back() == '\\') s.pop_back();
    return s;
}

std::string get_env_canonical(const wchar_t* name, std::string_view fallback = "") {
    DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed > 1) {
        std::wstring buf(needed, L'\0');
        DWORD got = GetEnvironmentVariableW(name, buf.data(), needed);
        if (got > 0) {
            buf.resize(got);
            std::string c = win::canonical_path(win::wide_to_utf8(buf));
            return trim_trailing_slash(std::move(c));
        }
    }
    if (!fallback.empty()) {
        return trim_trailing_slash(win::canonical_path(fallback));
    }
    return {};
}

bool ends_with_sv(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() &&
           text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool starts_with_sv(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() &&
           text.compare(0, prefix.size(), prefix) == 0;
}

std::string_view basename_view(std::string_view canon_path) {
    size_t pos = canon_path.find_last_of('\\');
    return (pos == std::string_view::npos) ? canon_path : canon_path.substr(pos + 1);
}

bool is_running_executable(std::string_view target_canon) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool matched = false;

    if (Process32FirstW(snap, &pe)) {
        wchar_t img_buf[MAX_PATH * 4]{};
        do {
            if (pe.th32ProcessID == 0 || pe.th32ProcessID == 4) continue;
            // Read-only query flag (Anti-Cheat safe).
            HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
            if (!proc) continue;
            DWORD len = static_cast<DWORD>(std::size(img_buf));
            if (QueryFullProcessImageNameW(proc, 0, img_buf, &len) && len > 0) {
                std::string proc_canon = win::canonical_path(
                    win::wide_to_utf8(std::wstring_view(img_buf, len)));
                if (proc_canon == target_canon) {
                    matched = true;
                }
            }
            CloseHandle(proc);
            if (matched) break;
        } while (Process32NextW(snap, &pe));
    }

    CloseHandle(snap);
    return matched;
}

} // namespace

SafetyGuard::SafetyGuard(std::filesystem::path audit_path,
                         SafetyAllowlist allowlist,
                         std::vector<ActionSpec> action_specs,
                         AppProfiler* profiler)
    : audit_path_(std::move(audit_path)),
      profiler_(profiler),
      allowlist_(std::move(allowlist)),
      specs_(std::move(action_specs)) {
    load_recent_audit();
}

void SafetyGuard::update_action_specs(std::vector<ActionSpec> specs) {
    std::lock_guard<std::mutex> lk(mtx_);
    specs_ = std::move(specs);
}

void SafetyGuard::update_allowlist(SafetyAllowlist allowlist) {
    std::lock_guard<std::mutex> lk(mtx_);
    allowlist_ = std::move(allowlist);
}

void SafetyGuard::update_timeout_sec(int timeout_sec) {
    std::lock_guard<std::mutex> lk(mtx_);
    proposal_timeout_sec_ = std::max(10, timeout_sec);
}

bool SafetyGuard::is_system_deny_listed(std::string_view exe_or_name) {
    std::string base = win::basename_lower(exe_or_name);
    for (const char* d : kSystemDenyList) {
        if (base == d) return true;
    }
    return false;
}

bool SafetyGuard::is_anti_cheat_listed(std::string_view exe_or_name) const {
    std::string base = win::basename_lower(exe_or_name);
    for (const char* ac : kHardAntiCheatExact) {
        if (base == ac) return true;
    }
    for (const char* pre : kHardAntiCheatPrefixes) {
        if (base.rfind(pre, 0) == 0) return true;
    }
    std::lock_guard<std::mutex> lk(mtx_);
    for (const auto& ac : allowlist_.anti_cheat_exact) {
        if (base == win::to_lower_ascii(ac)) return true;
    }
    for (const auto& pre : allowlist_.anti_cheat_prefixes) {
        std::string p = win::to_lower_ascii(pre);
        if (!p.empty() && base.rfind(p, 0) == 0) return true;
    }
    return false;
}

bool SafetyGuard::is_path_safe_to_delete(std::string_view raw_path, std::string& out_reason) const {
    out_reason.clear();
    if (raw_path.empty()) {
        out_reason = "Path is empty";
        return false;
    }

    std::string raw_str(raw_path);
    if (raw_str.size() >= 2 &&
        ((raw_str[0] == '\\' && raw_str[1] == '\\') || (raw_str[0] == '/' && raw_str[1] == '/'))) {
        out_reason = "UNC and device paths are blocked";
        return false;
    }

    bool is_abs_drive_path = (raw_str.size() >= 3 &&
                              std::isalpha(static_cast<unsigned char>(raw_str[0])) &&
                              raw_str[1] == ':' &&
                              (raw_str[2] == '\\' || raw_str[2] == '/'));
    if (!is_abs_drive_path) {
        out_reason = "Relative paths are blocked";
        return false;
    }

    if (raw_str.find("..") != std::string::npos) {
        std::string norm_raw = raw_str;
        std::replace(norm_raw.begin(), norm_raw.end(), '/', '\\');
        if (norm_raw == ".." ||
            norm_raw.rfind("..\\", 0) == 0 ||
            norm_raw.find("\\..\\") != std::string::npos ||
            (norm_raw.size() >= 3 && norm_raw.substr(norm_raw.size() - 3) == "\\..")) {
            out_reason = "Path traversal ('..') is blocked";
            return false;
        }
    }

    std::wstring raw_w = win::utf8_to_wide(raw_str);
    if (raw_w.empty()) {
        out_reason = "Invalid UTF-8 path";
        return false;
    }

    DWORD needed = GetFullPathNameW(raw_w.c_str(), 0, nullptr, nullptr);
    if (needed == 0 || needed > 32768) {
        out_reason = "GetFullPathNameW failed";
        return false;
    }
    std::wstring full_w(needed, L'\0');
    DWORD got = GetFullPathNameW(raw_w.c_str(), needed, full_w.data(), nullptr);
    if (got == 0) {
        out_reason = "GetFullPathNameW failed";
        return false;
    }
    full_w.resize(got);

    if (full_w.size() <= 3 && full_w.size() >= 2 && full_w[1] == L':') {
        out_reason = "Drive roots cannot be deleted";
        return false;
    }

    DWORD attr = GetFileAttributesW(full_w.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
        out_reason = "Symlinks/junctions (reparse points) are blocked";
        return false;
    }

    std::string canon = trim_trailing_slash(win::canonical_path(win::wide_to_utf8(full_w)));
    if (canon.size() <= 3 && canon.size() >= 2 && canon[1] == ':') {
        out_reason = "Drive roots cannot be deleted";
        return false;
    }

    auto under_prefix = [&](std::string_view prefix) {
        if (prefix.empty()) return false;
        if (canon == prefix) return true;
        return canon.size() > prefix.size() &&
               canon.compare(0, prefix.size(), prefix) == 0 &&
               canon[prefix.size()] == '\\';
    };

    auto has_segment = [&](std::string_view seg) {
        std::string needle = "\\" + std::string(seg) + "\\";
        if (canon.find(needle) != std::string::npos) return true;
        std::string tail = "\\" + std::string(seg);
        return ends_with_sv(canon, tail);
    };

    std::string win_dir = get_env_canonical(L"WINDIR", "C:\\Windows");
    if (under_prefix(win_dir)) {
        std::string win_temp = win_dir + "\\temp";
        bool inside_win_temp = (canon.size() > win_temp.size() + 1 &&
                                canon.compare(0, win_temp.size() + 1, win_temp + "\\") == 0);
        if (!inside_win_temp) {
            out_reason = "Windows system directory is protected";
            return false;
        }
    }

    std::string sys_drive = get_env_canonical(L"SystemDrive", "C:");
    while (!sys_drive.empty() && sys_drive.back() == '\\') sys_drive.pop_back();
    static constexpr const char* kSystemRootSuffixes[] = {
        "\\program files",
        "\\program files (x86)",
        "\\programdata",
        "\\recovery",
        "\\boot",
        "\\msocache",
        "\\perflogs"
    };
    for (const char* suffix : kSystemRootSuffixes) {
        std::string protected_root = sys_drive + suffix;
        if (under_prefix(protected_root)) {
            out_reason = "Protected system path: " + protected_root;
            return false;
        }
    }

    std::string user_profile = get_env_canonical(L"USERPROFILE");
    std::string local_appdata = get_env_canonical(L"LOCALAPPDATA");
    std::string roaming_appdata = get_env_canonical(L"APPDATA");

    // Block exact top-level personal roots while keeping individual files inside deletable.
    if (!user_profile.empty()) {
        static constexpr const char* kPersonalRoots[] = {
            "",
            "\\desktop",
            "\\documents",
            "\\downloads",
            "\\pictures",
            "\\videos",
            "\\music",
            "\\appdata",
            "\\appdata\\local",
            "\\appdata\\roaming",
            "\\onedrive"
        };
        for (const char* rel : kPersonalRoots) {
            std::string root_path = user_profile + rel;
            if (canon == root_path) {
                out_reason = "Top-level personal root directory cannot be deleted";
                return false;
            }
        }
    }
    if ((!local_appdata.empty() && canon == local_appdata) ||
        (!roaming_appdata.empty() && canon == roaming_appdata)) {
        out_reason = "Top-level AppData root directory cannot be deleted";
        return false;
    }

    if (!local_appdata.empty()) {
        static constexpr const char* kLocalAppDataTrees[] = {
            "\\programs",
            "\\packages",
            "\\microsoft\\windowsapps",
            "\\microsoft\\credentials",
            "\\microsoft\\vault"
        };
        for (const char* rel : kLocalAppDataTrees) {
            std::string tree = local_appdata + rel;
            if (under_prefix(tree)) {
                out_reason = "Protected application/credential path: " + tree;
                return false;
            }
        }
    }

    if (!roaming_appdata.empty()) {
        static constexpr const char* kRoamingAppDataTrees[] = {
            "\\microsoft\\protect",
            "\\microsoft\\credentials",
            "\\microsoft\\windows\\start menu"
        };
        for (const char* rel : kRoamingAppDataTrees) {
            std::string tree = roaming_appdata + rel;
            if (under_prefix(tree)) {
                out_reason = "Protected DPAPI/credential/Start Menu path: " + tree;
                return false;
            }
        }
    }

    static constexpr const char* kProtectedSegments[] = {
        "$recycle.bin",
        "system volume information",
        ".ssh",
        ".gnupg",
        ".aws",
        ".git",
        ".kube",
        ".docker"
    };
    for (const char* seg : kProtectedSegments) {
        if (has_segment(seg)) {
            out_reason = std::string("Protected segment: ") + seg;
            return false;
        }
    }

    std::string_view base = basename_view(canon);
    static constexpr const char* kProtectedFiles[] = {
        "hiberfil.sys",
        "pagefile.sys",
        "swapfile.sys",
        "bootmgr",
        "desktop.ini",
        ".env"
    };
    for (const char* fname : kProtectedFiles) {
        if (base == fname) {
            out_reason = std::string("Protected critical file: ") + fname;
            return false;
        }
    }

    static constexpr const char* kProtectedFilePrefixes[] = {
        "ntuser.dat",
        "usrclass.dat"
    };
    for (const char* pref : kProtectedFilePrefixes) {
        if (starts_with_sv(base, pref)) {
            out_reason = std::string("Protected registry hive file: ") + pref;
            return false;
        }
    }

    static constexpr const char* kProtectedDiskExts[] = {
        ".vhdx",
        ".vhd",
        ".vmdk",
        ".vdi"
    };
    for (const char* ext : kProtectedDiskExts) {
        if (ends_with_sv(base, ext)) {
            out_reason = std::string("Protected virtual disk image: ") + ext;
            return false;
        }
    }

    std::string own_root = trim_trailing_slash(win::canonical_path(win::project_root().string()));
    if (!own_root.empty() && under_prefix(own_root)) {
        out_reason = "Control Local directory is protected";
        return false;
    }

    wchar_t self_buf[MAX_PATH * 4]{};
    DWORD self_len = GetModuleFileNameW(nullptr, self_buf, static_cast<DWORD>(std::size(self_buf)));
    if (self_len > 0) {
        std::string self_exe = win::canonical_path(win::wide_to_utf8(std::wstring_view(self_buf, self_len)));
        if (canon == self_exe) {
            out_reason = "Active running executable cannot be deleted";
            return false;
        }
    }

    if (ends_with_sv(base, ".exe") && is_running_executable(canon)) {
        out_reason = "Executable belongs to a currently running process";
        return false;
    }

    if (profiler_) {
        auto profiles = profiler_->list_all();
        for (const auto& p : profiles) {
            if (!p.user_pinned || p.exe_path.empty()) continue;
            std::string pin_c = win::canonical_path(p.exe_path);
            if (canon == pin_c || under_prefix(pin_c)) {
                out_reason = "Path belongs to a user-pinned application";
                return false;
            }
        }
    }

    return true;
}

bool SafetyGuard::is_protected_process(uint32_t pid,
                                       const std::string& exe_path,
                                       uint32_t fg_pid,
                                       const std::string& fg_exe_path,
                                       bool for_kill) const {
    if (is_internal_classifier_pid(pid)) return true;
    if (!for_kill && is_local_ai_process(pid, exe_path)) return true;
    if (pid != 0 && fg_pid != 0 && pid == fg_pid) return true;
    if (!exe_path.empty()) {
        if (is_system_deny_listed(exe_path)) return true;
        if (is_anti_cheat_listed(exe_path)) return true;
        if (!fg_exe_path.empty() && win::canonical_path(exe_path) == win::canonical_path(fg_exe_path)) return true;
        if (profiler_ && profiler_->get_category(exe_path) == "game") return true;
    }
    return false;
}

SafetyTier SafetyGuard::evaluate_tier(const ActionRequest& req,
                                      OperatingMode mode,
                                      uint32_t fg_pid,
                                      const std::string& fg_exe_path) const {
    bool is_user = (req.origin == "user");

    // ManualPause blocks all non-user automated actions
    if (!is_user && mode == OperatingMode::ManualPause) {
        return SafetyTier::Blocked;
    }

    // Storage deletion is strictly HUMAN-ONLY (unconditionally blocked for any non-user origin)
    if (req.controller == "storage" &&
        (req.action == "delete_paths" || req.action == "recycle_paths" || req.action == "permanent_delete_paths") &&
        !is_user) {
        return SafetyTier::Blocked;
    }

    // Hard target checks on system / anti-cheat processes (always resolve PID->exe when PID > 0)
    if (req.controller == "memory" || req.controller == "bg_apps" || req.controller == "gpu") {
        if (req.action == "trim_process" || req.action == "set_eco_qos" || req.action == "kill_process") {
            uint32_t target_pid = json_param(req.params, "pid", 0u);
            if (target_pid == 0 && !req.target.empty()) {
                win::parse_strict_pid(req.target, target_pid);
            }
            if (req.action == "kill_process" && target_pid == 0 && !req.target.empty()) {
                const std::string target_low = win::to_lower_ascii(req.target);
                if (!ends_with_sv(target_low, ".exe")) {
                    return SafetyTier::Blocked;
                }
            }
            std::string resolved_exe;
            if (target_pid > 0) {
                win::query_process_image_path(target_pid, resolved_exe);
            }
            if (!req.target.empty() && (is_system_deny_listed(req.target) || is_anti_cheat_listed(req.target))) {
                return SafetyTier::Blocked;
            }
            if (!resolved_exe.empty() && (is_system_deny_listed(resolved_exe) || is_anti_cheat_listed(resolved_exe))) {
                return SafetyTier::Blocked;
            }
            if (target_pid > 0 && resolved_exe.empty() && req.action == "kill_process" && target_pid <= 4) {
                return SafetyTier::Blocked;
            }
            std::string check_exe = !resolved_exe.empty() ? resolved_exe : req.target;
            if (!is_user) {
                if (is_internal_classifier_pid(target_pid)) {
                    return SafetyTier::Blocked;
                }
                if (req.action == "kill_process") {
                    if (is_local_ai_process(target_pid, check_exe)) {
                        return SafetyTier::Blocked;
                    }
                    if (profiler_ && !check_exe.empty() && profiler_->is_user_pinned(check_exe)) {
                        return SafetyTier::Blocked;
                    }
                }
                if (is_protected_process(target_pid, check_exe, fg_pid, fg_exe_path, req.action == "kill_process")) {
                    return SafetyTier::Blocked;
                }
            }
        }
    }

    // Non-user modification of user_pinned app is unconditionally Blocked
    if (!is_user && profiler_ && !req.target.empty()) {
        if ((req.controller == "gpu" && req.action == "set_gpu_pref") ||
            (req.controller == "bg_apps" && req.action == "set_bg_policy") ||
            (req.action == "unpin_app")) {
            if (profiler_->is_user_pinned(req.target)) {
                return SafetyTier::Blocked;
            }
        }
    }

    // Services must strictly be allowlisted
    if (req.controller == "service" && (req.action == "start_service" || req.action == "stop_service")) {
        std::string svc_name = req.target.empty() ? json_param(req.params, "name", "") : req.target;
        std::lock_guard<std::mutex> lk(mtx_);
        if (!allowlist_.is_service_allowed(svc_name)) {
            return SafetyTier::Blocked;
        }
    }

    // Look up default tier from action specs
    SafetyTier tier = SafetyTier::Tier2RequireApproval;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        for (const auto& s : specs_) {
            if (s.controller == req.controller && s.action == req.action) {
                tier = s.default_tier;
                break;
            }
        }
    }

    // Spark-X AI recommendations always require Tier-2 user approval
    if (req.origin == "spark_ai" && tier < SafetyTier::Tier2RequireApproval) {
        tier = SafetyTier::Tier2RequireApproval;
    }

    return tier;
}

std::optional<PendingProposal> SafetyGuard::enqueue_proposal(const ActionRequest& req,
                                                             const std::string& reasoning_short,
                                                             const std::string& app_category,
                                                             double confidence,
                                                             OperatingMode mode,
                                                             uint32_t fg_pid,
                                                             const std::string& fg_exe_path) {
    prune_expired_proposals();

    // Enforce full SafetyGuard tier evaluation before queueing any proposal
    ActionRequest check_req = req;
    if (check_req.origin.empty() || check_req.origin == "user") {
        check_req.origin = "spark_ai";
    }
    if (evaluate_tier(check_req, mode, fg_pid, fg_exe_path) == SafetyTier::Blocked) {
        return std::nullopt;
    }

    std::string req_target_canon = win::canonical_path(req.target);
    int64_t now = win::now_epoch_ms();
    std::lock_guard<std::mutex> lk(mtx_);
    for (const auto& p : pending_) {
        if (p.request.controller == req.controller &&
            p.request.action == req.action &&
            win::canonical_path(p.request.target) == req_target_canon) {
            return p; // Deduplicated active proposal
        }
    }

    PendingProposal prop;
    prop.proposal_id = win::generate_id("prop");
    prop.created_ms = now;
    prop.expires_ms = now + static_cast<int64_t>(proposal_timeout_sec_) * 1000;
    prop.reasoning_short = reasoning_short;
    prop.app_category = app_category;
    prop.confidence = confidence;
    prop.request = req;
    prop.tier = static_cast<int>(SafetyTier::Tier2RequireApproval);
    pending_.push_back(prop);
    return prop;
}

ActionResult SafetyGuard::submit(const ActionRequest& req,
                                 const ControllerRegistry& registry,
                                 OperatingMode mode,
                                 uint32_t fg_pid,
                                 const std::string& fg_exe_path) {
    SafetyTier tier = evaluate_tier(req, mode, fg_pid, fg_exe_path);

    if (tier == SafetyTier::Blocked) {
        ActionResult res{false, false, "", "Blocked by SafetyGuard policy", ""};
        AuditEntry ae;
        ae.id = win::generate_id("aud");
        ae.timestamp_ms = win::now_epoch_ms();
        ae.controller = req.controller;
        ae.action = req.action;
        ae.target = req.target;
        ae.origin = req.origin;
        ae.reason = req.reason;
        ae.tier = static_cast<int>(tier);
        ae.ok = false;
        ae.message = res.message;
        record_audit(ae);
        return res;
    }

    bool is_user = (req.origin == "user");
    if (tier == SafetyTier::Tier2RequireApproval && !is_user) {
        auto prop = enqueue_proposal(req, req.reason.empty() ? "Requires user approval" : req.reason,
                                     "unknown", 0.75, mode, fg_pid, fg_exe_path);
        if (!prop) {
            return {false, false, "", "Blocked: proposal could not be queued (pinned or protected target)", ""};
        }
        return {true, true, prop->proposal_id, "Queued Tier-2 proposal awaiting user approval", ""};
    }

    ActionResult res = registry.dispatch(req);
    AuditEntry ae;
    ae.id = win::generate_id("aud");
    ae.timestamp_ms = win::now_epoch_ms();
    ae.controller = req.controller;
    ae.action = req.action;
    ae.target = req.target;
    ae.origin = req.origin;
    ae.reason = req.reason;
    ae.tier = static_cast<int>(tier);
    ae.ok = res.ok;
    ae.message = res.message;
    ae.rollback_token = res.rollback_token;
    record_audit(ae);
    return res;
}

ActionResult SafetyGuard::approve_proposal(const std::string& proposal_id,
                                           const ControllerRegistry& registry,
                                           OperatingMode mode,
                                           uint32_t fg_pid,
                                           const std::string& fg_exe_path) {
    prune_expired_proposals();
    PendingProposal prop;
    bool found = false;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        auto it = std::find_if(pending_.begin(), pending_.end(), [&](const PendingProposal& p) {
            return p.proposal_id == proposal_id;
        });
        if (it != pending_.end()) {
            prop = *it;
            pending_.erase(it);
            found = true;
        }
    }
    if (!found) {
        return {false, false, proposal_id, "Proposal not found or expired", ""};
    }
    // Execute as user-approved
    prop.request.origin = "user";
    if (prop.request.reason.empty()) prop.request.reason = prop.reasoning_short;
    return submit(prop.request, registry, mode, fg_pid, fg_exe_path);
}

bool SafetyGuard::reject_proposal(const std::string& proposal_id) {
    AuditEntry ae;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        auto it = std::find_if(pending_.begin(), pending_.end(), [&](const PendingProposal& p) {
            return p.proposal_id == proposal_id;
        });
        if (it == pending_.end()) return false;
        ae.id = win::generate_id("aud");
        ae.timestamp_ms = win::now_epoch_ms();
        ae.controller = it->request.controller;
        ae.action = it->request.action;
        ae.target = it->request.target;
        ae.origin = "user";
        ae.reason = "Rejected proposal " + proposal_id;
        ae.tier = it->tier;
        ae.ok = true;
        ae.message = "Rejected by user";
        pending_.erase(it);
    }
    record_audit(ae);
    return true;
}

size_t SafetyGuard::prune_expired_proposals() {
    return prune_expired_proposals_at(win::now_epoch_ms());
}

size_t SafetyGuard::prune_expired_proposals_at(int64_t now_ms) {
    std::vector<AuditEntry> expired_audits;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        for (auto it = pending_.begin(); it != pending_.end();) {
            if (now_ms >= it->expires_ms) {
                AuditEntry ae;
                ae.id = win::generate_id("aud");
                ae.timestamp_ms = now_ms;
                ae.controller = it->request.controller;
                ae.action = it->request.action;
                ae.target = it->request.target;
                ae.origin = it->request.origin;
                ae.reason = "Auto-rejected expired proposal " + it->proposal_id;
                ae.tier = it->tier;
                ae.ok = false;
                ae.message = "Expired after timeout";
                expired_audits.push_back(std::move(ae));
                it = pending_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (const auto& ae : expired_audits) {
        record_audit(ae);
    }
    return expired_audits.size();
}

ActionResult SafetyGuard::rollback_action(const std::string& audit_id,
                                          const std::string& rollback_token,
                                          const ControllerRegistry& registry) {
    std::string token = rollback_token;
    std::string controller;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        for (const auto& ae : audit_recent_) {
            if (!audit_id.empty() && ae.id == audit_id) {
                controller = ae.controller;
                if (token.empty()) token = ae.rollback_token;
                break;
            }
            if (!token.empty() && ae.rollback_token == token) {
                controller = ae.controller;
                break;
            }
        }
    }
    if (controller.empty() && !token.empty()) {
        try {
            auto j = nlohmann::json::parse(token);
            controller = json_param(j, "controller", "");
        } catch (...) {}
    }
    if (controller.empty() || token.empty()) {
        return {false, false, "", "Rollback token or controller not found", ""};
    }

    ActionResult res = registry.rollback(controller, token);
    if (res.ok && !audit_id.empty()) {
        std::lock_guard<std::mutex> lk(mtx_);
        for (auto& ae : audit_recent_) {
            if (ae.id == audit_id) {
                ae.rolled_back = true;
                break;
            }
        }
    }
    AuditEntry ae;
    ae.id = win::generate_id("aud");
    ae.timestamp_ms = win::now_epoch_ms();
    ae.controller = controller;
    ae.action = "rollback";
    ae.target = audit_id;
    ae.origin = "user";
    ae.reason = "Manual rollback";
    ae.tier = 0;
    ae.ok = res.ok;
    ae.message = res.message;
    record_audit(ae);
    return res;
}

std::vector<PendingProposal> SafetyGuard::list_pending() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return pending_;
}

std::vector<AuditEntry> SafetyGuard::recent_audit(size_t max_count) const {
    std::lock_guard<std::mutex> lk(mtx_);
    std::vector<AuditEntry> out;
    out.reserve(std::min(max_count, audit_recent_.size()));
    for (size_t i = 0; i < audit_recent_.size() && i < max_count; ++i) {
        out.push_back(audit_recent_[i]);
    }
    return out;
}

void SafetyGuard::record_audit(const AuditEntry& entry) {
    nlohmann::json j = entry;
    const std::string line = j.dump();
    {
        std::lock_guard<std::mutex> io_lk(audit_io_mtx_);
        win::append_line_file(audit_path_, line);
    }
    std::lock_guard<std::mutex> lk(mtx_);
    audit_recent_.push_front(entry);
    while (audit_recent_.size() > 200) {
        audit_recent_.pop_back();
    }
}

void SafetyGuard::load_recent_audit() {
    std::ifstream ifs(audit_path_);
    if (!ifs.is_open()) return;
    std::string line;
    std::deque<AuditEntry> loaded;
    std::unordered_set<std::string> rolled_back_ids;
    while (std::getline(ifs, line)) {
        if (line.empty()) continue;
        try {
            auto j = nlohmann::json::parse(line);
            AuditEntry ae = j.get<AuditEntry>();
            if (ae.action == "rollback" && ae.ok && !ae.target.empty()) {
                rolled_back_ids.insert(ae.target);
            }
            loaded.push_front(std::move(ae));
            while (loaded.size() > 200) loaded.pop_back();
        } catch (...) {}
    }
    for (auto& ae : loaded) {
        if (rolled_back_ids.count(ae.id)) {
            ae.rolled_back = true;
        }
    }
    audit_recent_ = std::move(loaded);
}

} // namespace cl
