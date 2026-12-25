#include "controllers/controller_registry.hpp"
#include "common/win_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <chrono>
#include <filesystem>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace cl {

namespace {

std::mutex g_ai_mtx;
std::string g_active_profile_id;
std::string g_active_profile_name;
std::vector<std::string> g_active_stop_procs = {"llama-server.exe", "litellm.exe"};
std::vector<std::string> g_active_cleanup_dirs;
uint64_t g_last_cpu_time = 0;
int64_t g_last_active_ms = 0;
int64_t g_last_check_ms = 0;
double g_idle_mins = 0.0;

void clean_dirs(const std::vector<std::string>& dirs) {
    std::error_code ec;
    for (const auto& d : dirs) {
        if (d.empty()) continue;
        std::filesystem::path dir(win::utf8_to_wide(d));
        if (!std::filesystem::exists(dir, ec) || !std::filesystem::is_directory(dir, ec)) continue;
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            if (ec) { ec.clear(); continue; }
            std::filesystem::remove_all(entry.path(), ec);
        }
    }
}

uint64_t sum_llama_cpu_100ns() {
    uint64_t total = 0;
    for (uint32_t pid : win::find_pids_by_name("llama-server.exe")) {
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
    DWORD flags = show_console ? (CREATE_NEW_CONSOLE | CREATE_NEW_PROCESS_GROUP)
                               : (CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP);
    BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, flags, nullptr,
                             work_dir.empty() ? nullptr : work_dir.c_str(), &si, &pi);
    if (!ok) return false;
    if (out_pid) *out_pid = pi.dwProcessId;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

bool launch_script_entry(const AiProfileEntry& p) {
    std::filesystem::path sp(win::utf8_to_wide(p.script_path));
    if (p.script_path.empty() || !std::filesystem::exists(sp)) return false;

    std::wstring work_dir = p.working_dir.empty() ? sp.parent_path().wstring() : win::utf8_to_wide(p.working_dir);
    std::string ext = win::to_lower_ascii(win::wide_to_utf8(sp.extension().wstring()));
    std::wstring extra = win::utf8_to_wide(p.args);

    if (ext == ".ps1") {
        std::wstring args = L"-NoProfile -ExecutionPolicy Bypass -File \"" + sp.wstring() + L"\"";
        if (!extra.empty()) args += L" " + extra;
        return launch_detached(L"powershell.exe", args, work_dir, p.show_console);
    }
    if (ext == ".bat" || ext == ".cmd") {
        std::wstring args = L"/c \"\"" + sp.wstring() + L"\"";
        if (!extra.empty()) args += L" " + extra;
        args += L"\"";
        return launch_detached(L"cmd.exe", args, work_dir, p.show_console);
    }
    return launch_detached(sp.wstring(), extra, work_dir, p.show_console);
}

void launch_companions(const AiProfilesConfig& cfg, const AiProfileEntry& p) {
    std::wstring default_exe = win::utf8_to_wide(cfg.llama_server_exe);
    for (const auto& c : p.companions) {
        std::wstring exe = c.exe_path.empty() ? default_exe : win::utf8_to_wide(c.exe_path);
        if (exe.empty() || !std::filesystem::exists(exe)) continue;
        if (!c.model_path.empty() && !std::filesystem::exists(win::utf8_to_wide(c.model_path))) continue;
        std::wstring args;
        if (!c.model_path.empty()) {
            args = L"-m \"" + win::utf8_to_wide(c.model_path) + L"\" ";
        }
        args += win::utf8_to_wide(c.args);
        std::wstring wd = std::filesystem::path(exe).parent_path().wstring();
        launch_detached(exe, args, wd, c.show_console);
    }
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

std::set<std::string> collect_all_stop_procs(const AiProfilesConfig& cfg) {
    std::set<std::string> procs = {"llama-server.exe", "litellm.exe"};
    for (const auto& p : cfg.profiles) {
        for (const auto& n : p.stop_processes) if (!n.empty()) procs.insert(n);
    }
    for (const auto& e : cfg.extensions) {
        for (const auto& n : e.stop_processes) if (!n.empty()) procs.insert(n);
    }
    return procs;
}

std::vector<std::string> collect_all_cleanup_dirs(const AiProfilesConfig& cfg) {
    std::set<std::string> uniq;
    for (const auto& p : cfg.profiles) {
        for (const auto& d : p.cleanup_dirs) if (!d.empty()) uniq.insert(d);
    }
    for (const auto& e : cfg.extensions) {
        for (const auto& d : e.cleanup_dirs) if (!d.empty()) uniq.insert(d);
    }
    return {uniq.begin(), uniq.end()};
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
            auto t0 = std::chrono::steady_clock::now();
            std::string prev_id;
            std::set<std::string> stop_procs = collect_all_stop_procs(cfg);
            std::vector<std::string> cleanup = collect_all_cleanup_dirs(cfg);
            {
                std::lock_guard<std::mutex> lk(g_ai_mtx);
                prev_id = g_active_profile_id;
                for (const auto& n : g_active_stop_procs) if (!n.empty()) stop_procs.insert(n);
                for (const auto& d : g_active_cleanup_dirs) if (!d.empty()) cleanup.push_back(d);
                g_active_profile_id.clear();
                g_active_profile_name.clear();
                g_last_cpu_time = 0;
                g_last_active_ms = 0;
                g_idle_mins = 0.0;
            }
            int killed_total = 0;
            for (const auto& pname : stop_procs) {
                killed_total += win::kill_processes_by_name_fast(pname);
            }
            clean_dirs(cleanup);
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            nlohmann::json rb = {{"controller", "local_ai"}, {"prev_profile_id", prev_id}};
            return {true, false, "",
                    "Stopped Local AI (" + std::to_string(killed_total) + " process(es)) in " + std::to_string(ms) + " ms",
                    prev_id.empty() ? "" : rb.dump()};
        }

        if (req.action == "status") {
            std::string active;
            bool running = is_local_ai_running(&active);
            nlohmann::json st = {
                {"ai_running", running},
                {"active_model", active},
                {"idle_mins", get_local_ai_idle_mins()}
            };
            return {true, false, "", st.dump(), ""};
        }

        if (req.action == "list_profiles") {
            return {true, false, "", nlohmann::json(cfg).dump(), ""};
        }

        if (req.action == "start_profile") {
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

            // Stop any currently running AI processes & clean temp dirs before switching
            for (const auto& pname : entry->stop_processes) {
                if (!pname.empty()) win::kill_processes_by_name_fast(pname);
            }
            clean_dirs(entry->cleanup_dirs);

            bool ok = false;
            if (entry->kind == "script") {
                ok = launch_script_entry(*entry);
                if (!ok) {
                    return {false, false, "", "Script not found or failed to launch: " + entry->script_path, ""};
                }
            } else {
                std::wstring llama_exe = win::utf8_to_wide(cfg.llama_server_exe);
                if (llama_exe.empty() || !std::filesystem::exists(llama_exe)) {
                    return {false, false, "", "llama-server.exe not configured or missing. Set it in Tab 4 -> AI Settings.", ""};
                }
                std::wstring model_w = win::utf8_to_wide(entry->model_path);
                if (model_w.empty() || !std::filesystem::exists(model_w)) {
                    return {false, false, "", "GGUF model file not found: " + entry->model_path, ""};
                }
                std::wstring args = L"-m \"" + model_w + L"\"";
                if (!entry->args.empty()) args += L" " + win::utf8_to_wide(entry->args);
                std::wstring wd = entry->working_dir.empty()
                                      ? std::filesystem::path(llama_exe).parent_path().wstring()
                                      : win::utf8_to_wide(entry->working_dir);
                ok = launch_detached(llama_exe, args, wd, entry->show_console);
                if (!ok) {
                    return {false, false, "", "Failed to launch llama-server.exe for " + entry->name, ""};
                }
                launch_companions(cfg, *entry);
            }

            {
                std::lock_guard<std::mutex> lk(g_ai_mtx);
                g_active_profile_id = entry->id;
                g_active_profile_name = entry->name.empty() ? entry->id : entry->name;
                g_active_stop_procs = entry->stop_processes;
                g_active_cleanup_dirs = entry->cleanup_dirs;
                g_last_cpu_time = 0;
                g_last_active_ms = win::now_epoch_ms();
                g_last_check_ms = g_last_active_ms;
                g_idle_mins = 0.0;
            }
            return {true, false, "", "Launched: " + (entry->name.empty() ? entry->id : entry->name),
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

bool is_local_ai_running(std::string* out_active_model) {
    auto pids = win::find_pids_by_name("llama-server.exe");
    bool running = !pids.empty();
    if (!running) {
        auto litellm = win::find_pids_by_name("litellm.exe");
        running = !litellm.empty();
    }
    std::lock_guard<std::mutex> lk(g_ai_mtx);
    if (!running) {
        g_active_profile_id.clear();
        g_active_profile_name.clear();
        g_last_cpu_time = 0;
        g_last_active_ms = 0;
        g_idle_mins = 0.0;
    } else if (g_active_profile_name.empty()) {
        g_active_profile_name = "external";
        g_last_active_ms = win::now_epoch_ms();
        g_last_check_ms = g_last_active_ms;
    }
    if (out_active_model) *out_active_model = g_active_profile_name;
    return running;
}

double get_local_ai_idle_mins() {
    auto pids = win::find_pids_by_name("llama-server.exe");
    if (pids.empty()) {
        std::lock_guard<std::mutex> lk(g_ai_mtx);
        g_idle_mins = 0.0;
        return 0.0;
    }
    uint64_t cpu_now = sum_llama_cpu_100ns();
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
