#include "controllers/controller_registry.hpp"
#include "daemon/safety_guard.hpp"
#include "common/win_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>

#include <chrono>
#include <filesystem>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace cl {

namespace {

constexpr const char* kBuiltinAiProcs[] = {
    "llama-server.exe",
    "llama-cli.exe",
    "litellm.exe",
    "ollama.exe",
    "ollama_llama_server.exe",
    "koboldcpp.exe",
    "koboldcpp_cu12.exe",
    "koboldcpp_nocuda.exe",
    "llmster.exe",
    "tabbyapi.exe"
};

constexpr const char* kForbiddenStopNames[] = {
    "controllocal.exe",
    "cl_ui.exe",
    "cl_daemon.exe",
    "cl_elevated.exe",
    "explorer.exe",
    "cmd.exe",
    "powershell.exe",
    "pwsh.exe",
    "svchost.exe",
    "conhost.exe",
    "python.exe",
    "pythonw.exe",
    "node.exe",
    "vgc.exe",
    "vgtray.exe",
    "easyanticheat.exe",
    "easyanticheat_eos.exe",
    "beservice.exe",
    "sguard64.exe",
    "sguardsvc64.exe"
};

// Strict lock order: g_lifecycle_mtx -> g_ai_mtx.
std::mutex g_lifecycle_mtx;
std::mutex g_ai_mtx;
HANDLE g_ai_job = nullptr;
std::unordered_map<uint32_t, uint64_t> g_managed_pids; // pid -> creation_time_100ns
std::unordered_set<uint32_t> g_live_managed_cache;
int64_t g_live_cache_ms = 0;
constexpr int64_t kLiveCacheTtlMs = 250;
uint32_t g_internal_classifier_pid = 0;
std::set<std::string> g_configured_stop_names;
std::string g_active_profile_id;
std::string g_active_profile_name;
std::vector<std::string> g_active_stop_procs = {"llama-server.exe", "litellm.exe"};
std::vector<std::string> g_active_cleanup_dirs;
uint64_t g_last_cpu_time = 0;
int64_t g_last_active_ms = 0;
int64_t g_last_check_ms = 0;
double g_idle_mins = 0.0;

bool is_forbidden_stop_name(std::string_view exe_or_name, const SafetyAllowlist* allowlist = nullptr) {
    if (exe_or_name.empty()) return true;
    std::string base = win::basename_lower(exe_or_name);
    if (SafetyGuard::is_system_deny_listed(base)) return true;
    if (base.rfind("ace-guard", 0) == 0) return true;
    for (const char* name : kForbiddenStopNames) {
        if (base == name) return true;
    }
    if (allowlist) {
        for (const auto& ac : allowlist->anti_cheat_exact) {
            if (base == win::to_lower_ascii(ac)) return true;
        }
        for (const auto& pre : allowlist->anti_cheat_prefixes) {
            std::string p = win::to_lower_ascii(pre);
            if (!p.empty() && base.rfind(p, 0) == 0) return true;
        }
    }
    return false;
}

bool is_reparse_point_path(const std::filesystem::path& p) {
    DWORD attr = GetFileAttributesW(p.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

std::wstring system_tool_path(const wchar_t* rel_path, const wchar_t* fallback_name) {
    wchar_t sys_dir[MAX_PATH]{};
    UINT n = GetSystemDirectoryW(sys_dir, static_cast<UINT>(std::size(sys_dir)));
    if (n > 0 && n < std::size(sys_dir)) {
        std::filesystem::path full = std::filesystem::path(std::wstring(sys_dir, n)) / rel_path;
        std::error_code ec;
        if (std::filesystem::is_regular_file(full, ec) && !ec) return full.wstring();
    }
    return fallback_name;
}

bool is_managed_instance_alive(uint32_t pid, uint64_t expected_ct) {
    if (pid == 0) return false;
    if (expected_ct != 0) return win::is_same_process_instance(pid, expected_ct);
    return win::is_process_running(pid);
}

HANDLE ensure_ai_job_locked() {
    if (!g_ai_job) {
        // Deliberately omit JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE so daemon restarts
        // do not terminate intentional user-launched Local AI sessions.
        g_ai_job = CreateJobObjectW(nullptr, nullptr);
    }
    return g_ai_job;
}

bool is_builtin_ai_name(std::string_view base_lower) {
    for (const char* name : kBuiltinAiProcs) {
        if (base_lower == name) return true;
    }
    return false;
}

bool is_known_ai_name_locked(std::string_view exe_or_name) {
    if (exe_or_name.empty()) return false;
    std::string base = win::basename_lower(exe_or_name);
    if (is_builtin_ai_name(base)) return true;
    return g_configured_stop_names.find(base) != g_configured_stop_names.end();
}

std::vector<uint32_t> query_job_pids_locked(bool* out_saw_classifier = nullptr) {
    std::vector<uint32_t> pids;
    if (out_saw_classifier) *out_saw_classifier = false;
    if (!g_ai_job) return pids;
    DWORD max_ids = 64;
    for (int attempt = 0; attempt < 5; ++attempt) {
        size_t buf_bytes = sizeof(JOBOBJECT_BASIC_PROCESS_ID_LIST) +
                           static_cast<size_t>(max_ids) * sizeof(ULONG_PTR);
        std::vector<unsigned char> buf(buf_bytes, 0);
        DWORD ret_len = 0;
        if (QueryInformationJobObject(g_ai_job, JobObjectBasicProcessIdList,
                                      buf.data(), static_cast<DWORD>(buf.size()), &ret_len)) {
            const auto* list = reinterpret_cast<const JOBOBJECT_BASIC_PROCESS_ID_LIST*>(buf.data());
            for (DWORD i = 0; i < list->NumberOfProcessIdsInList; ++i) {
                uint32_t pid = static_cast<uint32_t>(list->ProcessIdList[i]);
                if (pid == 0) continue;
                if (pid == g_internal_classifier_pid) {
                    if (out_saw_classifier) *out_saw_classifier = true;
                    continue;
                }
                pids.push_back(pid);
            }
            return pids;
        }
        if (GetLastError() != ERROR_MORE_DATA) break;
        max_ids *= 2;
    }
    return pids;
}

void invalidate_managed_cache_locked() {
    g_live_managed_cache.clear();
    g_live_cache_ms = 0;
}

std::vector<uint32_t> collect_live_managed_pids_locked(bool* out_saw_classifier = nullptr) {
    std::set<uint32_t> live;
    for (uint32_t pid : query_job_pids_locked(out_saw_classifier)) {
        if (pid == 0 || pid == g_internal_classifier_pid) continue;
        auto it = g_managed_pids.find(pid);
        const uint64_t ct = (it != g_managed_pids.end()) ? it->second : 0;
        if (is_managed_instance_alive(pid, ct)) {
            live.insert(pid);
        } else if (it != g_managed_pids.end()) {
            g_managed_pids.erase(it);
        }
    }
    for (auto it = g_managed_pids.begin(); it != g_managed_pids.end();) {
        const uint32_t pid = it->first;
        const uint64_t ct = it->second;
        if (pid == 0 || pid == g_internal_classifier_pid || !is_managed_instance_alive(pid, ct)) {
            it = g_managed_pids.erase(it);
        } else {
            live.insert(pid);
            ++it;
        }
    }
    g_live_managed_cache.clear();
    g_live_managed_cache.insert(live.begin(), live.end());
    g_live_cache_ms = win::now_epoch_ms();
    return {live.begin(), live.end()};
}

bool is_managed_pid_cached_locked(uint32_t pid) {
    if (pid == 0 || pid == g_internal_classifier_pid) return false;
    const int64_t now = win::now_epoch_ms();
    if (g_live_cache_ms == 0 || (now - g_live_cache_ms) >= kLiveCacheTtlMs) {
        collect_live_managed_pids_locked();
    }
    return g_live_managed_cache.find(pid) != g_live_managed_cache.end();
}

void reset_active_tracking_locked() {
    g_active_profile_id.clear();
    g_active_profile_name.clear();
    g_active_stop_procs = {"llama-server.exe", "litellm.exe"};
    g_active_cleanup_dirs.clear();
    g_last_cpu_time = 0;
    g_last_active_ms = 0;
    g_last_check_ms = 0;
    g_idle_mins = 0.0;
}

std::vector<uint32_t> find_matching_pids_excluding(const std::set<std::string>& stop_names,
                                                   uint32_t exclude_pid,
                                                   const std::unordered_set<uint32_t>* exclude_set) {
    std::vector<uint32_t> out;
    std::unordered_set<std::string> lower_names;
    for (const auto& n : stop_names) {
        if (!n.empty()) lower_names.insert(win::basename_lower(n));
    }
    if (lower_names.empty()) return out;

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            uint32_t pid = pe.th32ProcessID;
            if (pid <= 4 || pid == exclude_pid) continue;
            if (exclude_set && exclude_set->find(pid) != exclude_set->end()) continue;
            std::string bname = win::to_lower_ascii(win::wide_to_utf8(pe.szExeFile));
            if (lower_names.find(bname) != lower_names.end()) {
                out.push_back(pid);
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return out;
}

void wait_pids_exit(const std::vector<uint32_t>& pids, int max_wait_ms = 1000) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(max_wait_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        bool any_alive = false;
        for (uint32_t pid : pids) {
            if (win::is_process_running(pid)) {
                any_alive = true;
                break;
            }
        }
        if (!any_alive) return;
        Sleep(50);
    }
}

void safe_remove_tree(const std::filesystem::path& path, const ControllerContext* ctx) {
    if (!ctx || !ctx->is_path_safe_to_delete) return;
    if (is_reparse_point_path(path)) return;

    std::string reason;
    if (!ctx->is_path_safe_to_delete(win::wide_to_utf8(path.wstring()), reason)) return;

    DWORD attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) return;

    if ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        std::error_code iter_ec;
        std::filesystem::directory_iterator it(path, std::filesystem::directory_options::skip_permission_denied, iter_ec);
        std::filesystem::directory_iterator end;
        std::vector<std::filesystem::path> children;
        while (!iter_ec && it != end) {
            children.push_back(it->path());
            iter_ec.clear();
            it.increment(iter_ec);
        }
        for (const auto& child : children) {
            safe_remove_tree(child, ctx);
        }
    }

    std::error_code rm_ec;
    rm_ec.clear();
    std::filesystem::remove(path, rm_ec);
}

void clean_dirs(const std::vector<std::string>& dirs, const ControllerContext* ctx) {
    if (!ctx || !ctx->is_path_safe_to_delete) return;
    for (const auto& d : dirs) {
        if (d.empty()) continue;
        std::filesystem::path dir(win::utf8_to_wide(d));
        if (is_reparse_point_path(dir)) continue;

        std::string reason;
        if (!ctx->is_path_safe_to_delete(win::wide_to_utf8(dir.wstring()), reason)) continue;

        std::error_code ec;
        ec.clear();
        if (!std::filesystem::exists(dir, ec) || ec) continue;
        ec.clear();
        if (!std::filesystem::is_directory(dir, ec) || ec) continue;

        std::error_code iter_ec;
        std::filesystem::directory_iterator it(dir, std::filesystem::directory_options::skip_permission_denied, iter_ec);
        std::filesystem::directory_iterator end;
        std::vector<std::filesystem::path> children;
        while (!iter_ec && it != end) {
            children.push_back(it->path());
            iter_ec.clear();
            it.increment(iter_ec);
        }
        for (const auto& child : children) {
            safe_remove_tree(child, ctx);
        }
    }
}

uint64_t sum_pids_cpu_100ns(const std::vector<uint32_t>& pids) {
    uint64_t total = 0;
    for (uint32_t pid : pids) {
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!h) continue;
        FILETIME ct{}, et{}, kt{}, ut{};
        if (GetProcessTimes(h, &ct, &et, &kt, &ut)) {
            ULARGE_INTEGER k{}, u{};
            k.LowPart = kt.dwLowDateTime;
            k.HighPart = kt.dwHighDateTime;
            u.LowPart = ut.dwLowDateTime;
            u.HighPart = ut.dwHighDateTime;
            total += k.QuadPart + u.QuadPart;
        }
        CloseHandle(h);
    }
    return total;
}

bool launch_detached(const std::wstring& exe, const std::wstring& args, const std::wstring& work_dir,
                     bool show_console = false, uint32_t* out_pid = nullptr) {
    std::wstring cmd = L"\"" + exe + L"\"";
    if (!args.empty()) cmd += L" " + args;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = show_console ? SW_SHOWNORMAL : SW_HIDE;
    PROCESS_INFORMATION pi{};
    DWORD flags = (show_console ? (CREATE_NEW_CONSOLE | CREATE_NEW_PROCESS_GROUP)
                                : (CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP)) | CREATE_SUSPENDED;
    BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, flags, nullptr,
                             work_dir.empty() ? nullptr : work_dir.c_str(), &si, &pi);
    if (!ok) return false;

    uint64_t ct = 0;
    win::query_process_creation_time(pi.dwProcessId, ct);
    {
        std::lock_guard<std::mutex> lk(g_ai_mtx);
        HANDLE job = ensure_ai_job_locked();
        if (!job || !AssignProcessToJobObject(job, pi.hProcess)) {
            TerminateProcess(pi.hProcess, 1);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            return false;
        }
        g_managed_pids[pi.dwProcessId] = ct;
        invalidate_managed_cache_locked();
    }

    if (ResumeThread(pi.hThread) == static_cast<DWORD>(-1)) {
        TerminateProcess(pi.hProcess, 1);
        {
            std::lock_guard<std::mutex> lk(g_ai_mtx);
            g_managed_pids.erase(pi.dwProcessId);
            invalidate_managed_cache_locked();
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return false;
    }

    if (out_pid) *out_pid = pi.dwProcessId;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

bool launch_script_entry(const AiProfileEntry& p) {
    const std::string script_utf8 = trim_ascii_ws(p.script_path);
    std::filesystem::path sp(win::utf8_to_wide(script_utf8));
    std::error_code ec;
    if (script_utf8.empty() || !std::filesystem::is_regular_file(sp, ec) || ec) return false;

    const std::string wd_utf8 = trim_ascii_ws(p.working_dir);
    std::wstring work_dir = wd_utf8.empty() ? sp.parent_path().wstring() : win::utf8_to_wide(wd_utf8);
    std::string ext = win::to_lower_ascii(win::wide_to_utf8(sp.extension().wstring()));
    std::wstring extra = win::utf8_to_wide(flatten_args_whitespace(p.args));

    if (ext == ".ps1") {
        std::wstring args = L"-NoProfile -ExecutionPolicy Bypass -File \"" + sp.wstring() + L"\"";
        if (!extra.empty()) args += L" " + extra;
        return launch_detached(system_tool_path(L"WindowsPowerShell\\v1.0\\powershell.exe", L"powershell.exe"),
                               args, work_dir, p.show_console);
    }
    if (ext == ".bat" || ext == ".cmd") {
        std::wstring args = L"/c \"\"" + sp.wstring() + L"\"";
        if (!extra.empty()) args += L" " + extra;
        args += L"\"";
        return launch_detached(system_tool_path(L"cmd.exe", L"cmd.exe"), args, work_dir, p.show_console);
    }
    return launch_detached(sp.wstring(), extra, work_dir, p.show_console);
}

int launch_companions(const AiProfilesConfig& cfg, const AiProfileEntry& p) {
    int skipped_or_failed = 0;
    const std::string default_exe_utf8 = trim_ascii_ws(cfg.llama_server_exe);
    for (const auto& c : p.companions) {
        const std::string exe_utf8 = has_non_ws(c.exe_path) ? trim_ascii_ws(c.exe_path) : default_exe_utf8;
        if (exe_utf8.empty()) {
            ++skipped_or_failed;
            continue;
        }
        std::wstring exe = win::utf8_to_wide(exe_utf8);
        std::error_code ec;
        if (!std::filesystem::is_regular_file(exe, ec) || ec) {
            ++skipped_or_failed;
            continue;
        }

        const std::string model_utf8 = trim_ascii_ws(c.model_path);
        if (!model_utf8.empty()) {
            std::error_code model_ec;
            if (!std::filesystem::is_regular_file(win::utf8_to_wide(model_utf8), model_ec) || model_ec) {
                ++skipped_or_failed;
                continue;
            }
        }
        std::wstring args;
        if (!model_utf8.empty()) {
            args = L"-m \"" + win::utf8_to_wide(model_utf8) + L"\"";
        }
        std::string flat_args = flatten_args_whitespace(c.args);
        if (!flat_args.empty()) {
            if (!args.empty()) args += L" ";
            args += win::utf8_to_wide(flat_args);
        }
        std::wstring wd = std::filesystem::path(exe).parent_path().wstring();
        if (!launch_detached(exe, args, wd, c.show_console)) {
            ++skipped_or_failed;
        }
    }
    return skipped_or_failed;
}

const AiProfileEntry* find_entry_by_id(const AiProfilesConfig& cfg, const std::string& id) {
    for (const auto& p : cfg.profiles) {
        if (p.id == id) return &p;
    }
    for (const auto& e : cfg.extensions) {
        if (e.id == id) return &e;
    }
    return nullptr;
}

std::set<std::string> collect_all_stop_procs(const AiProfilesConfig& cfg, const SafetyAllowlist* allowlist) {
    std::set<std::string> procs;
    for (const char* name : kBuiltinAiProcs) procs.insert(name);
    for (const auto& p : cfg.profiles) {
        for (const auto& n : p.stop_processes) {
            if (!n.empty() && !is_forbidden_stop_name(n, allowlist)) procs.insert(win::basename_lower(n));
        }
    }
    for (const auto& e : cfg.extensions) {
        for (const auto& n : e.stop_processes) {
            if (!n.empty() && !is_forbidden_stop_name(n, allowlist)) procs.insert(win::basename_lower(n));
        }
    }
    return procs;
}

std::vector<std::string> collect_enabled_cleanup_dirs(const AiProfilesConfig& cfg) {
    std::set<std::string> uniq;
    for (const auto& p : cfg.profiles) {
        if (!p.enabled) continue;
        for (const auto& d : p.cleanup_dirs) if (!d.empty()) uniq.insert(d);
    }
    for (const auto& e : cfg.extensions) {
        if (!e.enabled) continue;
        for (const auto& d : e.cleanup_dirs) if (!d.empty()) uniq.insert(d);
    }
    return {uniq.begin(), uniq.end()};
}

// Requires g_lifecycle_mtx held by caller.
bool stop_managed_local_ai_locked(std::string* out_summary) {
    std::vector<uint32_t> live_pids;
    std::vector<std::pair<uint32_t, uint64_t>> live_instances;
    HANDLE job = nullptr;
    uint32_t classifier_pid = 0;
    bool saw_classifier_in_job = false;
    {
        std::lock_guard<std::mutex> lk(g_ai_mtx);
        live_pids = collect_live_managed_pids_locked(&saw_classifier_in_job);
        live_instances.reserve(live_pids.size());
        for (uint32_t pid : live_pids) {
            auto it = g_managed_pids.find(pid);
            live_instances.emplace_back(pid, (it != g_managed_pids.end()) ? it->second : 0);
        }
        job = g_ai_job;
        classifier_pid = g_internal_classifier_pid;
    }

    if (live_pids.empty()) {
        std::lock_guard<std::mutex> lk(g_ai_mtx);
        g_managed_pids.clear();
        reset_active_tracking_locked();
        if (out_summary) *out_summary = "No managed Local AI running";
        return true;
    }

    if (job && !saw_classifier_in_job) {
        TerminateJobObject(job, 1);
    }
    for (const auto& [pid, ct] : live_instances) {
        if (pid == classifier_pid) continue;
        if (is_managed_instance_alive(pid, ct)) {
            win::terminate_process_fast(pid, 1);
        }
    }
    wait_pids_exit(live_pids, 1000);

    size_t survivors = 0;
    for (const auto& [pid, ct] : live_instances) {
        if (pid != classifier_pid && is_managed_instance_alive(pid, ct)) {
            ++survivors;
        }
    }

    {
        std::lock_guard<std::mutex> lk(g_ai_mtx);
        if (survivors == 0) {
            if (g_ai_job) {
                CloseHandle(g_ai_job);
                g_ai_job = nullptr;
            }
            g_managed_pids.clear();
            invalidate_managed_cache_locked();
            reset_active_tracking_locked();
        } else {
            collect_live_managed_pids_locked();
        }
    }

    const size_t stopped = live_pids.size() - survivors;
    if (out_summary) {
        *out_summary = "Stopped " + std::to_string(stopped) + " managed Local AI process(es)";
        if (survivors > 0) {
            *out_summary += " (" + std::to_string(survivors) + " still exiting)";
        }
    }
    return survivors == 0;
}

class LocalAiController final : public IHwController {
public:
    explicit LocalAiController(std::shared_ptr<ControllerContext> ctx) : ctx_(std::move(ctx)) {}

    std::string_view id() const override { return "local_ai"; }

    std::vector<ActionSpec> supported_actions() const override {
        return {
            {"local_ai", "start_profile", SafetyTier::Tier1AutoNotify, "Launch a configured GGUF model profile or script/bat extension by id"},
            {"local_ai", "stop_ai", SafetyTier::Tier1AutoNotify, "Stop active Local AI processes and clean configured temporary directories"},
            {"local_ai", "status", SafetyTier::Tier0Auto, "Query Local AI status"},
            {"local_ai", "list_profiles", SafetyTier::Tier0Auto, "List configured Local AI profiles and script extensions"},
        };
    }

    ActionResult execute(const ActionRequest& req) override {
        AiProfilesConfig cfg = (ctx_ && ctx_->get_ai_profiles) ? ctx_->get_ai_profiles() : AiProfilesConfig{};

        if (req.action == "stop_ai") {
            std::lock_guard<std::mutex> life_lk(g_lifecycle_mtx);
            auto t0 = std::chrono::steady_clock::now();
            const bool force_all = json_param(req.params, "force_all", false);
            const bool effective_force_all = force_all && (req.origin == "user");
            const SafetyAllowlist* allowlist_ptr = ctx_ ? &ctx_->allowlist : nullptr;
            const uint32_t self_pid = GetCurrentProcessId();

            std::string prev_id;
            std::string prev_name;
            std::set<std::string> stop_procs = collect_all_stop_procs(cfg, allowlist_ptr);
            std::vector<std::string> cleanup = collect_enabled_cleanup_dirs(cfg);
            uint32_t classifier_pid = 0;
            bool had_managed = false;
            {
                std::lock_guard<std::mutex> lk(g_ai_mtx);
                prev_id = g_active_profile_id;
                prev_name = g_active_profile_name;
                classifier_pid = g_internal_classifier_pid;
                for (const auto& n : g_active_stop_procs) {
                    if (!n.empty() && !is_forbidden_stop_name(n, allowlist_ptr)) {
                        stop_procs.insert(win::basename_lower(n));
                    }
                }
                for (const auto& d : g_active_cleanup_dirs) {
                    if (!d.empty()) cleanup.push_back(d);
                }
                had_managed = !collect_live_managed_pids_locked().empty();
            }

            std::string managed_summary;
            bool managed_ok = stop_managed_local_ai_locked(&managed_summary);

            int force_killed = 0;
            int force_survivors = 0;
            if (effective_force_all) {
                std::vector<uint32_t> targets = find_matching_pids_excluding(stop_procs, classifier_pid, nullptr);
                std::vector<std::pair<uint32_t, uint64_t>> eligible;
                std::vector<uint32_t> eligible_pids;
                for (uint32_t pid : targets) {
                    if (pid <= 4 || pid == self_pid || pid == classifier_pid) continue;
                    std::string img_path;
                    if (!win::query_process_image_path(pid, img_path) || img_path.empty()) continue;
                    if (is_forbidden_stop_name(img_path, allowlist_ptr)) continue;
                    uint64_t ct = 0;
                    if (!win::query_process_creation_time(pid, ct)) continue;
                    eligible.emplace_back(pid, ct);
                    eligible_pids.push_back(pid);
                }
                for (const auto& [pid, ct] : eligible) {
                    if (!win::is_same_process_instance(pid, ct)) continue;
                    if (win::terminate_process_fast(pid, 1)) {
                        ++force_killed;
                    }
                }
                if (!eligible_pids.empty()) {
                    wait_pids_exit(eligible_pids, 1000);
                }
                for (const auto& [pid, ct] : eligible) {
                    if (win::is_same_process_instance(pid, ct)) {
                        ++force_survivors;
                    }
                }
            }

            const bool still_running = is_local_ai_running(nullptr);
            if (!still_running) {
                clean_dirs(cleanup, ctx_.get());
            }

            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            nlohmann::json rb = {{"controller", "local_ai"}, {"prev_profile_id", prev_id}};
            const bool overall_ok = managed_ok && (force_survivors == 0);
            std::string msg;
            if (!effective_force_all && !had_managed && still_running) {
                msg = "No managed Local AI running; external AI session left untouched (temp cleanup skipped)";
            } else if (still_running) {
                msg = managed_summary;
                if (effective_force_all) {
                    msg += ", force-stopped " + std::to_string(force_killed) + " external process(es)";
                    if (force_survivors > 0) {
                        msg += " (" + std::to_string(force_survivors) + " failed/still running)";
                    }
                }
                msg += "; external AI still running (temp cleanup skipped)";
            } else if (effective_force_all) {
                msg = managed_summary + ", force-stopped " + std::to_string(force_killed) +
                      " external process(es) in " + std::to_string(ms) + " ms";
            } else {
                msg = managed_summary + " in " + std::to_string(ms) + " ms";
            }

            return {overall_ok, false, "", msg, prev_id.empty() ? "" : rb.dump()};
        }

        if (req.action == "status") {
            std::string active;
            bool managed = is_managed_ai_running(&active);
            bool external = is_external_ai_running();
            bool running = managed || external;
            if (!managed) active = external ? "external" : "";
            nlohmann::json st = {
                {"ai_running", running},
                {"ai_managed_running", managed},
                {"ai_external_running", external},
                {"active_model", active},
                {"idle_mins", get_local_ai_idle_mins()}
            };
            return {true, false, "", st.dump(), ""};
        }

        if (req.action == "list_profiles") {
            return {true, false, "", nlohmann::json(cfg).dump(), ""};
        }

        if (req.action == "start_profile") {
            std::lock_guard<std::mutex> life_lk(g_lifecycle_mtx);
            std::string id = json_param(req.params, "profile_id", req.target);
            if (id.empty()) {
                return {false, false, "", "Missing profile_id for start_profile", ""};
            }
            const AiProfileEntry* entry = find_entry_by_id(cfg, id);
            if (!entry) {
                return {false, false, "", "AI profile/extension not found: " + id, ""};
            }
            if (!entry->enabled) {
                return {false, false, "", "AI profile/extension is disabled: " + entry->name, ""};
            }

            // Stop only managed AI processes; never kill external sessions or the internal classifier.
            stop_managed_local_ai_locked(nullptr);
            const bool ext_running = is_external_ai_running();
            if (!ext_running && !is_local_ai_running(nullptr)) {
                clean_dirs(entry->cleanup_dirs, ctx_.get());
            }

            bool ok = false;
            int companion_failures = 0;
            if (entry->kind == "script") {
                ok = launch_script_entry(*entry);
                if (!ok) {
                    return {false, false, "", "Script not found or failed to launch: " + entry->script_path, ""};
                }
            } else {
                const std::string llama_utf8 = trim_ascii_ws(cfg.llama_server_exe);
                std::wstring llama_exe = win::utf8_to_wide(llama_utf8);
                std::error_code ec;
                if (llama_utf8.empty() || !std::filesystem::is_regular_file(llama_exe, ec) || ec) {
                    return {false, false, "", "llama-server.exe not configured or missing. Set it in Tab 3 -> GPU & Local AI -> Cài đặt AI.", ""};
                }
                const std::string model_utf8 = trim_ascii_ws(entry->model_path);
                std::wstring model_w = win::utf8_to_wide(model_utf8);
                ec.clear();
                if (model_utf8.empty() || !std::filesystem::is_regular_file(model_w, ec) || ec) {
                    return {false, false, "", "GGUF model file not found: " + entry->model_path, ""};
                }
                if (ctx_ && ctx_->get_rules && ctx_->prepare_for_ai && ctx_->get_rules().ai_auto_prep_before_start) {
                    ctx_->prepare_for_ai({
                        {"model_path", model_utf8},
                        {"allow_purge_standby", true}
                    });
                }
                std::wstring args = L"-m \"" + model_w + L"\"";
                std::string flat_args = flatten_args_whitespace(entry->args);
                if (!flat_args.empty()) args += L" " + win::utf8_to_wide(flat_args);
                const std::string wd_utf8 = trim_ascii_ws(entry->working_dir);
                std::wstring wd = wd_utf8.empty()
                                      ? std::filesystem::path(llama_exe).parent_path().wstring()
                                      : win::utf8_to_wide(wd_utf8);
                ok = launch_detached(llama_exe, args, wd, entry->show_console);
                if (!ok) {
                    return {false, false, "", "Failed to launch llama-server.exe for " + entry->name, ""};
                }
                companion_failures = launch_companions(cfg, *entry);
            }

            const SafetyAllowlist* allowlist_ptr = ctx_ ? &ctx_->allowlist : nullptr;
            {
                std::lock_guard<std::mutex> lk(g_ai_mtx);
                g_active_profile_id = entry->id;
                g_active_profile_name = entry->name.empty() ? entry->id : entry->name;
                g_active_stop_procs.clear();
                for (const auto& n : entry->stop_processes) {
                    if (!n.empty() && !is_forbidden_stop_name(n, allowlist_ptr)) {
                        std::string b = win::basename_lower(n);
                        g_active_stop_procs.push_back(b);
                        g_configured_stop_names.insert(b);
                    }
                }
                g_active_cleanup_dirs = entry->cleanup_dirs;
                g_last_cpu_time = 0;
                g_last_active_ms = win::now_epoch_ms();
                g_last_check_ms = g_last_active_ms;
                g_idle_mins = 0.0;
            }
            std::string msg = "Launched: " + (entry->name.empty() ? entry->id : entry->name);
            if (companion_failures > 0) {
                msg += " (Warning: " + std::to_string(companion_failures) + " companion(s) skipped/failed to launch)";
            }
            if (ext_running) {
                double free_vram = (ctx_ && ctx_->get_telemetry) ? ctx_->get_telemetry().rtx_vram_free_mb : 0.0;
                msg += " (Warning: external AI is already running — watch for port/VRAM contention";
                if (free_vram > 0.0 && free_vram < 2000.0) {
                    msg += ", free VRAM " + std::to_string(static_cast<int>(free_vram)) + " MB";
                }
                msg += ")";
            }
            return {true, false, "", msg,
                    nlohmann::json{{"controller", "local_ai"}, {"stop_on_rollback", true}}.dump()};
        }

        return {false, false, "", "Unknown local_ai action: " + req.action, ""};
    }

    ActionResult rollback(const std::string& rollback_token) override {
        try {
            auto j = nlohmann::json::parse(rollback_token);
            if (json_param(j, "stop_on_rollback", false)) {
                ActionRequest req;
                req.controller = "local_ai";
                req.action = "stop_ai";
                req.origin = "user";
                return execute(req);
            }
            std::string prev_id = json_param(j, "prev_profile_id", "");
            if (!prev_id.empty()) {
                ActionRequest req;
                req.controller = "local_ai";
                req.action = "start_profile";
                req.target = prev_id;
                req.params = {{"profile_id", prev_id}};
                req.origin = "user";
                return execute(req);
            }
        } catch (...) {}
        return {false, false, "", "Nothing to roll back for local_ai", ""};
    }

private:
    std::shared_ptr<ControllerContext> ctx_;
};

} // namespace

void register_internal_classifier_pid(uint32_t pid) {
    std::lock_guard<std::mutex> lk(g_ai_mtx);
    g_internal_classifier_pid = pid;
}

bool is_internal_classifier_pid(uint32_t pid) {
    if (pid == 0) return false;
    std::lock_guard<std::mutex> lk(g_ai_mtx);
    return pid == g_internal_classifier_pid;
}

void update_configured_ai_stop_names(const std::vector<std::string>& names) {
    std::lock_guard<std::mutex> lk(g_ai_mtx);
    g_configured_stop_names.clear();
    for (const auto& n : names) {
        if (!n.empty() && !is_forbidden_stop_name(n)) {
            g_configured_stop_names.insert(win::basename_lower(n));
        }
    }
}

bool is_managed_ai_pid(uint32_t pid) {
    if (pid == 0) return false;
    std::lock_guard<std::mutex> lk(g_ai_mtx);
    return is_managed_pid_cached_locked(pid);
}

bool is_local_ai_process(uint32_t pid, std::string_view exe_or_name) {
    if (!exe_or_name.empty() && is_builtin_ai_name(win::basename_lower(exe_or_name))) {
        return true;
    }
    std::lock_guard<std::mutex> lk(g_ai_mtx);
    if (is_managed_pid_cached_locked(pid)) {
        return true;
    }
    return is_known_ai_name_locked(exe_or_name);
}

bool is_managed_ai_running(std::string* out_active_model) {
    std::lock_guard<std::mutex> lk(g_ai_mtx);
    bool running = !collect_live_managed_pids_locked().empty();
    if (!running) {
        g_active_profile_id.clear();
        g_active_profile_name.clear();
        g_last_cpu_time = 0;
        g_last_active_ms = 0;
        g_last_check_ms = 0;
        g_idle_mins = 0.0;
    }
    if (out_active_model) {
        *out_active_model = running ? g_active_profile_name : std::string();
    }
    return running;
}

bool is_external_ai_running() {
    std::set<std::string> names;
    uint32_t classifier_pid = 0;
    std::unordered_set<uint32_t> managed_set;
    {
        std::lock_guard<std::mutex> lk(g_ai_mtx);
        for (const char* n : kBuiltinAiProcs) names.insert(n);
        for (const auto& n : g_configured_stop_names) names.insert(n);
        classifier_pid = g_internal_classifier_pid;
        for (uint32_t pid : collect_live_managed_pids_locked()) {
            managed_set.insert(pid);
        }
    }
    return !find_matching_pids_excluding(names, classifier_pid, &managed_set).empty();
}

bool stop_managed_local_ai(std::string* out_summary) {
    std::lock_guard<std::mutex> life_lk(g_lifecycle_mtx);
    return stop_managed_local_ai_locked(out_summary);
}

bool is_local_ai_running(std::string* out_active_model) {
    std::string managed_name;
    bool managed = is_managed_ai_running(&managed_name);
    bool external = is_external_ai_running();
    if (out_active_model) {
        if (managed) {
            *out_active_model = managed_name.empty() ? "managed" : managed_name;
        } else if (external) {
            *out_active_model = "external";
        } else {
            out_active_model->clear();
        }
    }
    return managed || external;
}

double get_local_ai_idle_mins() {
    std::vector<uint32_t> pids;
    {
        std::lock_guard<std::mutex> lk(g_ai_mtx);
        pids = collect_live_managed_pids_locked();
        if (pids.empty()) {
            g_idle_mins = 0.0;
            g_last_cpu_time = 0;
            g_last_active_ms = 0;
            g_last_check_ms = 0;
            return 0.0;
        }
    }

    uint64_t cpu_now = sum_pids_cpu_100ns(pids);
    int64_t now_ms = win::now_epoch_ms();
    std::lock_guard<std::mutex> lk(g_ai_mtx);
    if (g_last_active_ms == 0) {
        g_last_active_ms = now_ms;
        g_last_check_ms = now_ms;
        g_last_cpu_time = cpu_now;
        return 0.0;
    }
    int64_t dt_ms = now_ms - g_last_check_ms;
    if (dt_ms >= 1000) {
        uint64_t dcpu = (cpu_now >= g_last_cpu_time) ? (cpu_now - g_last_cpu_time) : 0;
        if (dcpu > 500000ULL) {
            g_last_active_ms = now_ms;
        }
        g_last_cpu_time = cpu_now;
        g_last_check_ms = now_ms;
    }
    g_idle_mins = static_cast<double>(now_ms - g_last_active_ms) / 60000.0;
    return g_idle_mins;
}

std::unique_ptr<IHwController> make_local_ai_controller(std::shared_ptr<ControllerContext> ctx) {
    return std::make_unique<LocalAiController>(std::move(ctx));
}

} // namespace cl
